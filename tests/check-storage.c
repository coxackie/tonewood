/* Presets, per-output checkpoints and recovery in private XDG trees. */
#include "eq.h"
#include <sys/wait.h>

#define TRIAL "/tmp/preferences"
#define CONFIG TRIAL "/config/tonewood"
#define SETTINGS CONFIG "/settings.conf"
#define DATA TRIAL "/data/tonewood"
#define EDITS "/tmp/preset-edits"
#define SAVED EDITS "/config/tonewood/presets/"
#define EDIT_IRS EDITS "/data/tonewood/ir-*"
#define HOME_ALT "/tmp/alternate"
#define SELECTION RUNTIME "/selection"
#define CANDIDATE RUNTIME "/selection.next"
#define NAME "Studio 1"
#define LABEL "Café \"A\"\\room"
#define warn(message, ...) g_free(control(ARGS(controller, __VA_ARGS__), 0, message))
#define check(...) check_fields(ARGS(__VA_ARGS__))
#define CURRENT(name, modified) "current_preset", name, "preset_modified", #modified

static void check_fields(const char *const pairs[])
{
    g_autoptr(Snapshot) s = snapshot();
    for (; *pairs; pairs += 2) {
        const char *value = field(s, pairs[0]);
        assert(pairs[1]);
        if (g_strcmp0(value, pairs[1]))
            g_error("%s: expected '%s', got '%s'", pairs[0], pairs[1], value ? value : "(missing)");
    }
}

static char *runtime_ir(void)
{
    g_autofree char *name = setting("impulse");
    assert(name && *name);
    return g_build_filename(RUNTIME, name, NULL);
}

static void presets(const char *expected)
{
    g_autofree char *list = ctl("presets");
    EQ(list, expected);
}

static Session preference_session(const char *root)
{
    Session s = session(48000);
    g_autofree char *config = g_build_filename(root, "config", NULL);
    g_autofree char *data = g_build_filename(root, "data", NULL);
    assert(!setenv("XDG_CONFIG_HOME", config, 1) && !setenv("XDG_DATA_HOME", data, 1));
    return s;
}

static void end_preferences(Session s)
{
    assert(!unsetenv("XDG_CONFIG_HOME") && !unsetenv("XDG_DATA_HOME"));
    end_session(s);
}

static void end_route(char *route)
{
    deactivate(route);
    g_free(route);
}

/* Derive the data directory from the actual output key, not a route token. */
static char *association(char **copies)
{
    const char *config = getenv("XDG_CONFIG_HOME"), *data = getenv("XDG_DATA_HOME");
    g_autofree char *pattern = g_build_filename(config ? config : HOME_ALT "/.config",
                                                "tonewood/outputs/*/last.conf", NULL);
    char *checkpoint = one_file(pattern);
    if (copies) {
        g_autofree char *dir = g_path_get_dirname(checkpoint);
        g_autofree char *key = g_path_get_basename(dir);
        *copies = g_build_filename(data ? data : HOME_ALT "/.local/share", "tonewood/outputs", key, NULL);
    }
    return checkpoint;
}

static GDir *open_dir(const char *path)
{
    GError *error = NULL;
    GDir *dir = g_dir_open(path, 0, &error);
    if (!dir) g_error("%s", error->message);
    return dir;
}

/* Unlike a '*' glob, include abandoned hidden staging files. */
static void check_dir(const char *path, const char *only)
{
    g_autoptr(GDir) dir = open_dir(path);
    const char *name = g_dir_read_name(dir);
    g_autofree char *found = name ? g_build_filename(path, name, NULL) : NULL;
    EQ(found, only);
    if (name && (name = g_dir_read_name(dir))) g_error("Unexpected entry: %s/%s", path, name);
}

static char *single_ir(const char *copies)
{
    g_autofree char *pattern = g_build_filename(copies, "ir-*", NULL);
    char *path = one_file(pattern);
    check_dir(copies, path);
    return path;
}

static struct stat mode(const char *path, mode_t expected)
{
    struct stat st;
    if (lstat(path, &st)) g_error("%s: %s", path, g_strerror(errno));
    if ((st.st_mode & 0777) != expected || !(expected == 0700 ? S_ISDIR(st.st_mode) : S_ISREG(st.st_mode)))
        g_error("%s: expected mode %04o, got %o", path, expected, st.st_mode);
    return st;
}

static void set_mode(const char *path, mode_t permissions)
{
    assert(!chmod(path, permissions));
    mode(path, permissions);
}

static void absent(const char *path)
{
    struct stat st;
    if (!lstat(path, &st) || errno != ENOENT) g_error("Expected no entry at %s", path);
}

