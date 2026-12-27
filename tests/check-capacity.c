/* Trace all eight graph submissions, including the host's automatic handoffs. */
#include "audio.h"
#include "policy.h"

#define SELECTION RUNTIME "/selection"
#define CANDIDATE RUNTIME "/selection.next"
#define TRACE "updates"

enum { GUARDS = 4 | 32 }; /* Trim and limiter selection bits, not adapter slots. */
static const char *const thresholds[] = { "-20", "-30" }, *const drives[] = { "0", "18" };
static const char *const bands[] = { BANDS, "pk:1200:-3:1" }, *const preamps[] = { "-3", "-6" };
static const char *const controls[] = { "floor:Min", "ratio:Mult" }, *const mixers[] = { "warmL:Gain 2", "warmR:Gain 2" };
static Device sinks[2];
static char targets[2][64];

typedef struct { unsigned mask[8], count; } Trace;

static Trace updates(void)
{
    FILE *f = fopen(TRACE, "r");
    assert(f);
    Trace t = {0};
    unsigned mask;
    while (fscanf(f, "%u", &mask) == 1) {
        assert(t.count < G_N_ELEMENTS(t.mask));
        t.mask[t.count++] = mask;
    }
    assert(t.count && feof(f) && !fclose(f) && !unlink(TRACE));
    return t;
}

static void single(unsigned mask)
{
    Trace t = updates();
    g_assert_cmpuint(t.count, ==, 1);
    g_assert_cmpuint(t.mask[0], ==, mask);
}

static void guards(Trace t)
{
    assert(t.count >= 2 && ((t.mask[0] == 4 && t.mask[1] == 32) || (t.mask[0] == 32 && t.mask[1] == 4)));
}

static void full(void)
{
    Trace t = updates();
    guards(t);
    g_assert_cmpuint(t.count, ==, 8);
    unsigned seen = 0;
    for (unsigned i = 0; i < t.count; ++i) {
        unsigned bit = t.mask[i];
        assert(bit && !(bit & (bit - 1)) && !(seen & bit));
        seen |= bit;
    }
    g_assert_cmpuint(seen, ==, 255);
}

static void profile(const char *binding, int i)
{
    apply(binding, "trim", i ? ".5" : ".25");
    apply(binding, "limiter", i ? "-2" : "-1");
    apply(binding, "eq", bands[i]);
    apply(binding, "warmth", drives[i]);
    apply(binding, "bass", i ? "8" : "4");
    apply(binding, "stereo", i ? "75:0:0:0:0:0:0" : "110:0:0:0:0:0:0");
    apply(binding, "crossfeed", i ? "jmeier" : "cmoy");
    g_autofree char *spec = g_strconcat(preamps[i], "@" GRAPHIC, NULL);
    apply(binding, "graphic", spec);
    const Tap taps[] = { { 8192, 16384 }, { 16384, 8192 } };
    room(binding, &taps[i], 1);
    apply(binding, "compression", thresholds[i]);
}

static Snapshot *selected(const char *db, bool on, bool configured)
{
    Snapshot *s = snapshot();
    EQ(field(s, "compression"), on ? "1" : "0");
    EQ(field(s, "compression_set"), configured ? "1" : "0");
    EQ(field(s, "compression_db"), db);
    return s;
}

static void check_eq(const Snapshot *s, int i, const char *preset, const char *graphic, const char *preamp)
{
    EQ(field(s, "eq"), "1");
    EQ(field(s, "graphic"), "1");
    EQ(field(s, "bands"), bands[i]);
    EQ(field(s, "graphic_preset"), preset);
    EQ(field(s, "graphic_bands"), graphic);
    EQ(field(s, "graphic_preamp_db"), preamp);
}

static void check_tone(const Snapshot *s, int i, const char *graphic)
{
    EQ(field(s, "warmth"), "1");
    EQ(field(s, "warmth_set"), "1");
    EQ(field(s, "bass"), "1");
    EQ(field(s, "warmth_db"), drives[i]);
    check_eq(s, i, "custom", graphic, preamps[i]);
}

