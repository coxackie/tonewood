/* Real user manager, only inside the delegated supervision sandbox. */
#include "policy.h"
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>

#define RUN_DIR "/run/phase1"
#define BUS "unix:path=" RUN_DIR "/bus"
#define PREFIX "/tmp/.local"
#define LIB PREFIX "/lib/tonewood"
#define UNITS PREFIX "/lib/systemd/user"
#define UNIT "tonewood.service"
#define DROPIN UNITS "/" UNIT ".d/test.conf"
#define OVERRIDE ".config/systemd/user/" UNIT
#define NEXT ENGINE_PROTOCOL "0"
#define SYSTEMCTL "systemctl", "--user", "--no-pager", "--no-ask-password"

static char *checked(const char *const argv[], int seconds)
{
    g_auto(Result) r = command(argv, seconds);
    if (r.status) {
        g_autofree char *cmd = g_strjoinv(" ", (char **)argv);
        g_error("%s: status %d: %s%s", cmd, r.status, r.out, r.err);
    }
    g_strstrip(r.out);
    return g_steal_pointer(&r.out);
}

#define build(...) g_free(checked(ARGS("make", "-s", "-j2", __VA_ARGS__), 18))
#define systemctl(...) checked(ARGS(SYSTEMCTL, __VA_ARGS__), 15)
#define manage(...) g_free(systemctl(__VA_ARGS__))

static char *property(const char *name)
{
    return systemctl("show", UNIT, "--value", "-p", name);
}

static void check_property(const char *name, const char *expected)
{
    g_autofree char *value = property(name);
    EQ(value, expected);
}

static void empty_directory(const char *path)
{
    g_autoptr(GDir) dir = g_dir_open(path, 0, NULL);
    assert(dir && !g_dir_read_name(dir));
}

static void check_cgroup(pid_t pid, const char *group)
{
    assert(group && *group == '/');
    g_autofree char *path = g_strdup_printf("/proc/%d/cgroup", pid);
    g_autofree char *actual = read_text(path);
    g_autofree char *expected = g_strconcat("0::", group, NULL);
    EQ(g_strstrip(actual), expected);
}

static void setup(void)
{
    /* test_init checked the private PID namespace, home, cwd and PipeWire paths. */
    assert(getuid() != 0);
    check_cgroup(getpid(), "/");
    empty_directory(RUN_DIR);
    empty_directory("/etc");
    EQ(getenv("DBUS_SESSION_BUS_ADDRESS"), BUS);
    EQ(getenv("DBUS_SYSTEM_BUS_ADDRESS"), BUS);
    EQ(getenv("SYSTEMD_UNIT_PATH"), "/tmp/.config/systemd/user:" RUN_DIR "/systemd/user:" UNITS);
    EQ(getenv("SYSTEMD_GENERATOR_PATH"), "/tmp/none");
    EQ(getenv("SYSTEMD_ENVIRONMENT_GENERATOR_PATH"), "/tmp/none");

    const char *path = ".config/wireplumber/wireplumber.conf.d/test.conf";
    g_autoptr(GString) profile = g_string_new_take(read_text(path));
    assert(g_string_replace(profile, "support.dbus = disabled", "support.dbus = required", 0) == 1);
    write_text(path, profile->str);
    build("PREFIX=" PREFIX, "install");
    controller = PREFIX "/bin/tonewoodctl";
    engine = LIB "/tonewood";

    /* Only the default socket delegates. Both names stay in the private mount. */
    assert(!symlink("phase1", RUN_DIR "/pipewire-0"));
    assert(!unsetenv("PIPEWIRE_REMOTE") && !unsetenv("PIPEWIRE_RUNTIME_DIR"));
    g_autofree char *passwd = g_strdup_printf("root:x:0:0::/root:/bin/sh\ntest:x:%u:%u::/tmp:/bin/sh\n",
                                            getuid(), getgid());
    g_autofree char *group = g_strdup_printf("root:x:0:\ntest:x:%u:\n", getgid());
    write_text("/etc/passwd", passwd);
    write_text("/etc/group", group);
    g_autofree char *id = RUN("systemd-id128", "new");
    write_text("/etc/machine-id", id);
    g_autofree char *runtime = g_strdup_printf("/run/user/%u", getuid());
    assert(!mkdir("/run/user", 0755) && !symlink(RUN_DIR, runtime));
    assert(!mkdir("none", 0700));

    const char *targets[] = { "basic", "default", "paths", "sockets", "timers", "shutdown", "exit" };
    for (size_t i = 0; i < G_N_ELEMENTS(targets); i++) {
        g_autofree char *file = g_strconcat(UNITS "/", targets[i], ".target", NULL);
        g_autofree char *unit = g_strdup_printf("[Unit]\nDescription=Private %s\n", targets[i]);
        write_text(file, unit);
    }
    DO("cp", "/usr/lib/systemd/user/graphical-session.target", UNITS);
    write_text(UNITS "/desktop.target", "[Unit]\nRequires=graphical-session.target\nAfter=graphical-session.target\n");
    assert(!mkdir(UNITS "/" UNIT ".d", 0755));
    write_text(DROPIN, "[Service]\nStandardOutput=append:/tmp/service.log\nStandardError=inherit\n");
}