/* GString keeps the exact length even for WAVs and embedded NULs. */
static GString *contents(const char *path)
{
    g_autofree char *data = NULL;
    gsize length;
    GError *error = NULL;
    if (!g_file_get_contents(path, &data, &length, &error)) g_error("%s", error->message);
    return g_string_new_len(data, length);
}

static void same(const char *path, const GString *expected)
{
    g_autoptr(GString) actual = contents(path);
    if (!g_string_equal(actual, expected)) g_error("Contents changed: %s", path);
}

static void write_bytes(const char *path, const char *data, size_t length)
{
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(data, 1, length, f) != length || fclose(f))
        g_error("%s: %s", path, g_strerror(errno));
}

static void replace_text(const char *path, const GString *original, const char *from, const char *to)
{
    g_autoptr(GString) bad = g_string_new_len(original->str, original->len);
    if (!g_string_replace(bad, from, to, 0)) g_error("%s: missing '%s' to corrupt", path, from);
    write_bytes(path, bad->str, bad->len);
}

static void free_contents(void *data)
{
    g_string_free(data, true);
}

static void collect(GHashTable *files, const char *path, bool named_only)
{
    g_autoptr(GDir) dir = open_dir(path);
    const char *name;
    while ((name = g_dir_read_name(dir))) {
        if (named_only && !g_str_has_prefix(name, "ir-")) continue;
        g_autofree char *file = g_build_filename(path, name, NULL);
        if (!named_only && g_file_test(file, G_FILE_TEST_IS_DIR)) {
            collect(files, file, false);
        } else if (g_file_test(file, G_FILE_TEST_IS_REGULAR)) {
            GString *data = contents(file);
            g_hash_table_insert(files, g_steal_pointer(&file), data);
        }
    }
}

enum Files { ALL_EDITS, NAMED_IRS };

static GHashTable *stored(enum Files which)
{
    GHashTable *files = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, free_contents);
    if (which == NAMED_IRS) {
        collect(files, DATA, true);
    } else {
        collect(files, EDITS, false);
        collect(files, RUNTIME, false);
    }
    return files;
}

static void unchanged(enum Files which, GHashTable *before)
{
    g_autoptr(GHashTable) after = stored(which);
    g_assert_cmpuint(g_hash_table_size(after), ==, g_hash_table_size(before));
    GHashTableIter it;
    gpointer path, data;
    g_hash_table_iter_init(&it, before);
    while (g_hash_table_iter_next(&it, &path, &data)) {
        GString *actual = g_hash_table_lookup(after, path);
        if (!actual || !g_string_equal(data, actual)) g_error("Missing or changed: %s", (char *)path);
    }
}

static void in_named(GHashTable *named, const char *path)
{
    g_autoptr(GString) ir = contents(path);
    GHashTableIter it;
    gpointer data;
    g_hash_table_iter_init(&it, named);
    while (g_hash_table_iter_next(&it, NULL, &data))
        if (g_string_equal(ir, data)) return;
    g_error("%s did not match any named preset IR", path);
}

static void sparse_preset(void)
{
    Session s = preference_session("/tmp/sparse-preset");
    char *route = activate();
    apply(route, "trim", "0.5");
    apply(route, "save", "Trim");
    apply(route, "bypass");
    g_autofree char *checkpoint = association(NULL);
    g_autoptr(GString) selection = contents(SELECTION), last = contents(checkpoint);
    room(route, (Tap[]){{16384, 8192}}, 1);
    const char *stages[][2] = {
        {"ir-mix", "37"}, {"eq", BANDS}, {"graphic", "warm"}, {"crossfeed", "cmoy"},
        {"stereo", "120:0:0:0:0:0:0"}, {"limiter", "-2.4"}, {"bass", "9"},
        {"compression", "-30"}, {"warmth", "7"}
    };
    for (size_t i = 0; i < G_N_ELEMENTS(stages); i++) apply(route, stages[i][0], stages[i][1]);
    apply(route, "save", "Full");
    g_autoptr(GString) full = contents(SELECTION), saved = contents(checkpoint);
    assert(!g_string_equal(full, selection) && !g_string_equal(saved, last));
    apply(route, "load", "Trim");
    same(SELECTION, selection);
    same(checkpoint, last);
    assert(!file_count(RUNTIME "/ir-*"));
    end_route(route);
    end_preferences(s);
    puts("  Trim-only load cleared all optional stages and retained bypass and output");
}

static void legacy(const char *path)
{
    g_autofree char *text = read_text(path);
    g_autoptr(GString) old = g_string_new(NULL);
    size_t length = strlen(text);
    char *rest = text, *line;
    while ((line = strsep(&rest, "\n"))) {
        if (g_str_has_prefix(line, "impulse_name") || g_str_has_prefix(line, "preset") ||
            g_str_has_prefix(line, "ir_mix")) continue;
        g_string_append(old, line);
        if (rest) g_string_append_c(old, '\n');
    }
    assert(old->len && old->len < length);
    write_text(path, old->str);
}

