/* AutoEq import, independent retained layers and private XDG presets. */
#include "eq.h"

#define DATA "/tmp/private data"
#define SOURCE "/tmp/profile.txt"
#define BOM "\xef\xbb\xbf"
#define SELECTION RUNTIME "/selection"
#define NAME "Studio 1"
#define DISABLED "EQ disabled"
#define SAVED PRESETS "/" NAME ".conf"
#define BROKEN PRESETS "/broken.conf"

typedef struct { const char *from, *to; } Edit;
typedef struct { const char *enabled; double db; const char *bands; } Layer;

static void unchanged(const char *path, GBytes *before)
{
    g_autoptr(GBytes) after = read_bytes(path);
    if (!g_bytes_equal(before, after)) g_error("Unexpected change to %s", path);
}

static double decimal(const char *value)
{
    char *end;
    assert(value && *value);
    double n = g_ascii_strtod(value, &end);
    assert(!*end && isfinite(n));
    return n;
}

static Layer layer(const Snapshot *s, bool graphic)
{
    Layer value = { field(s, graphic ? "graphic" : "eq"),
                    decimal(field(s, graphic ? "graphic_preamp_db" : "preamp_db")),
                    field(s, graphic ? "graphic_bands" : "bands") };
    assert(value.enabled && value.bands);
    return value;
}

static void same(Layer actual, Layer expected)
{
    EQ(actual.enabled, expected.enabled);
    g_assert_cmpfloat(actual.db, ==, expected.db);
    EQ(actual.bands, expected.bands);
}

static void check_profile(const char *path, bool graphic)
{
    g_auto(Result) r = command(ARGS("env", "-i", controller, "check-autoeq", path), 4);
    EQ(r.err, "");
    assert(r.status == 0);
    EQ(r.out, graphic ? "graphic\n" : "eq\n");
}

static Snapshot *imported(const char *route, const char *path, bool graphic)
{
    check_profile(path, graphic);
    g_autoptr(Snapshot) before = snapshot();
    apply(route, "autoeq", path);
    Snapshot *after = snapshot();
    same(layer(after, !graphic), layer(before, !graphic));
    EQ(layer(after, graphic).enabled, "1");
    return after;
}

static void variant(const char *route, const char *text, bool graphic, Layer expected)
{
    write_text(SOURCE, text);
    g_autoptr(Snapshot) s = imported(route, SOURCE, graphic);
    same(layer(s, graphic), expected);
}

static void autoeq_variants(const char *route)
{
    const char *paths[] = { PROFILE, FIXED };
    for (size_t i = 0; i < G_N_ELEMENTS(paths); i++) {
        bool graphic = i == 1;
        g_autoptr(Snapshot) s = imported(route, paths[i], graphic);
        Layer actual = layer(s, graphic);
        Profile p = parse_profile(paths[i], 48000);
        assert(fabs(actual.db - p.preamp) <= 1e-6);
        g_auto(GStrv) bands = g_strsplit(actual.bands, ",", -1);
        g_assert_cmpint(g_strv_length(bands), ==, p.count);
        for (int j = 0; j < p.count; j++) {
            Band b = p.bands[j];
            g_auto(GStrv) parts = g_strsplit(bands[j], ":", -1);
            assert(g_strv_length(parts) == 4);
            EQ(parts[0], !strcmp(b.kind, "PK") ? "pk" : !strcmp(b.kind, "LSC") ? "ls" : "hs");
            assert(decimal(parts[1]) == b.hz && decimal(parts[2]) == b.gain && decimal(parts[3]) == b.q);
        }

        g_autofree char *text = read_text(paths[i]);
        g_autoptr(GString) input = g_string_new(text);
        assert(g_string_replace(input, "Filter 10:", " \t# Filter 10:", 0));
        g_clear_pointer(&bands[p.count - 1], g_free);
        g_autofree char *shorter = g_strjoinv(",", bands);
        variant(route, input->str, false, (Layer){ "1", actual.db, shorter });
        g_string_assign(input, BOM "# AutoEq\n\n \t\n");
        g_string_append(input, g_strchomp(text));
        assert(g_string_replace(input, "Filter 2:", "\t # comment\nFilter 2:", 0));
        g_string_append(input, "\n# end");
        g_string_replace(input, "\n", "\r\n", 0);
        variant(route, input->str, graphic, actual);
    }

    g_autoptr(GString) canonical = g_string_new("Preamp: -3 dB\n");
    g_auto(GStrv) grid = g_strsplit(GRAPHIC, ",", -1);
    for (int i = 0; grid[i]; i++) {
        g_auto(GStrv) b = g_strsplit(grid[i], ":", -1);
        g_string_append_printf(canonical, "Filter %d: ON PK Fc %s Hz Gain %s dB Q %s\n",
                               i + 1, b[1], b[2], b[3]);
    }
    variant(route, canonical->str, true, (Layer){ "1", -3, GRAPHIC });
    /* Ten peaks alone do not make a complete, slider-representable grid. */
    const Edit edits[] = { {"31.25", "31"}, {"1.4142135623730951", "1.41"},
                           {"1.5", "1.55"}, {"1.5", "-12.1"} };
    for (size_t i = 0; i < G_N_ELEMENTS(edits); i++) {
        g_autoptr(GString) input = g_string_new(canonical->str);
        g_autoptr(GString) bands = g_string_new(GRAPHIC);
        assert(g_string_replace(input, edits[i].from, edits[i].to, 1));
        assert(g_string_replace(bands, edits[i].from, edits[i].to, 1));
        variant(route, input->str, false, (Layer){ "1", -3, bands->str });
    }
    apply(route, "graphic", "off");
}

