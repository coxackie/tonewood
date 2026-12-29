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

#define DIRECT "direct", SINK, NAME
#define PINNED "direct", SPARE, NAME
#define THROUGH "through", SINK, NAME
#define BYPASSED "bypassed", SINK, NAME

static Json *active_graph(void)
{
    g_autoptr(Json) g = graph();
    EACH_OBJECT(g, link)
        if (kind(link, "Link") && g_strcmp0(text(link, "/info/state"), "active")) return NULL;
    return g_steal_pointer(&g);
}

/* Unlike applications, consume one occurrence per expected stream. */
static void streams(const char *const expected[])
{
    g_autoptr(Snapshot) s = snapshot();
    g_autoptr(Json) g = NULL;
    WAIT(3, (g = active_graph()) != NULL);
    g_autofree char *before = link_signature(g);
    g_autofree char *out = RUN(controller, "streams");
    g_autofree char *after = current_links();
    EQ(after, before);
    g_auto(GStrv) rows = g_strsplit(out, "\n", -1);
    unsigned count = 0;
    for (; *expected; expected += 3, count++) {
        const char *label = "";
        if (*expected[1]) {
            g_autofree char *key = g_strdup_printf("%u:%" G_GINT64_FORMAT, cookie(g), serial(node(g, expected[1])));
            label = g_hash_table_lookup(s->outputs, key);
            assert(label);
        }
        g_autofree char *wanted = g_strconcat(*expected, "\t", label, "\t", expected[2], NULL);
        char **row = rows;
        while (*row && strcmp(*row, wanted)) row++;
        if (!*row) g_error("Missing stream '%s' in '%s'", wanted, out);
        **row = '\0';
    }
    if (count) assert(g_str_has_suffix(out, "\n"));
    g_assert_cmpuint(g_strv_length(rows), ==, count ? count + 1 : 0);
}

#define play(name, target, identity) play_as(name, target, identity, NAME)
static pid_t play_as(const char *name, const char *target, const char *identity, const char *label)
{
    g_autofree char *props = g_strdup_printf("{ node.name = %s application.name = \"%s\" "
                                         "state.restore-target = false %s }", name, label, identity);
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
    pid_t app = play_as("unlinked", "0", PLAYER, "  ");
    WAIT(3, has_node("unlinked"));
    streams(ARGS("unknown", "", ID));
    if (display) gui("missing");
    stop(app);
    WAIT(3, !has_node("unlinked"));
    g_autofree char *route = ctl("follow");
    g_autoptr(Snapshot) s = observed("waiting", NULL, NULL);
    EQ(field(s, "route"), route);
    streams(ARGS(NULL));
    apply(route, "deactivate");
}

static void live(bool display)
{
    list(NULL);
    if (display) {
        gui("empty");
        assert(!g_mkdir_with_parents(".local/share/applications", 0700));
        assert(g_file_set_contents(".local/share/applications/" ID ".desktop",
            "[Desktop Entry]\nType=Application\nName=Music <Box>\nExec=/usr/bin/true\n", -1, NULL));
        pid_t named = play_as("named", "0", PLAYER, ID);
        WAIT(3, has_node("named"));
        streams(ARGS("unknown", "", ID));
        list("0\t" KEY "\t" ID);
        gui("names");
        stop(named);
        WAIT(3, !has_node("named"));
    }
    Device a, b;
    pair(&a, &b);
    pid_t first = play("first", NULL, PLAYER), second = play("second", NULL, PLAYER);
    pid_t other = play("other", NULL, BINARY);
    paths("first", SINK, "second", SINK, "other", SINK);
    streams(ARGS(DIRECT, DIRECT, DIRECT));
    list(INCLUDED, OTHER);
    invalid("include", KEY);
    invalid("exclude");
    invalid("restore", KEY, "extra");
    invalid("exclude", "id:absent");
    invalid("exclude", "id:a\nb");

    g_autofree char *route = ctl("follow");
    paths("first", EFFECT, "second", EFFECT, "other", EFFECT, OUT, SINK);
    g_autoptr(Snapshot) ready = observed("ready", NULL, NULL);
    EQ(field(ready, "route"), route);
    list(INCLUDED, OTHER);
    if (display) gui("switch");
    list(INCLUDED, OTHER);
    pid_t explicit = play("explicit", EFFECT, PLAYER), pinned = play("pinned", SPARE, PLAYER);
    paths("first", EFFECT, "second", EFFECT, "other", EFFECT, "explicit", EFFECT, "pinned", SPARE, OUT, SINK);
    streams(ARGS(THROUGH, THROUGH, THROUGH, THROUGH, PINNED));
    edit("exclude", EXCLUDED, OTHER);
    paths("first", SINK, "second", SINK, "other", EFFECT, "explicit", EFFECT, "pinned", SPARE, OUT, SINK);
    streams(ARGS(DIRECT, DIRECT, THROUGH, THROUGH, PINNED));
    apply(field(ready, "binding"), "bypass");
    expect("bypass", "1");
    streams(ARGS(DIRECT, DIRECT, BYPASSED, BYPASSED, PINNED));
    if (display) gui("bypassed");
    apply(field(ready, "binding"), "restore");
    list(EXCLUDED, OTHER);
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

static bool split_ready(int channels)
{
    g_autoptr(Json) g = graph();
    return port_id(g, "split", "out", "FL", false) > 0 && port_id(g, "split", "out", "FR", false) > 0 &&
           links(g, "split", NULL) == channels && links(g, "split", SINK) == (channels >= 1) &&
           links(g, "split", EFFECT) == (channels == 2);
}

static void split_stream(bool display)
{
    /* Keep this deliberately malformed display name off the other player's exclusion key. */
    pid_t split = play_as("split", "0", BINARY, "Split\\t<Player>");
    WAIT(3, split_ready(0));
    streams(ARGS(DIRECT, THROUGH, "unknown", "", "Split <Player>"));
    g_autoptr(Json) g = graph();
    link_ports(port_id(g, "split", "out", "FL", false), port_id(g, SINK, "in", "FL", false));
    WAIT(3, split_ready(1));
    streams(ARGS(DIRECT, THROUGH, "unknown", "", "Split <Player>"));
    link_ports(port_id(g, "split", "out", "FR", false), port_id(g, EFFECT, "in", "FR", false));
    WAIT(3, split_ready(2));
    streams(ARGS(DIRECT, THROUGH, "mixed", "", "Split <Player>"));
    if (display) gui("split");
    stop(split);
    WAIT(3, !has_node("split"));
}

static void persisted(bool display)
{
    list(EXCLUDED);
    streams(ARGS(NULL));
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
    paths("first", SINK, "third", EFFECT, OUT, SINK);
    list(EXCLUDED, FALLBACK);
    split_stream(display);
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
    persisted(display);
    if (display) stop(display);
    stop(policy);
    stop(server);
    stop(bus);
}
