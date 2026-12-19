/* Private package replacements. Only via sh tests/run-isolated upgrade. */
#include "audio.h"
#include "policy.h"
#include <sys/stat.h>
#include <sys/wait.h>

#define NEXT ENGINE_PROTOCOL "0" /* Protocols are opaque, not decimal numbers. */
#define FILTERS "hp:25:0:0.70710678,no:50:0:10,lp:16000:0:0.70710678"
#define OWNER RUNTIME "/owner"
#define OTHER RUNTIME "/other"
#define SELECTION RUNTIME "/selection"
#define PLUGINS "dynamic-bass.so", "sample-limiter.so"
static const char *const package[] = { "tonewoodctl", "tonewood", PLUGINS, NULL };
static const char *const plugins[] = { PLUGINS, NULL };

enum { MUSIC = 230 }; /* Trim, limiter, warmth + bass, compression and EQ. */

/* Copy rather than link, then replace each live inode without writing through it. */
static void replace(const char *from, const char *to, const char *const files[])
{
    for (size_t i = 0; files[i]; i++) {
        g_autofree char *src = g_build_filename(from, files[i], NULL);
        g_autofree char *dst = g_build_filename(to, files[i], NULL);
        DO("cp", src, "temporary");
        assert(!rename("temporary", dst));
    }
}

static void build(const char *const argv[])
{
    g_auto(Result) r = command(argv, 20);
    if (r.status) g_error("Build failed (%d): %s%s", r.status, r.out, r.err);
}

static void prepare(void)
{
    assert(!mkdir("same", 0700));
    replace(BIN, "same", package);
    build(ARGS("make", "-s", "-j2", "BUILD=next", "ENGINE_PROTOCOL=" NEXT, "engine"));
    build(ARGS("make", "-s", "-j2", "BUILD=compatible", "DISPLAY_NAME=Compatible build", "compatible/tonewood"));

    g_autoptr(GBytes) original = read_bytes(engine), compatible = read_bytes("compatible/tonewood");
    assert(!g_bytes_equal(original, compatible));
}

static void reject_snapshot(void)
{
    g_autofree char *out = control(ARGS(controller, "snapshot"), 1, "ownership");
    EQ(out, "");
}

static void reject_owner(const char *route, const char *exe, GBytes *before)
{
    reject_snapshot();
    reject(NULL, route, "deactivate");
    reject(NULL, route, "trim", "0.25");
    g_autoptr(GBytes) after = read_bytes(SELECTION);
    assert(g_bytes_equal(before, after) && !access(exe, F_OK));
}

static void identity(void)
{
    g_autofree char *route = activate();
    apply(route, "trim", "0.5");
    g_autofree char *exe = g_strdup_printf("/proc/%d/exe", host_pid());
    g_autofree char *original = read_text(OWNER);
    struct stat st;
    assert(!stat(OWNER, &st) && (st.st_mode & 0777) == 0600);
    replace("same", BIN, package);
    expect("engine_updated", "1");
    assert(!stat(exe, &st) && !st.st_nlink);
    g_autoptr(GBytes) before = read_bytes(SELECTION);

    assert(!rename(OWNER, OTHER));
    reject_owner(route, exe, before);
    assert(!symlink(OTHER, OWNER));
    reject_owner(route, exe, before);
    assert(!unlink(OWNER) && !rename(OTHER, OWNER));
    assert(!link(OWNER, OTHER));
    reject_owner(route, exe, before);
    assert(!unlink(OTHER) && !chmod(OWNER, 0644));
    reject_owner(route, exe, before);
    assert(!chmod(OWNER, 0600));

    /* Corrupt each field independently, including the protocol before the newline. */
    assert(g_str_has_suffix(original, "\n"));
    for (const char *p = original; *p; p++) {
        if (!g_ascii_isspace(*p)) continue;
        g_autofree char *bad = g_strdup_printf("%.*s1%s", (int)(p - original), original, p);
        write_text(OWNER, bad);
        reject_owner(route, exe, before);
    }
    FILE *f = fopen(OWNER, "wb");
    assert(f && fwrite(original, strlen(original) + 1, 1, f) == 1 && !fclose(f));
    reject_owner(route, exe, before);
    write_text(OWNER, original);
    g_assert_cmpint(finish(START("same/tonewoodctl", "snapshot"), 5), ==, 1);
    g_assert_cmpint(finish(START("same/tonewoodctl", route, "deactivate"), 5), ==, 1);
    deactivate(route);

    g_autofree char *key = destination();
    g_autofree char *current = ctl("resume", "--device", key);
    g_autofree char *saved = read_text(OWNER);
    replace("same", BIN, package);
    write_text(OWNER, original);
    reject(NULL, current, "deactivate");
    write_text(OWNER, saved);
    reject(NULL, route, "deactivate");
    deactivate(current);
    puts("Identical reinstall; unsafe, incorrect, foreign and stale ownership rejected");
}