static void rejected_edits(const char *route)
{
    g_autoptr(GHashTable) before = stored(ALL_EDITS);
    const char *stale = "current preset changed";
    const char *cases[][4] = {
        {stale, "current-replace", NAME}, {stale, "current-delete", NAME},
        {stale, "current-rename", NAME, "Moved"}, {stale, "current-save", NAME, "New"},
        {stale, "current-save", "", "New"}, {NULL, "current-save", "Copy"},
        {NULL, "current-rename", "Copy"}, {NULL, "current-delete", "Copy", NAME},
        {NULL, "current-replace", "Copy", NAME}, {NULL, "current-save", "Copy", NAME}
    };
    for (size_t i = 0; i < G_N_ELEMENTS(cases); i++) {
        const char **c = cases[i];
        reject(c[0], route, c[1], c[2], c[3]);
        unchanged(ALL_EDITS, before);
    }
}

static void preset_edits(void)
{
    const char *saved = SAVED NAME ".conf", *copy = SAVED "Copy.conf";
    const char *source = "/tmp/" LABEL "\t\n\xff.irs";
    Tap taps[3001] = {{16384, 8192}};
    Session s = preference_session(EDITS);
    char *route = activate();
    write_wav(source, 48000, taps, G_N_ELEMENTS(taps));
    apply(route, "ir", source);
    assert(!unlink(source));
    apply(route, "trim", "0.5");
    apply(route, "eq", BANDS);
    apply(route, "current-save", "", NAME);
    g_autofree char *original = one_file(EDIT_IRS);
    check(CURRENT(NAME, 0), "impulse_name", LABEL "   .irs");
    g_autofree char *text = read_text(saved);
    assert(!strstr(text, "\npreset=") && !strstr(text, "/tmp/"));
    apply(route, "bypass");
    check(CURRENT(NAME, 0), "bypass", "1");
    const char *edits[][2] = {{"trim", "0.25"}, {"eq", "-1@" BANDS}, {"ir", "off"}, {"ir-mix", "0"}};
    for (size_t i = 0; i < G_N_ELEMENTS(edits); i++) {
        apply(route, edits[i][0], edits[i][1]);
        check(CURRENT(NAME, 1));
        apply(route, "load", NAME);
        check(CURRENT(NAME, 0), "impulse_name", LABEL "   .irs", "ir_mix", "100");
    }
    room(route, taps, G_N_ELEMENTS(taps));
    g_autofree char *label = g_path_get_basename(ROOM);
    check(CURRENT(NAME, 0), "impulse_name", label);
    ino_t inode = mode(original, 0400).st_ino;
    apply(route, "current-replace", NAME);
    assert(file_count(EDIT_IRS) == 1 && mode(original, 0400).st_ino == inode);
    g_autofree char *line = g_strdup_printf("impulse_name=%s\n", label);
    assert(file_contains(saved, line));
    taps[3000] = (Tap){1, 1}; /* Same length, different bytes beyond the first block. */
    room(route, taps, G_N_ELEMENTS(taps));
    check(CURRENT(NAME, 1));
    g_autofree char *runtime = runtime_ir();
    g_autoptr(GString) before = contents(saved);
    set_mode(runtime, 0644);
    reject(NULL, route, "replace", NAME);
    set_mode(runtime, 0400);
    same(saved, before);
    assert(file_count(EDIT_IRS) == 1 && g_file_test(original, G_FILE_TEST_IS_REGULAR));
    const char *bad[] = {"unknown=1\n", "impulse_name=again\n", "preset=Other\n", "ir_mix=101\n",
                         "ir_mix=\n", "ir_mix=20\nir_mix=30\n", "ir_mix=0.4\n"};
    for (size_t i = 0; i < G_N_ELEMENTS(bad); i++) {
        g_autoptr(GString) invalid = g_string_new_len(before->str, before->len);
        g_string_append(invalid, bad[i]);
        write_bytes(copy, invalid->str, invalid->len);
        set_mode(copy, 0600);
        reject(NULL, route, "load", "Copy");
        reject(NULL, route, "delete", "Copy");
        same(copy, invalid);
    }
    assert(!unlink(copy) && !symlink(saved, copy));
    const char *targets[] = {"Missing", "../last", "Copy"};
    for (size_t i = 0; i < G_N_ELEMENTS(targets); i++) {
        reject(NULL, route, "replace", targets[i]);
        reject(NULL, route, "rename", targets[i], "New");
        reject(NULL, route, "delete", targets[i]);
    }
    assert(g_file_test(copy, G_FILE_TEST_IS_SYMLINK));
    same(saved, before);
    assert(file_count(EDIT_IRS) == 1 && g_file_test(original, G_FILE_TEST_IS_REGULAR));
    assert(!unlink(copy));
    write_bytes(copy, before->str, before->len);
    set_mode(copy, 0600);
    reject(NULL, route, "rename", NAME, "Copy");
    apply(route, "replace", NAME);
    check(CURRENT(NAME, 0));
    assert(file_count(EDIT_IRS) == 2 && g_file_test(original, G_FILE_TEST_IS_REGULAR));
    apply(route, "delete", "Copy");
    absent(original);

    /* A second client selects another preset without changing the route. */
    apply(route, "trim", "0.125");
    apply(route, "current-save", NAME, "Copy");
    check(CURRENT("Copy", 0), "trim_scale", "0.125");
    rejected_edits(route);
    apply(route, "rename", NAME, "Temporary");
    check(CURRENT("Copy", 0));
    apply(route, "rename", "Temporary", NAME);
    apply(route, "current-delete", "Copy");
    check(CURRENT("", 0));
    apply(route, "load", NAME);
    g_autofree char *longest = g_strnfill(64, 'A');
    apply(route, "current-rename", NAME, longest);
    check(CURRENT(longest, 0), "last_preset", longest);
    apply(route, "current-rename", longest, "Moved");
    check(CURRENT("Moved", 0), "last_preset", "Moved");
    absent(saved);
    presets("Moved");
    end_route(route);

    g_autofree char *checkpoint = association(NULL);
    route = activate();
    expect("current_preset", "");
    apply(route, "recall");
    check(CURRENT("Moved", 0), "impulse_name", label);
    g_autofree char *prior = one_file(EDIT_IRS);
    room(route, (Tap[]){{8192, 8192}}, 1);
    apply(route, "ir-mix", "37");
    apply(route, "replace", "Moved");
    check(CURRENT("Moved", 0), "ir_mix", "37");
    absent(prior);
    assert(file_count(EDIT_IRS) == 1);
    legacy(SELECTION);
    check("impulse_name", "", "current_preset", "", "ir_mix", "100");
    legacy(SAVED "Moved.conf");
    apply(route, "ir-mix", "12");
    apply(route, "load", "Moved");
    check(CURRENT("Moved", 0), "impulse_name", "", "ir_mix", "100");
    apply(route, "delete", "Moved");
    check("current_preset", "", "last_preset", "");
    g_autofree char *retained = runtime_ir();
    assert(!file_count(EDIT_IRS) && g_file_test(retained, G_FILE_TEST_IS_REGULAR));
    apply(route, "ir-mix", "55");
    end_route(route);
    legacy(checkpoint);
    route = activate();
    apply(route, "recall");
    check("impulse_name", "", "current_preset", "", "ir_mix", "100");
    g_autofree char *recalled = runtime_ir();
    assert(g_file_test(recalled, G_FILE_TEST_IS_REGULAR));
    end_route(route);
    end_preferences(s);
    puts("  Preset provenance, private IR comparison, safe edits and legacy metadata passed");
}

