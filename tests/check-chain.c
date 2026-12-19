/* Stereo continuity, tails, headroom and live clocks on a private loopback. */
#include "chain.h"

typedef struct { Session services; pid_t loopback; } Fixture;

static Fixture begin(int rate)
{
    Fixture f = { .services = session(rate) };
    f.loopback = START(BIN "reference",
        "capture.props = { node.name = " EFFECT " media.class = Audio/Sink "
        "audio.position = [ FL FR ] priority.session = 1 state.restore-props = false "
        "filter.smart = true filter.smart.targetable = true filter.smart.target = { node.name = " SINK " } } "
        "playback.props = { node.name = " OUT " target.object = " SINK " audio.position = [ FL FR ] "
        "node.passive = true node.dont-fallback = true node.linger = true node.dont-reconnect = false "
        "node.dont-move = true stream.dont-remix = true state.restore-props = false state.restore-target = false }");
    WAIT(3, is_routed());
    calibrate(rate);
    return f;
}

static void end(Fixture f)
{
    stop(f.loopback);
    WAIT(3, !has_node(EFFECT));
    end_session(f.services);
}

static void switch_test(void)
{
    const int modes[] = {DRY, TONE, BOTH, REVERB, BOTH, DRY, BOTH, TONE, DRY};
    enum { COUNT = 48000 * 5 };
    payload(COUNT);
    Playback p = playback(48000, EFFECT, true, TRACKS);
    for (size_t i = 1; i < G_N_ELEMENTS(modes); i++) {
        g_usleep(480000);
        configure(modes[i], modes[i-1]);
    }
    finish_playback(p);

    /* Stay on the original absolute frame index through filter warm-up.
     * Require 1024 consecutive unambiguous matches for each new mode. */
    g_autofree unsigned char *masks = verify_payload(COUNT, -1);
    int start = 0;
    printf("  Dry → EQ → both → room → both → dry → both → EQ → dry; frames until settled:");
    for (size_t i = 1; i < G_N_ELEMENTS(modes); i++) {
        int end = start;
        while (end < COUNT && (masks[end] & (1 << modes[i-1]))) end++;
        assert(end < COUNT && end - start > 4800);
        unsigned char run[1024];
        memset(run, 1 << modes[i], sizeof run);
        unsigned char *match = memmem(masks + end, COUNT + WINDOW - end, run, sizeof run);
        assert(match);
        start = match - masks;
        assert(end <= start && start < end + WINDOW);
        printf(" %d", start - end);
    }
    assert(COUNT - start > 4800);
    for (int i = start; i < COUNT + WINDOW; i++) assert(masks[i] & (1 << DRY));

    size_t n, onset = 0;
    g_autofree Frame *data = recording(&n);
    while (onset < n && !data[onset].l) onset++;
    assert(n - onset >= COUNT);
    int silent = 0;
    for (size_t i = onset; i < onset + COUNT; i++)
        if (!data[i].l && !data[i].r) silent++;
    printf("; %d silent stereo frames\n", silent);
    assert(!silent);
}

static void tail_test(void)
{
    /* The EQ is neutral at DC. Removing it must not interrupt reflections
     * already in flight in the downstream convolver. */
    configure(BOTH, -1);
    enum { COUNT = 72000 };
    g_autofree Frame *dc = g_new(Frame, COUNT);
    for (int i = 0; i < COUNT; i++) dc[i] = (Frame){.125f, -.125f};
    assert(g_file_set_contents("dc.raw", (const char *)dc, COUNT * sizeof *dc, NULL));
    Playback p = playback(48000, EFFECT, true, ARGS("dc.raw"));
    g_usleep(650000);
    configure(REVERB, BOTH);
    finish_playback(p);

    size_t n, first = 0;
    g_autofree Frame *data = recording(&n);
    while (first < n && fabs(data[first].l) <= .01) first++;
    assert(n - first >= 60000);
    g_autofree Tap *taps = reflections(48000);
    double l = 0, r = 0, peak = 0;
    for (int i = 0; i < 4800; i++) {
        l += taps[i].l;
        r += taps[i].r;
    }
    l = fabs(l / 32768 * .125);
    r = fabs(r / 32768 * .125);
    for (size_t i = first + 12000; i < first + 60000; i++) {
        peak = fmax(peak, fabs(fabs(data[i].l) - l));
        peak = fmax(peak, fabs(fabs(data[i].r) - r));
    }
    printf("  Removing EQ on a constant signal: maximum room output deviation %.7f FS\n", peak);
    assert(peak < 1e-5);
}