static void wait_state(const char *state)
{
    snapshot_free(observed(state, NULL, NULL));
}

static void compatible_audio(const char *binding)
{
    apply(binding, "trim", "0.5");
    pid_t gen = start_cmd(NULL, "numbered.raw", ARGS(BIN "frames", "generate", "96000"));
    g_assert_cmpint(finish(gen, 3), ==, 0);
    pid_t rec = recorder(48000);
    pid_t app = play_stream(PLAY, NULL, "numbered.raw");
    active_path(SINK, true);
    wait_state("ready");
    g_usleep(400000);
    g_autofree char *before = current_links();
    replace("same", BIN, package);
    assert(!rename("compatible/tonewood", engine));
    g_autoptr(Snapshot) s = snapshot();
    EQ(field(s, "engine_updated"), "1");
    assert(!field(s, "restart_required"));
    EQ(field(s, "binding"), binding);
    g_autofree char *after = current_links();
    EQ(after, before);
    g_assert_cmpint(finish(app, 4), ==, 0);
    g_usleep(100000);
    stop(rec);
    pid_t verify = start_cmd("out.raw", "changes", ARGS(BIN "frames", "verify", "96000"));
    g_assert_cmpint(finish(verify, 3), ==, 0);
    g_autofree char *changes = read_text("changes");
    EQ(g_strstrip(changes), "0 0.5");
    wait_state("pending");
}

static void live_edits(const char *binding)
{
    pid_t app = play_stream(PLAY, NULL, NULL);
    wait_state("ready");
    g_autofree char *trim = ctl(binding, "trim", "0.25");
    assert(strstr(trim, "check=matched"));
    apply(binding, "bass", "5");
    apply(binding, "warmth", "9");
    apply(binding, "limiter", "-2");
    apply(binding, "compression", "-30");
    apply(binding, "eq", FILTERS);
    apply(binding, "save", "Music");
    matched(binding, MUSIC, "verify");
    stop(app);
    wait_state("pending");
}

static GHashTable *runtime_files(void)
{
    g_autoptr(GDir) dir = g_dir_open(RUNTIME, 0, NULL);
    assert(dir);
    GHashTable *files = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)g_bytes_unref);
    const char *name;
    while ((name = g_dir_read_name(dir))) {
        char *path = g_build_filename(RUNTIME, name, NULL);
        g_hash_table_insert(files, path, read_bytes(path));
    }
    return files;
}