static bool processing(void)
{
    g_autoptr(Json) g = graph();
    return running(g, EFFECT);
}

static bool direct_playback(void)
{
    g_autoptr(Json) g = graph();
    return links(g, NULL, NULL) == 2 && stereo(g, PLAY, SINK);
}

static const Impulse quarter_trim = {{0.125}, {0.125}};

static void recall_settings(const char *original)
{
    Session s = preference_session(TRIAL);
    char *route = activate();
    check("last_settings", "1", "last_preset", "last", "trim_scale", "0", "bypass", "0",
          "bands", "", "impulse", "");
    g_autoptr(Snapshot) snap = snapshot();
    assert(snap->presets->len == 2 && g_ptr_array_find_with_equal_func(snap->presets, "last", g_str_equal, NULL) &&
           g_ptr_array_find_with_equal_func(snap->presets, "Work", g_str_equal, NULL));
    g_autoptr(GString) dry = contents(SELECTION);
    pid_t play = busy_player();
    reject("pause playback", route, "recall");
    reject("pause playback", route, "load", "Work");
    expect("last_preset", "last");
    same(SELECTION, dry);
    assert(!file_count(RUNTIME "/ir-*"));
    stop(play);
    WAIT(3, is_routed() && !processing());
    apply(route, "recall");
    check("bypass", "1", "trim", "1", "ir", "1", "eq", "0", "trim_scale", "0.25", "preamp_db", "-7");
    g_autofree char *bands = setting("bands"), *runtime = runtime_ir();
    assert(bands && *bands);
    g_autoptr(GString) ir = contents(original);
    same(runtime, ir);
    measure(48000, EFFECT, true, 1);
    apply(route, "restore");
    g_free(impulse(48000, &quarter_trim));
    reject(NULL, route, "recall");
    end_route(route);
    end_preferences(s);
}

