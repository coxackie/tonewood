/* Dynamic Compression: linked detector, live threshold edits and host cost. */
#include "audio.h"
#include <sys/wait.h>

static double db(double value)
{
    return 20 * log10(fmax(value, 1e-12));
}

static const int tones[] = { 50, 1000, 30 };

static Frame *steps(int rate)
{
    Frame *x = g_new0(Frame, rate * 7 / 2);
    x[rate / 10] = (Frame){ .95f, -.95f };
    double quiet = pow(10, -32.0 / 20), loud = pow(10, -8.0 / 20);
    for (int i = rate / 5; i < rate * 2; ++i) {
        double v = i >= rate / 2 && i < rate * 3 / 2 ? loud : quiet;
        x[i] = (Frame){ v, -.37 * v };
    }
    /* Opposite polarity, one-sided and right-dominant bass. */
    const double left[] = { 1, 0, -.37 }, right[] = { -1, 1, 1 };
    for (int j = 0; j < 3; ++j)
        for (int i = (4 + j) * rate / 2; i < (5 + j) * rate / 2; ++i) {
            double v = .5 * sin(2 * G_PI * tones[j] * ((double)i / rate));
            x[i] = (Frame){ left[j] * v, right[j] * v };
        }
    return x;
}

/* Single-file captures have different deadlines from the shared track feeder. */
static void collect(Playback p, const Frame *x, Frame *y, size_t count, double timeout)
{
    assert(!p.feeder);
    g_free(p.path);
    int status;
    WAIT(timeout, waitpid(p.player, &status, WNOHANG) == p.player);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    g_usleep(100000);
    stop(p.recorder);
    size_t n, onset = 0, pad = 0;
    g_autofree Frame *raw = recording(&n);
    while (onset < n && !raw[onset].l) ++onset;
    while (pad < count && !x[pad].l) ++pad;
    assert(onset < n && pad < count && onset >= pad && n - (onset - pad) >= count);
    memcpy(y, raw + (onset - pad), count * sizeof *y);
}

static double check_steps(int rate, const Frame *x, Frame *y, int threshold_db, double trim, int quantum)
{
    int count = rate * 7 / 2;
    write_frames(x, count);
    Playback p = playback(rate, EFFECT, false, NULL);
    if (quantum) driver(rate, quantum);
    collect(p, x, y, count, 3.0 + (double)count / rate);

    /* Independent double-precision recurrence, with no block boundaries. */
    double a = 1 - exp(-1 / (rate * .012)), stage[3] = {0};
    double threshold = pow(10, threshold_db / 10.0), worst = 0, expected = 0, actual = 0;
    int frame = 0, channel = 0;
    for (int i = 0; i < count; ++i) {
        double l = x[i].l, r = x[i].r, power = fmax(l * l, r * r);
        for (int k = 0; k < 3; ++k) {
            stage[k] += a * (power - stage[k]);
            power = stage[k];
        }
        double gain = fmin(1, pow(threshold / fmax(power, 1e-30), .25));
        double want[] = { l * gain * trim, r * gain * trim }, got[] = { y[i].l, y[i].r };
        for (int c = 0; c < 2; ++c) {
            double error = fabs(got[c] - want[c]);
            if (error <= worst) continue;
            worst = error;
            frame = i;
            channel = c;
            actual = got[c];
            expected = want[c];
        }
    }
    if (!(worst < .0001))
        g_error("%d Hz, %d dB, frame %d channel %d: got %g, expected %g, error %g FS",
                rate, threshold_db, frame, channel, actual, expected, worst);
    return worst;
}

/* Fit the right-channel fundamental over a coherent 200 ms, then subtract it. */
static double residual(const Frame *end, int rate, int hz)
{
    int n = rate / 5;
    const Frame *v = end - n;
    double w = 2 * G_PI * hz / rate, c = 0, s = 0;
    for (int i = 0; i < n; ++i) {
        c += v[i].r * cos(w * i);
        s += v[i].r * sin(w * i);
    }
    double noise = 0, signal = 0;
    for (int i = 0; i < n; ++i) {
        double fit = 2 * (c * cos(w * i) + s * sin(w * i)) / n;
        double diff = v[i].r - fit;
        noise += diff * diff;
        signal += fit * fit;
    }
    assert(signal > 0);
    return db(sqrt(noise / signal));
}

