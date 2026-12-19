/* Headless follow stress: interrupted edits, live changes, suspension and teardown. */
#include "switch.h"
#include <fcntl.h>
#include <sys/wait.h>

static Device sinks[2];
static char targets[2][40];
static const char *const rooms[] = { "/tmp/left.wav", "/tmp/right.wav" };

/* Both halves of each shared graph must differ independently between outputs. */
enum { BASS, WARMTH, PEQ, GEQ, COMPRESSION, TRIM, MIX, CROSSFEED, WIDTH, LIMITER, STAGES };
static const char *const stages[STAGES] = {
    "bass", "warmth", "eq", "graphic", "compression", "trim", "ir-mix", "crossfeed", "stereo", "limiter"
};
typedef const char *Profile[STAGES];
static Profile profiles[2] = {
    { "5", "0", "-6@" BANDS, "-3@" GRAPHIC, "-24", "0.5", "100", "cmoy", "120:0:0:0:0:0:0", "-1.0" },
    { "7", "9", "-2@pk:1200:-3:1", NULL, "-30", "0.125", "65", "jmeier", "80:0:0:0:0:0:0", "-2.0" }
};

static const char *effect(int stage)
{
    return stage == MIX ? "ir" : stages[stage];
}

/* Include orphaned helpers, not just direct children of the test. */
static bool processes(pid_t host)
{
    g_autoptr(GDir) proc = g_dir_open("/proc", 0, NULL);
    assert(proc);
    bool found = false;
    const char *entry;
    while ((entry = g_dir_read_name(proc))) {
        gint64 pid;
        if (!g_ascii_string_to_signed(entry, 10, 1, G_MAXINT, &pid, NULL)) continue;
        g_autofree char *path = g_build_filename("/proc", entry, "comm", NULL);
        g_autofree char *name = NULL;
        g_autoptr(GError) error = NULL;
        if (!g_file_get_contents(path, &name, NULL, &error)) {
            if (g_error_matches(error, G_FILE_ERROR, G_FILE_ERROR_NOENT)) continue;
            g_error("%s", error->message);
        }
        g_strchomp(name);
        if (!strcmp(name, "tonewoodctl") || !strcmp(name, "interrupt")) return false;
        if (strcmp(name, "tonewood")) continue;
        if (pid != host) return false;
        found = true;
    }
    return found == (host != 0);
}

static int collect(GHashTable *files, const char *root)
{
    g_autoptr(GDir) dir = g_dir_open(root, 0, NULL);
    assert(dir);
    int checkpoints = 0;
    const char *name;
    while ((name = g_dir_read_name(dir))) {
        g_autofree char *path = g_build_filename(root, name, NULL);
        if (g_file_test(path, G_FILE_TEST_IS_DIR)) checkpoints += collect(files, path);
        else if (g_file_test(path, G_FILE_TEST_IS_REGULAR)) {
            checkpoints += !strcmp(name, "last.conf");
            g_hash_table_insert(files, g_strdup(path), read_bytes(path));
        }
    }
    return checkpoints;
}

static GHashTable *stored(void)
{
    GHashTable *files = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)g_bytes_unref);
    int count = collect(files, "/tmp/config");
    g_assert_cmpint(count + collect(files, "/tmp/share"), ==, 2);
    return files;
}

static void unchanged(GHashTable *baseline)
{
    g_autoptr(GHashTable) now = stored();
    g_assert_cmpuint(g_hash_table_size(now), ==, g_hash_table_size(baseline));
    GHashTableIter it;
    gpointer path, data;
    g_hash_table_iter_init(&it, baseline);
    while (g_hash_table_iter_next(&it, &path, &data)) {
        GBytes *current = g_hash_table_lookup(now, path);
        if (!current || !g_bytes_equal(current, data)) g_error("Changed file: %s", (char *)path);
    }
}

