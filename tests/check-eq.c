/* Retained parametric and graphic stages, including the offline built-in catalog. */
#include "chain.h" /* TONE_PROFILE */

#define FILTERS "/tmp/filters.txt"
#define PREFIX "Preamp: -3 dB\nFilter 1: ON "
#define EXTENDED "hp:25:0:0.70710678,no:50:0:10,lp:16000:0:0.70710678"
#define MANUAL PRESETS "/Manual.conf"

enum { POINTS = 481 + 80, SLIDERS = 10 };

static double decimal(const char *value)
{
    char *end;
    assert(value && *value);
    double n = g_ascii_strtod(value, &end);
    assert(!*end && isfinite(n));
    return n;
}

static void layer(const Snapshot *s, const char *stage, const char *enabled, double db, const char *bands)
{
    bool graphic = !strcmp(stage, "graphic");
    EQ(field(s, stage), enabled);
    g_assert_cmpfloat(decimal(field(s, graphic ? "graphic_preamp_db" : "preamp_db")), ==, db);
    EQ(field(s, graphic ? "graphic_bands" : "bands"), bands);
}

static char *resume(void)
{
    g_autofree char *key = destination();
    return ctl("resume", "--device", key);
}

static GBytes *selection(void)
{
    return read_bytes(RUNTIME "/selection");
}

static void unchanged(GBytes *before)
{
    g_autoptr(GBytes) after = selection();
    assert(g_bytes_equal(before, after));
}

static Profile graphic(void)
{
    Profile p = { .preamp = -3, .count = SLIDERS };
    for (int i = 0; i < SLIDERS; i++)
        p.bands[i] = (Band){ "PK", ldexp(31.25, i), graphic_gains[i], M_SQRT2 };
    return p;
}

static Profile combined(Profile a, Profile b)
{
    assert(a.count + b.count <= (int)G_N_ELEMENTS(a.bands));
    memcpy(a.bands + a.count, b.bands, b.count * sizeof(Band));
    a.count += b.count;
    a.preamp += b.preamp;
    return a;
}

static char *peaks(const Profile *p)
{
    GString *spec = g_string_new(NULL);
    for (int i = 0; i < p->count; i++) {
        Band b = p->bands[i];
        EQ(b.kind, "PK");
        g_string_append_printf(spec, "%spk:%g:%g:%g", i ? "," : "", b.hz, b.gain, b.q);
    }
    return g_string_free(spec, false);
}

static void response(int rate, const char *label, Profile p)
{
    printf("  %s\n", label);
    check_response(rate, &p, true);
}

/* Keep the measured points for the single-list comparison and tighter Flat bound. */
static int curve(int rate, const Profile *p, double *db)
{
    double hz[POINTS];
    int n = frequency_grid(p, hz);
    capture_curve(rate, hz, n, db, true);
    for (int i = 0; i < n; i++) {
        double expected = expected_db(rate, hz[i], p);
        if (fabs(db[i] - expected) >= .1)
            g_error("%g Hz: measured %.9g dB, expected %.9g dB", hz[i], db[i], expected);
    }
    return n;
}

static double sustained_db(int rate, double hz, double settle)
{
    int skip = lround(rate * settle), length = skip + rate / 2;
    g_autofree Frame *in = g_new(Frame, length);
    for (int i = 0; i < length; i++) {
        double angle = 2 * G_PI * hz * i / rate;
        in[i] = (Frame){ .5 * cos(angle), .5 * sin(angle) };
    }
    write_frames(in, length);
    capture(rate, EFFECT, false);
    size_t count, start = 0;
    g_autofree Frame *out = recording(&count);
    while (start < count && !out[start].l) start++;
    start += skip;
    int n = rate / 3;
    assert(start + n <= count);
    double power = 0;
    for (int i = 0; i < n; i++) {
        double l = out[start + i].l, r = out[start + i].r;
        power += l*l + r*r;
    }
    assert(power > 0);
    return 10 * log10(4 * power / n);
}

