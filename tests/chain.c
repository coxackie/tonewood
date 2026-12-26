/* Independent stereo EQ and room references for the private chain tests. */
#include "chain.h"
#include <fcntl.h>

Tap *reflections(int rate)
{
    static const struct { int ms; Tap tap; } echoes[] = {
        {0, {24576, 22528}}, {11, {6144, 0}}, {17, {0, 5120}},
        {29, {4096, 3072}}, {53, {-2048, 2048}}, {87, {3072, 4096}}
    };
    Tap *taps = g_new0(Tap, rate / 10);
    for (size_t i = 0; i < G_N_ELEMENTS(echoes); i++) {
        int offset = lrint(rate * echoes[i].ms / 1000.0);
        assert(offset < rate / 10);
        taps[offset] = echoes[i].tap;
    }
    return taps;
}

void write_reflections(const char *path, int rate)
{
    g_autofree Tap *taps = reflections(rate);
    write_wav(path, rate, taps, rate / 10);
}

static Impulse *room_response(int rate)
{
    assert(rate / 10 <= WINDOW);
    g_autofree Tap *taps = reflections(rate);
    Impulse *ir = g_new0(Impulse, 1);
    for (int i = 0; i < rate / 10; i++) {
        ir->l[i] = taps[i].l / 32768.0;
        ir->r[i] = taps[i].r / 32768.0;
    }
    return ir;
}

Impulse *tone_reference(int rate)
{
    /* continuity reads the measured mono EQ followed by the known stereo
     * kernel, never a recording of the cascade it is supposed to check. */
    enum { EQ_TAPS = 384 };
    float ref[EQ_TAPS + 2 * WINDOW];
    Impulse *tone = impulse(rate, NULL);
    g_autofree Impulse *ir = room_response(rate);
    double tail = 0;
    for (int i = 0; i < WINDOW; i++) {
        assert(fabs(tone->l[i] - tone->r[i]) < TOLERANCE);
        if (i < EQ_TAPS) ref[i] = tone->l[i];
        else tail += fabs(tone->l[i]);
        ref[EQ_TAPS + 2*i] = ir->l[i];
        ref[EQ_TAPS + 2*i + 1] = ir->r[i];
    }
    assert(tail < 1e-5);
    assert(g_file_set_contents("reference.raw", (const char *)ref, sizeof ref, NULL));
    return tone;
}

#define GRAPH(...) #__VA_ARGS__
static const char tone_graph[] = GRAPH({
    "nodes": [{"type":"builtin", "name":"eq", "label":"param_eq", "config":{"filters":[
        {"type":"bq_peaking", "freq":1300, "gain":6, "q":1.0},
        {"type":"bq_peaking", "freq":4100, "gain":-3, "q":1.4},
        {"type":"bq_peaking", "freq":8500, "gain":2, "q":0.8}]}}],
    "inputs":["eq:In 1", "eq:In 2"], "outputs":["eq:Out 1", "eq:Out 2"]
});
static const char room_graph[] = GRAPH({
    "nodes": [
        {"type":"builtin", "name":"left", "label":"convolver",
         "config":{"filename":["/tmp/room-48000.wav", "/tmp/room-44100.wav"], "channel":0}},
        {"type":"builtin", "name":"right", "label":"convolver",
         "config":{"filename":["/tmp/room-48000.wav", "/tmp/room-44100.wav"], "channel":1}}],
    "inputs":["left:In", "right:In"], "outputs":["left:Out", "right:Out"]
});

static void stage(Json *params, const char *key, const char *graph)
{
    assert(!json_object_array_add(params, json_object_new_string(key)));
    assert(!json_object_array_add(params, graph ? json_object_new_string(graph) : NULL));
}