static void restricted(const char *route)
{
    g_autoptr(Snapshot) s = observed("ready", NULL, NULL);
    EQ(field(s, "engine_protocol"), ENGINE_PROTOCOL);
    EQ(field(s, "controller_protocol"), NEXT);
    EQ(field(s, "restart_required"), "1");
    EQ(field(s, "engine_updated"), "1");
    EQ(field(s, "recovery"), "1");
    EQ(field(s, "check"), "unavailable");
    EQ(field(s, "route"), route);
    const char *hidden[] = { "trim", "compression", "compression_set", "compression_db",
                             "warmth", "warmth_set", "warmth_db" };
    for (size_t i = 0; i < G_N_ELEMENTS(hidden); i++) assert(!field(s, hidden[i]));
    g_autofree char *status = ctl("status");
    assert(strstr(status, "restart_required=1"));

    const char *binding = field(s, "binding");
    g_autoptr(GHashTable) before = runtime_files();
    reject("restart", binding, "verify");
    reject("restart", binding, "trim", "0.5");
    reject("restart", binding, "compression", "off");
    reject("restart", binding, "restore");
    reject("restart", binding, "bypass");
    reject("restart", binding, "bass", "1");
    reject("restart", binding, "warmth", "off");
    reject("restart", binding, "eq", FILTERS);
    reject("restart", binding, "load", "Music");
    reject("restart", binding, "delete", "Music");
    g_autoptr(GHashTable) after = runtime_files();
    g_assert_cmpuint(g_hash_table_size(after), ==, g_hash_table_size(before));
    GHashTableIter it;
    gpointer path, data;
    g_hash_table_iter_init(&it, before);
    while (g_hash_table_iter_next(&it, &path, &data)) {
        GBytes *now = g_hash_table_lookup(after, path);
        if (!now || !g_bytes_equal(data, now)) g_error("Unexpected change to %s", (char *)path);
    }
}

static void pinned_modules(pid_t pid)
{
    g_autofree char *path = g_strdup_printf("/proc/%d/maps", pid);
    g_autofree char *maps = read_text(path);
    g_auto(GStrv) lines = g_strsplit(maps, "\n", -1);
    for (size_t i = 0; plugins[i]; i++) {
        g_autofree char *deleted = g_strconcat(plugins[i], " (deleted)", NULL);
        assert(strstr(maps, deleted));
        for (size_t j = 0; lines[j]; j++) assert(!g_str_has_suffix(lines[j], plugins[i]));
    }
}

static void recall(const char *route)
{
    g_autofree char *current = ctl("follow");
    g_autoptr(Snapshot) s = observed("pending", NULL, NULL);
    g_assert_cmpstr(current, !=, route);
    EQ(field(s, "engine_protocol"), NEXT);
    EQ(field(s, "controller_protocol"), NEXT);
    assert(!field(s, "restart_required"));
    EQ(field(s, "trim_scale"), "0.25");
    EQ(field(s, "current_preset"), "Music");
    EQ(field(s, "preset_modified"), "0");
    EQ(field(s, "compression"), "1");
    EQ(field(s, "compression_set"), "1");
    EQ(field(s, "compression_db"), "-30");
    EQ(field(s, "warmth"), "1");
    EQ(field(s, "warmth_set"), "1");
    EQ(field(s, "bass"), "1");
    EQ(field(s, "warmth_db"), "9");
    EQ(field(s, "eq"), "1");
    EQ(field(s, "bands"), FILTERS);
    pid_t app = play_stream(PLAY, NULL, NULL);
    active_path(SINK, true);
    matched(field(s, "binding"), MUSIC, "verify");
    stop(app);
    wait_state("pending");
    deactivate(current);
    puts(ENGINE_PROTOCOL " vs " NEXT ": restricted snapshot, pinned helper and modules; compression, warmth, bass and EQ recalled");
}

