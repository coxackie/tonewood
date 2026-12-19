/* Dynamic Bass: detector response, live adjustments and seven-slot recovery. */
#include "eq.h"
#include "plugin-cost.h"

#define MODULE BIN "dynamic-bass.so"
#define MISSING "private dynamic bass unavailable"

static void tone(int rate, double hz, int seconds, double left, double right)
{
    int count = seconds * rate;
    g_autofree Frame *data = g_new(Frame, count);
    for (int i = 0; i < count; ++i) {
        double x = sin(2 * G_PI * hz * i / rate);
        data[i] = (Frame){ left * x, right * x };
    }
    write_frames(data, count);
}

static void gain(int rate, double hz, double expected)
{
    const double levels[] = { .125, .0625 };
    tone(rate, hz, 3, levels[0], levels[1]);
    capture(rate, EFFECT, false);
    size_t count;
    g_autofree Frame *data = recording(&count);
    /* Skip recorder padding and two seconds of detector settling, then measure twelve cycles. */
    int n = lround(12 * rate / hz);
    g_autofree double *samples = g_new(double, n);
    for (int ch = 0; ch < 2; ++ch) {
        size_t start = 0;
        while (start < count && fabs(ch ? data[start].r : data[start].l) <= .01) ++start;
        start += 2 * rate;
        assert(start + n <= count);
        for (int i = 0; i < n; ++i)
            samples[i] = ch ? data[start + i].r : data[start + i].l;
        double db = spectrum_db(samples, n, rate, hz) - 20 * log10(levels[ch] * n / 2);
        printf("  %d Hz, %.3f Hz tone: %+.3f dB, expected %+.1f\n", rate, hz, db, expected);
        assert(fabs(db - expected) < .2);
    }
}

static void selected(bool on, const char *db, bool configured)
{
    g_autoptr(Snapshot) s = snapshot();
    EQ(field(s, "bass"), on ? "1" : "0");
    EQ(field(s, "bass_set"), configured ? "1" : "0");
    EQ(field(s, "bass_db"), db);
}

#define FLAG "bass_enabled=1\n"
#define LEVEL "bass_db=12\n"
#define LEGACY PRESETS "/Legacy.conf"

static void legacy(const char *preset, const char *replacement)
{
    g_autoptr(GString) text = g_string_new(preset);
    assert(g_string_replace(text, FLAG LEVEL, replacement, 0) == 1);
    write_text(LEGACY, text->str);
    assert(!chmod(LEGACY, 0600));
}

static void invalid(const char *route)
{
    g_autofree char *before = read_text(RUNTIME "/selection");
    g_autofree char *preset = read_text(PRESETS "/Enabled.conf");
    assert(strstr(preset, "limiter_enabled=1\nlimiter_db=-2.4\n" FLAG LEVEL));
    const char *broken[] = { FLAG, LEVEL, LEVEL FLAG, FLAG FLAG LEVEL, FLAG LEVEL LEVEL, "bass_enabled=2\n" LEVEL };
    for (size_t i = 0; i < G_N_ELEMENTS(broken); ++i) {
        legacy(preset, broken[i]);
        reject(NULL, route, "load", "Legacy");
    }
    const char *bad[] = { "", "0", "16", "-1", "+5", "05", "5.0", "1e1", "NaN", "5dB", " 5", "5 ", "5\n" };
    for (size_t i = 0; i < G_N_ELEMENTS(bad); ++i) {
        reject(NULL, route, "bass", bad[i]);
        g_autofree char *entry = g_strdup_printf(FLAG "bass_db=%s\n", bad[i]);
        legacy(preset, entry);
        reject(NULL, route, "load", "Legacy");
    }
    g_autofree char *after = read_text(RUNTIME "/selection");
    EQ(before, after);
    assert(access(RUNTIME "/selection.next", F_OK) && errno == ENOENT);
    legacy(preset, "");
    apply(route, "load", "Legacy");
    selected(false, "5", false);
    expect("limiter_db", "-2.4");
    apply(route, "bass", "on");
    apply(route, "bass", "off");
    selected(false, "5", true);
    expect("preset_modified", "0");
}