static double delta(const Frame *y, const Frame *x, int n, double scale)
{
    double worst = 0;
    for (int i = 0; i < n; ++i) {
        worst = fmax(worst, fabs(y[i].l - scale * x[i].l));
        worst = fmax(worst, fabs(y[i].r - scale * x[i].r));
    }
    return worst;
}

static double gain(const Frame *x, const Frame *y, int i)
{
    return db(y[i].l / x[i].l);
}

static void report(int rate, const Frame *x, const Frame *y, double error)
{
    int start = rate / 2, cut = rate * 3 / 2, reduced = 0;
    double sustained = gain(x, y, cut - 1), duck = gain(x, y, cut + rate / 10);
    double limit = pow(10, -.1 / 20), stereo_error = 0;
    for (int i = cut; i < rate * 2; ++i)
        if (y[i].l / x[i].l < limit) reduced = i - cut + 1;
    double recovery = 1000.0 * reduced / rate;
    for (int i = 0; i < rate * 7 / 2; ++i) {
        stereo_error = fmax(stereo_error, fabs(x[i].l * y[i].r - x[i].r * y[i].l));
        assert(fabs(y[i].l) - fabs(x[i].l) < 1e-6 && fabs(y[i].r) - fabs(x[i].r) < 1e-6);
    }
    double distortion[3];
    for (int j = 0; j < 3; ++j)
        distortion[j] = residual(y + (5 + j) * rate / 2, rate, tones[j]);
    printf("%d step %.3f dB, attack 5/10/20ms %.2f/%.2f/%.2f, 100ms %.2f dB, recovery %.1f ms, "
           "residual 50/1k/30 %.1f/%.1f/%.1f dB, stereo %.2g, model error %.2g FS\n",
           rate, sustained, gain(x, y, start + rate * 5 / 1000), gain(x, y, start + rate / 100),
           gain(x, y, start + rate / 50), duck, recovery, distortion[0], distortion[1], distortion[2],
           stereo_error, error);
    assert(stereo_error < 1e-7 && delta(y, x, start, 1) < 1e-6);
    assert(fabs(sustained + 8) < .02 && recovery > 0 && recovery < 500);
    assert(y[cut - 1].l > y[cut].l);
}

static void check_engine(int rate)
{
    Session s = session(rate);
    g_autofree char *route = activate();
    force_clock("quantum", 512);
    apply(route, "compression", "on");
    host_pid();
    int reported;
    assert(pulse_timing(rate, &reported) == 0 && reported == 0);
    int n = rate * 7 / 2;
    g_autofree Frame *x = steps(rate), *y = g_new(Frame, n), *other = g_new(Frame, n);
    double error = check_steps(rate, x, y, -24, 1, 0);
    report(rate, x, y, error);
    force_clock("quantum", 128);
    check_steps(rate, x, other, -24, 1, 128);
    double difference = delta(other, y, n, 1);
    printf("  quantum delta %.2g FS\n", difference);
    assert(difference < 1e-6);
    force_clock("quantum", 512);
    apply(route, "trim", "0.25");
    error = check_steps(rate, x, other, -24, .25, 0);
    assert(delta(other, y, n, .25) < 1e-6);
    printf("  %d: compression precedes trim, model error %.2g FS\n", rate, error);
    apply(route, "bypass");
    apply(route, "compression", "-30");
    measure(rate, EFFECT, false, 1);
    apply(route, "restore");
    check_steps(rate, x, y, -30, .25, 0);
    deactivate(route);
    end_session(s);

    /* A fresh host must construct the eighth slot before exposing the route. */
    s = session(rate);
    g_autofree char *key = destination(), *resumed = ctl("resume", "--device", key);
    expect("compression_db", "-30");
    check_steps(rate, x, y, -30, .25, 0);
    deactivate(resumed);
    end_session(s);
}

#define FLAG "compression_enabled=0\n"
#define LEVEL "compression_db=-21\n"
#define SAVED PRESETS "/Disabled.conf"

static void bad_preset(const char *route, const char *saved, const char *from, const char *to)
{
    g_autoptr(GString) damaged = g_string_new(saved);
    assert(g_string_replace(damaged, from, to, 0));
    write_text(SAVED, damaged->str);
    reject(NULL, route, "load", "Disabled");
}