static void extended_filters(int rate)
{
    Session s = session(rate);
    g_autofree char *route = activate(), *name = g_strdup_printf("Filters %d", rate);
    apply(route, "graphic", "flat");
    apply(route, "bypass");
    apply(route, "eq", "hp:20:0:0.1,lp:20000:0:2,no:60:0:20,pk:100:-24:0.1,pk:200:24:20");
    apply(route, "eq", "-3@" EXTENDED);
    apply(route, "restore");
    /* A short impulse DFT cannot resolve the deep low-frequency notch. */
    double hp = sustained_db(rate, 25, .5), notch = sustained_db(rate, 50, 1);
    double nearby = sustained_db(rate, 60, .5), lp = sustained_db(rate, 16000, .5);
    printf("  %d Hz: HP, notch, nearby, LP with -3 dB preamp: %g %g %g %g\n", rate, hp, notch, nearby, lp);
    assert(fabs(hp + 6.01) < .1 && fabs(lp + 6.01) < .1 && notch < -30 && nearby > -4 && nearby < -3);
    apply(route, "eq", "off");
    g_autoptr(Snapshot) disabled = snapshot();
    layer(disabled, "eq", "0", -3, EXTENDED);
    apply(route, "save", name);
    write_text(FILTERS, PREFIX "HPQ Fc 80 Hz Q 0.5\nFilter 2: ON LP Fc 12000 Hz\n"
               "Filter 3: ON PK Fc 500 Hz Gain -2 dB Q 1\n");
    apply(route, "autoeq", FILTERS);
    g_autoptr(Snapshot) mixed = snapshot();
    layer(mixed, "eq", "1", -3, "hp:80:0:0.5,lp:12000:0:0.70710678,pk:500:-2:1");
    apply(route, "load", name);
    g_autoptr(Snapshot) loaded = snapshot();
    layer(loaded, "eq", "0", -3, EXTENDED);
    write_text(FILTERS, PREFIX "HP Fc 25 Hz\nFilter 2: ON NO Fc 50 Hz Q 10\n"
               "Filter 3: ON LPQ Fc 16000 Hz Q 0.70710678\n");
    apply(route, "autoeq", FILTERS);
    g_autoptr(GBytes) before = selection();
    const char *bad[] = { "hp:19:0:1", "lp:20001:0:1", "hp:25:0:2.001", "lp:25:1:1",
                          "no:50:-1:10", "no:50:0:21", "no:50:nan:1", "bp:100:0:1",
                          "pk:100:-24.001:1", "pk:100:24.001:1", "pk:100:0:0.099", "pk:100:0:20.001" };
    for (size_t i = 0; i < G_N_ELEMENTS(bad); i++) reject(NULL, route, "eq", bad[i]);
    g_autoptr(GString) grid = g_string_new(GRAPHIC);
    assert(g_string_replace(grid, "pk:31.25:1.5", "no:31.25:0", 1));
    reject(NULL, route, "graphic", grid->str);
    const struct { const char *filter, *reason; } invalid[] = {
        { "NO Fc 50 Hz", "line 2: notch needs an explicit Q" }, { "NO Fc 50 Hz Q 30", "line 2: Q must be 0.1 to 20" },
        { "LPQ Fc 500 Hz", "line 2: expected Q" }, { "HPQ Fc 50 Hz Q 3", "line 2: Q must be 0.1 to 2" },
        { "HP Fc 30 Hz Gain 0 dB Q 1", "line 2: omit Gain" }, { "NO Fc 50 Hz Q 2 extra", "line 2: expected Q" },
        { "LP Fc 10 Hz", "line 2: Fc must be 20 to 20000" }
    };
    for (size_t i = 0; i < G_N_ELEMENTS(invalid); i++) {
        g_autofree char *input = g_strconcat(PREFIX, invalid[i].filter, "\n", NULL);
        write_text(FILTERS, input);
        reject(invalid[i].reason, "check-autoeq", FILTERS);
        reject(invalid[i].reason, route, "autoeq", FILTERS);
    }
    unchanged(before);
    deactivate(route);
    g_autofree char *cold = resume();
    g_autoptr(Snapshot) restored = snapshot();
    layer(restored, "eq", "1", -3, EXTENDED);
    EQ(field(restored, "graphic_preset"), "flat");
    assert(sustained_db(rate, 50, 1) < -30);
    deactivate(cold);
    end_session(s);
}