static bool is_socket(const char *path)
{
    struct stat st;
    return !stat(path, &st) && S_ISSOCK(st.st_mode);
}

static bool manager_ready(void)
{
    if (!is_socket(RUN_DIR "/systemd/private")) return false;
    g_auto(Result) r = command(ARGS(SYSTEMCTL, "is-active", "default.target"), 15);
    return !strcmp(g_strstrip(r.out), "active");
}

static pid_t start_manager(void)
{
    assert(access(RUN_DIR "/systemd/private", F_OK) && errno == ENOENT);
    g_autofree char *path = g_strdup(getenv("PATH"));
    assert(!setenv("PATH", "/tmp/none", 1));
    g_autofree char *route = ctl("follow");
    apply(route, "deactivate");
    assert(!setenv("PATH", path, 1));
    puts("Installed controller without a user manager or systemctl starts standalone");

    pid_t manager = START("/usr/lib/systemd/systemd", "--user", "--unit=default.target", "--log-target=console");
    WAIT(3, manager_ready());
    check_cgroup(manager, "/init.scope");
    check_property("FragmentPath", UNITS "/" UNIT);
    check_property("Type", "notify");
    return manager;
}

/* Keep all properties from the same systemctl reply, including the PID at readiness. */
static char **wait_state(const char *wanted)
{
    gint64 deadline = g_get_monotonic_time() + 6 * G_USEC_PER_SEC;
    for (;;) {
        g_autofree char *raw = systemctl("show", UNIT, "-p", "ActiveState,MainPID,Result,NRestarts,ControlGroup");
        g_auto(GStrv) info = g_strsplit(raw, "\n", -1);
        if (!g_strcmp0(g_environ_getenv(info, "ActiveState"), wanted)) return g_steal_pointer(&info);
        if (g_get_monotonic_time() >= deadline) g_error("Expected %s, got:\n%s", wanted, raw);
        g_usleep(30000);
    }
}

static pid_t owned(void)
{
    g_auto(GStrv) info = wait_state("active");
    pid_t pid = host_pid();
    g_autofree char *number = g_strdup_printf("%d", pid);
    EQ(g_environ_getenv(info, "MainPID"), number);
    EQ(g_environ_getenv(info, "NRestarts"), "0");
    check_cgroup(pid, g_environ_getenv(info, "ControlGroup"));
    return pid;
}

static bool alone(const char *path, const char *pid)
{
    g_autofree char *procs = read_text(path);
    return !strcmp(g_strstrip(procs), pid);
}

static void check_adoption(pid_t manager, pid_t pid)
{
    g_autofree char *path = g_strdup_printf("/proc/%d/status", pid);
    g_autofree char *status = read_text(path);
    g_autofree char *parent = g_strdup_printf("\nPPid:\t%d\n", manager);
    assert(strstr(status, parent));
    g_autofree char *group = property("ControlGroup");
    assert(*group == '/');
    g_autofree char *procs = g_strconcat("/sys/fs/cgroup", group, "/cgroup.procs", NULL);
    g_autofree char *number = g_strdup_printf("%d", pid);
    WAIT(3, alone(procs, number));
}