static double value(Json *effect, const char *key)
{
    Json *v = param(effect, key);
    assert(json_object_is_type(v, json_type_double) || json_object_is_type(v, json_type_int));
    return json_object_get_double(v);
}

static void check_controls(const char *db, const char *wrong)
{
    g_autoptr(Json) g = graph();
    Json *effect = node(g, EFFECT);
    for (size_t i = 0; i < G_N_ELEMENTS(controls); ++i) {
        double expected = !g_strcmp0(controls[i], wrong) ? .01 : pow(10, atoi(db) / 10.0);
        g_assert_cmpfloat_with_epsilon(value(effect, controls[i]), expected, 1e-6);
    }
}

static void check_mix(const char *drive, int boost, const char *wrong)
{
    g_autoptr(Json) g = graph();
    Json *effect = node(g, EFFECT);
    for (size_t i = 0; i < G_N_ELEMENTS(mixers); ++i) {
        double expected = !g_strcmp0(mixers[i], wrong) ? .125 : .07793882 * pow(10, atoi(drive) / 20.0);
        g_assert_cmpfloat_with_epsilon(value(effect, mixers[i]), expected, 1e-6);
    }
    g_assert_cmpfloat(value(effect, "bass:Boost"), ==, boost);
}

static void modified(const char *db, bool changed)
{
    g_autoptr(Snapshot) s = selected(db, true, true);
    EQ(field(s, "preset_modified"), changed ? "1" : "0");
}

static void graphic(const char *binding, const char *spec)
{
    matched(binding, 255, "graphic", spec);
    single(2);
}

/* Either layer can change a shared graph without changing the active mask. */
static void toggle(const char *binding, unsigned bit, const char *stage, bool on, int mask)
{
    matched(binding, mask, stage, on ? "on" : "off");
    single(bit);
    g_autoptr(Snapshot) s = selected(thresholds[1], true, true);
    EQ(field(s, stage), on ? "1" : "0");
    if (bit == 2) {
        bool restored = on && !strcmp(stage, "graphic");
        EQ(field(s, "preset_modified"), restored ? "0" : "1");
        if (restored) check_tone(s, 1, GRAPHIC);
    }
}

static void edits(const char *b)
{
    const char *bad[] = { "-11", "-37", "-24.5", "24" };
    for (size_t i = 0; i < G_N_ELEMENTS(bad); ++i)
        reject(NULL, b, "compression", bad[i]);
    const char *db[] = { "-12", "-36", thresholds[1] };
    for (size_t i = 0; i < G_N_ELEMENTS(db); ++i) {
        matched(b, 255, "compression", db[i]);
        check_controls(db[i], NULL);
        modified(db[i], strcmp(db[i], thresholds[1]) != 0);
    }
    assert(!unlink(TRACE));
    matched(b, 127, "compression", "off");
    single(128);
    snapshot_free(selected(thresholds[1], false, true));
    matched(b, 255, "compression", "on");
    single(128);
    check_controls(thresholds[1], NULL);

    toggle(b, 2, "eq", false, 255);
    toggle(b, 2, "graphic", false, 253);
    toggle(b, 2, "eq", true, 255);
    toggle(b, 2, "graphic", true, 255);
    for (int i = 0; i < 2; ++i) {
        g_autofree char *spec = g_strconcat(preamps[i], "@" GRAPHIC, NULL);
        graphic(b, spec);
        modified(thresholds[1], !i);
    }
    const char *boost[] = { "3", "8" };
    for (int i = 0; i < 2; ++i) {
        matched(b, 255, "bass", boost[i]);
        single(64);
        check_mix(drives[1], atoi(boost[i]), NULL);
        modified(thresholds[1], !i);
    }
    for (int i = 0; i < 2; ++i) {
        matched(b, 255, "warmth", drives[i]);
        single(64);
        check_mix(drives[i], 8, NULL);
        modified(thresholds[1], !i);
    }
    toggle(b, 64, "warmth", false, 255);
    toggle(b, 64, "warmth", true, 255);
    toggle(b, 64, "bass", false, 255);
    toggle(b, 64, "warmth", false, 191);
    toggle(b, 64, "warmth", true, 255);
    toggle(b, 64, "bass", true, 255);
    check_mix(drives[1], 8, NULL);
}

