/* Foreground host, independent of the controller and its runtime files. */
#include "chain.h"
#include "policy.h"
#include <sys/wait.h>

#define OTHER "test.other"
#define HALF "{\"type\":\"builtin\",\"name\":\"attenuate\",\"label\":\"linear\",\"control\":{\"Mult\":0.5}}"

static char *decimal(int64_t value)
{
    return g_strdup_printf("%" G_GINT64_FORMAT, value);
}

static void refused(const char *mode, unsigned instance, const char *target, const char *reason)
{
    g_autofree char *server = decimal(instance);
    g_auto(Result) r = command(ARGS(engine, mode, server, target), 7);
    if (r.status != 1 || !strstr(r.err, EFFECT) || !strstr(r.err, reason))
        g_error("%s %s %s: expected %s, got %d: %s", mode, server, target, reason, r.status, r.err);
}

/* A new link between the same endpoints is not the original link. */
static void retained(Json *before, Json *after)
{
    EACH_OBJECT(before, obj) {
        if (!kind(obj, "Link") && !kind(obj, "Node")) continue;
        Json *current = object_id(after, id_of(obj));
        assert(current && serial(current) == serial(obj));
        if (kind(obj, "Node"))
            EQ(text(current, "/info/props/node.name"), text(obj, "/info/props/node.name"));
    }
}

static bool connected(pid_t host, Json *other)
{
    assert(waitpid(host, NULL, WNOHANG) == 0);
    g_autoptr(Json) g = graph();
    if (other) {
        retained(other, g);
        assert(stereo(g, OTHER, SPARE));
    }
    return links(g, NULL, NULL) == (other ? 4 : 2) && stereo(g, OUT, SINK);
}

static pid_t launch(const char *mode, Json *other)
{
    g_autoptr(Json) before = graph();
    int64_t target = serial(node(before, SINK));
    g_autofree char *server = decimal(cookie(before)), *key = decimal(target);
    pid_t host = START(engine, mode, server, key);
    WAIT(3, connected(host, other));
    g_autoptr(Json) g = graph();
    Json *sink = node(g, EFFECT), *out = node(g, OUT);
    assert(number(out, "/info/props/target.object") == target);
    EQ(text(sink, "/info/props/tonewood.mode"), mode + 2);
    EQ(text(sink, "/info/props/node.description"), "Tonewood (Audio Processing)");
    EQ(text(out, "/info/props/node.description"), "Tonewood (Audio Processing)");
    EQ(default_output(g), SINK);
    assert(host_pid() == host);
    return host;
}

static void clean(pid_t host, int status)
{
    g_assert_cmpint(finish(host, 3), ==, status);
    WAIT(3, !has_node(EFFECT));
    check_clean();
}

static void handoff(pid_t host, int sig)
{
    pid_t play = player(48000, "client.raw", PLAY, EFFECT);
    Path original = active_path(SINK, true);
    g_usleep(350000);
    assert(!kill(host, sig));
    assert(active_path(SINK, false).play == original.play);
    g_autoptr(Json) g = graph();
    assert(links(g, NULL, NULL) == 2 && stereo(g, PLAY, SINK));
    stop(play);
    WAIT(3, !has_node(PLAY));
    clean(host, sig == SIGKILL ? -SIGKILL : 0);
}

static void live_gain(int rate, const double expected[], int n)
{
    g_autofree char *count = decimal(rate * n / 2);
    assert(!finish(start_cmd(NULL, "in.raw", ARGS(BIN "frames", "generate", count)), 2));
    Playback p = playback(rate, EFFECT, false, NULL);
    g_autoptr(Json) before = n > 2 ? graph() : NULL;
    for (int i = 1; i < n; i++) {
        g_usleep(420000);
        change_graph(0, expected[i] == 1 ? NULL : HALF);
        /* finish_playback checks the final path; also check intermediate edits. */
        if (i + 1 == n) break;
        g_autoptr(Json) g = graph();
        retained(before, g);
        retained(g, before);
        const char *names[] = {PLAY, EFFECT, OUT, SINK, REC};
        for (size_t j = 0; j < G_N_ELEMENTS(names); j++) {
            Json *fmt = at(node(before, names[j]), "/info/params/Format/0");
            assert(fmt && running(g, names[j]) && json_object_equal(fmt, at(node(g, names[j]), "/info/params/Format/0")));
        }
    }
    finish_playback(p);
    assert(!finish(start_cmd("out.raw", "gains", ARGS(BIN "frames", "verify", count)), 2));
    FILE *f = fopen("gains", "r");
    assert(f);
    int previous = -1, frame;
    double gain;
    for (int i = 0; i < n; i++) {
        assert(fscanf(f, "%d %lf", &frame, &gain) == 2);
        assert(frame > previous && (i || !frame));
        g_assert_cmpfloat(gain, ==, expected[i]);
        previous = frame;
    }
    char extra;
    assert(fscanf(f, " %c", &extra) == EOF && feof(f));
    fclose(f);
}

