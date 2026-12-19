/* Controller resource use, clock changes and sustained playback in private sessions. */
#include "chain.h"
#include "switch.h"
#include <sys/wait.h>

static void install_room(const char *route)
{
    g_autofree Tap *taps = reflections(48000);
    room(route, taps, 4800);
}

static char *combined(bool reference)
{
    char *route = activate();
    apply(route, "eq", BANDS);
    if (reference) g_free(tone_reference(48000));
    install_room(route);
    return route;
}

static const char legend[] = "Server / policy / optional host: private, PSS, anonymous PSS, shared-memory PSS (KiB), FDs";

static void print_sample(Footprint f)
{
    printf(" (%d, %d, %d, %d, %d)", f.private, f.pss, f.anon, f.shared, f.fds);
}

static void report(Session s, pid_t host)
{
    print_sample(footprint(s.server));
    print_sample(footprint(s.policy));
    if (host) print_sample(footprint(host));
    putchar('\n');
}

/* Sample like-for-like states, with no registry observer running. */
static void checkpoint(Session s, pid_t host, int cycle, const int points[5])
{
    for (int i = 0; i < 5; i++) {
        if (cycle != points[i]) continue;
        g_usleep(150000);
        printf("  %3d:", cycle);
        report(s, host);
    }
}

static void memory(void)
{
    const int regular[] = {1, 5, 20, 50, 100}, direct[] = {1, 5, 10, 25, 50};
    puts(legend);
    Session s = session(48000);
    g_autofree char *key = destination();
    puts("Dry activation/removal");
    for (int i = 1; i <= 100; i++) {
        g_autofree char *dry = ctl("activate", "--device", key);
        apply(dry, "deactivate");
        checkpoint(s, 0, i, regular);
    }
    end_session(s);

    s = session(48000);
    g_autofree char *route = combined(false);
    pid_t play = busy_player(), host = host_pid();
    g_autofree char *before = current_links();
    puts("Read-only reattachment");
    for (int i = 1; i <= 100; i++) {
        apply("status");
        checkpoint(s, host, i, regular);
    }
    puts("Active verification");
    for (int i = 1; i <= 100; i++) {
        matched(route, BOTH, "verify");
        checkpoint(s, host, i, regular);
    }
    puts("Active bypass/restore");
    for (int i = 1; i <= 100; i++) {
        matched(route, DRY, "bypass");
        matched(route, BOTH, "restore");
        checkpoint(s, host, i, regular);
    }
    assert(waitpid(play, NULL, WNOHANG) == 0);
    g_autofree char *after = current_links();
    EQ(after, before);
    matched(route, BOTH, "verify");
    stop(play);
    assert(!unlink("long.raw"));
    WAIT(3, is_routed());
    deactivate(route);
    end_session(s);

    s = session(48000);
    puts("Registry observation alone");
    for (int i = 1; i <= 100; i++) {
        json_object_put(graph());
        checkpoint(s, 0, i, regular);
    }
    end_session(s);

    s = session(48000);
    puts("Direct player creation");
    const Frame silence[4800] = {0};
    write_frames(silence, G_N_ELEMENTS(silence));
    for (int i = 1; i <= 50; i++) {
        play = start_cmd("in.raw", NULL, ARGS("pw-cat", "-p", "--raw", "--format", "f32",
                         "--rate", "48000", "--channels", "2", "-P", "{ node.name = " PLAY " }", "-"));
        g_assert_cmpint(finish(play, 3), ==, 0);
        checkpoint(s, 0, i, direct);
    }
    end_session(s);

    s = session(48000);
    puts("Direct monitor creation");
    for (int i = 1; i <= 50; i++) {
        stop(recorder(48000));
        checkpoint(s, 0, i, direct);
    }
    end_session(s);
}

static bool unlinked(void)
{
    g_autoptr(Json) g = graph();
    return !links(g, NULL, NULL);
}

static void captures(void)
{
    const int points[] = {1, 2, 5, 10, 20};
    puts(legend);
    payload(24000);
    for (int active = 0; active < 2; active++) {
        Session s = session(48000);
        g_autofree char *route = active ? combined(false) : NULL;
        pid_t host = active ? host_pid() : 0;
        const char *target = active ? EFFECT : SINK;
        printf("Overlapping player + recorder: %s\n", target);
        for (int i = 1; i <= 20; i++) {
            Playback p = playback(48000, target, true, TRACKS);
            g_usleep(150000);
            finish_playback(p);
            WAIT(3, active ? is_routed() : unlinked());
            checkpoint(s, host, i, points);
        }
        g_usleep(5500000);
        printf("  After suspend:");
        report(s, host);
        if (route) apply(route, "deactivate");
        end_session(s);
    }
}