static void inactive(void)
{
    g_auto(GStrv) info = wait_state("inactive");
    EQ(g_environ_getenv(info, "MainPID"), "0");
    EQ(g_environ_getenv(info, "Result"), "success");
    g_autofree char *status = ctl("status");
    EQ(status, "inactive");
}

static void stop_route(const char *route)
{
    apply(route, "deactivate");
    inactive();
}

static void autostart(bool enable)
{
    g_autofree char *result = ctl("autostart", enable ? "enable" : "disable");
    EQ(result, enable ? "enabled" : "disabled");
}

static void check_pending(const char *route)
{
    g_autoptr(Snapshot) s = observed("pending", NULL, NULL);
    EQ(field(s, "route"), route);
}

static void standalone_follow(void)
{
    g_autofree char *route = ctl("follow");
    check_pending(route);
    check_property("ActiveState", "inactive");
    apply(route, "deactivate");
}

static void standalone(void)
{
    assert(!setenv("PIPEWIRE_REMOTE", "phase1", 1));
    standalone_follow();
    assert(!unsetenv("PIPEWIRE_REMOTE"));
    assert(!setenv("PIPEWIRE_RUNTIME_DIR", RUN_DIR, 1));
    standalone_follow();
    assert(!unsetenv("PIPEWIRE_RUNTIME_DIR"));
    const char *installed = controller;
    controller = BIN "tonewoodctl";
    standalone_follow();
    controller = installed;

    g_autofree char *target = setting("default_output");
    assert(target);
    const char *modes[] = { "--device", "--explicit" };
    for (size_t i = 0; i < G_N_ELEMENTS(modes); i++) {
        g_autofree char *route = ctl("activate", modes[i], target);
        reject(NULL, "follow");
        check_property("ActiveState", "inactive");
        apply(route, "deactivate");
    }
    autostart(false);
    g_autofree char *route = ctl("follow");
    check_pending(route);
    pid_t pid = host_pid();
    autostart(true);
    reject(NULL, "follow");
    g_assert_cmpint(host_pid(), ==, pid);
    check_property("ActiveState", "inactive");
    apply(route, "deactivate");
    puts("Custom socket, checkout, fixed and disabled starts standalone; enable never adopts");
}

/* Before MAINPID handoff it is the launcher's child that waits for the route lock. */
static bool at_lock(void)
{
    g_autofree char *pid = property("MainPID");
    g_autofree char *path = g_strdup_printf("/proc/%s/task/%s/children", pid, pid);
    g_autofree char *children = NULL;
    if (!g_file_get_contents(path, &children, NULL, NULL)) return false;
    char *rest = children, *child;
    while ((child = strsep(&rest, " \n"))) {
        if (!*child) continue;
        g_autofree char *fds = g_strdup_printf("/proc/%s/fd", child);
        g_autoptr(GDir) dir = g_dir_open(fds, 0, NULL);
        if (!dir) continue;
        const char *name;
        while ((name = g_dir_read_name(dir))) {
            g_autofree char *fd = g_build_filename(fds, name, NULL);
            g_autofree char *target = g_file_read_link(fd, NULL);
            if (!g_strcmp0(target, RUNTIME)) return true;
        }
    }
    return false;
}

static void contention(void)
{
    int fd = open(RUNTIME, O_DIRECTORY | O_CLOEXEC);
    assert(fd >= 0 && !flock(fd, LOCK_EX | LOCK_NB));
    reject("busy", "follow");
    manage("start", "--no-block", UNIT);
    WAIT(3, at_lock());
    assert(!close(fd));
    owned();
    g_autoptr(Snapshot) pending = observed("pending", NULL, NULL);
    stop_route(field(pending, "route"));

    pid_t requests[8];
    int status[G_N_ELEMENTS(requests)];
    char outputs[G_N_ELEMENTS(requests)][32];
    for (size_t i = 0; i < G_N_ELEMENTS(requests); i++) {
        g_snprintf(outputs[i], sizeof outputs[i], "follow-%zu.out", i);
        requests[i] = start_cmd(NULL, outputs[i], ARGS(controller, "follow"));
    }
    for (size_t i = 0; i < G_N_ELEMENTS(requests); i++) status[i] = finish(requests[i], 15);
    owned();
    g_autoptr(Snapshot) current = observed("pending", NULL, NULL);
    const char *route = field(current, "route");
    unsigned successes = 0;
    for (size_t i = 0; i < G_N_ELEMENTS(requests); i++) {
        assert(status[i] == 0 || status[i] == 1);
        if (status[i]) continue;
        g_autofree char *out = read_text(outputs[i]);
        EQ(g_strstrip(out), route);
        successes++;
    }
    assert(successes);
    stop_route(route);
    puts("Brief service lock contention, busy writer and eight simultaneous starts passed");
}