static void interrupted_settings(const char *checkpoint, const char *copies, const char *original,
                                 GHashTable *named)
{
    Session s = preference_session(TRIAL);
    g_autoptr(GString) previous = contents(checkpoint);
    char *route = activate();
    interrupt_edit(route, "trim", "0.75");
    reject("incomplete update", route, "recall");
    end_route(route);
    route = activate();
    assert(!unlink(SELECTION));
    end_route(route);
    route = activate();
    expect("last_settings", "1");
    end_route(route);
    same(checkpoint, previous);
    check_dir(copies, original);

    route = activate();
    apply(route, "recall");
    expect("bypass", "0");
    g_free(impulse(48000, &quarter_trim));
    apply(route, "ir", "off");
    end_route(route);
    route = activate();
    apply(route, "bypass");
    pid_t play = busy_player();
    apply(route, "recall");
    check("bypass", "1", "ir", "0");
    g_autofree char *runtime = runtime_ir();
    in_named(named, runtime);
    stop(play);
    WAIT(3, is_routed());
    end_route(route);
    route = activate();
    apply(route, "trim", "0.75");
    apply(route, "trim", "off");
    reject("fresh route", route, "recall");
    expect("trim_scale", "0.75");
    end_route(route);
    check_dir(copies, NULL);
    unchanged(NAMED_IRS, named);

    route = activate();
    apply(route, "trim", "0.75");
    g_autoptr(GString) trimmed = contents(checkpoint);
    assert(strstr(trimmed->str, "trim=0.75\n") && strstr(trimmed->str, "trim_enabled=1\n"));
    interrupt_edit(route, "eq", BANDS);
    end_route(route);
    same(checkpoint, trimmed);
    route = activate();
    apply(route, "trim", "0.75");
    apply(route, "eq", BANDS);
    g_autoptr(GString) equalized = contents(checkpoint);
    write_wav(ROOM, 48000, &(Tap){8192, 16384}, 1);
    interrupt_edit(route, "ir", ROOM);
    assert(!unlink(ROOM));
    g_autoptr(GString) candidate = contents(CANDIDATE);
    g_autofree char *owned = one_file(RUNTIME "/ir-*"), *name = g_path_get_basename(owned);
    set_mode(owned, 0000); /* A valid record can retire even an unreadable IR. */
    apply(route, "restore");
    absent(CANDIDATE);
    absent(owned);

    /* Fabricate parseable but invalid records naming a never-imported WAV. */
    const char *unrelated = RUNTIME "/ir-ABCDEF";
    write_wav(unrelated, 48000, &(Tap){4096, -8192}, 1);
    set_mode(unrelated, 0600);
    g_autoptr(GString) saved = contents(unrelated);
    assert(g_string_replace(candidate, name, "ir-ABCDEF", 0) == 1);
    replace_text(CANDIDATE, candidate, "trim = 0.75\n", "trim = 0\n");
    set_mode(CANDIDATE, 0600);
    expect("recovery", "1");
    reject("incomplete update", route, "trim", "0.5");
    apply(route, "restore");
    check("recovery", "0", "trim_scale", "0.75", "bands", BANDS, "impulse", "");
    absent(CANDIDATE);
    same(unrelated, saved);

    replace_text(SELECTION, candidate, BANDS, "pk:1300:6:0");
    check("check", "unavailable", "recovery", "1");
    reject(NULL, route, "restore");
    end_route(route);
    absent(SELECTION);
    same(unrelated, saved);
    assert(!unlink(unrelated));
    same(checkpoint, equalized);
    end_preferences(s);
}

static void guard_storage(void)
{
    const char *file = CONFIG "/bypass-guard";
    assert(!setenv("XDG_CONFIG_HOME", TRIAL "/config", 1));
    g_autofree char *initial = RUN(controller, "bypass-guard", "status");
    EQ(initial, "disabled\n");
    reject("usage:", "bypass-guard");
    reject("usage:", "bypass-guard", "on");
    reject("usage:", "bypass-guard", "enable", "extra");
    absent(CONFIG);
    g_autofree char *enabled = RUN(controller, "bypass-guard", "enable");
    EQ(enabled, "enabled\n");
    mode(CONFIG, 0700);
    mode(file, 0600);
    check_dir(CONFIG, file);
    g_autoptr(GString) original = contents(file);
    EQ(original->str, enabled);
    assert(!rename(file, SETTINGS) && !symlink(SETTINGS, file));
    reject("could not read", "bypass-guard", "status");
    reject("could not save", "bypass-guard", "disable");
    same(SETTINGS, original);
    assert(!unlink(file) && !rename(SETTINGS, file));
    write_bytes(file, "disabled\n", sizeof "disabled\n"); /* Embedded NUL. */
    reject("could not read", "bypass-guard", "status");
    g_autofree char *disabled = RUN(controller, "bypass-guard", "disable");
    EQ(disabled, "disabled\n");
    assert(!unlink(file) && !rmdir(CONFIG) && !unsetenv("XDG_CONFIG_HOME"));
    puts("  Offline guard: defaults, arguments, private storage, symlink and malformed state passed");
}