void configure(int mode, int previous)
{
    /* Higher slots run first. Even an identical graph resets its history,
     * so submit only the changed slots, together in a single Props update. */
    int changed = previous == -1 ? BOTH : mode ^ previous;
    if (!changed) return;
    g_autoptr(Json) params = json_object_new_array();
    if (changed & TONE) stage(params, "audioconvert.filter-graph.1", mode & TONE ? tone_graph : NULL);
    if (changed & REVERB) stage(params, "audioconvert.filter-graph.0", mode & REVERB ? room_graph : NULL);
    change_slots(json_object_to_json_string_ext(params, JSON_C_TO_STRING_PLAIN | JSON_C_TO_STRING_NOSLASHESCAPE));
}

void calibrate(int rate)
{
    configure(TONE, -1);
    g_free(tone_reference(rate));
    configure(REVERB, TONE);
    g_autofree Impulse *ir = room_response(rate);
    g_free(impulse(rate, ir));
    configure(BOTH, REVERB);
    g_autofree Impulse *both = impulse(rate, NULL);
    const double *room_channels[] = {ir->l, ir->r}, *channels[] = {both->l, both->r};
    Profile profile = TONE_PROFILE;
    double hz[481 + G_N_ELEMENTS(profile.bands)], error = 0, peak = -INFINITY;
    int count = frequency_grid(&profile, hz);
    for (int i = 0; i < count; i++) {
        double tone = expected_db(rate, hz[i], &profile);
        for (int ch = 0; ch < 2; ch++) {
            double predicted = spectrum_db(room_channels[ch], rate / 10, rate, hz[i]) + tone;
            double measured = spectrum_db(channels[ch], WINDOW, rate, hz[i]);
            error = fmax(error, fabs(measured - predicted));
            peak = fmax(peak, measured);
        }
    }
    printf("  %d Hz stereo EQ + room: max error %.5f dB, peak %+.3f dB, "
           "full-scale sine margin needed %.3f dB\n", rate, error, peak, fmax(0, peak));
    assert(error < .03 && peak > 0);
    configure(DRY, -1);
}

static char *continuity(const char *action, int count, const char *input, int seconds, size_t expected)
{
    g_autofree char *n = g_strdup_printf("%d", count);
    /* Keep binary masks separate from diagnostics, which must survive sandbox exit. */
    int in = input ? open(input, O_RDONLY) : -1;
    int out = open("continuity.raw", O_CREAT | O_TRUNC | O_WRONLY, 0600);
    assert((!input || in >= 0) && out >= 0);
    pid_t pid = spawn_fds(in, out, STDERR_FILENO, ARGS(BIN "continuity", action, n));
    if (input) close(in);
    close(out);
    g_assert_cmpint(finish(pid, seconds), ==, 0);
    char *data;
    size_t bytes;
    assert(g_file_get_contents("continuity.raw", &data, &bytes, NULL));
    g_assert_cmpuint(bytes, ==, expected);
    return data;
}

void payload(int count)
{
    /* Non-quantum file boundaries, joined into one playback stream. */
    int cuts[] = {0, WINDOW + count / 3 + 17, WINDOW + 2 * count / 3 + 31, count + 2 * WINDOW};
    g_autofree char *data = continuity("generate", count, NULL, 4, cuts[3] * sizeof(Frame));
    for (int i = 0; i < 3; i++)
        assert(g_file_set_contents(TRACKS[i], data + cuts[i] * sizeof(Frame),
                                   (cuts[i+1] - cuts[i]) * sizeof(Frame), NULL));
}

unsigned char *verify_payload(int count, int mode)
{
    static const char *names[] = {"dry", "tone", "room", "both"};
    int n = count + WINDOW;
    const char *action = mode == BOTH ? "verify-both" : "verify";
    unsigned char *masks = (unsigned char *)continuity(action, count, "out.raw", 10, n);
    if (mode == -1) return masks;
    assert(mode >= DRY && mode <= BOTH);
    int first = -1, last = -1, mismatches = 0, tail = 0;
    for (int i = 0; i < n; i++) {
        if (masks[i] & (1 << mode)) continue;
        if (first < 0) first = i;
        last = i;
        tail += i >= count;
        mismatches++;
    }
    if (mismatches) g_error("%s: %d mismatches, first at frame %d, last %d, tail %d",
                            names[mode], mismatches, first, last, tail);
    return masks;
}