static void stored(void)
{
    Session s = session(48000);
    g_autofree char *route = activate();
    apply(route, "bass", "9");
    apply(route, "bass", "off");
    selected(false, "9", true);
    reject(NULL, route, "recall");
    apply(route, "save", "Disabled");
    assert(file_contains(PRESETS "/Disabled.conf", "bass_enabled=0\nbass_db=9\n"));
    apply(route, "bass", "12");
    apply(route, "limiter", "-2.4");
    apply(route, "save", "Enabled");
    invalid(route);
    apply(route, "bypass");
    apply(route, "load", "Enabled");
    selected(true, "12", true);
    expect("bypass", "1");
    apply(route, "load", "Disabled");
    selected(false, "9", true);
    expect("preset_modified", "0");
    apply(route, "bass", "on");
    selected(true, "9", true);
    expect("preset_modified", "1");
    expect("bypass", "1");
    apply(route, "restore");
    gain(48000, 62.5, 9);
    deactivate(route);

    assert(!rename(MODULE, "hidden"));
    g_autofree char *key = destination();
    reject(MISSING, "resume", "--device", key);
    g_autofree char *status = ctl("status");
    EQ(status, "inactive");
    g_autofree char *dry = activate();
    reject(MISSING, dry, "bass", "on");
    selected(false, "5", false);
    measure(48000, EFFECT, false, 1);
    deactivate(dry);
    assert(!rename("hidden", MODULE));
    end_session(s);
    puts("  Invalid inputs, legacy and disabled presets, bypass and missing module passed");
}

static void adjust(const char *route, int rate, bool warmth)
{
    apply(route, "bass", "5");
    if (warmth) apply(route, "warmth", "on");
    tone(rate, 125, 1, .0625, .0625);
    Playback p = playback(rate, EFFECT, true, ARGS("in.raw", "in.raw", "in.raw", "in.raw"));
    g_usleep(1500000);
    matched(route, 64, "bass", "9");
    g_usleep(1500000);
    matched(route, 64, "bass", "1");
    finish_playback(p);

    size_t count, start = 0;
    g_autofree Frame *data = recording(&count);
    for (size_t i = 0; i < count; ++i) assert(data[i].l == data[i].r);
    while (start < count && fabs(data[start].l) <= .001) ++start;
    /* Five cycles per 40 ms. Replacing the graph would lose the established boost. */
    int n = rate / 25;
    assert(start + 90 * n <= count);
    double minimum = INFINITY;
    for (int w = 0; w < 65; ++w) {
        double sum = 0;
        for (int i = 0; i < n; ++i) {
            double x = data[start + rate + w * n + i].l;
            sum += x * x;
        }
        double db = 10 * log10(2 * sum / n / (.0625 * .0625));
        if (!w) assert(4.8 < db && db < 5.2);
        if (w < 40) minimum = fmin(minimum, db);
        if (w == 40) assert(fabs(db - 9) < .2);
        if (w >= 40) assert(db > .8);
        if (w >= 60) assert(fabs(db - 1) < .1);
    }
    printf("  %d Hz, Warmth %d: +5 → +9 → +1 dB; minimum on increase %.3f dB\n", rate, warmth, minimum);
    assert(minimum > 4.8);
    selected(true, "1", true);
    expect("warmth", warmth ? "1" : "0");
}

static void switching(const char *route)
{
    /* Opposite channels null the detector; a unique value identifies each frame. */
    enum { N = 96000 };
    g_autofree Frame *ramp = g_new(Frame, N);
    for (int i = 0; i < N; ++i) {
        float x = .125f + i * 0x1p-20f;
        ramp[i] = (Frame){ x, -x };
    }
    write_frames(ramp, N);
    g_autofree char *maps = g_strdup_printf("/proc/%d/maps", host_pid());
    Playback p = playback(48000, EFFECT, true, ARGS("in.raw"));
    const char *values[] = { "on", "7", "off" };
    for (size_t i = 0; i < G_N_ELEMENTS(values); ++i) {
        g_usleep(400000);
        matched(route, i == 2 ? 0 : 64, "bass", values[i]);
        assert(file_contains(maps, "dynamic-bass.so"));
    }
    finish_playback(p);
    size_t count, seen = 0;
    g_autofree Frame *data = recording(&count);
    for (size_t i = 0; i < count; ++i) {
        assert(data[i].l == -data[i].r);
        if (data[i].l) {
            assert(seen < N && data[i].l == ramp[seen].l);
            ++seen;
        }
    }
    assert(seen == N);
    puts("  All 96,000 frames preserved during enable, adjustment and removal");
}

static void boost(int expected)
{
    g_autoptr(Json) g = graph();
    Json *effect = node(g, EFFECT), *props = at(effect, "/info/params/Props");
    assert(props);
    EACH_OBJECT(props, prop) {
        Json *params = at(prop, "/params");
        if (!params) continue;
        for (size_t i = 0; i < json_object_array_length(params); i += 2) {
            const char *key = json_object_get_string(json_object_array_get_idx(params, i));
            if (g_str_has_prefix(key, "bass:Boost")) EQ(key, "bass:Boost");
        }
    }
    g_assert_cmpfloat(json_object_get_double(param(effect, "bass:Boost")), ==, expected);
}