static void restore_full(const char *binding)
{
    matched(binding, 255, "restore");
    full();
    check_controls(thresholds[1], NULL);
    check_mix(drives[1], 8, NULL);
}

static void mismatches(const char *binding)
{
    for (size_t i = 0; i < G_N_ELEMENTS(controls); ++i) {
        g_autofree char *params = g_strdup_printf("[\"%s\",0.01]", controls[i]);
        change_slots(params);
        g_autofree char *report = control(ARGS(controller, binding, "verify"), 1, NULL);
        assert(strstr(report, "observed=127 unknown=1 check=mismatch"));
        check_controls(thresholds[1], controls[i]);
        restore_full(binding);
    }
    for (size_t i = 0; i < G_N_ELEMENTS(mixers); ++i) {
        g_autofree char *params = g_strdup_printf("[\"%s\",0.125]", mixers[i]);
        change_slots(params);
        g_autofree char *report = control(ARGS(controller, binding, "verify"), 1, NULL);
        assert(strstr(report, "observed=191 unknown=1 check=mismatch"));
        g_autofree char *edit = control(ARGS(controller, binding, "bass", "5"), 1, NULL);
        assert(strstr(edit, "check=mismatch"));
        g_autoptr(Snapshot) s = selected(thresholds[1], true, true);
        EQ(field(s, "recovery"), "1");
        check_mix(drives[1], 8, mixers[i]);
        restore_full(binding);
    }
}

static void faults(const char *binding)
{
    const char *fault[] = { "INTERRUPT=1", "MISSING=1", "NO_ACK=1" };
    for (size_t i = 0; i < G_N_ELEMENTS(fault); ++i) {
        /* Drop the acknowledgement even when the controls already match. */
        if (i != 2) {
            matched(binding, 0, "bypass");
            single(255);
        }
        g_autofree char *before = read_text(SELECTION);
        g_auto(Result) r = command(ARGS("env", fault[i], controller, binding, "restore"), 6);
        g_assert_cmpint(r.status, ==, i ? 1 : -SIGKILL);
        Trace t = updates();
        if (!i) {
            assert(t.count == 4);
            guards(t);
        } else {
            assert(t.mask[t.count - 1] == 32);
            for (unsigned j = 0; j < t.count; ++j) assert(t.mask[j] == 4 || t.mask[j] == 32);
        }
        g_autofree char *after = read_text(SELECTION);
        EQ(before, after);
        assert(g_file_test(CANDIDATE, G_FILE_TEST_IS_REGULAR));
        expect("recovery", "1");
        reject("incomplete", binding, "bass", "off");
        restore_full(binding);
        assert(access(CANDIDATE, F_OK) && errno == ENOENT);
    }
    puts("Single-update bypass; interrupted, missing-limiter and unacknowledged restores recovered explicitly");
}

static char *binding(const char *state, int i)
{
    g_autoptr(Snapshot) s = observed(state, targets[i], NULL);
    return g_strdup(field(s, "binding"));
}