static void reject_import(const char *route, GBytes *before, const char *path, const char *reason)
{
    g_auto(Result) check = command(ARGS("env", "-i", controller, "check-autoeq", path), 4);
    g_auto(Result) edit = command(ARGS(controller, route, "autoeq", path), 9);
    assert(check.status == 1 && edit.status == 1);
    EQ(check.out, "");
    EQ(edit.out, "");
    EQ(check.err, edit.err);
    if (!strstr(check.err, reason)) g_error("Expected %s, got %s", reason, check.err);
    assert(g_str_has_prefix(check.err, "tonewoodctl: AutoEQ") && !strstr(check.err, path));
    EQ(strchr(check.err, '\n'), "\n");
    unchanged(SELECTION, before);
}

static void invalid(const char *route)
{
    g_autoptr(GBytes) before = read_bytes(SELECTION);
    g_autofree char *text = read_text(PROFILE);
    const Edit edits[] = {
        {"-7.0", "7.0"}, {"-7.0", "nan"}, {"ON PK", "OFF PK"}, {"ON PK", "ON PEQ"},
        {"Filter 4:", "Filter 5:"}, {"120 Hz", "22050 Hz"}, {"Filter 1:", "Filter +1:"},
        {"ON PK", "ONPK"}, {"Q 0.70", "Q 0."}, {"-7.0", "-24.1"}, {"Q 0.70", "Q 0"},
        {"Gain -3.5", "Gain -3.5x"}, {"Preamp: -7.0 dB\n", ""}, {"Preamp:", "# Preamp:"},
        {"Filter 4:", "\t# Filter 4:"}, {"Preamp:", " Preamp:"}, {"Filter 1:", "\tFilter 1:"},
        {"-7.0 dB", "-7.0 dB # inline"}, {"Q 0.70", "Q 0.70 # inline"},
        {"Preamp:", BOM BOM "Preamp:"}, {"Preamp:", "\n" BOM "Preamp:"},
        {"Preamp:", "# misplaced " BOM "\nPreamp:"}
    };
    for (size_t i = 0; i < G_N_ELEMENTS(edits); i++) {
        g_autoptr(GString) bad = g_string_new(text);
        assert(g_string_replace(bad, edits[i].from, edits[i].to, 0));
        write_text(SOURCE, bad->str);
        reject_import(route, before, SOURCE, "AutoEQ line ");
    }
    g_autoptr(GString) many = g_string_new("Preamp: 0 dB\n");
    for (int i = 1; i <= 32; i++)
        g_string_append_printf(many, "Filter %d: ON PK Fc 100 Hz Gain 0 dB Q 1\n", i);
    write_text(SOURCE, many->str);
    check_profile(SOURCE, false);
    g_string_append(many, "Filter 33: ON PK Fc 100 Hz Gain 0 dB Q 1\n");
    g_autofree char *junk = g_strconcat(text, "\ninvalid", NULL);
    g_autofree char *mixed = g_strconcat(text, "\nGraphicEQ: 20 1", NULL);
    const struct { const char *text, *reason; } bad[] = {
        { "", "nonempty" }, { "# only\r\n \t\r\n", "missing Preamp:" },
        { "Preamp: 0 dB\n# no bands", "at least one filter" },
        { junk, "line 13: expected Filter 11: ON" }, { mixed, "line 13: GraphicEQ:" },
        { many->str, "line 34: at most 32" },
        { BOM "# header\r\n\r\nPreamp: -25 dB\r\n# later " BOM, "line 3: expected Preamp:" },
        { "Preamp: 0 dB\r\n\t# note\r\n\r\nFilter 2: ON HP Fc 20 Hz", "line 4: expected Filter 1: ON" },
        { "Preamp: 0 dB\nFilter 1: ON PK Fc 100 Hz Gain 24.1 dB Q 1", "line 2: Gain" },
        { "Preamp: 0 dB\nFilter 1: ON PK Fc 22049.9999 Hz Gain 0 dB Q 1", "line 2: Fc" },
        { "Preamp: 0 dB\nFilter 1: ON HP Fc 20 Hz\n# " BOM, "line 3: only one UTF-8 BOM" }
    };
    for (size_t i = 0; i < G_N_ELEMENTS(bad); i++) {
        write_text(SOURCE, bad[i].text);
        reject_import(route, before, SOURCE, bad[i].reason);
    }
    g_autoptr(GString) comment = g_string_new(text);
    g_string_append(comment, "\n#");
    assert(g_file_set_contents(SOURCE, comment->str, comment->len + 1, NULL)); /* embedded NUL */
    reject_import(route, before, SOURCE, "line 13: unexpected NUL");
    while (comment->len < 16383) g_string_append_c(comment, 'x');
    write_text(SOURCE, comment->str);
    check_profile(SOURCE, false);
    g_string_append_c(comment, 'x');
    write_text(SOURCE, comment->str);
    reject_import(route, before, SOURCE, "under 16 KiB");
    write_text(SOURCE, text);
    reject_import(route, before, "profile.txt", "absolute file path");
    reject_import(route, before, "/tmp", "regular file");
    assert(!unlink(SOURCE) && !symlink(PROFILE, SOURCE));
    reject_import(route, before, SOURCE, "symbolic link");
    assert(!unlink(SOURCE));
    reject_import(route, before, SOURCE, "No such file");
    puts("  Invalid profiles preserved the previous chain");
}

