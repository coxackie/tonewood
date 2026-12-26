/* Harmonic Warmth: distortion products, stage order and saved selections. */
#include "audio.h"

#define BASS BIN "dynamic-bass.so"

static void selected(bool on, const char *drive, const char *key, const char *value)
{
    g_autoptr(Snapshot) s = snapshot();
    EQ(field(s, "warmth"), on ? "1" : "0");
    EQ(field(s, "warmth_set"), drive ? "1" : "0");
    EQ(field(s, "warmth_db"), drive ? drive : "6");
    if (key) EQ(field(s, key), value);
}

typedef double (*Wave)(double t);
static double tone(double t) { return .5 * sin(1000 * t); }
static double pair(double t) { return .25 * (sin(1000 * t) + sin(3500 * t)); }
static double close_pair(double t) { return .25 * (sin(1000 * t) + sin(1125 * t)); }
static double bass_tone(double t) { return .125 * sin(125 * t); }

static Frame *listen(const char *route, int rate, Wave left, Wave right, int mask, bool edit)
{
    g_autofree Frame *x = g_new(Frame, rate);
    for (int i = 0; i < rate; ++i) {
        double t = 2 * G_PI * i / rate;
        x[i] = (Frame){ left ? left(t) : 0, right ? right(t) : 0 };
    }
    write_frames(x, rate);
    Playback p = playback(rate, EFFECT, true, ARGS("in.raw", "in.raw", "in.raw"));
    matched(route, mask, "verify");
    if (edit) {
        g_usleep(1400000);
        matched(route, mask, "warmth", "18");
    }
    finish_playback(p);
    size_t n, start = 0;
    Frame *raw = recording(&n);
    while (start < n && fmax(fabs(raw[start].l), fabs(raw[start].r)) <= .01) ++start;
    assert(n - start >= (size_t)(29 * rate / 10));
    if (!left)
        for (size_t i = start; i < n; ++i) assert(raw[i].l == 0);
    return memmove(raw, raw + start, (n - start) * sizeof *raw);
}

static double db(double value)
{
    return 20 * log10(fmax(value, 1e-12));
}

/* A coherent second makes Hz exact DFT bins. DC has no negative-frequency partner. */
static double peak(const Frame *window, int rate, bool right, int hz)
{
    double re = 0, im = 0, w = 2 * G_PI * hz / rate;
    for (int i = 0; i < rate; ++i) {
        double v = right ? window[i].r : window[i].l;
        re += v * cos(w * i);
        im -= v * sin(w * i);
    }
    return (hz ? 2 : 1) * hypot(re, im) / rate;
}

static void pilot(const Frame *window, int rate, bool right, int drive, double trim)
{
    double dc = peak(window, rate, right, 0), fundamental = peak(window, rate, right, 1000);
    assert(dc < 1e-6 && fabs(fundamental - .5 * trim) < 1e-5);
    double h2 = db(peak(window, rate, right, 2000) / fundamental);
    /* Halving the input must halve H2 relative to the fundamental. */
    double expected = -35.02 + drive + db(trim);
    printf("  drive %+d, trim %g: H2 %.3f dBc, DC %.2g FS\n", drive, trim, h2, dc);
    assert(fabs(h2 - expected) < .03);
}

static double beat(const char *route, int rate, int boost, bool edit)
{
    /* Only Warmth can generate 125 Hz on the left. The right tunes the shared bell. */
    g_autofree Frame *y = listen(route, rate, close_pair, bass_tone, 64, edit);
    if (edit) {
        /* Five cycles per window expose a detector reset during the Drive edit. */
        int n = rate / 25;
        double low = INFINITY, high = -INFINITY;
        for (int start = rate; start < 2 * rate; start += n) {
            double sum = 0;
            for (int i = start; i < start + n; ++i) {
                double v = y[i].r;
                sum += v * v;
            }
            double gain = 10 * log10(2 * sum / n / (.125 * .125));
            low = fmin(low, gain);
            high = fmax(high, gain);
        }
        printf("  Bass during Drive edit: %.3f to %.3f dB\n", low, high);
        assert(fabs(low - boost) < .2 && fabs(high - boost) < .2);
    }
    const Frame *window = y + 19 * rate / 10;
    double gain = db(peak(window, rate, true, 125) / .125);
    assert(fabs(gain - boost) < .2);
    return peak(window, rate, false, 125);
}

static bool suspended(void)
{
    g_autoptr(Json) g = graph();
    return !g_strcmp0(text(node(g, EFFECT), "/info/state"), "suspended");
}