static void activation(void)
{
    g_autofree char *seed = ctl("follow");
    g_autofree char *key = binding("pending", 0);
    apply(key, "trim", ".25");
    apply(seed, "deactivate");
    assert(!unlink(TRACE));

    const char *cases[] = { "START_DURING_TRIM=installed", "START_DURING_TRIM=missing" };
    for (size_t i = 0; i < G_N_ELEMENTS(cases); ++i) {
        g_autofree char *route = control(ARGS("env", cases[i], controller, "follow"), 0, NULL);
        WAIT(3, !access("idle-trim", F_OK));
        assert(!unlink("idle-trim"));
        if (!i) {
            measure(48000, EFFECT, true, .25);
            snapshot_free(observed("pending", targets[0], NULL));
        } else {
            pid_t play = play_stream(PLAY, NULL, NULL);
            g_autoptr(Snapshot) failed = observed("failed", targets[0], NULL);
            EQ(field(failed, "recovery"), "1");
            g_autoptr(Json) g = graph();
            assert(!links(g, OUT, NULL) && !access(CANDIDATE, F_OK));
            assert(access(SELECTION, F_OK) && errno == ENOENT);
            stop(play);
        }
        Trace t = updates();
        assert(t.count >= 2 && t.mask[0] == 4 && !t.mask[1]);
        if (i) assert(t.count == 2);
        for (unsigned j = 1; j < t.count; j++) assert(!(t.mask[j] & 4));
        apply(route, "deactivate");
    }
    puts("Playback during idle trim readback: gain verified downstream; missing gain stayed detached");
}

static void same_path(int i, Path original)
{
    Path current = active_path(i ? SPARE : SINK, true);
    assert(current.play == original.play && current.target == original.target);
    assert(current.links[0] == original.links[0] && current.links[1] == original.links[1]);
}

static bool suspended(void)
{
    g_autoptr(Json) g = graph();
    return !g_strcmp0(text(node(g, EFFECT), "/info/state"), "suspended");
}

static pid_t replace_presets(pid_t play, Path original)
{
    /* One installation plus seven removals, with protection removed last. */
    select_sink(sinks[0]);
    g_autofree char *a = binding("ready", 0);
    matched(a, 2, "verify");
    Trace t = updates();
    assert(t.count == 3 && t.mask[0] == 255 - GUARDS - 2 && t.mask[1] == 2 && t.mask[2] == GUARDS);
    same_path(0, original);
    stop(play);
    snapshot_free(observed("pending", targets[0], NULL));
    WAIT(9, suspended());
    profile(a, 0);
    apply(a, "save", "First");
    assert(!unlink(TRACE));
    const char *names[] = { "First", "Full" };
    for (int i = 1; i >= 0; --i) {
        g_autofree char *report = ctl(a, "load", names[i]);
        assert(strstr(report, "check=pending"));
        full();
        g_autoptr(Snapshot) s = selected(thresholds[i], true, true);
        check_tone(s, i, GRAPHIC);
        EQ(field(s, "current_preset"), names[i]);
        EQ(field(s, "preset_modified"), "0");
    }
    play = play_stream(PLAY, NULL, NULL);
    snapshot_free(observed("ready", targets[0], NULL));
    matched(a, 255, "verify");
    check_controls(thresholds[0], NULL);
    puts("Mixed removals with protection last, suspended full preset replacements and resume passed");
    return play;
}

static char *handoff(int i, Path original)
{
    select_sink(sinks[i]);
    char *b = binding("ready", i);
    matched(b, 255, "verify");
    full();
    check_controls(thresholds[i], NULL);
    same_path(i, original);
    return b;
}