static void preamp_limit(int rate)
{
    Profile p = combined((Profile){ -24, 1, {{"PK", 1000, 3, 1}} }, graphic());
    p.preamp = -48;
    double hz[POINTS], db[POINTS], worst = 0;
    int n = frequency_grid(&p, hz);
    capture_curve(rate, hz, n, db, true);
    /* Resolve float impulse misses below the first slider independently. Always
     * check the low endpoint and the overlapping boosts with sustained tones. */
    for (int i = 0; i < n; i++) {
        double expected = expected_db(rate, hz[i], &p);
        double error = fabs(db[i] - expected);
        worst = fmax(worst, error);
        if (error >= .1) g_assert_cmpfloat(hz[i], <, 31.25);
        if (error < .1 && hz[i] != 20 && hz[i] != 1000) continue;
        double delta = sustained_db(rate, hz[i], .5) - expected;
        printf("    %g Hz sustained error %+.5f dB\n", hz[i], delta);
        assert(fabs(delta) < .1);
    }
    printf("  %d Hz: -48 dB preamp, max impulse error %.5f dB\n", rate, worst);
}

static void fixed_presets(const char *route)
{
    /* Only legacy presets may reclassify a grid explicitly assigned to Parametric. */
    apply(route, "eq", "-4@" GRAPHIC);
    apply(route, "graphic", "off");
    apply(route, "save", "Manual");
    g_autoptr(GString) limits = g_string_new("-3@" GRAPHIC);
    assert(g_string_replace(limits, ":2:", ":12:", 1));
    assert(g_string_replace(limits, ":-3:", ":-12:", 0));
    const char *edits[] = { limits->str, GRAPHIC };
    for (size_t i = 0; i < G_N_ELEMENTS(edits); i++) {
        apply(route, "graphic", edits[i]);
        g_autoptr(Snapshot) edited = snapshot();
        layer(edited, "graphic", "1", i ? 0 : -3, i ? GRAPHIC : limits->str + 3);
        apply(route, "graphic", "off");
        expect("preset_modified", "1");
    }
    apply(route, "load", "Manual");
    g_autoptr(Snapshot) current = snapshot();
    layer(current, "eq", "1", -4, GRAPHIC);
    layer(current, "graphic", "0", -3, GRAPHIC);
    EQ(field(current, "preset_modified"), "0");

    g_autofree char *saved = read_text(MANUAL);
    g_auto(GStrv) lines = g_strsplit(saved, "\n", -1);
    g_autoptr(GString) legacy = g_string_new(NULL);
    for (int i = 0; lines[i]; i++)
        if (!g_str_has_prefix(lines[i], "graphic_"))
            g_string_append_printf(legacy, "%s%s", lines[i], lines[i+1] ? "\n" : "");
    for (int enabled = 1; enabled >= 0; enabled--) {
        if (!enabled) assert(g_string_replace(legacy, "eq_enabled=1", "eq_enabled=0", 0));
        write_text(MANUAL, legacy->str);
        apply(route, "load", "Manual");
        g_autoptr(Snapshot) migrated = snapshot();
        layer(migrated, "eq", "0", 0, "");
        layer(migrated, "graphic", enabled ? "1" : "0", -4, GRAPHIC);
        EQ(field(migrated, "preset_modified"), "0");
    }
}

