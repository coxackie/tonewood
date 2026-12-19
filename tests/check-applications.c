/* Exercise the installed exclusion policy only in the disposable namespace. */
#include "policy.h"

#define STAGE "/tmp/stage/usr"
#define LIB STAGE "/lib/tonewood/"
#define POLICY STAGE "/share/wireplumber/"
#define STATE ".local/state/wireplumber/tonewood-exclusions"
#define ID "local.Test.Player"
#define KEY "id:" ID
#define NAME "Test <Player>"
#define BINARY "application.process.binary = test-player"
#define PLAYER "application.id = " ID " " BINARY

static void install(void)
{
    g_auto(Result) r = command(ARGS("make", "-s", "PREFIX=/usr", "DESTDIR=/tmp/stage", "install"), 18);
    if (r.status) g_error("make install: status %d\n%s%s", r.status, r.out, r.err);
    assert(file_contains(STAGE "/share/licenses/tonewood/LICENSE", "Version 3, 29 June 2007"));
    assert(file_contains(STAGE "/share/licenses/tonewood/THIRD_PARTY.md", "GPL-3.0-only"));
    assert(g_file_test(POLICY "wireplumber.conf.d/90-tonewood.conf", G_FILE_TEST_IS_REGULAR));
    assert(g_file_test(POLICY "scripts/tonewood-exclusions.lua", G_FILE_TEST_IS_REGULAR));
    controller = STAGE "/bin/tonewoodctl";
    engine = LIB "tonewood";
}

static pid_t start_display(void)
{
    assert(!symlink("/fonts", "/etc/fonts"));
    /* The GTK client finds tonewoodctl next to its own executable. */
    DO("cp", BIN "applications-test", LIB "applications-test");
    pid_t display = START("gtk4-broadwayd", ":7");
    WAIT(3, file_count("/run/phase1/*broadway*"));
    return display;
}

static void gui(const char *step)
{
    g_auto(Result) r = command(ARGS("env", "G_DEBUG=fatal-warnings", "GTK_A11Y=test", "GTK_IM_MODULE=simple",
                                  "GDK_BACKEND=broadway", "BROADWAY_DISPLAY=:7", "GSK_RENDERER=cairo",
                                  "GSETTINGS_BACKEND=memory", LIB "applications-test", step), 7);
    if (r.status) g_error("Applications page %s: status %d\n%s%s", step, r.status, r.out, r.err);
    fputs(r.out, stdout);
}

static bool policy_ready(void)
{
    g_autofree char *metadata = RUN("pw-cli", "ls", "Metadata");
    return strstr(metadata, "sm-objects") && strstr(metadata, "tonewood-exclusions");
}

static pid_t staged_policy(void)
{
    pid_t policy = START("env", "XDG_DATA_DIRS=" STAGE "/share:/usr/share", "wireplumber", "-p", "test");
    WAIT(3, policy_ready());
    return policy;
}

/* Exact, distinct TSV rows, independent of registry enumeration order. */
#define INCLUDED "0\t" KEY "\t" NAME
#define EXCLUDED "1\t" KEY "\t" NAME
#define OTHER "0\tbinary:test-player\t" NAME
#define FALLBACK "0\tname:" NAME "\t" NAME
#define list(...) applications(ARGS(controller, "applications"), 0, ARGS(__VA_ARGS__))
#define edit(action, ...) applications(ARGS(controller, "applications", action, KEY), 0, ARGS(__VA_ARGS__))
#define invalid(...) applications(ARGS(controller, "applications", __VA_ARGS__), 1, ARGS(NULL))

static void applications(const char *const argv[], int status, const char *const expected[])
{
    g_autofree char *out = control(argv, status, NULL);
    g_auto(GStrv) rows = g_strsplit(out, "\n", -1);
    unsigned count = 0;
    for (; expected[count]; count++)
        if (!g_strv_contains((const char *const *)rows, expected[count]))
            g_error("Missing application row '%s' in '%s'", expected[count], out);
    g_assert_cmpuint(g_strv_length(rows), ==, count);
}

static pid_t play(const char *name, const char *target, const char *identity)
{
    g_autofree char *props = g_strdup_printf("{ node.name = %s application.name = \"" NAME "\" "
                                         "state.restore-target = false %s }", name, identity);
    return start_cmd("/dev/zero", NULL, ARGS("pw-cat", "-p", "--raw", "--rate", "48000", "--format", "f32",
                     "--channels", "2", "--channel-map", "FL,FR", "--latency", "512", "-P", props,
                     target ? "--target" : "-", target, "-"));
}

static bool linked(const char *const routes[])
{
    g_autoptr(Json) g = graph();
    for (size_t i = 0; routes[i]; i += 2)
        if (!stereo(g, routes[i], routes[i+1]) || !running(g, routes[i])) return false;
    return true;
}
#define paths(...) WAIT(3, linked(ARGS(__VA_ARGS__)))

static void switch_output(Device sink, const char *name)
{
    select_sink(sink);
    paths("first", name, "second", name, "other", EFFECT, OUT, name);
}