static void audio(int rate)
{
    printf("%d Hz\n", rate);
    Session s = session(rate);
    g_autofree char *route = activate();
    force_clock("quantum", 512);
    selected(false, NULL, NULL, NULL);
    apply(route, "warmth", "on");
    selected(true, "6", NULL, NULL);
    g_autofree Frame *y = listen(route, rate, tone, pair, 64, true);
    int late = 19 * rate / 10;
    for (int drive = 6; drive <= 18; drive += 12) {
        const Frame *window = y + (drive == 18 ? late : rate / 10);
        pilot(window, rate, false, drive, 1);
        assert(fabs(peak(window, rate, true, 1000) - .25) < 1e-5);
        assert(fabs(peak(window, rate, true, 3500) - .25) < 1e-5);
        double imd = db(peak(window, rate, true, 4500) / .25);
        double expected = (rate == 44100 ? -50.49 : -50.43) + drive;
        printf("  1 + 3.5 kHz sum: %.3f dB relative to either input\n", imd);
        assert(fabs(imd - expected) < .03);
    }
    WAIT(9, suspended());
    g_autofree Frame *resumed = listen(route, rate, tone, tone, 64, false);
    pilot(resumed + late, rate, false, 18, 1);
    pilot(resumed + late, rate, true, 18, 1);
    apply(route, "warmth", "0");
    apply(route, "bass", "9");
    double both = beat(route, rate, 9, true);
    apply(route, "warmth", "off");
    selected(false, "18", "bass", "1");
    double bass = beat(route, rate, 9, false);
    apply(route, "warmth", "on");
    apply(route, "bass", "off");
    selected(true, "18", "bass", "0");
    double warm = beat(route, rate, 0, false);
    assert(warm > 1e-4 && bass < .01 * warm);
    double gain = db(both / warm);
    printf("  Dynamic Bass gain on generated 125 Hz: %.3f dB\n", gain);
    assert(fabs(gain - 9) < .2);
    apply(route, "trim", "0.5");
    deactivate(route);
    end_session(s);

    /* A fresh host must not need the private bass plugin for Warmth alone. */
    assert(!rename(BASS, "hidden"));
    s = session(rate);
    g_autofree char *key = destination(), *fresh = ctl("resume", "--device", key);
    selected(true, "18", "bass", "0");
    g_autofree Frame *right = listen(fresh, rate, NULL, tone, 68, false);
    pilot(right + late, rate, true, 18, .5);
    apply(fresh, "bypass");
    apply(fresh, "warmth", "-3");
    selected(true, "-3", "bypass", "1");
    measure(rate, EFFECT, false, 1);
    apply(fresh, "restore");
    g_autofree Frame *left = listen(fresh, rate, tone, NULL, 68, false);
    pilot(left + late, rate, false, -3, .5);
    apply(fresh, "warmth", "off");
    measure(rate, EFFECT, false, .5);
    deactivate(fresh);
    end_session(s);
    assert(!rename("hidden", BASS));
}

#define FLAG "warmth_enabled=0\n"
#define LEVEL "warmth_db=0\n"
#define SAVED PRESETS "/Zero.conf"

static void presets(void)
{
    Session s = session(48000);
    g_autofree char *route = activate();
    apply(route, "save", "Dry");
    apply(route, "warmth", "on");
    selected(true, "6", "preset_modified", "1");
    apply(route, "warmth", "off");
    selected(false, "6", "preset_modified", "0");
    apply(route, "warmth", "0");
    selected(true, "0", NULL, NULL);
    apply(route, "warmth", "off");
    selected(false, "0", "preset_modified", "1");
    reject(NULL, route, "recall");
    apply(route, "save", "Zero");
    apply(route, "warmth", "-3");
    apply(route, "save", "Low");
    apply(route, "warmth", "18");
    selected(true, "18", "preset_modified", "1");
    apply(route, "save", "High");
    apply(route, "load", "Dry");
    selected(false, NULL, NULL, NULL);
    apply(route, "load", "Zero");
    selected(false, "0", "preset_modified", "0");
    apply(route, "warmth", "on");
    selected(true, "0", NULL, NULL);
    apply(route, "load", "High");
    selected(true, "18", "preset_modified", "0");
    apply(route, "load", "Low");
    selected(true, "-3", "preset_modified", "0");
    g_autofree char *before = NULL, *after = NULL;
    size_t a, b;
    assert(g_file_get_contents(RUNTIME "/selection", &before, &a, NULL));
    const char *bad[] = { "", "-4", "19", "+9", "+0", "-0", "00", "09", "-03", "1.0", "1e1", " 1", "1 ", "1\n", "9dB" };
    for (size_t i = 0; i < G_N_ELEMENTS(bad); ++i) reject(NULL, route, "warmth", bad[i]);
    g_autofree char *saved = read_text(SAVED);
    const char *fields[] = { FLAG, LEVEL, LEVEL FLAG, FLAG FLAG LEVEL, "warmth_enabled=2\n" LEVEL,
                             FLAG "warmth_db=19\n", FLAG "warmth_db=-0\n" };
    for (size_t i = 0; i < G_N_ELEMENTS(fields); ++i) {
        g_autoptr(GString) damaged = g_string_new(saved);
        assert(g_string_replace(damaged, FLAG LEVEL, fields[i], 0));
        write_text(SAVED, damaged->str);
        reject(NULL, route, "load", "Zero");
    }
    assert(g_file_get_contents(RUNTIME "/selection", &after, &b, NULL));
    g_assert_cmpmem(before, a, after, b);
    assert(access(RUNTIME "/selection.next", F_OK) < 0 && errno == ENOENT);
    puts("  Unset, disabled zero, enabled presets and invalid drives passed");
    deactivate(route);
    end_session(s);
}

int main(void)
{
    test_init();
    audio(48000);
    audio(44100);
    presets();
    return 0;
}