static void live(void)
{
    Session s = session(48000);
    g_autofree char *route = activate();
    force_clock("quantum", 512);
    switching(route);
    pid_t play = busy_player();
    g_autoptr(Json) initial = graph();
    g_autofree char *path = link_signature(initial);
    for (int db = 1; db <= 15; ++db) {
        g_autofree char *value = g_strdup_printf("%d", db);
        check_match(ARGS(controller, route, "bass", value), 64, "headroom=review");
        selected(true, value, true);
    }
    check_match(ARGS(controller, route, "bass", "off"), 0, "headroom=unity-or-less");
    matched(route, 64, "bass", "on");
    check_match(ARGS(controller, route, "verify"), 64, "headroom=review");
    boost(15);
    change_graph(5, "{\"nodes\":[{\"type\":\"ladspa\",\"plugin\":\"dynamic-bass\",\"label\":\"dynamic_bass\","
                    "\"name\":\"bass\",\"control\":{\"Boost\":3}}],\"inputs\":[\"bass:L\",\"bass:R\"],"
                    "\"outputs\":[\"bass:Out L\",\"bass:Out R\"]}");
    g_autofree char *wrong = control(ARGS(controller, route, "verify"), 1, NULL);
    assert(strstr(wrong, "observed=0 unknown=1 check=mismatch"));
    boost(3);
    matched(route, 64, "restore");
    apply(route, "trim", "0.8");
    apply(route, "eq", "pk:1300:6:1");
    room(route, &(Tap){ 16384, 8192 }, 1);
    apply(route, "crossfeed", "default");
    apply(route, "stereo", "150:0:0:0:0:0:0");
    apply(route, "limiter", "on");
    matched(route, 127, "verify");
    matched(route, 127, "restore");
    /* Slot order: limiter, stereo, crossfeed, IR, EQ, bass, trim. */
    const int bits[] = { 32, 8, 16, 1, 2, 64, 4 };
    for (size_t i = 0; i < G_N_ELEMENTS(bits); ++i) {
        change_graph(i, NULL);
        g_autofree char *report = control(ARGS(controller, route, "verify"), 1, NULL);
        g_autofree char *expected = g_strdup_printf("observed=%d unknown=0 check=mismatch", 127 - bits[i]);
        if (!strstr(report, expected)) g_error("Slot %zu: expected %s in %s", i, expected, report);
        matched(route, 127, "restore");
    }
    matched(route, 0, "bypass");
    selected(true, "15", true);
    expect("bypass", "1");
    matched(route, 127, "restore");
    assert(waitpid(play, NULL, WNOHANG) == 0);
    g_autoptr(Json) final = graph();
    g_autofree char *after = link_signature(final);
    EQ(path, after);
    stop(play);
    WAIT(3, is_routed());
    deactivate(route);
    end_session(s);
}

static void resume(void)
{
    Session s = session(48000);
    g_autofree char *key = destination();
    g_autofree char *route = ctl("resume", "--device", key);
    pid_t play = busy_player();
    matched(route, 127, "verify");
    selected(true, "15", true);
    expect("bypass", "0");
    assert(!rename(MODULE, "hidden"));
    reject(MISSING, route, "bass", "5");
    matched(route, 127, "verify");
    matched(route, 0, "bypass");
    reject(MISSING, route, "restore");
    selected(true, "15", true);
    expect("bypass", "1");
    apply(route, "bass", "off");
    matched(route, 63, "restore");
    stop(play);
    deactivate(route);
    assert(!rename("hidden", MODULE));
    end_session(s);
    puts("  Live controls, seven-slot recovery, bypass and startup resume passed");
}

int main(int argc, char **argv)
{
    test_init();
    assert(!setenv("LADSPA_PATH", "/nonexistent", 1));
    if (argc == 2 && !strcmp(argv[1], "--cost")) {
        plugin_cost("bass", 64);
        return 0;
    }
    if (argc != 1) {
        fputs("usage: sh tests/run-isolated dynamic [--cost]\n", stderr);
        return 1;
    }
    const int rates[] = { 48000, 44100 };
    for (size_t i = 0; i < G_N_ELEMENTS(rates); ++i) {
        int rate = rates[i], reported;
        Session s = session(rate);
        g_autofree char *route = activate();
        force_clock("quantum", 512);
        selected(false, "5", false);
        apply(route, "bass", "on");
        selected(true, "5", true);
        assert(pulse_timing(rate, &reported) == 0 && reported == 0);
        gain(rate, rate / (8 * round(rate / 500.0)), 5);
        gain(rate, 41.2, 4);
        apply(route, "bypass");
        selected(true, "5", true);
        expect("bypass", "1");
        measure(rate, EFFECT, false, 1);
        apply(route, "restore");
        adjust(route, rate, false);
        adjust(route, rate, true);
        deactivate(route);
        end_session(s);
    }
    stored();
    live();
    resume();
}