static void reactivation(pid_t manager, Device a, Device b, const char *initial)
{
    mpris_player();
    pid_t app = play_stream(PLAY, NULL, NULL);
    int64_t original = active_path(SINK, false).play;
    g_autofree char *stale = g_strdup(initial);
    for (int i = 0; i < 8; i++) {
        g_autofree char *route = ctl("follow");
        g_assert_cmpint(active_path(SINK, true).play, ==, original);
        pid_t pid = owned();
        g_autoptr(Snapshot) current = observed("ready", NULL, NULL);
        EQ(field(current, "route"), route);
        reject(NULL, stale, "deactivate");
        if (!i) {
            const char *binding = field(current, "binding");
            apply(binding, "trim", "0.5");
            apply(binding, "bypass");
            apply(binding, "restore");
            select_sink(b);
            g_assert_cmpint(active_path(SPARE, true).play, ==, original);
            select_sink(a);
            g_assert_cmpint(active_path(SINK, true).play, ==, original);
            g_autoptr(Snapshot) back = observed("ready", NULL, NULL);
            EQ(field(back, "trim_scale"), "0.5");
        }
        g_assert_cmpint(owned(), ==, pid);
        stop_route(route);
        g_assert_cmpint(active_path(SINK, false).play, ==, original);
        g_assert_cmpint(pause_count(), ==, 0);
        empty_directory(RUNTIME);
        g_free(stale);
        stale = g_steal_pointer(&route);
    }

    apply("follow");
    active_path(SINK, true);
    check_adoption(manager, owned());
    manage("stop", "desktop.target");
    inactive();
    g_assert_cmpint(active_path(SINK, false).play, ==, original);
    g_assert_cmpint(pause_count(), ==, 0);
    g_autofree char *log = read_text("session.log");
    if (strstr(log, "Supervising process") || strstr(log, "with signal SIGKILL"))
        g_error("Unexpected supervision warning or forced shutdown:\n%s", log);

    /* Positive control: actual output loss must reach this same MPRIS player. */
    destroy_id(a.id);
    WAIT(3, pause_count() > 0);
    stop(app);
    select_sink(add_sink(SINK, 1000, NULL));
    WAIT(3, is_default(SINK));
    puts("Rapid supervised starts, stale stops, live edits, A/B/A and logout without Pause passed");
}

static void failed(const char *result)
{
    g_auto(GStrv) info = wait_state("failed");
    EQ(g_environ_getenv(info, "Result"), result);
    g_autofree char *status = ctl("status");
    EQ(status, "inactive");
}

static void failed_starts(void)
{
    manage("mask", UNIT);
    reject(NULL, "follow");
    inactive();
    manage("unmask", UNIT);
    autostart(true);
    const char *path = UNITS "/" UNIT;
    g_autofree char *original = read_text(path);
    g_autoptr(GString) obsolete = g_string_new(original);
    assert(g_string_replace(obsolete, "Type=notify", "Type=forking", 0) == 1);
    assert(g_string_replace(obsolete, "--service-follow", "follow", 0) == 1);
    write_text(path, obsolete->str);
    manage("daemon-reload");
    reject(NULL, "follow");
    inactive();
    write_text(path, original);
    DO("cp", path, OVERRIDE);
    manage("daemon-reload");
    reject(NULL, "follow");
    inactive();
    assert(!unlink(OVERRIDE));

    g_autofree char *dropin = read_text(DROPIN);
    g_autofree char *missing = g_strconcat(dropin, "Environment=PATH=/tmp/none\n", NULL);
    write_text(DROPIN, missing);
    manage("daemon-reload");
    reject("not confirmed", "follow");
    failed("exit-code");
    assert(file_contains("service.log", "tonewoodctl: systemd-notify:"));
    g_autofree char *slow = g_strconcat(dropin, "TimeoutStartSec=300ms\nExecStartPre=/usr/bin/sleep 3\n", NULL);
    write_text(DROPIN, slow);
    manage("daemon-reload");
    reject("not confirmed", "follow");
    failed("timeout");
    write_text(DROPIN, dropin);
    manage("daemon-reload");
    puts("Masked, obsolete and mismatched units refused; notification failure and timeout had no fallback");
}