static void dual_eq(int rate)
{
    Profile fixed = parse_profile(FIXED, rate), tone = TONE_PROFILE;
    tone.preamp = -2;
    Profile both = combined(tone, fixed), full = { .preamp = -5.5, .count = 32 };
    for (int i = 1; i <= full.count; i++)
        full.bands[i-1] = (Band){ "PK", 500 * i, i % 2 ? -1 : 1, 2 };
    g_autofree char *spec = peaks(&full), *value = g_strconcat("-5.5@", spec, NULL);
    Session s = session(rate);
    g_autofree char *route = activate();
    apply(route, "autoeq", FIXED);
    reject(NULL, route, "eq", "on");
    g_autoptr(Snapshot) initial = snapshot();
    layer(initial, "eq", "0", 0, "");
    EQ(field(initial, "graphic"), "1");
    response(rate, "Rounded graphic alone", fixed);
    apply(route, "eq", "-2@" BANDS);
    double separate[POINTS], single[POINTS], delta = 0;
    int n = curve(rate, &both, separate);
    apply(route, "graphic", "off");
    response(rate, "Parametric alone", tone);
    const char *rounded = field(initial, "graphic_bands");
    assert(rounded && *rounded);
    g_autofree char *ordered = g_strdup_printf("%g@" BANDS ",%s", both.preamp, rounded);
    apply(route, "eq", ordered);
    assert(curve(rate, &both, single) == n);
    for (int i = 0; i < n; i++) delta = fmax(delta, fabs(separate[i] - single[i]));
    printf("  %d Hz: independent preamps vs single list, max delta %.8g dB\n", rate, delta);
    assert(delta < .0001);

    apply(route, "eq", "-24@pk:1000:3:1");
    apply(route, "graphic", "-24@" GRAPHIC);
    preamp_limit(rate);
    apply(route, "bypass");
    apply(route, "eq", value);
    apply(route, "graphic", "-3@" GRAPHIC);
    reject(NULL, route, "graphic", BANDS);
    expect("bypass", "1");
    measure(rate, EFFECT, true, 1);
    apply(route, "restore");
    response(rate, "Restored 32 + 10 bands", combined(full, graphic()));
    deactivate(route);

    g_autofree char *cold = resume();
    g_autoptr(Snapshot) restored = snapshot();
    layer(restored, "eq", "1", -5.5, spec);
    layer(restored, "graphic", "1", -3, GRAPHIC);
    response(rate, "Cold 32 + 10 bands", combined(full, graphic()));
    apply(cold, "eq", "off");
    if (rate == 48000) {
        deactivate(cold);
        g_free(cold);
        cold = resume();
    }
    g_autoptr(Snapshot) disabled = snapshot();
    layer(disabled, "eq", "0", -5.5, spec);
    layer(disabled, "graphic", "1", -3, GRAPHIC);
    response(rate, "Canonical graphic alone", graphic());
    if (rate == 48000) fixed_presets(cold);
    deactivate(cold);
    end_session(s);
}

enum { FLAT, WARM, DEEP_WARM, BRIGHT, VOCAL, BASS, SOFT, V_SHAPED, BUILTINS };
typedef struct { const char *name, *bands; double db; } Graphic;
typedef struct { Graphic selection; Profile curve; } Preset;

/* Catalog specs borrow the untrimmed command output until both rates finish. */
static void graphic_catalog(char *raw, Preset *catalog)
{
    const char *names[BUILTINS] = { "flat", "warm", "deep-warm", "bright", "vocal-clarity",
                                    "bass", "soft-treble", "v-shaped" };
    assert(g_str_has_suffix(raw, "\n"));
    for (int i = 0; i < BUILTINS; i++) {
        char *spec = strsep(&raw, "\n");
        EQ(strsep(&spec, "\t"), names[i]);
        assert(spec && !strpbrk(spec, " \t\r\n\v\f"));
        catalog[i].selection = (Graphic){ names[i], spec, 0 };
        Profile *p = &catalog[i].curve;
        *p = graphic();
        p->preamp = 0;
        g_auto(GStrv) bands = g_strsplit(spec, ",", -1);
        assert(g_strv_length(bands) == SLIDERS);
        double g[SLIDERS];
        for (int j = 0; j < SLIDERS; j++) {
            g_auto(GStrv) b = g_strsplit(bands[j], ":", -1);
            assert(g_strv_length(b) == 4);
            EQ(b[0], "pk");
            double width = decimal(b[3]), q = p->bands[j].q;
            assert(decimal(b[1]) == p->bands[j].hz && fabs(width - q) <= 1e-7 * fmax(fabs(width), q));
            g[j] = p->bands[j].gain = decimal(b[2]);
            assert(g[j] >= -12 && g[j] <= 0 && g[j] == round(10 * g[j]) / 10);
            if (i == FLAT) assert(!g[j]);
        }
        for (int k = 0; k < i; k++) {
            bool different = false;
            for (int j = 0; j < SLIDERS; j++) different |= g[j] != catalog[k].curve.bands[j].gain;
            assert(different);
        }
        double low = g[0] + g[1] + g[2], mid = g[4] + g[5] + g[6], high = g[7] + g[8] + g[9];
        if (i == WARM || i == DEEP_WARM) assert(low > high);
        if (i == BRIGHT) assert(high > low);
        if (i == VOCAL) assert(g[5] + g[6] + g[7] > fmax(low, high));
        if (i == BASS) assert(low > mid);
        if (i == SOFT) assert(high < mid);
        if (i == V_SHAPED) assert(mid < fmin(low, high));
    }
    EQ(raw, "");
}