static void response(int rate, const char *label, double extra_db)
{
    Profile p = parse_profile(PROFILE, rate);
    p.preamp += extra_db;
    printf("  %s\n", label);
    check_response(rate, &p, true);
}

static void permissions(const char *path, mode_t mode)
{
    struct stat st;
    assert(!stat(path, &st));
    g_assert_cmpuint(st.st_mode & 0777, ==, mode);
}

static bool contains(const char *text, const char *separators, const char *item)
{
    g_auto(GStrv) parts = g_strsplit_set(text, separators, -1);
    return g_strv_contains((const char *const *)parts, item);
}

static bool listed(const Snapshot *s, const char *name)
{
    return g_ptr_array_find_with_equal_func(s->presets, name, g_str_equal, NULL);
}

static void check_presets(const Snapshot *s)
{
    assert(s->presets->len == 2 && listed(s, NAME) && listed(s, DISABLED));
}

static void save_profile(const char *route)
{
    autoeq_variants(route);
    g_autofree char *report = control(ARGS(controller, route, "autoeq", PROFILE), 0,
                                      "without independent attenuation");
    assert(contains(report, " \t\n", "preamp_db=-7") && strstr(report, "trim=off"));
    invalid(route);
    g_autofree char *bands = setting("bands");
    g_autofree char *edit = g_strconcat("-6@", bands, NULL);
    apply(route, "eq", edit);
    response(48000, "Manual profile preamp edit", 1);
    g_autofree char *original = g_strconcat("-7@", bands, NULL);
    apply(route, "eq", original);
    response(48000, "AutoEq and preamp once", 0);
    apply(route, "trim", "0.5");
    room(route, (Tap[]){{16384, 16384}}, 1);
    response(48000, "AutoEq + trim + IR", 20 * log10(.25));
    apply(route, "save", NAME);
    reject(NULL, route, "save", NAME);
    g_autofree char *long_name = g_strnfill(65, 'A');
    const char *unsafe[] = { "../unsafe", "/tmp/path", "", long_name };
    for (size_t i = 0; i < G_N_ELEMENTS(unsafe); i++) {
        reject(NULL, route, "save", unsafe[i]);
        reject(NULL, route, "load", unsafe[i]);
    }
    g_autofree char *names = ctl("presets");
    EQ(names, NAME);
}