static void follow(void)
{
    g_autofree char *route = ctl("follow");
    g_autoptr(Snapshot) initial = observed("pending", NULL, NULL);
    pid_t pid = host_pid();
    compatible_audio(field(initial, "binding"));
    live_edits(field(initial, "binding"));

    g_autoptr(Json) g = graph();
    Json *sink = node(g, SINK);
    Device a = { id_of(sink), serial(sink) }, b = add_sink(SPARE, 500, NULL);
    select_sink(b);
    g_autofree char *target = g_strdup_printf("%u:%" G_GINT64_FORMAT, cookie(g), b.serial);
    snapshot_free(observed("pending", target, NULL));
    /* Interrupt installation after unlinking every file, before adding any replacement. */
    for (size_t i = 0; package[i]; i++) {
        g_autofree char *path = g_strconcat(BIN, package[i], NULL);
        assert(!unlink(path));
    }
    pid_t app = play_stream(PLAY, NULL, NULL);
    active_path(SPARE, true);
    select_sink(a);
    active_path(SINK, true);
    puts("Changed compatible engine, 96,000 exact frames, live edits and B to A with all four files absent");

    replace("next", BIN, package);
    restricted(route);
    stop(app);
    wait_state("pending");
    app = play_stream(PLAY, NULL, NULL);
    active_path(SINK, true);
    select_sink(b);
    active_path(SPARE, true);
    select_sink(a);
    active_path(SINK, true);
    wait_state("ready");
    pinned_modules(pid);
    stop(app);
    wait_state("pending");
    destroy_id(b.id);
    deactivate(route);
    g_autoptr(GHashTable) remaining = runtime_files();
    assert(!g_hash_table_size(remaining));
    recall(route);
}

static void partial(void)
{
    replace("same", BIN, package);
    replace("next", BIN, plugins);
    g_autofree char *key = destination();
    g_autofree char *route = ctl("activate", "--explicit", key);
    pid_t pid = host_pid();
    reject("unavailable", route, "limiter", "on");
    reject("unavailable", route, "bass", "on");
    apply(route, "warmth", "on");
    expect("warmth", "1");
    apply(route, "trim", "0.5");
    replace("next", BIN, ARGS("tonewoodctl"));
    assert(host_pid() == pid);
    g_autoptr(Snapshot) s = snapshot();
    assert(!field(s, "engine_updated"));
    EQ(field(s, "restart_required"), "1");
    reject("restart", route, "bypass");
    deactivate(route);
    reject(NULL, "follow");
    WAIT(3, !has_node(EFFECT));
    puts("Mismatched modules unavailable; controller-first replacement blocked even with identical host inode");
}

static void foreign(void)
{
    g_autofree char *key = destination();
    const char *target = strchr(key, ':') + 1;
    g_autofree char *args = g_strdup_printf(
        "capture.props = { node.name = " EFFECT " media.class = Audio/Sink "
        "audio.position = [ FL FR ] priority.session = 1 state.restore-props = false "
        "filter.smart = true filter.smart.targetable = true filter.smart.target = { object.serial = \"%s\" } } "
        "playback.props = { node.name = " OUT " target.object = \"%s\" audio.position = [ FL FR ] "
        "node.passive = true node.dont-fallback = true node.linger = true node.dont-reconnect = false "
        "node.dont-move = true stream.dont-remix = true state.restore-props = false state.restore-target = false }",
        target, target);
    pid_t owner = START(BIN "reference", args);
    WAIT(3, is_routed());
    g_autoptr(Json) g = graph();
    g_autofree char *route = g_strdup_printf("%u:%" G_GINT64_FORMAT, cookie(g), serial(node(g, EFFECT)));
    g_autofree char *before = link_signature(g);
    reject(NULL, "activate", "--explicit", key);
    reject(NULL, "status");
    reject_snapshot();
    reject(NULL, route, "trim", "0.5");
    reject(NULL, route, "deactivate");
    assert(waitpid(owner, NULL, WNOHANG) == 0);
    g_autofree char *after = current_links();
    EQ(after, before);
    measure(48000, EFFECT, true, 1);
    stop(owner);
    WAIT(3, !has_node(EFFECT));
    check_clean();
}

int main(void)
{
    test_init();
    prepare();
    pid_t bus = private_bus();
    Session s = session(48000);
    identity();
    follow();
    partial();
    foreign();
    end_session(s);
    stop(bus);
    return 0;
}