enum { NO_EQ = 1, OFF = 2, BYPASSED = 4, MODIFIED = 8 };

static void check(Graphic selected, const Graphic *custom, const char *name, unsigned flags)
{
    g_autoptr(Snapshot) s = snapshot();
    EQ(field(s, "bypass"), flags & BYPASSED ? "1" : "0");
    if (flags & NO_EQ) layer(s, "eq", "0", 0, "");
    else layer(s, "eq", "1", -2, BANDS);
    EQ(field(s, "current_preset"), name);
    EQ(field(s, "preset_modified"), flags & MODIFIED ? "1" : "0");
    EQ(field(s, "graphic_preset"), selected.name);
    EQ(field(s, "graphic"), flags & OFF ? "0" : "1");
    EQ(field(s, "graphic_bands"), selected.bands);
    assert(fabs(decimal(field(s, "graphic_preamp_db")) - selected.db) <= 1e-6);
    if (custom) {
        EQ(field(s, "graphic_custom_bands"), custom->bands);
        assert(fabs(decimal(field(s, "graphic_custom_preamp_db")) - custom->db) <= 1e-6);
    } else {
        assert(!field(s, "graphic_custom_bands") && !field(s, "graphic_custom_preamp_db"));
    }
}

static void reject_graphic(const char *route, const char *value)
{
    g_autoptr(GBytes) before = selection();
    reject(NULL, route, "graphic", value);
    unchanged(before);
}

static void corrupt(const char *path, const char *original, const char *from, const char *to)
{
    g_autoptr(GString) bad = g_string_new(original);
    assert(g_string_replace(bad, from, to, 0));
    write_text(path, bad->str);
}