static void replacement(void)
{
    g_autofree char *route = ctl("follow");
    pid_t pid = owned();
    g_autofree char *number = g_strdup_printf("%d", pid);
    g_autoptr(Snapshot) pending = observed("pending", NULL, NULL);
    const char *binding = field(pending, "binding");
    apply(binding, "trim", "0.5");
    build("BUILD=next", "ENGINE_PROTOCOL=" NEXT, "engine");
    const char *dirs[] = { "build", "next" };
    const char *files[] = { "tonewood", "tonewoodctl", "sample-limiter.so", "dynamic-bass.so" };
    for (size_t i = 0; i < G_N_ELEMENTS(dirs); i++) {
        for (size_t j = 0; j < G_N_ELEMENTS(files); j++) {
            g_autofree char *src = g_build_filename(dirs[i], files[j], NULL);
            g_autofree char *dst = g_build_filename(LIB, files[j], NULL);
            DO("cp", src, "replacement");
            assert(!rename("replacement", dst));
        }
        g_autoptr(Snapshot) s = snapshot();
        EQ(field(s, "engine_updated"), "1");
        EQ(field(s, "route"), route);
        check_property("MainPID", number);
        if (!i) {
            assert(!field(s, "restart_required"));
            apply(binding, "trim", "0.25");
        } else {
            EQ(field(s, "restart_required"), "1");
            reject("restart", binding, "bypass");
        }
    }
    stop_route(route);
    g_autofree char *current = ctl("follow");
    g_assert_cmpstr(current, !=, route);
    g_assert_cmpint(owned(), !=, pid);
    g_autoptr(Snapshot) s = observed("pending", NULL, NULL);
    EQ(field(s, "engine_protocol"), NEXT);
    EQ(field(s, "trim_scale"), "0.25");
    reject(NULL, route, "deactivate");
    stop_route(current);
    puts("Compatible and incompatible package replacements and explicit relaunch passed");
}

int main(void)
{
    test_init();
    setup();
    pid_t bus = START("dbus-daemon", "--session", "--nofork", "--nopidfile", "--address=" BUS);
    WAIT(3, is_socket(RUN_DIR "/bus"));
    pid_t server = start_server(48000);
    pid_t manager = start_manager();
    reject(NULL, "--service-follow");
    assert(!setenv("NOTIFY_SOCKET", "", 1) && !setenv("INVOCATION_ID", "", 1));
    reject("launcher failed", "--service-follow");
    assert(!unsetenv("NOTIFY_SOCKET") && !unsetenv("INVOCATION_ID"));
    autostart(true);
    inactive();
    manage("start", "desktop.target");
    pid_t pid = owned();
    g_autoptr(Snapshot) initial = observed("waiting", NULL, NULL);
    const char *route = field(initial, "route");
    check_adoption(manager, pid);
    pid_t policy = start_policy();
    Device a, b;
    pair(&a, &b);
    check_pending(route);
    autostart(false);
    g_assert_cmpint(owned(), ==, pid);
    stop_route(route);
    autostart(true);
    puts("Login before policy and outputs, verified MainPID and disable while active passed");

    standalone();
    contention();
    reactivation(manager, a, b, route);
    failed_starts();
    replacement();

    apply("follow");
    pid = owned();
    snapshot_free(observed("pending", NULL, NULL));
    assert(!kill(pid, SIGKILL));
    failed("signal");
    apply("follow");
    owned();
    snapshot_free(observed("pending", NULL, NULL));
    stop(server);
    g_auto(GStrv) failure = wait_state("failed");
    EQ(g_environ_getenv(failure, "Result"), "exit-code");
    EQ(g_environ_getenv(failure, "NRestarts"), "0");
    finish(policy, 5);
    assert(!waitpid(manager, NULL, WNOHANG) && !waitpid(bus, NULL, WNOHANG));
    puts("No automatic restart after engine crash or server loss");
    return 0;
}