static void missing(bool display)
{
    invalid(NULL);
    if (display) gui("missing");
    g_autofree char *route = ctl("follow");
    g_autoptr(Snapshot) s = observed("waiting", NULL, NULL);
    EQ(field(s, "route"), route);
    apply(route, "deactivate");
}

static void live(bool display)
{
    list(NULL);
    if (display) gui("empty");
    Device a, b;
    pair(&a, &b);
    pid_t first = play("first", NULL, PLAYER), second = play("second", NULL, PLAYER);
    pid_t other = play("other", NULL, BINARY);
    paths("first", SINK, "second", SINK, "other", SINK);
    list(INCLUDED, OTHER);
    invalid("include", KEY);
    invalid("exclude");
    invalid("restore", KEY, "extra");
    invalid("exclude", "id:absent");
    invalid("exclude", "id:a\nb");

    g_autofree char *route = ctl("follow");
    paths("first", EFFECT, "second", EFFECT, "other", EFFECT);
    list(INCLUDED, OTHER);
    if (display) gui("switch");
    list(INCLUDED, OTHER);
    pid_t explicit = play("explicit", EFFECT, PLAYER), pinned = play("pinned", SPARE, PLAYER);
    paths("explicit", EFFECT, "pinned", SPARE);
    edit("exclude", EXCLUDED, OTHER);
    paths("first", SINK, "second", SINK, "other", EFFECT, "explicit", EFFECT, "pinned", SPARE);
    edit("exclude", EXCLUDED, OTHER);
    g_assert_cmpint(pause_count(), ==, 0);
    puts("Exact identity, all occurrences, explicit choices, live exclusion without Pause passed");

    switch_output(b, SPARE);
    switch_output(a, SINK);
    g_autoptr(Json) g = graph();
    g_autofree char *id = g_strdup_printf("%d", id_of(node(g, "first")));
    g_autofree char *metadata = RUN("pw-metadata", "-n", "default", id);
    assert(!strstr(metadata, "target.object"));
    edit("restore", INCLUDED, OTHER);
    paths("first", EFFECT, "second", EFFECT, "other", EFFECT);
    g_assert_cmpint(pause_count(), ==, 0);
    puts("Follow A/B/A and restore without pinning the player passed");

    stop(explicit);
    stop(pinned);
    stop(second);
    stop(other);
    edit("exclude", EXCLUDED);
    paths("first", SINK);
    stop(first);
    apply(route, "deactivate");
    WAIT(5, file_contains(STATE, KEY));
}

static void persisted(void)
{
    list(EXCLUDED);
    pid_t first = play("first", NULL, PLAYER);
    paths("first", SINK);
    /* The same node name alone must not opt a third-party filter into exclusions. */
    pid_t unmarked = START("env", "PIPEWIRE_DLCLOSE=false", BIN "reference",
        "capture.props = { node.name = " EFFECT " media.class = Audio/Sink "
        "audio.position = [ FL FR ] priority.session = 1 state.restore-props = false "
        "filter.smart = true filter.smart.targetable = true } "
        "playback.props = { node.name = " OUT " audio.position = [ FL FR ] node.passive = true "
        "node.linger = true node.dont-reconnect = false stream.dont-remix = true "
        "state.restore-props = false state.restore-target = false }");
    paths("first", EFFECT);
    /* A bare loopback has no player handoff on shutdown. */
    stop(first);
    stop(unmarked);
    WAIT(3, !has_node(EFFECT));

    first = play("first", NULL, PLAYER);
    paths("first", SINK);
    g_autofree char *route = ctl("follow");
    g_autoptr(Snapshot) s = observed("pending", NULL, NULL);
    EQ(field(s, "route"), route);
    paths("first", SINK);
    apply(route, "deactivate");
    paths("first", SINK);
    puts("Persistence across policy and engine restarts, unmarked filter unaffected");

    g_autofree char *token = setting("default_output");
    g_autofree char *fixed = ctl("activate", "--device", token);
    pid_t third = play("third", NULL, "");
    paths("first", SINK, "third", EFFECT);
    list(EXCLUDED, FALLBACK);
    stop(first);
    edit("restore", FALLBACK);
    first = play("first", NULL, PLAYER);
    paths("first", EFFECT, "third", EFFECT);
    apply(fixed, "deactivate");
    paths("first", SINK, "third", SINK);
    g_autofree char *log = read_text("session.log");
    assert(!strstr(log, "tonewood-exclusions.lua:"));
    puts("Fixed device, offline removal, name fallback and clean deactivation passed");
    stop(first);
    stop(third);
}

int main(int argc, char **argv)
{
    assert(argc == 1 || (argc == 2 && !strcmp(argv[1], "--gui")));
    test_init();
    install();
    pid_t bus = private_bus();
    mpris_player();
    pid_t display = argc == 2 ? start_display() : 0;
    pid_t server = start_server(48000), policy = start_policy();
    missing(display);
    stop(policy);
    policy = staged_policy();
    live(display);
    stop(policy);
    policy = staged_policy();
    persisted();
    if (display) stop(display);
    stop(policy);
    stop(server);
    stop(bus);
}
