/* The panel and its in-Shell assertions remain JS. Only this driver runs outside Shell. */
#include "policy.h"
#include <sys/wait.h>

#define EXT "share/gnome-shell/extensions/tonewood@local/"

int main(int argc, char **argv)
{
    (void)argv;
    assert(argc == 1);
    test_init();
    pid_t bus = private_bus();
    assert(!symlink("/fonts", "/etc/fonts"));
    assert(!g_mkdir_with_parents("lib/tonewood", 0700));
    DO("cp", BIN "tonewood", BIN "tonewoodctl", BIN "dynamic-bass.so", BIN "sample-limiter.so", "lib/tonewood/");
    DO("make", "-s", "PREFIX=/tmp", "install-gnome");
    assert(file_contains(EXT "LICENSE", "Version 3, 29 June 2007"));
    assert(!access(EXT "wave-symbolic.svg", R_OK));
    assert(!rename(EXT "extension.js", EXT "panel.js"));
    assert(!rename(EXT "controller.js", EXT "native.js"));
    DO("cp", "/tests/gnome-controller.js", EXT "controller.js");
    DO("cp", "/tests/gnome.js", EXT "extension.js");
    assert(!g_mkdir_with_parents("share/applications", 0700));
    write_text("share/applications/io.github.coxackie.Tonewood.desktop",
               "[Desktop Entry]\nType=Application\nName=Test\nExec=/usr/bin/touch /tmp/launched\n");
    DO("gsettings", "set", "org.gnome.shell", "enabled-extensions", "['tonewood@local']");
    Session s = session(48000);
    pid_t shell = START("gnome-shell", "--headless", "--no-x11", "--virtual-monitor", "800x600");
    WAIT(18, !access("result", F_OK) || waitpid(shell, NULL, WNOHANG) == shell);
    g_autofree char *result = read_text("result");
    EQ(result, "pass");
    g_autofree char *status = ctl("status");
    EQ(status, "inactive");
    stop(shell);
    g_autofree char *log = read_text("session.log");
    char *rest = log, *line;
    while ((line = strsep(&rest, "\n")))
        if (strstr(line, "tonewood@local") && (strstr(line, "ERROR") || strstr(line, "WARNING")))
            g_error("%s", line);
    end_session(s);
    stop(bus);
    puts("GNOME Shell: installation guards, menu, failed read, notifications, bypass, edits and teardown passed");
}