static void recall_bypassed(const char *route)
{
    apply(route, "eq", "off");
    apply(route, "save", DISABLED);
    g_free(impulse(48000, &(Impulse){ .l = {.25}, .r = {.25} }));
    g_autofree char *manual = ctl(route, "eq", BANDS);
    assert(contains(manual, " \t\n", "preamp_db=0"));
    apply(route, "bypass");
    g_autofree char *loaded = ctl(route, "load", NAME);
    assert(strstr(loaded, "bypass=on"));
    g_autoptr(Snapshot) s = snapshot();
    check_presets(s);
    EQ(field(s, "bypass"), "1");
    EQ(field(s, "trim"), "1");
    EQ(field(s, "eq"), "1");
    EQ(field(s, "ir"), "1");
    EQ(field(s, "trim_scale"), "0.5");
    EQ(field(s, "preamp_db"), "-7");
    assert(g_str_has_prefix(field(s, "bands"), "ls:120:-3.5:0.70,"));
    same(layer(s, true), (Layer){ "0", -3, GRAPHIC });
    g_autofree char *ir = one_file(RUNTIME "/ir-*");
    EQ(field(s, "impulse"), strrchr(ir, '/') + 1);
    measure(48000, EFFECT, true, 1);
    apply(route, "restore");
    response(48000, "Restored after recall in bypass", 20 * log10(.25));
}

static void reject_preset(const char *route, const char *bad)
{
    write_text(BROKEN, bad);
    assert(!chmod(BROKEN, 0600));
    g_autofree char *names = ctl("presets");
    g_autoptr(Snapshot) s = snapshot();
    assert(!contains(names, "\n", "broken") && !listed(s, "broken"));
    reject(NULL, route, "load", "broken");
}

static void broken_presets(const char *route, const char *saved)
{
    reject_preset(route, "");
    g_autofree char *short_file = g_strndup(saved, 50);
    reject_preset(route, short_file);
    g_auto(GStrv) sections = g_strsplit(saved, "impulse=", 2);
    assert(sections[1]);
    reject_preset(route, sections[0]);
    g_autofree char *duplicate = g_strconcat(saved, "trim=0.5\n", NULL);
    reject_preset(route, duplicate);
    g_autofree char *unknown = g_strconcat(saved, "graph=\"unsafe\"\n", NULL);
    reject_preset(route, unknown);
    g_autoptr(GString) disabled = g_string_new(saved);
    assert(g_string_replace(disabled, "eq_enabled=1", "eq_enabled=0", 0));
    assert(g_string_replace(disabled, "\nbands=", "\nbands=hp:10:0:1,", 0));
    reject_preset(route, disabled->str);
    g_autoptr(GString) excess = g_string_new("\nbands=");
    for (int i = 0; i < 32; i++) g_string_append(excess, "pk:100:0:1,");
    const Edit edits[] = {
        {"version=1", "version=2"}, {"eq_enabled=1", "eq_enabled=2"}, {"\nbands=", excess->str},
        {"graphic_enabled=0", "graphic_enabled=2"}, {"graphic_preamp_db=-3\n", ""},
        {"graphic_preamp_db=-3", "graphic_preamp_db=1"}, {GRAPHIC, BANDS}, {GRAPHIC, ""},
        {"preamp_db=-7", "preamp_db=1"}, {"trim=0.5", "trim=nan"}, {"ls:120", "ls:0"},
        {"impulse=ir-", "impulse=../"}
    };
    for (size_t i = 0; i < G_N_ELEMENTS(edits); i++) {
        g_autoptr(GString) bad = g_string_new(saved);
        assert(g_string_replace(bad, edits[i].from, edits[i].to, 0));
        reject_preset(route, bad->str);
    }
    write_text(BROKEN, saved);
    assert(!chmod(BROKEN, 0644));
    reject(NULL, route, "load", "broken");
    assert(!unlink(BROKEN) && !symlink(SAVED, BROKEN));
    reject(NULL, route, "load", "broken");
}

