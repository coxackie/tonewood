/* Independent reference model and stereo measurements for the private tests. */
#include "eq.h"
#include <complex.h>

enum { GRID_POINTS = 481, EQ_WINDOW = 16384, PADDING = 8192 };

/* Keep the manual curve's gains when testing the rounded grid and fractional preamp. */
const double graphic_gains[10] = { 1.5, 2, 1, -.5, -1, 2, -.5, 1, 1.5, -3 };

/* Both have ten filters. Only the rounded octave grid should open as graphic EQ. */
void write_eq_fixtures(void)
{
    write_text(PROFILE,
        "Preamp: -7.0 dB\n"
        "Filter 1: ON LSC Fc 120 Hz Gain -3.5 dB Q 0.70\n"
        "Filter 2: ON HSC Fc 11000 Hz Gain 1.5 dB Q 0.80\n"
        "Filter 3: ON PK Fc 35 Hz Gain 2.2 dB Q 1.20\n"
        "Filter 4: ON PK Fc 230 Hz Gain -1.5 dB Q 2.25\n"
        "Filter 5: ON PK Fc 420 Hz Gain 3.5 dB Q 0.90\n"
        "Filter 6: ON PK Fc 915 Hz Gain -2.2 dB Q 3.00\n"
        "Filter 7: ON PK Fc 1375 Hz Gain 1.8 dB Q 1.15\n"
        "Filter 8: ON PK Fc 2400 Hz Gain -3.3 dB Q 6.00\n"
        "Filter 9: ON PK Fc 5300 Hz Gain 5.5 dB Q 1.75\n"
        "Filter 10: ON PK Fc 7200 Hz Gain -1.2 dB Q 4.50\n");

    g_autoptr(GString) text = g_string_new("Preamp: -5.4 dB\n");
    for (int i = 0; i < (int)G_N_ELEMENTS(graphic_gains); i++)
        g_string_append_printf(text, "Filter %d: ON PK Fc %d Hz Gain %g dB Q 1.41\n",
                               i + 1, (int)ldexp(31.25, i), graphic_gains[i]);
    write_text(FIXED, text->str);
}

static char **fields(GRegex *pattern, const char *line, const char *path, int number)
{
    g_autoptr(GMatchInfo) match = NULL;
    if (!g_regex_match(pattern, line, 0, &match))
        g_error("%s:%d: invalid EQ fixture line: %s", path, number, line);
    return g_match_info_fetch_all(match);
}

/* Deliberately narrower than the engine's AutoEq importer. */
#define NUMBER "(-?[0-9]+(?:\\.[0-9]+)?)"
Profile parse_profile(const char *path, int rate)
{
    g_autofree char *text = read_text(path);
    g_auto(GStrv) lines = g_regex_split_simple("\\R", text, 0, 0);
    int count = g_strv_length(lines);
    if (count && !*lines[count - 1]) count--;
    if (count < 2 || count > 64)
        g_error("%s: expected a preamp and 1–63 bands", path);

    g_autoptr(GRegex) header = g_regex_new("^Preamp: " NUMBER " dB$", 0, 0, NULL);
    g_autoptr(GRegex) filter = g_regex_new("^Filter ([0-9]+): ON (PK|LSC|HSC) Fc " NUMBER
                                         " Hz Gain " NUMBER " dB Q " NUMBER "$", 0, 0, NULL);
    g_auto(GStrv) first = fields(header, lines[0], path, 1);
    Profile profile = { .preamp = g_ascii_strtod(first[1], NULL), .count = count - 1 };
    if (!(profile.preamp >= -24 && profile.preamp <= 0))
        g_error("%s: invalid preamp", path);
    for (int i = 1; i < count; i++) {
        g_auto(GStrv) f = fields(filter, lines[i], path, i + 1);
        if (g_ascii_strtoll(f[1], NULL, 10) != i)
            g_error("%s:%d: expected filter %d", path, i + 1, i);
        Band band = { g_intern_string(f[2]), g_ascii_strtod(f[3], NULL),
                      g_ascii_strtod(f[4], NULL), g_ascii_strtod(f[5], NULL) };
        if (!(band.hz > 0 && band.hz < rate / 2.0 && band.gain >= -24 && band.gain <= 24 &&
              band.q >= 0.1 && band.q <= 20))
            g_error("%s: filter %d out of range", path, i);
        profile.bands[i - 1] = band;
    }
    return profile;
}