static void presets(void)
{
    Session s = session(48000);
    g_autofree char *route = activate();
    apply(route, "save", "Dry");
    apply(route, "compression", "on");
    apply(route, "compression", "off");
    expect("preset_modified", "0");
    apply(route, "compression", "-21");
    apply(route, "compression", "off");
    apply(route, "save", "Disabled");
    apply(route, "load", "Dry");
    expect("compression_set", "0");
    apply(route, "load", "Disabled");
    g_autoptr(Snapshot) state = snapshot();
    EQ(field(state, "compression"), "0");
    EQ(field(state, "compression_db"), "-21");
    g_autofree char *saved = read_text(SAVED), *before = NULL, *after = NULL;
    assert(strstr(saved, FLAG LEVEL));
    size_t a, b;
    assert(g_file_get_contents(RUNTIME "/selection", &before, &a, NULL));
    const char *bad[] = { "", "-37", "-11", "+24", "24", "-24dB", "-24.0", "-024", " -24", "-24 ", "-24\n" };
    for (size_t i = 0; i < G_N_ELEMENTS(bad); ++i) {
        reject(NULL, route, "compression", bad[i]);
        bad_preset(route, saved, "-21", bad[i]);
    }
    const char *fields[] = { FLAG LEVEL FLAG LEVEL, FLAG, LEVEL, "compression_enabled=2\n" LEVEL };
    for (size_t i = 0; i < G_N_ELEMENTS(fields); ++i)
        bad_preset(route, saved, FLAG LEVEL, fields[i]);
    assert(g_file_get_contents(RUNTIME "/selection", &after, &b, NULL));
    g_assert_cmpmem(before, a, after, b);
    assert(access(RUNTIME "/selection.next", F_OK) < 0 && errno == ENOENT);
    puts("Fixed resume, bypass, disabled/absent thresholds and malformed selections passed");
    deactivate(route);
    end_session(s);
}

static bool effect_state(const char *state)
{
    g_autoptr(Json) g = graph();
    return !g_strcmp0(text(node(g, EFFECT), "/info/state"), state);
}

static void edits(int rate)
{
    Session s = session(rate);
    g_autofree char *route = activate();
    force_clock("quantum", 512);
    /* A constant input reveals gain excursions hidden by ordinary peak/RMS readings. */
    int n = rate * 3 / 2;
    g_autofree Frame *x = g_new(Frame, n), *y = g_new(Frame, rate * 7 / 2);
    float loud = pow(10, -8.0 / 20), quiet = pow(10, -32.0 / 20);
    for (int i = 0; i < n; ++i) {
        float v = i < rate ? loud : quiet;
        x[i] = (Frame){ v, v };
    }
    write_frames(x, n);
    apply(route, "compression", "on");
    Playback p = playback(rate, EFFECT, false, NULL);
    g_usleep(500000);
    matched(route, 128, "compression", "-30");
    g_usleep(150000);
    g_autoptr(Json) g = graph();
    Json *effect = node(g, EFFECT);
    collect(p, x, y, n, 3);
    int start = rate / 3, end = rate * 9 / 10;
    double before = gain(x, y, start), last = before, low = before, peak = before, step = 0;
    for (int i = start + 1; i < end; ++i) {
        double v = gain(x, y, i);
        low = fmin(low, v);
        peak = fmax(peak, v);
        step = fmax(step, fabs(v - last));
        last = v;
    }
    double tail = gain(x, y, n - rate / 10);
    printf("%d controller: gain before/peak/after/quiet %.3f/%.3f/%.3f/%.3f dB, largest step %.3f dB\n",
           rate, before, peak, last, tail, step);
    g_assert_cmpfloat(json_object_get_double(param(effect, "floor:Min")), ==, .001);
    g_assert_cmpfloat(json_object_get_double(param(effect, "ratio:Mult")), ==, .001);
    assert(fabs(before + 8) < .01 && fabs(last + 11) < .01 && fabs(tail) < .01);
    assert(peak <= before + .01 && low >= last - .01);
    WAIT(9, effect_state("suspended"));
    g_autofree Frame *input = steps(rate);
    double error = check_steps(rate, input, y, -30, 1, 0);
    printf("  %d: resumed live threshold, model error %.2g FS\n", rate, error);
    deactivate(route);
    end_session(s);
}