static void selection(const Snapshot *s, int d, const Profile p, bool bypass)
{
    EQ(field(s, "recovery"), "0");
    EQ(field(s, "bypass"), bypass ? "1" : "0");
    assert(!field(s, "route_error"));
    const char *ir = field(s, "impulse"), *name;
    assert(ir && *ir);
    g_autoptr(GDir) dir = g_dir_open(RUNTIME, 0, NULL);
    assert(dir);
    int count = 0;
    while ((name = g_dir_read_name(dir))) {
        assert(g_strv_contains(ARGS("owner", "selection", ir), name));
        ++count;
    }
    assert(count == 3);
    EQ(field(s, "impulse_name"), strrchr(rooms[d], '/') + 1);
    g_autofree char *path = g_build_filename(RUNTIME, ir, NULL);
    g_autoptr(GBytes) actual = read_bytes(path), expected = read_bytes(rooms[d]);
    assert(g_bytes_equal(actual, expected));
    for (int k = 0; k < STAGES; ++k)
        EQ(field(s, effect(k)), p || k == TRIM || k == MIX ? "1" : "0");
    EQ(field(s, "trim_scale"), p ? p[TRIM] : profiles[d][TRIM]);
    EQ(field(s, "ir_mix"), p ? p[MIX] : "100");
    if (!p) return;
    EQ(field(s, "graphic_preset"), "custom");
    g_autofree char *eq = g_strconcat(field(s, "preamp_db"), "@", field(s, "bands"), NULL);
    g_autofree char *graphic = g_strconcat(field(s, "graphic_preamp_db"), "@", field(s, "graphic_bands"), NULL);
    EQ(eq, p[PEQ]);
    EQ(graphic, p[GEQ]);
    EQ(field(s, "warmth_db"), p[WARMTH]);
    EQ(field(s, "bass_db"), p[BASS]);
    EQ(field(s, "compression_db"), p[COMPRESSION]);
    EQ(field(s, "crossfeed_profile"), p[CROSSFEED]);
    EQ(field(s, "stereo_settings"), p[WIDTH]);
    EQ(field(s, "limiter_db"), p[LIMITER]);
}

static char *checked(const char *state, int d, const Profile p)
{
    g_autoptr(Snapshot) s = observed(state, targets[d], NULL);
    selection(s, d, p, false);
    const char *binding = field(s, "binding");
    if (!strcmp(state, "ready")) matched(binding, p ? 255 : 5, "verify");
    return g_strdup(binding);
}

static void after_edit(const char *binding, int d, const Profile p, bool bypass)
{
    g_autoptr(Snapshot) s = snapshot();
    EQ(field(s, "follow"), "ready");
    EQ(field(s, "binding"), binding);
    selection(s, d, p, bypass);
}

static void same_path(int d, Path original)
{
    Path current = active_path(d ? SPARE : SINK, true);
    assert(current.play == original.play && current.target == original.target);
    assert(current.links[0] == original.links[0] && current.links[1] == original.links[1]);
}

static int reading(pid_t pid)
{
    Footprint f = footprint(pid);
    printf(" (%d, %d, %d, %d, %d)", f.private, f.pss, f.anon, f.shared, f.fds);
    return f.fds;
}

static int host_reading(pid_t host)
{
    int fds = reading(host);
    printf(" host dirty heap: %d\n", dirty_heap(host));
    return fds;
}

static bool unlinked(void)
{
    g_autoptr(Json) g = graph();
    return !links(g, OUT, NULL);
}

static void interrupt(const char *binding, int i, int d, bool full)
{
    const char *actions[] = { "ir", "eq", "trim" }, *values[] = { rooms[d], BANDS, "0.375" };
    int out = open("/dev/null", O_WRONLY), err = creat("interrupt.err", 0600);
    assert(out >= 0 && err >= 0);
    pid_t job = spawn_fds(-1, out, err, ARGS("env", "STOP_REFRESH=1", BIN "interrupt", binding,
                          full ? effect(i / 2) : actions[i % 3], full ? "off" : values[i % 3]));
    close(out);
    close(err);
    g_autofree char *status = g_strdup_printf("/proc/%d/status", job);
    WAIT(3, file_contains(status, "State:\tT"));
    assert(!access(RUNTIME "/selection.next", F_OK));
    reject("busy", binding, "bypass");
    select_sink(sinks[d]);
    WAIT(3, unlinked());
    if (i % 4 < 2) {
        select_sink(sinks[1 - d]);
        select_sink(sinks[d]);
    }
    assert(!kill(job, i % 2 ? SIGKILL : SIGCONT));
    int rc = finish(job, 5);
    if (i % 2) g_assert_cmpint(rc, ==, -SIGKILL);
    else {
        g_autofree char *error = read_text("interrupt.err");
        if (rc != 1 || !strstr(error, "live state not confirmed"))
            g_error("Superseded edit returned %d: %s", rc, error);
    }
}