static void preferences(void)
{
    Session s = preference_session(TRIAL);
    check("preferred_mode", "explicit", "last_preset", "", "last_settings", "0");
    absent(CONFIG);
    absent(DATA);
    char *route = activate();
    expect("preferred_mode", "device");
    g_autofree char *key = destination();
    reject(NULL, "activate", "--explicit", key);
    expect("preferred_mode", "device");
    reject(NULL, route, "recall");
    apply(route, "trim", "0.5");
    g_autofree char *copies = NULL, *checkpoint = association(&copies);
    assert(file_contains(checkpoint, "trim=0.5\n"));
    absent(copies);
    apply(route, "autoeq", PROFILE);
    room(route, (Tap[]){{16384, 16384}}, 1);
    g_autofree char *original = single_ir(copies);
    struct stat st = mode(original, 0400);
    apply(route, "save", "last");
    expect("last_preset", "last");
    apply(route, "save", "Work");
    reject(NULL, route, "save", "last");
    reject(NULL, route, "load", "Missing");
    expect("last_preset", "Work");
    apply(route, "load", "last");
    apply(route, "eq", "off");
    apply(route, "trim", "0.25");
    apply(route, "bypass");
    expect("last_settings", "1");
    assert(file_contains(checkpoint, "preset=last\nbypass=1\n"));
    absent(CONFIG "/last.conf");
    absent(DATA "/last");
    deactivate(route);
    g_autoptr(GString) settings = contents(SETTINGS), last = contents(checkpoint);
    EQ(settings->str, "version=1\nmode=device\nlast_preset=last\n");
    assert(settings->len == strlen(settings->str));
    assert(!strstr(last->str, route) && strstr(last->str, "bypass=1\n"));
    g_free(route);
    mode(SETTINGS, 0600);
    mode(checkpoint, 0600);
    g_autofree char *dir = g_path_get_dirname(checkpoint);
    mode(dir, 0700);
    mode(CONFIG "/outputs", 0700);
    mode(copies, 0700);
    mode(DATA "/outputs", 0700);
    check_dir(copies, original);
    mode(original, 0400);
    g_autoptr(GHashTable) named = stored(NAMED_IRS);
    g_assert_cmpuint(g_hash_table_size(named), ==, 2);
    in_named(named, original);
    end_preferences(s);

    recall_settings(original);
    check_dir(copies, original);
    struct stat now = mode(original, 0400);
    assert(now.st_ino == st.st_ino && now.st_mtim.tv_sec == st.st_mtim.tv_sec &&
           now.st_mtim.tv_nsec == st.st_mtim.tv_nsec);
    unchanged(NAMED_IRS, named);
    interrupted_settings(checkpoint, copies, original, named);
    puts("  Committed edits, dry activation, explicit recall, bypass, retained settings and IR reuse passed");
}

static void reject_resume(const char *key, const char *checkpoint, const GString *previous)
{
    g_autofree char *out = control(ARGS(controller, "resume", "--device", key), 1, "cannot restore last settings");
    EQ(out, "");
    expect("route", "inactive");
    check_dir(RUNTIME, NULL);
    same(checkpoint, previous);
    check_clean();
}

static void resumed_response(void)
{
    g_autofree Impulse *measured = impulse(48000, NULL);
    const double hz[] = {100, 1000, 10000};
    for (int ch = 0; ch < 2; ch++) {
        double gain = ch ? 0.0625 : 0.125;
        Profile profile = {20 * log10(gain) - 3, 1, {{"PK", 1000, -6, 1}}};
        for (size_t i = 0; i < G_N_ELEMENTS(hz); i++) {
            double db = spectrum_db(ch ? measured->r : measured->l, WINDOW, 48000, hz[i]);
            double expected = expected_db(48000, hz[i], &profile);
            if (!(fabs(db - expected) < 0.01))
                g_error("Resumed channel %d, %g Hz: %g dB, expected %g", ch, hz[i], db, expected);
        }
    }
}