static void explicit_route(void)
{
    g_autoptr(Json) g = graph();
    unsigned instance = cookie(g);
    int64_t id = serial(node(g, SINK));
    g_autofree char *key = decimal(id), *absent = decimal(id + 100000);
    refused("--explicit", instance ^ 1, key, "server instance");
    refused("--explicit", instance, absent, "not available");
    refused("--device", instance, "-1", "usage");
    refused("--explicit", instance, "1 node.name=other", "usage");
    DO("pw-cli", "create-node", "adapter", "{ factory.name = support.null-audio-sink media.class = Audio/Sink "
       "node.name = test.mono priority.session = 1 audio.position = [ MONO ] object.linger = true }");
    WAIT(3, has_node("test.mono"));
    g_autoptr(Json) devices = graph();
    Json *mono = node(devices, "test.mono");
    g_autofree char *target = decimal(serial(mono));
    refused("--explicit", instance, target, "stereo");
    destroy_id(id_of(mono));
    check_clean();

    pid_t watcher = start_cmd(NULL, "defaults.log", ARGS("stdbuf", "-oL", "pw-metadata", "-n", "default",
                                                         "-m", "0", "default.audio.sink"));
    WAIT(3, file_contains("defaults.log", SINK));
    pid_t host = launch("--explicit", NULL);
    refused("--device", instance, key, "already in use");
    live_gain(48000, (double[]){1, .5}, 2);
    measure(48000, SINK, true, 1);
    live_gain(48000, (double[]){.5, 1, .5}, 3);
    handoff(host, SIGTERM);
    assert(waitpid(watcher, NULL, WNOHANG) == 0);
    stop(watcher);
    assert(!file_contains("defaults.log", EFFECT));
    puts("Explicit gains, unchanged default and SIGTERM handoff verified");
}

enum { COUNT = 3 * 48000 };

static void tracks(int mode)
{
    Playback p = playback(48000, EFFECT, true, TRACKS);
    g_usleep(500000);
    finish_playback(p);
    g_free(verify_payload(COUNT, mode));
}

static void combined(Session s)
{
    measure(48000, SINK, true, 1);
    idle((pid_t[]){s.server, s.policy}, 2, 3);
    pid_t host = launch("--device", NULL);
    measure(48000, EFFECT, true, 1);
    configure(BOTH, -1);
    g_autofree Impulse *cold = impulse(48000, NULL);
    idle((pid_t[]){s.server, s.policy, host}, 3, 3);
    printf("  Host private: %d KiB\n", private_kib(host));
    calibrate(48000);
    configure(BOTH, -1);
    g_free(impulse(48000, cold));

    payload(COUNT);
    g_autofree char *maps = g_strdup_printf("/proc/%d/maps", host);
    tracks(BOTH);
    configure(DRY, -1);
    tracks(DRY);
    assert(file_contains(maps, "libfftw3f.so"));
    configure(BOTH, -1);
    tracks(BOTH);
    pid_t play = busy_player();
    int warmed = 0;
    for (int cycle = 0; cycle <= 60; cycle++) {
        configure(BOTH, -1);
        configure(DRY, -1);
        if (cycle != 10 && cycle != 60) continue;
        g_usleep(100000);
        assert(waitpid(play, NULL, WNOHANG) == 0 && file_contains(maps, "libfftw3f.so"));
        if (cycle == 10) warmed = private_kib(host);
        else printf("  Host private change over 50 warmed cycles: %+d KiB\n", private_kib(host) - warmed);
    }
    stop(play);
    WAIT(3, is_routed());
    measure(48000, EFFECT, true, 1);
    configure(BOTH, -1);
    tracks(BOTH);
    handoff(host, SIGKILL);
    puts("Device insertion, EQ + room, master bypass, restore and SIGKILL handoff verified");
}