/* Only trim + IR preserve the exact stereo frame codes. Pass the entire
 * capture to the strict decoder, including partially silent frames. */
static void strict_capture(void)
{
    int in = open("capture.raw", O_RDONLY), out = creat("decode.out", 0600);
    assert(in >= 0 && out >= 0);
    pid_t pid = spawn_fds(in, out, STDERR_FILENO, ARGS(BIN "decode", "A", "B", "strict"));
    close(in);
    close(out);
    int rc = finish(pid, 5);
    g_autofree char *report = read_text("decode.out");
    fputs(report, stdout);
    g_assert_cmpint(rc, ==, 0);
    assert(g_str_has_prefix(report, "switches=24 "));
}

static void full_capture(int switches)
{
    FILE *raw = fopen("capture.raw", "rb");
    assert(raw);
    float f[4];
    size_t n;
    int counts[2] = {0}, last = -1, runs = 0;
    while ((n = fread(f, 1, sizeof f, raw)) == sizeof f) {
        for (int j = 0; j < 4; ++j) assert(fabs(f[j]) < 1);
        bool a = fabs(f[0]) > 1e-6 || fabs(f[1]) > 1e-6;
        bool b = fabs(f[2]) > 1e-6 || fabs(f[3]) > 1e-6;
        assert(!(a && b));
        if (!a && !b) continue;
        ++counts[b];
        if (last != b) {
            assert(b == runs % 2);
            last = b;
            ++runs;
        }
    }
    assert(!n && !ferror(raw) && !fclose(raw));
    g_assert_cmpint(runs, ==, switches + 1);
    assert(MIN(counts[0], counts[1]) >= 4096);
    printf("Full-chain active frames A/B: %d %d with no simultaneous output\n", counts[0], counts[1]);
}

static void overlap(bool full)
{
    g_autoptr(GHashTable) baseline = stored();
    int switches = full ? 2 * STAGES : 24;
    assert(!finish(start_cmd(NULL, "numbered.raw", ARGS(BIN "decode")), 4));
    pid_t rec = monitor();
    pid_t app = play_stream(PLAY, NULL, "numbered.raw");
    g_autofree char *binding = checked("ready", 0, full ? profiles[0] : NULL);
    Path original = active_path(SINK, true);
    pid_t host = full ? host_pid() : 0;
    if (full) {
        printf("Host before full-chain interruptions: private/PSS/anon/shared KiB, FDs:");
        host_reading(host);
    }
    for (int i = 0; i < switches; ++i) {
        int d = 1 - i % 2;
        interrupt(binding, i, d, full);
        g_autofree char *previous = binding;
        binding = checked("ready", d, full ? profiles[d] : NULL);
        reject("stale", previous, "restore");
        same_path(d, original);
        unchanged(baseline);
    }
    assert(!waitpid(app, NULL, WNOHANG) && !waitpid(rec, NULL, WNOHANG));
    if (full) {
        printf("Host after full-chain interruptions:");
        host_reading(host);
    }
    stop(app);
    g_usleep(120000); /* The monitor keeps both sinks running while the capture drains. */
    stop(rec);
    snapshot_free(observed("pending", targets[0], NULL));
    if (full) full_capture(switches);
    else strict_capture();
    printf("%d overlapping changes: %d killed and %d superseded edits; checkpoints unchanged\n",
           switches, switches / 2, switches / 2);
}

static bool suspended(void)
{
    g_autoptr(Json) g = graph();
    const char *names[] = { SINK, SPARE, EFFECT };
    for (size_t i = 0; i < G_N_ELEMENTS(names); ++i)
        if (g_strcmp0(text(node(g, names[i]), "/info/state"), "suspended")) return false;
    const char *out = text(node(g, OUT), "/info/state");
    return out && strcmp(out, "running");
}