static Session fixed_allocator(void)
{
    /* Only the disposable server inherits the glibc override, not policy or the product. */
    assert(!getenv("MALLOC_MMAP_THRESHOLD_"));
    assert(!setenv("MALLOC_MMAP_THRESHOLD_", "131072", 1));
    pid_t server = start_server(48000);
    assert(!unsetenv("MALLOC_MMAP_THRESHOLD_"));
    pid_t policy = start_policy();
    add_sink(SINK, 1000, NULL);
    WAIT(3, is_default(SINK));
    return (Session){server, policy};
}

static void mixed(void)
{
    for (int fixed = 0; fixed < 2; fixed++) {
        printf("  Server allocator: %s\n", fixed ? "fixed threshold" : "default");
        Session s = fixed ? fixed_allocator() : session(48000);
        g_autofree char *key = destination();
        for (int i = 1; i <= 20; i++) {
            g_autofree char *route = ctl("activate", "--device", key);
            int start = private_kib(s.server);
            g_autofree Impulse *ir = impulse(48000, NULL);
            for (int j = 0; j < WINDOW; j++)
                assert(ir->l[j] == (j == 0) && ir->r[j] == (j == 0));
            Footprint live = footprint(s.server);
            int dirty = dirty_heap(s.server);
            deactivate(route);
            g_usleep(100000);
            if (i > 5 && i % 5) continue;
            printf("  Cycle %d server private at launch %d after capture", i, start);
            print_sample(live);
            printf(" dirty heap %d after removal", dirty);
            print_sample(footprint(s.server));
            printf(" policy %d\n", private_kib(s.policy));
        }
        end_session(s);
    }
}

/* Measure native conversion of the single 48 kHz IR independently of the EQ. */
static double pilot_gain(int rate)
{
    const Profile eq = {0, 1, {{"PK", 9600, -12, 8}}};
    Session s = session(rate);
    g_autofree char *route = activate();
    install_room(route);
    g_autofree Impulse *ir = impulse(rate, NULL);
    double gain = spectrum_db(ir->r, WINDOW, rate, 9600) + expected_db(rate, 9600, &eq);
    deactivate(route);
    end_session(s);
    return gain;
}

static void clocks(void)
{
    double db48000 = pilot_gain(48000), db44100 = pilot_gain(44100);
    Session s = session(48000);
    force_clock("quantum", 512);
    live_rate("direct", NULL, 0, 0);
    g_autofree char *route = activate();
    apply(route, "eq", "pk:9600:-12:8");
    install_room(route);
    pid_t owner = host_pid();
    live_rate("controller", route, db48000, db44100);
    apply(route, "bypass");
    live_rate("bypass", NULL, 0, 0);
    apply(route, "restore");
    assert(host_pid() == owner);
    deactivate(route);
    end_session(s);
}

static void sustained(void)
{
    enum { COUNT = 60 * 48000 };
    const int elapsed[] = {2, 20, 40, 57};
    Session s = session(48000);
    g_autofree char *route = combined(true);
    pid_t host = host_pid();
    payload(COUNT);
    Playback p = playback(48000, EFFECT, true, TRACKS);
    gint64 start = g_get_monotonic_time();
    for (size_t i = 0; i < G_N_ELEMENTS(elapsed); i++) {
        gint64 left = start + elapsed[i] * G_USEC_PER_SEC - g_get_monotonic_time();
        if (left > 0) g_usleep(left);
        matched(route, BOTH, "verify");
        printf("  %ds private KiB (server, policy, host): %d %d %d\n", elapsed[i],
               private_kib(s.server), private_kib(s.policy), private_kib(host));
    }
    assert(waitpid(p.player, NULL, WNOHANG) == 0);
    finish_playback(p);
    g_free(verify_payload(COUNT, BOTH));
    printf("  Three-file payload: %d stereo frames plus tail verified\n", COUNT);
    deactivate(route);
    end_session(s);
}

int main(int argc, char **argv)
{
    test_init();
    const struct { const char *option; void (*run)(void); } tests[] = {
        {"--memory", memory}, {"--captures", captures}, {"--mixed", mixed},
        {"--clocks", clocks}, {"--sustained", sustained}
    };
    bool selected[G_N_ELEMENTS(tests)] = {0};
    for (int i = 1; i < argc; i++) {
        size_t j = 0;
        while (j < G_N_ELEMENTS(tests) && strcmp(argv[i], tests[j].option)) j++;
        if (j == G_N_ELEMENTS(tests)) {
            fprintf(stderr, "Unknown reliability option: %s\n", argv[i]);
            return 2;
        }
        selected[j] = true;
    }
    for (size_t i = 0; i < G_N_ELEMENTS(tests); i++)
        if (argc == 1 || selected[i]) tests[i].run();
    return 0;
}