double expected_db(int rate, double hz, const Profile *profile)
{
    /* Evaluate analog prototypes at the bilinear-warped ratio, independently
     * of both the engine's float biquad coefficients and the captured audio. */
    assert(hz > 0 && hz < rate / 2.0);
    assert(profile->count >= 0 && profile->count <= (int)G_N_ELEMENTS(profile->bands));
    double warped = tan(G_PI * hz / rate);
    double db = profile->preamp;
    for (int i = 0; i < profile->count; i++) {
        const Band *b = &profile->bands[i];
        double a = pow(10.0, b->gain / 40.0);
        double complex s = I * warped / tan(G_PI * b->hz / rate);
        double complex h;
        if (!strcmp(b->kind, "PK")) {
            h = (1 + s*s + a*s/b->q) / (1 + s*s + s/(a*b->q));
        } else {
            if (!strcmp(b->kind, "HSC")) s = 1 / s;
            else EQ(b->kind, "LSC");
            double complex slope = sqrt(a) * s / b->q;
            h = a * (s*s + slope + a) / (a*s*s + slope + 1);
        }
        db += 20 * log10(cabs(h));
    }
    if (!isfinite(db)) g_error("non-finite predicted response at %g Hz", hz);
    return db;
}

static int compare_hz(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

int frequency_grid(const Profile *profile, double *hz)
{
    assert(profile->count >= 0 && profile->count <= (int)G_N_ELEMENTS(profile->bands));
    for (int i = 0; i < GRID_POINTS; i++)
        hz[i] = 20 * pow(1000.0, (double)i / (GRID_POINTS - 1));
    int count = GRID_POINTS;
    for (int i = 0; i < profile->count; i++)
        hz[count++] = profile->bands[i].hz;
    qsort(hz, count, sizeof *hz, compare_hz);
    int unique = 1;
    for (int i = 1; i < count; i++)
        if (hz[i] != hz[unique - 1]) hz[unique++] = hz[i];
    return unique;
}

double spectrum_db(const double *data, int count, int rate, double hz)
{
    /* Evaluate the DFT at the requested frequency, not the nearest FFT bin. */
    assert(count > 0 && hz > 0 && hz < rate / 2.0);
    double complex z = cexp(-2.0 * I * G_PI * hz / rate);
    double complex h = 0;
    for (int i = count - 1; i >= 0; i--)
        h = h * z + data[i];
    double db = 20 * log10(cabs(h));
    if (!isfinite(db)) g_error("non-finite measured response at %g Hz", hz);
    return db;
}

static void write_impulses(void)
{
    const int count = 2 * (PADDING + EQ_WINDOW);
    g_autofree Frame *input = g_new0(Frame, count);
    input[PADDING].l = 0.5f;
    input[PADDING + EQ_WINDOW].r = -0.25f;
    write_frames(input, count);
}

static bool silent(Frame frame)
{
    return fabs(frame.l) < 1e-7 && fabs(frame.r) < 1e-7;
}

static void read_impulse(double *data)
{
    size_t count, start = 0;
    g_autofree Frame *frames = recording(&count);
    while (start < count && silent(frames[start])) start++;
    if (count - start < 2 * EQ_WINDOW)
        g_error("incomplete stereo impulse capture: %zu frames", count - start);

    /* Align only once: the inverted right response must match the left
     * sample for sample exactly one window later, with no channel leakage. */
    for (int i = 0; i < EQ_WINDOW; i++) {
        Frame left = frames[start + i], right = frames[start + EQ_WINDOW + i];
        data[i] = 2.0 * left.l;
        if (fabs(left.r) >= 1e-7 || fabs(right.l) >= 1e-7 || fabs(data[i] + 4.0 * right.r) >= 1e-6)
            g_error("stereo mismatch at offset %d: (%.9g, %.9g) then (%.9g, %.9g)",
                    i, left.l, left.r, right.l, right.r);
    }
    for (size_t i = start + 2 * EQ_WINDOW; i < count; i++)
        if (!silent(frames[i])) g_error("unexpected impulse tail at frame %zu", i);
}

void capture_curve(int rate, const double *hz, int count, double *db, bool via_default)
{
    assert(count > 0);
    write_impulses();
    capture(rate, EFFECT, via_default);
    g_autofree double *data = g_new(double, EQ_WINDOW);
    read_impulse(data);
    for (int i = 0; i < count; i++)
        db[i] = spectrum_db(data, EQ_WINDOW, rate, hz[i]);
}

void check_response(int rate, const Profile *profile, bool via_default)
{
    double hz[GRID_POINTS + G_N_ELEMENTS(profile->bands)], db[G_N_ELEMENTS(hz)];
    int count = frequency_grid(profile, hz);
    capture_curve(rate, hz, count, db, via_default);
    double max_error = 0;
    int worst = 0, peak = 0;
    for (int i = 0; i < count; i++) {
        double error = fabs(db[i] - expected_db(rate, hz[i], profile));
        if (error >= max_error) {
            max_error = error;
            worst = i;
        }
        if (db[i] > db[peak]) peak = i;
    }
    printf("  %d Hz: peak %+.4f dB at %.1f Hz; max error %.5f dB at %.1f Hz\n",
           rate, db[peak], hz[peak], max_error, hz[worst]);
    if (max_error >= 0.1)
        g_error("%g Hz: measured %.9g dB, expected %.9g dB", hz[worst], db[worst],
                expected_db(rate, hz[worst], profile));
}
