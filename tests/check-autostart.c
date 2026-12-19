/* Login choices are independent of the current route. No user manager needed. */
#include "graph.h"

static void check(const char *args[], const char *expected, const char *calls, const char *path)
{
    write_text("login-calls", "");
    g_autofree char *saved = g_strdup(getenv("PATH"));
    assert(!setenv("PATH", path, 1));
    g_auto(Result) r = command(args, 4);
    assert(!setenv("PATH", saved, 1));
    g_assert_cmpint(r.status, ==, !*expected);
    EQ(r.out, expected);
    assert(!!*r.err == !*expected);
    g_autofree char *log = read_text("login-calls");
    EQ(log, calls);
}

#define LOGIN(...) ((const char *[]){controller, "autostart", __VA_ARGS__, NULL})
#define CHECK(action, result, log) check(LOGIN(action), result, log, "/tmp/build")
#define SHOW "show\n"
#define ENABLE SHOW "enable\n"
#define DISABLE SHOW "disable\n"

int main(int argc, char **argv)
{
    (void)argv;
    assert(argc == 1);
    test_init();
    CHECK(NULL, "", "");
    CHECK("start", "", "");
    CHECK("--now", "", "");
    check(LOGIN("enable", "--now"), "", "", "/tmp/build");
    check(LOGIN("disable", "other.service"), "", "", "/tmp/build");
    check(LOGIN("status"), "", "", "/nonexistent");
    const char *bad[] = {"", "masked\n", "enabled-runtime\n", "static\n", "enabled\nextra\n", "disabled"};
    for (size_t i = 0; i < G_N_ELEMENTS(bad); ++i) {
        write_text("login-state", bad[i]);
        CHECK("status", "", SHOW);
        CHECK("enable", "", SHOW);
    }
    write_text("login-state", "disabled\n");
    write_text("login-unavailable", "");
    CHECK("enable", "", SHOW);
    assert(!unlink("login-unavailable"));
    CHECK("status", "disabled\n", SHOW);
    CHECK("disable", "disabled\n", SHOW);
    write_text("login-refused", "");
    CHECK("enable", "", ENABLE);
    assert(!unlink("login-refused"));
    write_text("login-ignored", "");
    CHECK("enable", "", ENABLE SHOW);
    assert(!unlink("login-ignored"));
    CHECK("enable", "enabled\n", ENABLE SHOW);
    CHECK("enable", "enabled\n", SHOW);
    assert(access(RUNTIME, F_OK) && access(".config/tonewood", F_OK));
    puts("Autostart: offline, invalid, unsupported, idempotent and refused changes passed");

    pid_t server = start_server(48000), policy = start_policy();
    g_autofree char *route = ctl("follow");
    pid_t pid = host_pid();
    CHECK("disable", "disabled\n", DISABLE SHOW);
    assert(host_pid() == pid);
    expect("route", route);
    CHECK("enable", "enabled\n", ENABLE SHOW);
    assert(host_pid() == pid);
    expect("route", route);
    apply(route, "deactivate");
    CHECK("status", "enabled\n", SHOW);
    expect("route", "inactive");
    stop(policy);
    stop(server);
    puts("Autostart: route and login changes were independent");
}