static void automatic_resume(void)
{
    Session s = preference_session("/tmp/resume");
    g_autofree char *key = destination();
    char *route = ctl("resume", "--device", key);
    check("route", route, "last_settings", "0", "bypass", "0", "trim_scale", "0", "bands", "", "impulse", "");
    apply(route, "trim", "0.25");
    apply(route, "eq", "-3@pk:1000:-6:1");
    room(route, (Tap[]){{16384, 8192}}, 1);
    end_route(route);
    g_autofree char *copies = NULL, *checkpoint = association(&copies), *ir = single_ir(copies);
    g_autoptr(GString) previous = contents(checkpoint), saved = contents(ir);
    const char *backup = "/tmp/resume/original.irs";
    assert(!rename(ir, backup));
    reject_resume(key, checkpoint, previous);
    assert(saved->len > 24);
    write_bytes(ir, saved->str, 24);
    set_mode(ir, 0400);
    reject_resume(key, checkpoint, previous);
    assert(!rename(backup, ir));
    route = ctl("resume", "--device", key);
    check("route", route, "bypass", "0", "trim_scale", "0.25", "trim", "1", "eq", "1", "ir", "1");
    g_autofree char *runtime = runtime_ir();
    same(ir, saved);
    same(runtime, saved);
    resumed_response();

    pid_t play = busy_player();
    matched(route, 7, "verify");
    apply(route, "deactivate"); /* The player must survive, so the graph isn't empty here. */
    g_free(route);
    WAIT(3, direct_playback());
    route = ctl("resume", "--device", key);
    WAIT(3, processing());
    matched(route, 7, "verify");
    matched(route, 7, "trim", "0.5");
    g_autofree char *report = ctl(route, "bypass");
    assert(strstr(report, "check=matched"));
    matched(route, 0, "verify");
    check("trim_scale", "0.5", "bypass", "1");
    assert(waitpid(play, NULL, WNOHANG) == 0);
    stop(play);
    WAIT(3, is_routed());
    measure(48000, EFFECT, true, 1);
    end_route(route);
    end_preferences(s);
    puts("  Fresh and busy resume, measured chain, live edits, bypass and damaged checkpoint IR passed");
}

static void invalid_settings(void)
{
    check("preferred_mode", "explicit", "last_preset", "");
}

static void invalid_checkpoint(const char *route)
{
    expect("last_settings", "0");
    reject(NULL, route, "recall");
}