static void damaged_storage(const char *route, const char *saved, const char *durable)
{
    apply(route, "load", NAME);
    response(48000, "Fresh server, original files not needed", 20 * log10(.25));
    g_autoptr(GBytes) before = read_bytes(SELECTION);
    pid_t pid = busy_player();
    g_autofree char *status = ctl("status"), *verify = ctl(route, "verify");
    assert(strstr(status, "headroom=unverified") && strstr(verify, "headroom=review"));
    reject(NULL, route, "load", DISABLED);
    stop(pid);
    WAIT(3, is_routed());
    broken_presets(route, saved);

    g_autofree char *ir = one_file(RUNTIME "/ir-*");
    g_autoptr(GBytes) original = read_bytes(ir);
    assert(!chmod(durable, 0600) && g_bytes_get_size(original) >= 24);
    FILE *f = fopen(durable, "wb");
    assert(f && fwrite(g_bytes_get_data(original, NULL), 1, 24, f) == 24 && !fclose(f));
    reject(NULL, route, "load", NAME);
    assert(!unlink(durable));
    reject(NULL, route, "load", NAME);
    g_autoptr(Snapshot) valid = snapshot();
    check_presets(valid);
    assert(!chmod(PRESETS, 0755));
    reject(NULL, "presets");
    g_autoptr(Snapshot) unsafe = snapshot();
    EQ(field(unsafe, "route"), route);
    assert(!unsafe->presets->len && !chmod(PRESETS, 0700));
    unchanged(SELECTION, before);
    unchanged(ir, original);
    g_autoptr(GDir) dir = g_dir_open(RUNTIME, 0, NULL);
    assert(dir && !access(RUNTIME "/owner", F_OK));
    int count = 0;
    while (g_dir_read_name(dir)) count++;
    assert(count == 3);
    apply(route, "restore");
    response(48000, "Runtime IR independent of damaged preset", 20 * log10(.25));
}

static void profiles(void)
{
    g_autofree char *empty = ctl("presets");
    g_autofree char *offline = control(ARGS(controller, "snapshot"), 1, "PipeWire");
    EQ(empty, "");
    EQ(offline, "");
    Session s = session(48000);
    g_autofree char *first = activate();
    save_profile(first);
    g_autofree char *saved = read_text(SAVED);
    assert(strstr(saved, "preamp_db=-7\n") && !strstr(saved, first) && !strstr(saved, "bypass"));
    assert(contains(saved, "\n", "graphic_enabled=0") && contains(saved, "\n", "graphic_preamp_db=-3") &&
           contains(saved, "\n", "graphic_bands=" GRAPHIC));
    g_autofree char *durable = one_file(DATA "/tonewood/ir-*");
    permissions(durable, 0400);
    permissions(SAVED, 0600);
    permissions("/tmp/.config/tonewood", 0700);
    permissions(PRESETS, 0700);
    permissions(DATA "/tonewood", 0700);
    recall_bypassed(first);
    deactivate(first);
    end_session(s);
    assert(g_file_test(RUNTIME, G_FILE_TEST_IS_DIR));
    g_autofree char *names = ctl("presets");
    assert(!strcmp(names, NAME "\n" DISABLED) || !strcmp(names, DISABLED "\n" NAME));
    assert(finish(start_cmd(NULL, "/dev/full", ARGS(controller, "presets")), 5) == 1);

    s = session(44100);
    g_autofree char *second = activate();
    apply(second, "load", DISABLED);
    g_autofree char *status = ctl("status");
    assert(strstr(status, "eq=off"));
    apply(second, "ir", "off");
    apply(second, "trim", "off");
    apply(second, "eq", "on");
    response(44100, "Persisted AutoEq at 44.1 kHz", 0);
    deactivate(second);
    end_session(s);

    s = session(48000);
    g_autofree char *fresh = activate();
    damaged_storage(fresh, saved, durable);
    deactivate(fresh);
    end_session(s);
    puts("  Private XDG presets survived deactivation, rejected unsafe paths and damaged input");
}

int main(int argc, char **argv)
{
    (void)argv;
    test_init();
    assert(!setenv("XDG_CONFIG_HOME", "/tmp/.config", 1) && !setenv("XDG_DATA_HOME", DATA, 1));
    assert(argc == 1);
    write_eq_fixtures();
    check_profile(PROFILE, false);
    check_profile(FIXED, true);
    reject("usage:", "check-autoeq");
    reject("usage:", "check-autoeq", PROFILE, FIXED);
    assert(!g_file_test(RUNTIME, G_FILE_TEST_EXISTS) && !g_file_test(".config/tonewood", G_FILE_TEST_EXISTS));
    profiles();
}