static void chain(const char *route)
{
    apply(route, "limiter", "on");
    apply(route, "trim", "0.8");
    apply(route, "bass", "on");
    apply(route, "eq", "pk:1300:3:1");
    room(route, (Tap[]){{ 16384, 16384 }}, 1);
    apply(route, "crossfeed", "default");
    apply(route, "stereo", "150:0:0:0:0:0:0");
}

static pid_t pilot(void)
{
    Frame cycle[48];
    for (int i = 0; i < 48; ++i) {
        float v = .5 * sin(2 * G_PI * 1000 * ((double)i / 48000));
        cycle[i] = (Frame){ v, v };
    }
    FILE *f = fopen("pilot.raw", "wb");
    assert(f);
    for (int i = 0; i < 20000; ++i) assert(fwrite(cycle, sizeof cycle, 1, f) == 1);
    assert(!fclose(f));
    pid_t pid = start_cmd("pilot.raw", NULL, ARGS("pw-cat", "-p", "--raw", "--format", "f32", "--rate", "48000",
                          "--channels", "2", "--target", EFFECT, "-P", "{ node.name = " PLAY " }", "-"));
    WAIT(3, effect_state("running"));
    return pid;
}

/* A persistent pilot spans several independently attached recorders. */
static double level(void)
{
    pid_t rec = recorder(48000);
    g_autofree char *path = NULL;
    WAIT(3, (path = live_path(EFFECT, 48000)));
    g_usleep(300000);
    stop(rec);
    WAIT(3, !has_node(REC));
    size_t n;
    g_autofree Frame *y = recording(&n);
    assert(n >= 9600);
    double sum = 0;
    for (size_t i = n - 9600; i < n; ++i) {
        double l = y[i].l, r = y[i].r;
        assert(fabs(l - r) < 1e-5);
        sum += l * l + r * r;
    }
    return db(sqrt(sum / (2 * 9600)));
}

static void cost(bool full, bool enabled)
{
    printf("Other stages: %d, compression: %s\n", full ? 7 : 0, enabled ? "True" : "False");
    Session s = session(48000);
    g_autofree char *route = activate();
    force_clock("quantum", 512);
    if (full) chain(route);
    pid_t pids[] = { host_pid(), s.server, s.policy };
    pid_t play = pilot();
    int mask = full ? 127 : 0;
    matched(route, mask, "verify");
    g_autofree char *initial = current_links();
    double before = level();
    if (enabled) matched(route, mask | 128, "compression", "on");
    driver(48000, 512);
    cpu(pids, 3);
    double reduction = level() - before;
    printf("  Pilot change %+.3f dB\n", reduction);
    assert(fabs(reduction - (enabled ? -7.485 : 0)) < .03);
    assert(waitpid(play, NULL, WNOHANG) == 0);
    g_autofree char *after = current_links();
    EQ(after, initial);
    stop(play);
    WAIT(3, is_routed());
    idle(pids, 1, 3);
    if (enabled) {
        play = pilot();
        assert(fabs(level() - before - reduction) < .03);
        const int thresholds[] = { -18, -30, -24 };
        for (size_t i = 0; i < G_N_ELEMENTS(thresholds); ++i) {
            g_autofree char *value = g_strdup_printf("%d", thresholds[i]);
            matched(route, mask | 128, "compression", value);
            double change = level() - before;
            printf("  After resume, threshold %s: %+.3f dB\n", value, change);
            assert(fabs(change - (thresholds[i] + 9.031) / 2) < .03);
        }
        matched(route, mask, "compression", "off");
        assert(fabs(level() - before) < .03);
        matched(route, mask, "verify");
        stop(play);
        WAIT(3, is_routed());
    }
    deactivate(route);
    end_session(s);
}

int main(int argc, char **argv)
{
    test_init();
    if (argc == 1 || (argc == 2 && !strcmp(argv[1], "--engine"))) {
        check_engine(48000);
        check_engine(44100);
        presets();
    } else if (argc == 2 && !strcmp(argv[1], "--edits")) {
        edits(48000);
        edits(44100);
    } else if (argc == 2 && !strcmp(argv[1], "--cost")) {
        for (int full = 0; full < 2; ++full)
            for (int enabled = 0; enabled < 2; ++enabled) cost(full, enabled);
    } else {
        fputs("usage: sh tests/run-isolated compression [--engine | --edits | --cost]\n", stderr);
        return 1;
    }
    return 0;
}