static double capture_peak(void)
{
    capture(48000, EFFECT, true);
    size_t n;
    g_autofree Frame *data = recording(&n);
    double peak = 0;
    for (size_t i = 0; i < n; i++)
        peak = fmax(peak, fmax(fabs(data[i].l), fabs(data[i].r)));
    return peak;
}

static void headroom(void)
{
    configure(BOTH, -1);
    g_autofree Impulse *ir = impulse(48000, NULL);
    /* A sign-matched pulse exposes transient gain a sine grid can miss. */
    g_autofree Frame *signal = g_new0(Frame, 3 * WINDOW);
    double l = 0, r = 0;
    for (int i = 0; i < WINDOW; i++) {
        l += fabs(ir->l[i]);
        r += fabs(ir->r[i]);
        signal[2*WINDOW - 1 - i] = (Frame){copysign(.1, ir->l[i]), copysign(.1, ir->r[i])};
    }
    write_frames(signal, 3 * WINDOW);
    double bound = fmax(l, r), peak = capture_peak();
    printf("  Sign-matched pulse: %.3f dB gain; finite impulse L1 estimate %.3f dB\n",
           20 * log10(peak / .1), 20 * log10(bound));
    assert(fabs(peak - .1 * bound) < 1e-4);
    change_graph(2, "{\"type\":\"builtin\",\"name\":\"attenuate\",\"label\":\"linear\",\"control\":{\"Mult\":0.25}}");
    double guarded = capture_peak();
    assert(fabs(guarded - .25 * peak) < 1e-5);
    printf("  Independent guard: peak %.5f → %.5f FS\n", peak, guarded);
    change_slots("[\"audioconvert.filter-graph.0\",null,\"audioconvert.filter-graph.1\",null,"
                 "\"audioconvert.filter-graph.2\",null]");
    measure(48000, EFFECT, true, 1);
}

static void chains(void)
{
    Fixture f = begin(48000);
    switch_test();
    tail_test();
    headroom();
    end(f);
}

static int64_t effect_serial(void)
{
    g_autoptr(Json) g = graph();
    return serial(node(g, EFFECT));
}

static void quanta(int rate, int64_t retained)
{
    const int sizes[] = {128, 256, 512, 1024};
    force_clock("rate", rate);
    for (size_t i = 0; i < G_N_ELEMENTS(sizes); i++) {
        force_clock("quantum", sizes[i]);
        int count = 2 * rate;
        payload(count);
        Playback p = playback(rate, EFFECT, true, TRACKS);
        driver(rate, sizes[i]);
        finish_playback(p);
        g_free(verify_payload(count, BOTH));
        g_assert_cmpint(effect_serial(), ==, retained);
    }
}

static void clocks(void)
{
    /* Calibrate separately, then retain the same loopback for both rates. */
    Fixture f = begin(44100);
    assert(!rename("reference.raw", "reference-44100.raw"));
    end(f);
    f = begin(48000);
    configure(BOTH, -1);
    int64_t retained = effect_serial();
    quanta(48000, retained);
    assert(!rename("reference-44100.raw", "reference.raw"));
    quanta(44100, retained);
    force_clock("quantum", 512);
    force_clock("rate", 48000);
    live_rate("combined", NULL, 0, 0);
    g_assert_cmpint(effect_serial(), ==, retained);
    end(f);
}

int main(int argc, char **argv)
{
    test_init();
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--chains") && strcmp(argv[i], "--clocks")) {
            fputs("Available tests: --chains, --clocks\n", stderr);
            return EXIT_FAILURE;
        }
    }
    write_reflections("/tmp/room-48000.wav", 48000);
    write_reflections("/tmp/room-44100.wav", 44100);
    if (argc == 1) {
        chains();
        clocks();
    }
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--chains")) chains();
        else clocks();
    }
    return 0;
}