static void suspended_cpu(pid_t host)
{
    g_usleep(250000);
    Schedule before = schedule(host);
    gint64 start = g_get_monotonic_time();
    g_usleep(6 * G_USEC_PER_SEC);
    Schedule after = schedule(host);
    double elapsed = (g_get_monotonic_time() - start) / 1e6;
    assert(after.ns >= before.ns && after.slices >= before.slices);
    printf("  Suspended: %.3f ms CPU, %" G_GINT64_FORMAT " scheduled slices in %.3f s\n",
           (after.ns - before.ns) / 1e6, after.slices - before.slices, elapsed);
}

static void churn(Session services, bool extended)
{
    int pairs = extended ? 200 : 50, suspensions = extended ? 12 : 3;
    Profile current[2];
    memcpy(current, profiles, sizeof current);
    for (int d = 1; d >= 0; --d) {
        select_sink(sinks[d]);
        g_autofree char *binding = checked("pending", d, NULL);
        for (int k = 0; k < STAGES; ++k) apply(binding, stages[k], current[d][k]);
    }
    overlap(true);
    g_autoptr(GHashTable) baseline = stored();
    pid_t host = host_pid();
    const char *frames = extended ? "5760000" : "2880000";
    assert(!finish(start_cmd(NULL, "long.raw", ARGS(BIN "continuity", "generate", frames)), 4));
    pid_t app = play_stream(PLAY, NULL, "long.raw");
    g_autofree char *binding = checked("ready", 0, current[0]);
    Path original = active_path(SINK, true);
    puts("Private/PSS/anonymous PSS/shared memory PSS (KiB), FDs: server, policy, host");
    int active_fds = 0, suspended_fds = 0;
    for (int i = 1; i <= pairs; ++i) {
        int k = (i - 1) / 2 % STAGES;
        for (int d = 1; d >= 0; --d) {
            select_sink(sinks[d]);
            g_free(binding);
            binding = checked("ready", d, current[d]);
            same_path(d, original);
            const char *value = profiles[i % 2 ? 1 - d : d][k];
            assert(strcmp(current[d][k], value));
            matched(binding, 255, stages[k], value);
            current[d][k] = value;
            after_edit(binding, d, current[d], false);
        }
        matched(binding, 0, "bypass");
        after_edit(binding, 0, current[0], true);
        matched(binding, 255, "restore");
        after_edit(binding, 0, current[0], false);
        if (!(i % 2)) unchanged(baseline);
        if (i == 1 || i == 10 || !(i % 25)) {
            g_usleep(150000);
            assert(processes(host));
            printf("  %d switches:", 2 * i);
            reading(services.server);
            reading(services.policy);
            int fds = host_reading(host);
            if (i == 1) active_fds = fds;
            g_assert_cmpint(fds, ==, active_fds);
        }
    }
    same_path(0, original);
    driver(48000, 512);
    sample_load("Ten effects, playing", services, host, 3);
    assert(!waitpid(app, NULL, WNOHANG));
    same_path(0, original);
    for (int i = 1; i <= suspensions; ++i) {
        stop(app);
        g_autofree char *pending = checked("pending", 0, current[0]);
        EQ(pending, binding);
        g_usleep(5 * G_USEC_PER_SEC); /* No graph observers during the policy delay. */
        WAIT(4, suspended());
        detached();
        assert(processes(host));
        if (i == 1 || i == (suspensions + 1) / 2 || i == suspensions) suspended_cpu(host);
        printf("  Suspension %d: host", i);
        int fds = host_reading(host);
        if (i == 1) suspended_fds = fds;
        g_assert_cmpint(fds, ==, suspended_fds);
        app = play_stream(PLAY, NULL, NULL);
        g_autofree char *ready = checked("ready", 0, current[0]);
        EQ(ready, binding);
        active_path(SINK, true);
    }
    stop(app);
    snapshot_free(observed("pending", targets[0], NULL));
    printf("%d full-chain switches, %d live edits, %d bypass/restore pairs, %d suspensions\n",
           2 * pairs, 2 * pairs, pairs, suspensions);
}