static void handoffs(Path original)
{
    for (int n = 0; n < 4; ++n) {
        int i = 1 - n % 2;
        g_free(handoff(i, original));
        g_autoptr(Snapshot) s = selected(thresholds[i], true, true);
        check_tone(s, i, GRAPHIC);
    }
    puts("Four eight-graph handoffs verified, including both compression controls and stable player links");

    const char *presets[] = { "warm", "bright" }, *specs[2] = {0};
    g_autofree char *list = ctl("graphic-presets");
    char *rest = list, *line;
    while ((line = strsep(&rest, "\n"))) {
        char *name = strsep(&line, "\t");
        assert(line && *line && !strchr(line, '\t'));
        for (int i = 0; i < 2; ++i)
            if (!strcmp(name, presets[i])) specs[i] = line;
    }
    assert(specs[0] && specs[1]);
    g_autoptr(GString) other = g_string_new(GRAPHIC);
    assert(g_string_replace(other, ":1.5:", ":-1.5:", 1) == 1);
    const char *custom[] = { GRAPHIC, other->str };
    for (int i = 1; i >= 0; --i) {
        g_autofree char *b = handoff(i, original);
        if (i) {
            g_autofree char *spec = g_strconcat(preamps[i], "@", custom[i], NULL);
            graphic(b, spec);
        }
        graphic(b, presets[i]);
    }
    for (int i = 1; i >= 0; --i) {
        g_autofree char *b = handoff(i, original);
        g_autoptr(Snapshot) s = selected(thresholds[i], true, true);
        check_eq(s, i, presets[i], specs[i], "0");
        EQ(field(s, "graphic_custom_bands"), custom[i]);
        EQ(field(s, "graphic_custom_preamp_db"), preamps[i]);
        graphic(b, "custom");
        g_autoptr(Snapshot) restored = selected(thresholds[i], true, true);
        check_tone(restored, i, custom[i]);
    }
    puts("Follow retained both built-ins and restored each output’s own Custom in the shared EQ slot");

    apply("bypass-guard", "enable");
    g_autofree char *b = handoff(1, original);
    reject("pause playback", b, "bypass");
    reject("pause playback", b, "restore");
    assert(access(TRACE, F_OK) && errno == ENOENT);
    assert(access(CANDIDATE, F_OK) && errno == ENOENT);
    matched(b, 255, "verify");
    g_free(handoff(0, original));
    apply("bypass-guard", "disable");
    puts("Guard refused live master edits without submissions but allowed both detached full-chain handoffs");
}

int main(void)
{
    test_init();
    /* Follow opens its sibling controller before the first automatic switch. */
    assert(!rename(BIN "capacity", BIN "tonewoodctl"));
    pid_t bus = private_bus();
    pid_t server = start_server(48000), policy = start_policy();
    pair(&sinks[0], &sinks[1]);
    g_autoptr(Json) g = graph();
    for (int i = 0; i < 2; ++i)
        snprintf(targets[i], sizeof targets[i], "%u:%" G_GINT64_FORMAT, cookie(g), sinks[i].serial);
    activation();
    assert(!setenv("XDG_CONFIG_HOME", "/tmp/config", 1));
    assert(!setenv("XDG_DATA_HOME", "/tmp/share", 1));
    g_autofree char *route = ctl("follow");
    g_autofree char *a = binding("pending", 0);
    apply(a, "eq", BANDS);
    select_sink(sinks[1]);
    g_autofree char *b = binding("pending", 1);
    snapshot_free(selected("-24", false, false));
    apply(b, "compression", "on");
    snapshot_free(selected("-24", true, true));
    profile(b, 1);
    apply(b, "save", "Full");
    pid_t play = play_stream(PLAY, NULL, NULL);
    snapshot_free(observed("ready", targets[1], NULL));
    Path original = active_path(SPARE, true);
    matched(b, 255, "verify");
    check_controls(thresholds[1], NULL);
    g_autofree char *saved = read_text(SELECTION);
    g_autoptr(GString) invalid = g_string_new(saved);
    assert(g_string_replace(invalid, "enabled = 255\n", "enabled = 511\n", 0) == 1);
    write_text(SELECTION, invalid->str);
    reject("no matching selection", b, "status");
    write_text(SELECTION, saved);
    edits(b);
    restore_full(b);
    mismatches(b);
    faults(b);
    play = replace_presets(play, original);
    handoffs(active_path(SINK, true));
    stop(play);
    snapshot_free(observed("pending", targets[0], NULL));
    apply(route, "deactivate");
    g_autoptr(GDir) dir = g_dir_open(RUNTIME, 0, NULL);
    assert(dir && !g_dir_read_name(dir));
    stop(policy);
    stop(server);
    stop(bus);
}