static void observe_clock(const char *route, pid_t owner, int rate)
{
    g_autofree char *report = ctl(route, "verify");
    g_autofree char *target = g_strdup_printf("target_rate=%d ", rate);
    printf("  Driver %d %s\n", rate, report);
    assert(strstr(report, "observed=3 unknown=0 check=matched") && strstr(report, target));
    assert(g_str_has_prefix(report, route) && report[strlen(route)] == ' ' && host_pid() == owner);
}

void live_rate(const char *mode, const char *route, double db48000, double db44100)
{
    /* Resample a fixed 48 kHz client. At 9.6 kHz the two right-channel
     * kernels give sharply different gains. */
    const int rates[] = {48000, 44100, 48000};
    bool direct = !strcmp(mode, "direct"), combined = !strcmp(mode, "combined");
    bool controlled = !strcmp(mode, "controller");
    assert(direct || combined || (controlled && route) || !strcmp(mode, "bypass"));
    pid_t owner = controlled ? host_pid() : 0;
    enum { COUNT = 48000 * 5, LENGTH = COUNT + 2 * WINDOW };
    g_autofree Frame *pilot = g_new0(Frame, LENGTH);
    for (int i = 0; i < COUNT; i++) {
        float sample = .1 * sin(2 * G_PI * i / 5 + .2);
        pilot[WINDOW + i] = (Frame){sample, sample};
    }
    assert(g_file_set_contents("pilot.raw", (const char *)pilot, LENGTH * sizeof *pilot, NULL));
    printf("  Live rate control: %s\n", mode);
    Playback p = playback(48000, direct ? SINK : EFFECT, true, ARGS("pilot.raw"));
    gint64 until = g_get_monotonic_time();
    for (size_t i = 0; i < G_N_ELEMENTS(rates); i++) {
        force_clock("rate", rates[i]);
        g_usleep(250000);
        driver(rates[i], 512);
        if (controlled) observe_clock(route, owner, rates[i]);
        /* pw-top can return early on node events. Keep the full plateau. */
        until += 1500000;
        gint64 left = until - g_get_monotonic_time();
        if (left > 0) g_usleep(left);
    }
    finish_playback(p);

    size_t n, onset = 0;
    g_autofree Frame *data = recording(&n);
    while (onset < n && fabs(data[onset].r) <= .01) onset++;
    for (size_t i = 0; i < G_N_ELEMENTS(rates); i++) {
        int rate = rates[i];
        size_t start = onset + i * 72000 + 24000;
        assert(start + 12000 <= n);
        double sum = 0, expected = 0;
        for (size_t j = start; j < start + 12000; j++) {
            double x = data[j].r;
            sum += x * x;
        }
        double gain = 20 * log10(sqrt(sum / 12000) * sqrt(2) / .1);
        if (controlled) expected = rate == 48000 ? db48000 : db44100;
        if (combined) {
            g_autofree Impulse *ir = room_response(rate);
            expected = spectrum_db(ir->r, rate / 10, rate, 9600) + expected_db(rate, 9600, &TONE_PROFILE);
        }
        printf("  Active pilot at %d: %+.3f dB vs expected %+.3f dB\n", rate, gain, expected);
        assert(fabs(gain - expected) < .1);
    }
    int zeros = 0, run = 0, longest = 0;
    double peak = 0;
    for (size_t i = onset + 24000; i < MIN(n, onset + 192000); i++) {
        if (data[i].r == 0) {
            zeros++;
            run++;
            longest = MAX(longest, run);
        } else run = 0;
        peak = fmax(peak, fabs(data[i].r));
    }
    printf("  During clock changes: %d silent samples; longest run %.3f ms; peak %.5f FS\n",
           zeros, longest / 48.0, peak);
}
