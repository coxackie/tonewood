#define _GNU_SOURCE
#include "autostart.h"
#include "route.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define UNIT "tonewood.service"

enum state { UNAVAILABLE, DISABLED, ENABLED };

static bool systemctl(const char *action, const char *option, char *out, size_t size)
{
    int fds[2];
    if (pipe(fds) < 0) return false;
    pid_t child = fork();
    if (!child) {
        close(fds[0]);
        if (dup2(fds[1], STDOUT_FILENO) < 0) _exit(126);
        if (fds[1] != STDOUT_FILENO) close(fds[1]);
        alarm(10);
        execlp("systemctl", "systemctl", "--user", "--no-pager", "--no-ask-password",
               action, option, UNIT, (char *)NULL);
        _exit(127);
    }
    close(fds[1]);
    size_t n = 0;
    ssize_t count;
    while ((count = read(fds[0], out + n, size - n)) > 0) n += count;
    close(fds[0]);
    int status;
    if (child < 0 || waitpid(child, &status, 0) != child || status || count < 0 || n == size || memchr(out, 0, n))
        return false;
    out[n] = 0;
    return true;
}

/* is-enabled can work offline and cannot distinguish disabled from missing by exit status. */
static enum state login_state(void)
{
    char line[64];
    if (!systemctl("show", "--property=UnitFileState", line, sizeof line)) return UNAVAILABLE;
    if (!strcmp(line, "UnitFileState=enabled\n")) return ENABLED;
    if (!strcmp(line, "UnitFileState=disabled\n")) return DISABLED;
    return UNAVAILABLE;
}

bool supervision(bool *enabled)
{
    *enabled = false;
    /* A checkout or a client addressing a different server must never start
     * the desktop installation. The unit lives beside the private lib directory. */
    if (getenv("PIPEWIRE_REMOTE") || getenv("PIPEWIRE_RUNTIME_DIR") || getenv("PIPEWIRE_CORE") ||
        getenv("PIPEWIRE_CONFIG_DIR") || getenv("PIPEWIRE_CONFIG_NAME") || getenv("PIPEWIRE_PROPS")) return true;
    char path[PATH_MAX];
    struct stat installed, live;
    if (!sibling_path(path, sizeof path, "../systemd/user/" UNIT)) return false;
    if (stat(path, &installed)) return errno == ENOENT;
    const char *dir = getenv("XDG_RUNTIME_DIR");
    if (!dir || snprintf(path, sizeof path, "%s/systemd/private", dir) >= (int)sizeof path) return false;
    if (stat(path, &live)) return errno == ENOENT;
    if (!S_ISSOCK(live.st_mode)) return false;

    char info[PATH_MAX + 256];
    if (!systemctl("show", "--property=UnitFileState,ActiveState,FragmentPath,NeedDaemonReload,Type",
                   info, sizeof info)) return false;
    bool current = false, notify = false, stopped = false, matching = false;
    char *rest = info, *line;
    while ((line = strsep(&rest, "\n"))) {
        if (!strcmp(line, "UnitFileState=disabled")) return true;
        if (!strcmp(line, "UnitFileState=enabled")) *enabled = true;
        if (!strcmp(line, "NeedDaemonReload=no")) current = true;
        if (!strcmp(line, "Type=notify")) notify = true;
        if (!strcmp(line, "ActiveState=inactive") || !strcmp(line, "ActiveState=failed")) stopped = true;
        if (!strncmp(line, "FragmentPath=", 13) && !stat(line + 13, &live))
            matching = live.st_dev == installed.st_dev && live.st_ino == installed.st_ino;
    }
    return *enabled && current && notify && stopped && matching;
}

int start_service(void)
{
    char line[64];
    if (!systemctl("start", "--job-mode=fail", line, sizeof line) ||
        !systemctl("show", "--property=MainPID", line, sizeof line) || strncmp(line, "MainPID=", 8)) return -1;
    char *end;
    long pid = strtol(line + 8, &end, 10);
    return pid > 1 && pid <= INT_MAX && !strcmp(end, "\n") ? (int)pid : -1;
}

/* Notify from ExecStart itself, but only after the user manager has adopted
 * the engine. An earlier MAINPID handoff makes systemd treat it as a non-child
 * and can cause immediate SIGKILL instead of a graceful logout. */
int service_launcher(void)
{
    const char *socket = getenv("NOTIFY_SOCKET"), *invocation = getenv("INVOCATION_ID");
    int fds[2];
    if (!socket || !*socket || !invocation || !*invocation || pipe2(fds, O_CLOEXEC)) return -1;
    pid_t launcher = fork();
    if (!launcher) {
        close(fds[0]);
        return fds[1];
    }
    close(fds[1]);
    int status;
    uint32_t pid;
    if (launcher < 0 || waitpid(launcher, &status, 0) != launcher || status ||
        read(fds[0], &pid, sizeof pid) != sizeof pid || pid <= 1) return -1;
    char argument[32];
    snprintf(argument, sizeof argument, "--pid=%u", pid);
    execlp("systemd-notify", "systemd-notify", "--ready", argument, (char *)NULL);
    perror("tonewoodctl: systemd-notify");
    return -1;
}

int autostart(const char *action)
{
    enum state wanted = UNAVAILABLE;
    if (action && !strcmp(action, "enable")) wanted = ENABLED;
    else if (action && !strcmp(action, "disable")) wanted = DISABLED;
    else if (!action || strcmp(action, "status")) {
        fputs("usage: tonewoodctl autostart status|enable|disable\n", stderr);
        return EXIT_FAILURE;
    }

    enum state current = login_state();
    if (current == UNAVAILABLE) {
        fputs("tonewoodctl: login startup unavailable; check the systemd user session and " UNIT "\n", stderr);
        return EXIT_FAILURE;
    }
    if (wanted != UNAVAILABLE && current != wanted) {
        char line[64];
        if (!systemctl(action, "--quiet", line, sizeof line) || login_state() != wanted) {
            fputs("tonewoodctl: login startup change not confirmed; check autostart status\n", stderr);
            return EXIT_FAILURE;
        }
        current = wanted;
    }
    return puts(current == ENABLED ? "enabled" : "disabled") >= 0 && !fflush(stdout) ? EXIT_SUCCESS : EXIT_FAILURE;
}