static void graphic_presets(int rate, const Preset *catalog)
{
    Profile fixed = parse_profile(FIXED, rate), tone = TONE_PROFILE;
    tone.preamp = -2;
    g_autofree char *spec = peaks(&fixed);
    Graphic manual = { "custom", GRAPHIC, -3 }, rounded = { "custom", spec, fixed.preamp };
    Graphic warm = catalog[WARM].selection, bright = catalog[BRIGHT].selection;
    g_autofree char *builtin = g_strdup_printf("Warm %d", rate), *edited = g_strdup_printf("Manual %d", rate);
    Session s = session(rate);
    g_autofree char *route = activate();
    check((Graphic){ "", "", 0 }, NULL, "", NO_EQ | OFF);
    reject_graphic(route, "custom");
    /* Flat last, so leaving the previous curve installed must fail. */
    for (int i = BUILTINS - 1; i >= 0; i--) {
        Graphic choice = catalog[i].selection;
        apply(route, "graphic", choice.name);
        check(choice, NULL, "", NO_EQ);
        if (i == FLAT) {
            double db[POINTS];
            int n = curve(rate, &catalog[i].curve, db);
            for (int j = 0; j < n; j++) g_assert_cmpfloat(fabs(db[j]), <, .001);
        } else response(rate, choice.name, catalog[i].curve);
    }
    reject_graphic(route, "custom");
    apply(route, "eq", "-2@" BANDS);
    apply(route, "graphic", "-3@" GRAPHIC);
    check(manual, NULL, "", 0);
    apply(route, "save", edited);
    apply(route, "graphic", "off");
    check(manual, NULL, edited, OFF | MODIFIED);
    apply(route, "graphic", "on");
    check(manual, NULL, edited, 0);
    apply(route, "graphic", "warm");
    check(warm, &manual, edited, MODIFIED);
    apply(route, "save", builtin);
    check(warm, &manual, builtin, 0);
    g_autofree char *saved = g_strconcat(PRESETS "/", builtin, ".conf", NULL);
    g_autofree char *original = NULL, *replaced = NULL;
    size_t length, size;
    assert(g_file_get_contents(saved, &original, &length, NULL) && strlen(original) == length);
    assert(!strstr(original, GRAPHIC) && strstr(original, "graphic_preset=warm\n"));
    corrupt(saved, original, "graphic_preset=warm", "graphic_preset=unknown");
    reject(NULL, route, "load", builtin);
    corrupt(saved, original, "graphic_bands=\n", "graphic_bands=" GRAPHIC "\n");
    reject(NULL, route, "load", builtin);
    write_text(saved, original);
    check(warm, &manual, builtin, 0);

    /* Identical filters entered manually are still a change of selection. */
    apply(route, "graphic", warm.bands);
    check((Graphic){ "custom", warm.bands, 0 }, NULL, builtin, MODIFIED);
    apply(route, "load", edited);
    check(manual, NULL, edited, 0);
    apply(route, "graphic", "bright");
    apply(route, "graphic", "custom");
    check(manual, NULL, edited, 0);
    response(rate, "Manual restored once", combined(tone, graphic()));
    apply(route, "graphic", "deep-warm");
    apply(route, "autoeq", FIXED);
    check(rounded, NULL, edited, MODIFIED);
    apply(route, "load", builtin);
    check(warm, &rounded, builtin, 0);
    apply(route, "replace", builtin);
    assert(g_file_get_contents(saved, &replaced, &size, NULL));
    g_assert_cmpmem(replaced, size, original, length);
    apply(route, "graphic", "warm");
    reject_graphic(route, "unknown-preset");
    check(warm, &rounded, builtin, 0);
    response(rate, "Reselected warm once", combined(tone, catalog[WARM].curve));
    apply(route, "graphic", "off");
    check(warm, &rounded, builtin, OFF | MODIFIED);
    response(rate, "Graphic disabled", tone);
    apply(route, "bypass");
    apply(route, "graphic", "bright");
    check(bright, &rounded, builtin, BYPASSED | MODIFIED);
    measure(rate, EFFECT, true, 1);
    apply(route, "graphic", "off");
    deactivate(route);

    /* Validate retained Custom even under a disabled, bypassed built-in. */
    g_autofree char *next = activate();
    g_autofree char *path = one_file("/tmp/.config/tonewood/outputs/*/last.conf");
    g_autofree char *checkpoint = read_text(path);
    expect("last_settings", "1");
    corrupt(path, checkpoint, rounded.bands, BANDS);
    expect("last_settings", "0");
    reject(NULL, next, "recall");
    write_text(path, checkpoint);
    apply(next, "recall");
    check(bright, &rounded, builtin, OFF | BYPASSED | MODIFIED);
    apply(next, "graphic", "on");
    check(bright, &rounded, builtin, BYPASSED | MODIFIED);
    apply(next, "restore");
    response(rate, "Recalled bright + parametric", combined(tone, catalog[BRIGHT].curve));
    deactivate(next);
    g_autofree char *cold = resume();
    check(bright, &rounded, builtin, MODIFIED);
    response(rate, "Cold bright + parametric", combined(tone, catalog[BRIGHT].curve));
    apply(cold, "graphic", "custom");
    check(rounded, NULL, builtin, MODIFIED);
    response(rate, "Recalled rounded Custom + parametric", combined(tone, fixed));
    deactivate(cold);
    end_session(s);
}

int main(int argc, char **argv)
{
    test_init();
    assert(!setenv("XDG_CONFIG_HOME", "/tmp/.config", 1) && !setenv("XDG_DATA_HOME", "/tmp/private data", 1));
    bool dual = argc == 1 || (argc == 2 && !strcmp(argv[1], "--dual-eq"));
    bool presets = argc == 1 || (argc == 2 && !strcmp(argv[1], "--graphic-presets"));
    if (!dual && !presets) {
        fputs("usage: sh tests/run-isolated eq [--dual-eq | --graphic-presets]\n", stderr);
        return 2;
    }
    write_eq_fixtures();
    const int rates[] = { 48000, 44100 };
    if (presets) {
        g_autofree char *raw = RUN(controller, "graphic-presets");
        Preset catalog[BUILTINS];
        graphic_catalog(raw, catalog);
        for (size_t i = 0; i < G_N_ELEMENTS(rates); i++) graphic_presets(rates[i], catalog);
    }
    if (dual) {
        for (size_t i = 0; i < G_N_ELEMENTS(rates); i++) {
            extended_filters(rates[i]);
            dual_eq(rates[i]);
        }
    }
}