static void unsafe_preferences(void)
{
    Session s = preference_session(TRIAL);
    g_autofree char *copies = NULL, *checkpoint = association(&copies);
    char *route = activate();
    room(route, (Tap[]){{8192, 16384}}, 1);
    end_route(route);
    g_autofree char *ir = single_ir(copies);
    g_autoptr(GString) previous = contents(checkpoint), choices = contents(SETTINGS);
    /* Activation can replace an unreadable file, but must not forget the saved preset. */
    g_autofree char *key = destination();
    set_mode(SETTINGS, 0200);
    route = control(ARGS(controller, "activate", "--device", key), 0, "could not save preferences");
    set_mode(SETTINGS, 0600);
    same(SETTINGS, choices);
    g_autoptr(GString) dry = contents(SELECTION);
    check("preferred_mode", "device", "last_preset", "last", "last_settings", "1");
    g_autofree char *extra = g_strconcat(choices->str, "other=1\n", NULL);
    write_text(SETTINGS, extra);
    invalid_settings();
    write_text(SETTINGS, "version=1\nmode=device\nlast_preset=bad\tname\n");
    invalid_settings();
    replace_text(SETTINGS, choices, "device", "unknown");
    invalid_settings();
    write_bytes(SETTINGS, choices->str, choices->len + 1); /* Include the terminating NUL. */
    invalid_settings();
    write_bytes(SETTINGS, choices->str, choices->len);
    assert(previous->len > 5);
    write_bytes(checkpoint, previous->str, previous->len - 5);
    invalid_checkpoint(route);
    replace_text(checkpoint, previous, "bypass=0", "bypass=2");
    invalid_checkpoint(route);
    replace_text(checkpoint, previous, "impulse=ir-", "impulse=../");
    invalid_checkpoint(route);
    g_autofree char *unknown = g_strconcat(previous->str, "extra=1\n", NULL);
    write_text(checkpoint, unknown);
    invalid_checkpoint(route);
    write_bytes(checkpoint, previous->str, previous->len);
    check("preferred_mode", "device", "last_settings", "1");
    const char *paths[] = {SETTINGS, checkpoint};
    for (size_t i = 0; i < G_N_ELEMENTS(paths); i++) set_mode(paths[i], 0644);
    check("preferred_mode", "explicit", "last_settings", "0");
    reject(NULL, route, "recall");
    for (size_t i = 0; i < G_N_ELEMENTS(paths); i++) set_mode(paths[i], 0600);
    check("preferred_mode", "device", "last_settings", "1");
    g_autoptr(GString) saved = contents(ir);
    assert(saved->len > 24);
    set_mode(ir, 0600);
    write_bytes(ir, saved->str, 24);
    reject(NULL, route, "recall");
    assert(!unlink(ir));
    reject(NULL, route, "recall");
    g_autoptr(GDir) data = open_dir(DATA);
    const char *name;
    do name = g_dir_read_name(data); while (name && !g_str_has_prefix(name, "ir-"));
    assert(name);
    g_autofree char *target = g_build_filename(DATA, name, NULL);
    assert(g_file_test(target, G_FILE_TEST_IS_REGULAR) && !symlink(target, ir));
    reject(NULL, route, "recall");
    assert(!unlink(ir));
    write_bytes(ir, saved->str, saved->len);
    set_mode(ir, 0400);
    same(SELECTION, dry);
    assert(!file_count(RUNTIME "/ir-*"));
    end_route(route);

    for (size_t i = 0; i < G_N_ELEMENTS(paths); i++) {
        g_autofree char *backup = g_strconcat(paths[i], ".old", NULL);
        assert(!rename(paths[i], backup) && !symlink(backup, paths[i]));
    }
    check("preferred_mode", "explicit", "last_settings", "0");
    route = control(ARGS(controller, "activate", "--explicit", key), 0, "could not save preferences");
    reject(NULL, route, "recall");
    write_wav(ROOM, 48000, (Tap[]){{4096, 4096}}, 1);
    warn("could not save last settings", route, "ir", ROOM);
    assert(!unlink(ROOM));
    end_route(route);
    expect("route", "inactive");
    check_dir(copies, ir);
    for (size_t i = 0; i < G_N_ELEMENTS(paths); i++) {
        g_autofree char *backup = g_strconcat(paths[i], ".old", NULL);
        assert(g_file_test(paths[i], G_FILE_TEST_IS_SYMLINK) && !rename(backup, paths[i]));
    }
    same(SETTINGS, choices);
    same(checkpoint, previous);
    route = ctl("activate", "--explicit", key);
    expect("preferred_mode", "explicit");
    apply(route, "recall");
    g_autofree char *runtime = one_file(RUNTIME "/ir-*");
    assert(!unlink(runtime));
    warn("could not save last settings", route, "ir", "off");
    end_route(route);
    same(checkpoint, previous);
    same(ir, saved);
    g_autofree char *dir = g_path_get_dirname(checkpoint);
    const char *backup = CONFIG "/elsewhere";
    assert(!rename(dir, backup) && !symlink(backup, dir));
    reject("cannot restore last settings", "resume", "--device", key);
    route = activate();
    warn("could not save last settings", route, "trim", "0.5");
    end_route(route);
    same(checkpoint, previous);
    same(ir, saved);
    assert(!unlink(dir) && !rename(backup, dir));
    end_preferences(s);
    puts("  Unsafe and missing files rejected; failed writes preserved teardown and prior checkpoint");
}

static void fallback(void)
{
    Session s = session(48000);
    assert(!setenv("HOME", HOME_ALT, 1) && !getenv("XDG_CONFIG_HOME") && !getenv("XDG_DATA_HOME"));
    char *route = activate();
    presets("");
    write_wav(ROOM, 48000, (Tap[]){{16384, -16384}, {16384, -24576}}, 2);
    warn("max output absolute sum 1.25", route, "ir", ROOM);
    assert(!unlink(ROOM));
    apply(route, "save", NAME);
    assert(g_file_test(HOME_ALT "/.config/tonewood/presets/" NAME ".conf", G_FILE_TEST_IS_REGULAR));
    assert(file_count(HOME_ALT "/.local/share/tonewood/ir-*") == 1);
    presets(NAME);
    apply(route, "load", NAME);
    g_free(impulse(48000, &(Impulse){{0.5, 0.5}, {-0.5, -0.75}}));
    end_route(route);
    assert(g_file_test(HOME_ALT "/.config/tonewood/settings.conf", G_FILE_TEST_IS_REGULAR));
    g_autofree char *copies = NULL, *checkpoint = association(&copies), *ir = single_ir(copies);
    expect("last_preset", NAME);
    assert(!setenv("HOME", "/tmp", 1));
    end_session(s);
    puts("  XDG defaults and asymmetric IR passed");
}

int main(int argc, char **argv)
{
    (void)argv;
    assert(argc == 1);
    test_init();
    write_eq_fixtures();
    guard_storage();
    preferences();
    unsafe_preferences();
    automatic_resume();
    sparse_preset();
    preset_edits();
    fallback();
}