static bool independent(void)
{
    g_autoptr(Json) g = graph();
    return links(g, NULL, NULL) == 2 && stereo(g, OTHER, SPARE) && running(g, OTHER);
}

static void unrelated(void)
{
    Device spare = add_sink(SPARE, 500, NULL);
    pid_t play = player(48000, "client.raw", OTHER, SPARE);
    WAIT(3, independent());
    g_autoptr(Json) original = graph();
    pid_t host = launch("--device", original);
    change_graph(0, HALF);
    assert(!kill(host, SIGTERM) && !finish(host, 3));
    WAIT(3, independent());
    g_autoptr(Json) after = graph();
    retained(original, after);
    assert(waitpid(play, NULL, WNOHANG) == 0);
    stop(play);
    destroy_id(spare.id);
    check_clean();
    puts("Unrelated player kept its original links to the spare sink");
}

static void loss(void)
{
    pid_t host = launch("--explicit", NULL);
    g_autoptr(Json) g = graph();
    Json *sink = node(g, SINK);
    Device spare = add_sink(SPARE, 500, NULL);
    destroy_id(id_of(sink));
    g_assert_cmpint(finish(host, 3), ==, 1);
    g_autoptr(Json) lost = graph();
    assert(!links(lost, NULL, NULL) && !node(lost, EFFECT));
    Device fresh = add_sink(SINK, 1000, NULL);
    assert(fresh.serial != serial(sink));
    g_autofree char *stale = decimal(serial(sink));
    refused("--explicit", cookie(g), stale, "not available");
    destroy_id(spare.id);
    WAIT(3, is_default(SINK));
    check_clean();
    host = launch("--explicit", NULL);
    assert(!kill(host, SIGINT));
    clean(host, 0);

    host = launch("--explicit", NULL);
    g_autoptr(Json) active = graph();
    int link_id = -1;
    EACH_OBJECT(active, link)
        if (kind(link, "Link")) link_id = id_of(link);
    destroy_id(link_id);
    clean(host, 1);
    host = launch("--explicit", NULL);
    g_autoptr(Json) next = graph();
    destroy_id(id_of(node(next, EFFECT)));
    clean(host, 1);
    puts("Target, single-link and virtual sink loss, stale serial and SIGINT verified");
}

static void restarts(Session s)
{
    g_autoptr(Json) old = graph();
    pid_t host = launch("--explicit", NULL);
    change_graph(0, HALF);
    stop(s.policy);
    g_assert_cmpint(finish(host, 3), ==, 1);
    WAIT(3, !has_node(EFFECT));
    s.policy = start_policy();
    WAIT(3, is_default(SINK));
    check_clean();
    host = launch("--explicit", NULL);
    stop(s.server);
    g_assert_cmpint(finish(host, 3), ==, 1);
    finish(s.policy, 4);
    s = session(44100);
    g_autoptr(Json) fresh = graph();
    g_autofree char *key = decimal(serial(node(fresh, SINK)));
    refused("--explicit", cookie(old), key, "server instance");
    host = launch("--explicit", NULL);
    live_gain(44100, (double[]){1, .5, 1}, 3);
    assert(!kill(host, SIGTERM));
    clean(host, 0);
    end_session(s);
    puts("Policy and server restarts, stale cookie and fresh 44.1 kHz playback verified");
}

int main(void)
{
    test_init();
    write_reflections("/tmp/room-48000.wav", 48000);
    write_reflections("/tmp/room-44100.wav", 44100);
    assert(!finish(start_cmd(NULL, "client.raw", ARGS(BIN "frames", "generate", "192000")), 2));
    Session s = session(48000);
    combined(s);
    explicit_route();
    unrelated();
    loss();
    restarts(s);
}