static void lifecycle(Session services, const char *initial)
{
    g_autoptr(GHashTable) baseline = stored();
    g_autofree char *previous = g_strdup(initial);
    pid_t app = 0;
    int64_t player = 0;
    for (int i = 1; i <= 50; ++i) {
        if (i == 26) {
            app = play_stream(PLAY, NULL, NULL);
            player = active_path(SINK, false).play;
        }
        char *route = ctl("follow");
        g_free(checked(app ? "ready" : "pending", 0, profiles[0]));
        reject("stale", previous, "deactivate");
        if (app) g_assert_cmpint(active_path(SINK, true).play, ==, player);
        apply(route, "deactivate");
        g_free(previous);
        previous = route;
        WAIT(3, processes(0));
        if (app) g_assert_cmpint(active_path(SINK, false).play, ==, player);
        g_autoptr(Json) g = graph();
        assert(!node(g, EFFECT) && !node(g, OUT));
        g_assert_cmpint(links(g, NULL, NULL), ==, app ? 2 : 0);
        g_autofree char *filters = RUN("pw-metadata", "-n", "filters");
        assert(!strstr(filters, "filter.smart.target"));
        g_autoptr(GDir) dir = g_dir_open(RUNTIME, 0, NULL);
        assert(dir && !g_dir_read_name(dir));
        unchanged(baseline);
        if (i == 1 || i == 25 || i == 26 || i == 50) {
            g_usleep(150000);
            printf("  After shutdown %d:", i);
            reading(services.server);
            reading(services.policy);
            putchar('\n');
        }
    }
    stop(app);
    puts("25 idle and 25 playing activation/deactivation pairs; no leftover hosts, controllers, links or runtime files");
}

static void diagnostics(void)
{
    g_autofree char *log = read_text("session.log");
    g_autoptr(GHashTable) seen = g_hash_table_new(g_str_hash, g_str_equal);
    const char *known = "wp_properties_get: assertion 'self != NULL' failed";
    char *rest = log, *line;
    int count = 0;
    while ((line = strsep(&rest, "\n"))) {
        if (strstr(line, known)) ++count;
        else if (*line && !strstr(line, "mod.rt") && g_hash_table_add(seen, line))
            printf("Diagnostic: %s\n", line);
    }
    printf("WirePlumber teardown assertions: %d\n", count);
}

int main(int argc, char **argv)
{
    if (argc != 1 && (argc != 2 || strcmp(argv[1], "--long"))) {
        fputs("Usage: sh tests/run-isolated lifecycle [--long]\n", stderr);
        return 2;
    }
    test_init();
    g_autoptr(GString) other = g_string_new("-4@" GRAPHIC);
    assert(g_string_replace(other, ":1.5:", ":-1.5:", 1) == 1);
    profiles[1][GEQ] = other->str;
    pid_t bus = private_bus();
    Session services;
    services.server = start_server(48000);
    services.policy = start_policy();
    pair(&sinks[0], &sinks[1]);
    g_autoptr(Json) g = graph();
    for (int d = 0; d < 2; ++d)
        snprintf(targets[d], sizeof targets[d], "%u:%" G_GINT64_FORMAT, cookie(g), sinks[d].serial);
    assert(!setenv("XDG_CONFIG_HOME", "/tmp/config", 1));
    assert(!setenv("XDG_DATA_HOME", "/tmp/share", 1));
    g_autofree char *route = ctl("follow");
    for (int d = 0; d < 2; ++d) {
        if (d) select_sink(sinks[d]);
        g_autoptr(Snapshot) s = observed("pending", targets[d], NULL);
        const char *binding = field(s, "binding");
        Tap taps[4800] = {{ d ? 8192 : 16384, d ? 16384 : 8192 }};
        write_wav(rooms[d], 48000, taps, G_N_ELEMENTS(taps));
        apply(binding, "trim", profiles[d][TRIM]);
        apply(binding, "ir", rooms[d]);
    }
    select_sink(sinks[0]);
    g_free(checked("pending", 0, NULL));
    overlap(false);
    churn(services, argc == 2);
    apply(route, "deactivate");
    lifecycle(services, route);
    stop(services.policy);
    stop(services.server);
    stop(bus);
    diagnostics();
}
