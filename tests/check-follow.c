/* System Output regressions. Run only via sh tests/run-isolated follow. */
#include "switch.h"
#include "../src/route.h"
#include <fcntl.h>
#include <sndfile.h>
#include <sys/stat.h>
#include <sys/wait.h>

#define IR_A "/tmp/ir-AAAAAA"
#define IR_B "/tmp/ir-BBBBBB"
#define SELECTION RUNTIME "/selection"
#define CANDIDATE RUNTIME "/selection.next"
#define STEREO "150:-25:1:0:1000:0:1"
#define check(s, ...) check_fields(s, ARGS(__VA_ARGS__))

typedef struct {
    Device a, b;
    char server[12], first[40], second[40];
} Outputs;

static void follow_records(void)
{
    uint64_t generation = UINT64_MAX, target = UINT64_MAX;
    EQ(parse_follow_state("0:0:waiting", &generation, &target), "waiting");
    assert(!generation && !target);
    EQ(parse_follow_state("18446744073709551615:7:pending", &generation, &target), "pending");
    assert(generation == UINT64_MAX && target == 7);
    EQ(parse_follow_state("3:18446744073709551615:ready", &generation, &target), "ready");
    assert(generation == 3 && target == UINT64_MAX);

    const char *invalid[] = {
        "18446744073709551616:7:ready", "3:18446744073709551620:ready",
        "-1:7:ready", "3:+1:ready", " 1:7:ready", "3: 1:ready", ":7:ready", "3::ready",
        "3:7", "3:7:", "3:7:ready!", "3:7:abcdefghijklmnop"
    };
    for (unsigned i = 0; i < G_N_ELEMENTS(invalid); i++) {
        if (parse_follow_state(invalid[i], &generation, &target))
            g_error("Accepted malformed Follow record: %s", invalid[i]);
        assert(generation == 3 && target == UINT64_MAX);
    }
}

static Outputs outputs(void)
{
    Outputs p;
    pair(&p.a, &p.b);
    g_autoptr(Json) g = graph();
    snprintf(p.server, sizeof p.server, "%u", cookie(g));
    snprintf(p.first, sizeof p.first, "%s:%" G_GINT64_FORMAT, p.server, p.a.serial);
    snprintf(p.second, sizeof p.second, "%s:%" G_GINT64_FORMAT, p.server, p.b.serial);
    return p;
}

static char *token(const Outputs *p, Device d)
{
    return g_strdup_printf("%s:%" G_GINT64_FORMAT, p->server, d.serial);
}

static void check_fields(const Snapshot *s, const char *const pairs[])
{
    for (int i = 0; pairs[i]; i += 2) {
        const char *actual = field(s, pairs[i]);
        if (g_strcmp0(actual, pairs[i+1]))
            g_error("%s: expected '%s', got '%s'", pairs[i], pairs[i+1], actual ? actual : "(missing)");
    }
}

static const char *binding(const Snapshot *s)
{
    return field(s, "binding");
}

static void await(const char *state, const char *target)
{
    snapshot_free(observed(state, target, NULL));
}

static bool no_links(void)
{
    g_autoptr(Json) g = graph();
    return !links(g, NULL, NULL);
}

static void same_path(const char *name, Path original, bool incoming)
{
    Path now = active_path(name, true);
    assert(now.play == original.play && now.target == original.target);
    if (incoming) assert(now.links[0] == original.links[0] && now.links[1] == original.links[1]);
}

static bool suspended(void)
{
    g_autoptr(Json) g = graph();
    return !g_strcmp0(text(node(g, SINK), "/info/state"), "suspended") &&
           !g_strcmp0(text(node(g, EFFECT), "/info/state"), "suspended");
}

static bool paused(void)
{
    g_autoptr(Json) g = graph();
    return node(g, EFFECT) && !running(g, EFFECT);
}

static off_t file_size(const char *path)
{
    struct stat st;
    assert(!stat(path, &st));
    return st.st_size;
}

static void diagnostics(const char *label, off_t offset)
{
    FILE *log = fopen("session.log", "r");
    assert(log && !fseeko(log, offset, SEEK_SET));
    g_autofree char *line = NULL, *first = NULL;
    size_t size = 0;
    int count = 0;
    while (getline(&line, &size, log) >= 0) {
        if (!strstr(line, "assertion")) continue;
        if (!count++) first = g_strdup(line);
    }
    assert(!ferror(log) && !fclose(log));
    if (label && count) printf("%s diagnostics: %d %s", label, count, first);
    if (!label) printf("  Deactivation: policy assertions %d\n", count);
}

static void numbered(void)
{
    assert(!finish(start_cmd(NULL, "numbered.raw", ARGS(BIN "decode")), 4));
}

static void matrix_ir(const char *key)
{
    /* PCM32 diagonal (.0625, .375) at 80% wet gives the decoder's B (.25, .5). */
    enum { FRAMES = 16384 };
    g_autofree int *taps = g_new0(int, 4 * FRAMES);
    taps[0] = 1 << 27;
    taps[3] = 3 << 28;
    const char *path = "/tmp/second.irs";
    SF_INFO info = { .samplerate = 48000, .channels = 4, .format = SF_FORMAT_WAV | SF_FORMAT_PCM_32 };
    SNDFILE *file = sf_open(path, SFM_WRITE, &info);
    assert(file && sf_writef_int(file, taps, FRAMES) == FRAMES && !sf_close(file));
    apply(key, "ir", path);
    apply(key, "ir-mix", "80");
    assert(!unlink(path));
}

static void switching(const Outputs *p, const char *route, bool matrix)
{
    numbered();
    pid_t rec = monitor(), app = play_stream(PLAY, NULL, "numbered.raw");
    g_autoptr(Snapshot) active = observed("ready", p->first, NULL);
    Path original = active_path(SINK, true);
    matched(binding(active), 5, "verify");
    driver(48000, 512);
    g_usleep(250000);
    for (int i = 0; i < 12; i++) {
        bool a = i % 2, four = matrix && !a;
        select_sink(a ? p->a : p->b);
        g_autoptr(Snapshot) s = observed("ready", a ? p->first : p->second, NULL);
        check(s, "route", route, "impulse_channels", four ? "4" : "2", "ir_mix", four ? "80" : "100",
              "stereo", "0", "stereo_set", a ? "1" : "0", "crossfeed", "0",
              "crossfeed_profile", a ? "jmeier" : "default");
        same_path(a ? SINK : SPARE, original, true);
        g_usleep(160000 + i % 3 * 3000);
    }
    driver(48000, 512);
    assert(!waitpid(app, NULL, WNOHANG) && !waitpid(rec, NULL, WNOHANG));
    stop(app);
    g_usleep(120000);
    stop(rec);
    /* Keep the first bad frame and assertion visible even if decode aborts. */
    int fd = open("capture.raw", O_RDONLY);
    assert(fd >= 0);
    pid_t decoder = spawn_fds(fd, STDOUT_FILENO, STDERR_FILENO, ARGS(BIN "decode", "A", "B", "strict"));
    close(fd);
    g_assert_cmpint(finish(decoder, 4), ==, 0);
}

static void automatic(bool matrix)
{
    Outputs p = outputs();
    g_autofree char *route = ctl("follow");
    g_autoptr(Snapshot) initial = observed("pending", p.first, NULL);
    EQ(field(initial, "route"), route);
    assert(no_links());
    reject(NULL, route, "trim", "0.25");
    const char *old = binding(initial);
    apply(old, "trim", "0.5");
    apply(old, "ir", IR_A);
    apply(old, "stereo", STEREO);
    apply(old, "crossfeed", "jmeier");
    select_sink(p.b);
    g_autoptr(Snapshot) fresh = observed("pending", p.second, NULL);
    check(fresh, "impulse", "", "trim_scale", "0", "stereo_set", "0", "stereo", "0",
          "crossfeed", "0", "crossfeed_profile", "default");
    apply(binding(fresh), "trim", "0.125");
    if (matrix) matrix_ir(binding(fresh));
    else apply(binding(fresh), "ir", IR_B);
    select_sink(p.a);
    g_autoptr(Snapshot) back = observed("pending", p.first, NULL);
    g_assert_cmpstr(binding(back), !=, old);
    check(back, "trim_scale", "0.5", "stereo", "1", "stereo_settings", STEREO,
          "ir_mix", "100", "crossfeed", "1", "crossfeed_profile", "jmeier");
    reject(NULL, old, "stereo", "off");
    reject(NULL, old, "ir-mix", "10");
    reject(NULL, old, "crossfeed", "cmoy");
    apply(binding(back), "stereo", "off");
    apply(binding(back), "crossfeed", "off");
    reject(NULL, old, "eq", BANDS);
    switching(&p, route, matrix);

    g_autoptr(Snapshot) idle = observed("pending", p.first, NULL);
    assert(no_links());
    EQ(field(idle, "route"), route);
    const char *key = binding(idle);
    apply(key, "trim", "0.375");
    apply(key, "stereo", "on");
    apply(key, "crossfeed", "on");
    apply(key, "limiter", "-2.5");
    apply(key, "bass", "7");
    WAIT(9, suspended());
    pid_t app = play_stream(PLAY, NULL, NULL);
    g_autoptr(Snapshot) resumed = observed("ready", p.first, NULL);
    EQ(field(resumed, "trim_scale"), "0.375");
    matched(key, 125, "verify");
    select_sink(p.b);
    g_autoptr(Snapshot) other = observed("ready", p.second, NULL);
    check(other, "stereo", "0", "crossfeed", "0", "limiter", "0", "limiter_set", "0",
          "bass", "0", "bass_set", "0", "bass_db", "5");
    select_sink(p.a);
    g_autoptr(Snapshot) restored = observed("ready", p.first, NULL);
    check(restored, "stereo_settings", STEREO, "crossfeed", "1", "crossfeed_profile", "jmeier",
          "limiter", "1", "limiter_db", "-2.5", "bass", "1", "bass_db", "7");
    matched(binding(restored), 125, "verify");
    stop(app);
    g_autoptr(Snapshot) stopped = observed("pending", p.first, NULL);
    g_autofree char *ir = g_build_filename(RUNTIME, field(stopped, "impulse"), NULL);
    assert(!unlink(ir));
    app = play_stream(PLAY, NULL, NULL);
    await("failed", p.first);
    detached();
    stop(app);
    apply(route, "deactivate");
    destroy_id(p.b.id);
    destroy_id(p.a.id);
    puts("Independent bindings, stale edits, idle re-verification and lost runtime IR passed");
}

static void overlap(const char *name)
{
    /* Match WirePlumber's JSON exactly: the rescan need not emit another update. */
    g_autofree char *value = g_strdup_printf("{\"name\":\"%s\"}", name);
    DO(BIN "probe", "overlap", value);
    assert(is_default(name));
}

static void notifications(void)
{
    Outputs p = outputs();
    pid_t host = START(engine, "--follow", p.server);
    g_autoptr(Snapshot) a = observed("pending", p.first, NULL);
    apply(binding(a), "trim", "0.5");
    select_sink(p.b);
    g_autoptr(Snapshot) b = observed("pending", p.second, NULL);
    apply(binding(b), "trim", "0.25");
    pid_t app = play_stream(PLAY, NULL, NULL);
    g_autoptr(Snapshot) initial = observed("ready", p.second, NULL);
    Path original = active_path(SPARE, true);
    overlap(SINK);
    select_sink(p.a);
    g_autoptr(Snapshot) current = observed("ready", p.first, NULL);
    check(current, "route", field(initial, "route"), "trim_scale", "0.5");
    same_path(SINK, original, true);
    matched(binding(current), 4, "verify");
    reject(NULL, binding(initial), "bypass");

    g_autoptr(Json) before = graph();
    g_autofree char *original_links = link_signature(before);
    DO("pw-metadata", "-n", "default", "0", "default.configured.audio.sink",
       "{\"name\": \"test.absent\"}", "Spa:String:JSON");
    g_usleep(300000);
    g_autoptr(Snapshot) unchanged = observed("ready", p.first, NULL);
    EQ(binding(unchanged), binding(current));
    g_autoptr(Json) after = graph();
    g_autofree char *now = link_signature(after);
    EQ(now, original_links);
    stop(app);
    await("pending", p.first);
    overlap(SPARE);
    select_sink(p.b);
    g_autoptr(Snapshot) restored = observed("pending", p.second, NULL);
    EQ(field(restored, "trim_scale"), "0.25");
    g_assert_cmpstr(binding(restored), !=, binding(initial));
    detached();
    app = play_stream(PLAY, NULL, NULL);
    g_autoptr(Snapshot) ready = observed("ready", p.second, NULL);
    EQ(binding(ready), binding(restored));
    active_path(SPARE, true);
    matched(binding(restored), 4, "verify");
    apply(field(initial, "route"), "deactivate");
    assert(!finish(host, 3));
    stop(app);
    puts("Missed active and idle notifications recovered; unavailable preference preserved links");
}

static void unchanged(const char *path, const char *saved)
{
    g_autofree char *current = NULL;
    gsize length;
    assert(g_file_get_contents(path, &current, &length, NULL));
    g_assert_cmpmem(current, length, saved, strlen(saved));
}

static void replace_selection(const char *prefix, const char *replacement)
{
    g_autofree char *data = read_text(SELECTION);
    g_auto(GStrv) lines = g_strsplit(data, "\n", -1);
    int count = 0;
    for (int i = 0; lines[i]; i++) {
        if (!g_str_has_prefix(lines[i], prefix)) continue;
        g_free(lines[i]);
        lines[i] = g_strdup(replacement);
        count++;
    }
    assert(count == 1);
    g_autofree char *modified = g_strjoinv("\n", lines);
    write_text(SELECTION, modified);
}

static Device wireless(int suffix, const char *profile)
{
    g_autofree char *name = g_strdup_printf("bluez_output.demo.%d", suffix);
    g_autofree char *props = g_strconcat("device.api = bluez5 api.bluez5.address = \"02:00:00:00:00:AB\" "
                                       "api.bluez5.profile = ", profile, NULL);
    return add_sink(name, 1, props);
}

static void end_route(char *route)
{
    off_t offset = file_size("session.log");
    apply(route, "deactivate");
    g_free(route);
    diagnostics(NULL, offset);
}

#define CONFIG "/tmp/storage/config/tonewood"
#define DATA "/tmp/storage/data/tonewood"
#define CHECKPOINTS CONFIG "/outputs/*/last.conf"

static void checkpoints(void)
{
    Outputs p = outputs();
    char *route = ctl("activate", "--device", p.first);
    apply(route, "trim", "0.5");
    apply(route, "ir", IR_A);
    end_route(route);
    g_autofree char *checkpoint = one_file(CHECKPOINTS), *saved = read_text(checkpoint);
    g_autofree char *ir = one_file(DATA "/outputs/*/ir-*");
    /* A valid global checkpoint must be neither adopted nor overwritten. */
    write_text(CONFIG "/last.conf", saved);
    assert(!chmod(CONFIG "/last.conf", 0600) && !mkdir(DATA "/last", 0700));
    g_autofree char *base = g_path_get_basename(ir), *legacy = g_build_filename(DATA "/last", base, NULL);
    g_autofree char *original = NULL;
    gsize length;
    assert(g_file_get_contents(ir, &original, &length, NULL));
    assert(g_file_set_contents(legacy, original, length, NULL));
    assert(!chmod(legacy, 0400));
    select_sink(p.b);
    route = ctl("resume", "--device", p.second);
    g_autoptr(Snapshot) fresh = snapshot();
    check(fresh, "trim_scale", "0", "bands", "", "impulse", "", "current_preset", "", "last_settings", "0");
    reject(NULL, route, "recall");
    apply(route, "trim", "0.25");
    g_free(route);
    destroy_id(p.b.id);
    WAIT(3, !has_node(EFFECT));
    Device b = add_sink(SPARE, 500, NULL);
    assert(b.serial != p.b.serial);
    reject(NULL, "resume", "--device", p.second);
    g_autofree char *second = token(&p, b);
    route = ctl("resume", "--explicit", second);
    expect("trim_scale", "0.25");
    end_route(route);
    select_sink(p.a);
    route = ctl("resume", "--device", p.first);
    g_autoptr(Snapshot) restored = snapshot();
    check(restored, "trim_scale", "0.5", "ir", "1");
    g_free(impulse(48000, &(Impulse){ .l = {.25}, .r = {.125} }));
    end_route(route);
    unchanged(checkpoint, saved);
    for (int fault = 0; fault < 3; ++fault) {
        if (!fault) write_text(checkpoint, "invalid\n");
        else if (fault == 1) assert(!chmod(checkpoint, 0644));
        else assert(!rename(ir, "missing"));
        g_autofree char *out = control(ARGS(controller, "resume", "--device", p.first), 1,
                                       "cannot restore last settings");
        EQ(out, "");
        assert(!has_node(EFFECT) && !chmod(checkpoint, 0600));
        write_text(checkpoint, saved);
    }
    route = ctl("resume", "--explicit", second);
    expect("trim_scale", "0.25");
    assert(!rename("missing", ir));
    /* Simulate a connector change with a valid but stale runtime output key. */
    g_autofree char *dir = g_path_get_dirname(checkpoint), *key = g_path_get_basename(dir);
    g_autofree char *line = g_strdup_printf("output = \"%s\"", key);
    replace_selection("output = ", line);
    expect("check", "unavailable");
    reject(NULL, route, "trim", "0.125");
    reject(NULL, route, "save", "Stale");
    end_route(route);
    g_autofree char *presets = ctl("presets");
    EQ(presets, "");
    unchanged(CONFIG "/last.conf", saved);
    const char *copies[] = {legacy, ir};
    for (size_t i = 0; i < G_N_ELEMENTS(copies); i++) {
        g_autofree char *data = NULL;
        gsize size;
        assert(g_file_get_contents(copies[i], &data, &size, NULL));
        g_assert_cmpmem(data, size, original, length);
    }

    Device unknown = add_sink("test.unknown", 1, "node.virtual = false");
    g_autofree char *id = token(&p, unknown);
    reject("cannot uniquely identify", "resume", "--explicit", id);
    route = control(ARGS(controller, "activate", "--explicit", id), 0, "will not be remembered");
    reject(NULL, route, "recall");
    apply(route, "trim", "0.125");
    expect("last_settings", "0");
    end_route(route);
    destroy_id(unknown.id);
    assert(file_count(CHECKPOINTS) == 2);
    for (int i = 1; i <= 3; i++) {
        Device bt = wireless(i, i == 2 ? "headset-head-unit" : "a2dp-sink");
        g_autofree char *target = token(&p, bt);
        route = ctl("resume", "--explicit", target);
        expect("trim_scale", i == 3 ? "0.375" : "0");
        g_autofree char *raw = ctl("snapshot");
        assert(!strstr(raw, "bluez~"));
        if (i == 1) apply(route, "trim", "0.375");
        end_route(route);
        destroy_id(bt.id);
    }
    /* Same address and profile as the saved cardless sink, but the advertised
     * card is missing. A fresh controller and Follow must both withhold recall. */
    Device orphan = add_sink("bluez_output.demo.4", 1, "device.api = bluez5 api.bluez5.address = \"02:00:00:00:00:AB\" "
                             "api.bluez5.profile = a2dp-sink device.id = 99999 card.profile.device = 5");
    g_autofree char *target = token(&p, orphan);
    select_sink(orphan);
    WAIT(3, is_default("bluez_output.demo.4"));
    expect("last_settings", "0");
    reject("cannot uniquely identify", "resume", "--explicit", target);
    route = ctl("follow");
    g_autoptr(Snapshot) held = observed("unsupported", target, NULL);
    check(held, "check", "unavailable", "recovery", "1");
    detached();
    end_route(route);
    destroy_id(orphan.id);
    unchanged(checkpoint, saved);
    destroy_id(b.id);
    destroy_id(p.a.id);
    puts("Independent checkpoints, sink replacement, damaged data and BlueZ profile separation passed");
}

static void gain_recovery(void)
{
    Outputs p = outputs();
    g_autofree char *route = ctl("follow");
    g_autoptr(Snapshot) pending = observed("pending", p.first, NULL);
    const char *key = binding(pending);
    apply(key, "trim", "0.5");
    apply(key, "ir", IR_A);
    g_autofree char *checkpoint = one_file("/tmp/gain/config/tonewood/outputs/*/last.conf");
    g_autofree char *selection = read_text(SELECTION), *saved = read_text(checkpoint);
    pid_t app = play_stream(PLAY, NULL, NULL);
    g_autoptr(Snapshot) initial = observed("ready", p.first, NULL);
    pid_t client = START("env", "STOP_AFTER_RAMP=1", BIN "interrupt", key, "trim", "off");
    g_autofree char *status = g_strdup_printf("/proc/%d/status", client);
    WAIT(3, file_contains(status, "State:\tT"));
    g_autoptr(Json) g = graph();
    assert(param(node(g, EFFECT), "fade:Mult"));
    stop(app);
    WAIT(3, paused());
    assert(!kill(client, SIGCONT) && finish(client, 4) == 1);
    g_autoptr(Snapshot) stopped = observed("pending", p.first, NULL);
    EQ(field(stopped, "recovery"), "1");
    assert(!access(CANDIDATE, F_OK));
    detached();
    reject("incomplete update", key, "trim", "0.75");
    app = play_stream(PLAY, NULL, NULL);
    g_autoptr(Snapshot) resumed = observed("ready", p.first, NULL);
    check(resumed, "binding", key, "recovery", "0", "trim_scale", "0.5", "impulse", field(initial, "impulse"));
    assert(access(CANDIDATE, F_OK) && errno == ENOENT);
    matched(key, 5, "verify");
    active_path(SINK, true);

    interrupt_edit(key, "trim", "0.25");
    g_autoptr(Snapshot) killed = observed("ready", p.first, NULL);
    EQ(field(killed, "recovery"), "1");
    stop(app);
    await("pending", p.first);
    g_free(impulse(48000, &(Impulse){ .l = {.25}, .r = {.125} }));
    g_autoptr(Snapshot) recovered = observed("pending", p.first, NULL);
    EQ(field(recovered, "recovery"), "0");
    assert(access(CANDIDATE, F_OK) && errno == ENOENT);
    unchanged(SELECTION, selection);
    unchanged(checkpoint, saved);
    apply(key, "trim", "off");
    app = play_stream(PLAY, NULL, NULL);
    await("ready", p.first);
    interrupt_edit(key, "trim", "on");
    stop(app);
    await("pending", p.first);
    g_free(impulse(48000, &(Impulse){ .l = {.5}, .r = {.25} }));
    g_autoptr(Snapshot) idle = observed("pending", p.first, NULL);
    check(idle, "trim", "0", "recovery", "0", "trim_scale", "0.5");

    /* Restoring gain alone must not conceal loss of the live convolver. */
    app = play_stream(PLAY, NULL, NULL);
    await("ready", p.first);
    interrupt_edit(key, "trim", "on");
    change_graph(3, NULL);
    stop(app);
    await("pending", p.first);
    app = play_stream(PLAY, NULL, NULL);
    g_autoptr(Snapshot) failed = observed("failed", p.first, NULL);
    EQ(field(failed, "recovery"), "1");
    assert(!access(CANDIDATE, F_OK));
    detached();
    select_sink(p.b);
    g_autoptr(Snapshot) other = observed("ready", p.second, key);
    check(other, "trim_scale", "0", "impulse", "");
    assert(access(CANDIDATE, F_OK) && errno == ENOENT);
    reject(NULL, key, "restore");
    active_path(SPARE, true);
    apply(route, "deactivate");
    stop(app);
    destroy_id(p.b.id);
    destroy_id(p.a.id);
    puts("Interrupted gain changes, first playback, missing convolver and stale gain binding passed");
}

static volatile sig_atomic_t quitting;

static void quit_player(int sig)
{
    (void)sig;
    quitting = 1;
}

static pid_t responder(void)
{
    /* WirePlumber matches the parent PID. Only this player, never the engine
     * or the explicitly routed streams, may be a child of the MPRIS owner. */
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid) return pid;
    assert(signal(SIGTERM, quit_player) != SIG_ERR);
    int fd = open("calls", O_CREAT | O_TRUNC | O_WRONLY, 0600);
    assert(fd >= 0);
    mpris_player();
    pid_t stream = play_stream(PLAY, NULL, NULL);
    int reported = 0;
    while (!quitting) {
        assert(!waitpid(stream, NULL, WNOHANG));
        int count = pause_count();
        while (reported < count) {
            assert(write(fd, "P", 1) == 1); /* one byte per acknowledged Pause */
            reported++;
        }
        g_usleep(5000);
    }
    stop(stream);
    close(fd);
    exit(0);
}

static bool explicit_ready(void)
{
    g_autoptr(Json) g = graph();
    return stereo(g, "test.explicit", SPARE) && stereo(g, "test.manual", SPARE);
}

static void explicit_streams(const Outputs *p)
{
    pid_t other = play_stream("test.explicit", SPARE, NULL);
    pid_t pinned = play_stream("test.manual", NULL, NULL);
    WAIT(3, has_node("test.manual"));
    g_autoptr(Json) initial = graph();
    g_autofree char *id = g_strdup_printf("%d", id_of(node(initial, "test.manual")));
    g_autofree char *target = g_strdup_printf("%" G_GINT64_FORMAT, p->b.serial);
    DO("pw-metadata", "-n", "default", id, "target.object", target, "Spa:Id");
    WAIT(3, explicit_ready());
    printf("Filtered A/B/A: target property:");
    for (int i = 0; i < 3; i++) {
        select_sink(i == 1 ? p->b : p->a);
        WAIT(3, is_default(i == 1 ? SPARE : SINK));
        g_usleep(120000);
        g_autoptr(Json) g = graph();
        assert(stereo(g, "test.manual", SPARE));
        /* An initial target property, unlike a metadata move, need not stay pinned. */
        const char *peer = NULL;
        EACH_OBJECT(g, obj) {
            if (!kind(obj, "Node")) continue;
            const char *name = text(obj, "/info/props/node.name");
            if (stereo(g, "test.explicit", name)) peer = name;
        }
        assert(peer);
        printf(" %s", peer);
    }
    puts("; metadata: B/B/B");
    stop(pinned);
    stop(other);
}

static void held(const char *state, const char *route)
{
    g_autoptr(Snapshot) s = observed(state, NULL, NULL);
    check(s, "check", "unavailable", "recovery", "1", "route", route);
    assert(!field(s, "trim_scale"));
    g_autoptr(Json) g = graph();
    assert(!links(g, OUT, NULL) && stereo(g, PLAY, EFFECT));
    g_autofree char *streams = RUN(controller, "streams");
    assert(g_regex_match_simple("^unknown\t\t[^\t\r\n]+\n\\z", streams, 0, 0));
    reject(NULL, binding(s), "trim", "0.5");
}

static void incompatible(const Outputs *p, const char *route, Path original)
{
    const char *layouts[] = { "MONO", "FL FR FC LFE RL RR" };
    g_autofree char *ab = g_strdup_printf("%s\t" SINK "\n%s\t" SPARE, p->first, p->second);
    g_autofree char *ba = g_strdup_printf("%s\t" SPARE "\n%s\t" SINK, p->second, p->first);
    for (size_t i = 0; i < G_N_ELEMENTS(layouts); i++) {
        g_autofree char *args = g_strdup_printf(
            "{ factory.name = support.null-audio-sink media.class = Audio/Sink node.virtual = true "
            "node.name = test.other priority.session = 20 audio.position = [ %s ] "
            "object.linger = true state.restore-props = false }", layouts[i]);
        DO("pw-cli", "create-node", "adapter", args);
        WAIT(3, has_node("test.other"));
        g_autoptr(Json) g = graph();
        Device bad = { .id = id_of(node(g, "test.other")) };
        same_path(SINK, original, true);
        g_autofree char *list = ctl("list");
        assert(!strcmp(list, ab) || !strcmp(list, ba));
        select_sink(bad);
        held("unsupported", route);
        select_sink(p->a);
        same_path(SINK, original, true);
        destroy_id(bad.id);
    }
}

static void bluetooth(const Outputs *p, const char *route, Path original)
{
    Device b = add_sink(SPARE, 500, NULL);
    g_autofree char *second = token(p, b);
    g_autoptr(Snapshot) returned = observed("ready", second, NULL);
    g_assert_cmpstr(field(returned, "target"), !=, p->second);
    EQ(field(returned, "trim_scale"), "0.25");
    /* Total output loss destroyed the incoming links, not the player or sink. */
    same_path(SPARE, original, false);
    Device bt = wireless(1, "a2dp-sink");
    g_autofree char *first_bt = token(p, bt);
    select_sink(bt);
    await("ready", first_bt);
    /* The effective default may change while the configured one still names headphones. */
    DO("pw-metadata", "-n", "default", "0", "default.audio.sink", "{\"name\": \"" SPARE "\"}", "Spa:String:JSON");
    g_autoptr(Snapshot) early = observed("ready", second, NULL);
    EQ(field(early, "trim_scale"), "0.25");
    same_path(SPARE, original, false);
    DO("pw-metadata", "-n", "default", "0", "default.audio.sink", "{\"name\": \"bluez_output.demo.1\"}", "Spa:String:JSON");
    await("ready", first_bt);
    off_t before = file_size("calls");
    destroy_id(bt.id);
    g_autoptr(Snapshot) fallback = observed("ready", second, NULL);
    check(fallback, "route", route, "trim_scale", "0.25");
    g_assert_cmpstr(binding(fallback), !=, binding(returned));
    assert(*field(fallback, "impulse"));
    same_path(SPARE, original, false);
    matched(binding(fallback), 5, "verify");
    WAIT(3, file_size("calls") == before + 1);
    bt = wireless(2, "a2dp-sink");
    g_autofree char *next_bt = token(p, bt);
    select_sink(bt);
    await("ready", next_bt);
    select_sink(b);
    await("ready", second);
    same_path(SPARE, original, false);
    before = file_size("calls");
    destroy_id(bt.id);
    /* WirePlumber 0.5.21 defers rescans for two seconds after BlueZ removal. */
    g_usleep(2100000);
    same_path(SPARE, original, false);
    assert(file_size("calls") == before);
}

static void recovery(void)
{
    g_autofree char *waiting = ctl("follow");
    g_autoptr(Snapshot) empty = observed("waiting", NULL, NULL);
    EQ(field(empty, "route"), waiting);
    apply(waiting, "deactivate");
    Outputs p = outputs();
    g_autofree char *fixed = ctl("activate", "--explicit", p.second);
    apply(fixed, "trim", "0.25");
    apply(fixed, "ir", IR_B);
    apply(fixed, "deactivate");
    g_autofree char *ir = one_file("/tmp/recovery/data/tonewood/outputs/*/ir-*");
    pid_t app = responder();
    active_path(SINK, false);
    pid_t watcher = start_cmd(NULL, "defaults.log", ARGS("stdbuf", "-oL", "pw-metadata", "-n", "default",
                                                        "-m", "0", "default.audio.sink"));
    WAIT(3, file_contains("defaults.log", SINK));
    pid_t host = START(engine, "--follow", p.server);
    g_autoptr(Snapshot) dry = observed("ready", p.first, NULL);
    const char *route = field(dry, "route");
    check(dry, "trim_scale", "0", "impulse", "");
    Path original = active_path(SINK, true);
    for (int i = 0; i < 6; i++) {
        select_sink(p.b);
        select_sink(p.a);
    }
    g_autoptr(Snapshot) current = observed("ready", p.first, NULL);
    g_assert_cmpstr(binding(current), !=, binding(dry));
    same_path(SINK, original, true);
    reject(NULL, binding(dry), "bypass");
    explicit_streams(&p);
    same_path(SINK, original, true);
    assert(!file_size("calls"));
    assert(!rename(ir, "bad-ir"));
    select_sink(p.b);
    held("failed", route);
    assert(!rename("bad-ir", ir));
    select_sink(p.a);
    same_path(SINK, original, true);
    incompatible(&p, route, original);
    select_sink(p.b);
    g_autoptr(Snapshot) ready = observed("ready", p.second, NULL);
    EQ(field(ready, "trim_scale"), "0.25");
    same_path(SPARE, original, true);
    overlap(SINK);
    destroy_id(p.b.id);
    await("ready", p.first);
    same_path(SINK, original, true);
    destroy_id(p.a.id);
    await("waiting", NULL);
    WAIT(3, no_links());
    WAIT(3, file_size("calls") == 2);
    g_autoptr(Json) g = graph();
    assert(!default_output(g) && !waitpid(host, NULL, WNOHANG) && !waitpid(app, NULL, WNOHANG));
    assert(serial(node(g, EFFECT)) == original.target);
    bluetooth(&p, route, original);
    off_t before = file_size("calls");
    apply(route, "deactivate");
    assert(!finish(host, 3));
    active_path(SPARE, false);
    stop(watcher);
    assert(!file_contains("defaults.log", EFFECT) && file_size("calls") == before);
    assert(!kill(app, SIGTERM) && !finish(app, 3));
    g_autoptr(Json) final = graph();
    destroy_id(id_of(node(final, SPARE)));
    puts("Rapid reselection, damaged IR, layouts, fallback, total loss, Bluetooth and MPRIS passed");
}

static int card_id(void)
{
    g_autoptr(Json) g = graph();
    EACH_OBJECT(g, obj)
        if (kind(obj, "Device") && !g_strcmp0(text(obj, "/info/props/device.name"), "test.card"))
            return id_of(obj);
    return 0;
}

static void fixed_connector(const char *target, int card, const char *ports, bool verify)
{
    g_autofree char *route = ctl("activate", "--explicit", target);
    apply(route, "trim", "0.5");
    apply(route, "eq", BANDS);
    apply(route, "bypass");
    pid_t app = play_stream(PLAY, EFFECT, NULL);
    Path path = active_path(SINK, true);
    matched(route, 6, "restore");
    matched(route, 6, "verify");
    if (!verify) matched(route, 0, "bypass");

    g_autofree char *line = one_file("/tmp/connectors/config/tonewood/outputs/*~lineout/last.conf");
    g_autofree char *phones = one_file("/tmp/connectors/config/tonewood/outputs/*~headphones/last.conf");
    g_autofree char *a = read_text(line), *b = read_text(phones), *selection = read_text(SELECTION);
    int out = open("connector.out", O_CREAT | O_TRUNC | O_WRONLY, 0600);
    assert(out >= 0 && !setenv("TEST_PORTS", ports, 1));
    pid_t child = spawn_fds(card, out, out, ARGS(BIN "connector", route, verify ? "verify" : "restore"));
    close(out);
    assert(!unsetenv("TEST_PORTS"));
    int status = finish(child, 10);
    g_autofree char *report = read_text("connector.out");
    g_autofree char *observed_ports = g_strdup_printf("ports=%s\n", ports);
    if (status != 1 || !strstr(report, observed_ports) || strstr(report, "check=matched"))
        g_error("Stale %s across %s: exit %d\n%s", verify ? "verify" : "restore", ports, status, report);
    unchanged(line, a);
    unchanged(phones, b);
    unchanged(SELECTION, selection);
    assert(g_file_test(CANDIDATE, G_FILE_TEST_EXISTS) == !verify);
    g_autoptr(Snapshot) after = snapshot();
    bool back = ports[1] != 0;
    check(after, "route", route, "target", target, "check", back ? "cached" : "unavailable",
          "recovery", back && verify ? "0" : "1");
    same_path(SINK, path, true);
    stop(app);
    WAIT(3, !has_node(PLAY));
    deactivate(route);
}

static void connectors(void)
{
    int fds[2], id;
    assert(!pipe(fds));
    pid_t card = spawn_fds(fds[0], -1, -1, ARGS(BIN "card"));
    close(fds[0]);
    WAIT(3, (id = card_id()) > 0);
    g_autofree char *props = g_strdup_printf("device.id = %d device.api = alsa card.profile.device = 5 "
                                          "device.profile.name = analog-stereo", id);
    Device a = add_sink(SINK, 1000, props);
    select_sink(a);
    WAIT(3, is_default(SINK));
    g_autofree char *target = destination();
    g_autoptr(Snapshot) initial = snapshot();
    assert(strstr(g_hash_table_lookup(initial->outputs, target), "Line Out"));
    g_autofree char *route = ctl("follow");
    g_autoptr(Snapshot) line = observed("pending", target, NULL);
    apply(binding(line), "trim", "0.5");
    pid_t app = play_stream(PLAY, NULL, NULL);
    await("ready", target);
    Path original = active_path(SINK, true);
    assert(write(fds[1], "H", 1) == 1);
    g_autoptr(Snapshot) headphones = observed("ready", target, binding(line));
    assert(strstr(g_hash_table_lookup(headphones->outputs, target), "Headphones"));
    EQ(field(headphones, "trim_scale"), "0");
    reject(NULL, binding(line), "bypass");
    apply(binding(headphones), "trim", "0.25");
    assert(write(fds[1], "-", 1) == 1);
    await("unsupported", target);
    detached();
    assert(write(fds[1], "L", 1) == 1);
    g_autoptr(Snapshot) restored = observed("ready", target, NULL);
    EQ(field(restored, "trim_scale"), "0.5");
    same_path(SINK, original, true);
    assert(write(fds[1], "H", 1) == 1);
    g_autoptr(Snapshot) back = observed("ready", target, binding(restored));
    EQ(field(back, "trim_scale"), "0.25");
    same_path(SINK, original, true);
    matched(binding(back), 4, "verify");
    stop(app);
    await("pending", NULL);
    apply(route, "deactivate");
    fixed_connector(target, fds[1], "LH", false);
    fixed_connector(target, fds[1], "LH", true);
    fixed_connector(target, fds[1], "L", false);
    fixed_connector(target, fds[1], "H", true);
    destroy_id(a.id);
    close(fds[1]);
    assert(!finish(card, 3));
    puts("Same-node connector changes, absent Route and stale edits passed");
}

static char *children(pid_t host)
{
    g_autofree char *path = g_strdup_printf("/proc/%d/task/%d/children", host, host);
    return g_strstrip(read_text(path));
}

static pid_t stopped_helper(pid_t host)
{
    g_autofree char *list = children(host);
    char *rest = list, *word;
    while ((word = strsep(&rest, " "))) {
        if (!*word) continue;
        g_autofree char *path = g_strdup_printf("/proc/%s/status", word);
        if (file_contains(path, "State:\tT")) return atoi(word);
    }
    return 0;
}

static pid_t fault_host(const Outputs *p)
{
    /* The host pins its sibling controller at startup; arm each fault only once. */
    assert(!rename(controller, BIN "normal") && !link(BIN "interrupt", controller));
    return START("env", "FOLLOW_FAULT=1", engine, "--follow", p->server);
}

static void conflicts(const Outputs *p, pid_t host, pid_t app)
{
    g_autoptr(Json) before = graph();
    int out = id_of(node(before, OUT)), edge = 0;
    assert(stereo(before, OUT, SPARE));
    EACH_OBJECT(before, obj)
        if (!edge && kind(obj, "Link") && number(obj, "/info/output-node-id") == out) edge = id_of(obj);
    destroy_id(edge);
    await("failed", p->second);
    detached();
    select_sink(p->a);
    await("ready", p->first);
    pid_t exclusive = start_cmd("/dev/zero", NULL, ARGS("pw-cat", "-p", "--raw", "--rate", "48000",
        "--format", "f32", "--channels", "2", "--channel-map", "FL,FR", "--latency", "512", "--target", "0",
        "-P", "{ node.name = test.exclusive node.exclusive = true }", "-"));
    await("conflict", p->first);
    detached();
    stop(exclusive);
    await("ready", p->first);
    pid_t other = START(BIN "reference",
        "capture.props = { node.name = test.competing media.class = Audio/Sink audio.position = [ FL FR ] "
        "priority.session = 1 state.restore-props = false filter.smart = true filter.smart.targetable = true } "
        "playback.props = { node.name = test.competing.out audio.position = [ FL FR ] node.autoconnect = false "
        "node.passive = true node.linger = true node.dont-reconnect = false stream.dont-remix = true "
        "state.restore-props = false state.restore-target = false }");
    await("conflict", p->first);
    detached();
    assert(!waitpid(other, NULL, WNOHANG));
    stop(other);
    await("ready", p->first);
    g_autoptr(Json) g = graph();
    link_ports(port_id(g, OUT, "out", "FL", false), port_id(g, SPARE, "in", "FL", false));
    assert(finish(host, 3) == 1);
    WAIT(3, !has_node(EFFECT));
    assert(!waitpid(app, NULL, WNOHANG));
    active_path(SINK, false);
    stop(app);
    puts("Single-link loss, exclusive stream, competing filter and foreign edge passed");
}

static void faults(void)
{
    Outputs p = outputs();
    pid_t host = fault_host(&p), helper;
    await("pending", p.first);
    assert(!rename(BIN "normal", controller));
    /* Never trust cleanup filenames from a rejected selection. */
    write_text(RUNTIME "/sentinel", "unrelated");
    replace_selection("impulse = \"\"", "impulse = \"sentinel\"");
    expect("check", "unavailable");
    select_sink(p.b);
    await("pending", p.second);
    unchanged(RUNTIME "/sentinel", "unrelated");
    assert(!unlink(RUNTIME "/sentinel"));
    select_sink(p.a);
    g_autoptr(Snapshot) initial = observed("pending", p.first, NULL);
    apply(binding(initial), "ir", IR_A);
    write_text("stop-refresh", "");
    pid_t app = play_stream(PLAY, NULL, NULL);
    WAIT(3, (helper = stopped_helper(host)) > 0);
    stop(app);
    WAIT(3, paused());
    detached();
    assert(!kill(helper, SIGCONT));
    g_autoptr(Snapshot) pending = observed("pending", p.first, NULL);
    EQ(binding(pending), binding(initial));
    app = play_stream(PLAY, NULL, NULL);
    await("ready", p.first);
    apply(field(initial, "route"), "deactivate");
    assert(!finish(host, 3));

    /* Supersede B after verification, just before committing its selection. */
    host = fault_host(&p);
    g_autoptr(Snapshot) active = observed("ready", p.first, NULL);
    Path original = active_path(SINK, true);
    write_text("stop-commit", "");
    select_sink(p.b);
    WAIT(3, (helper = stopped_helper(host)) > 0);
    detached();
    select_sink(p.a);
    WAIT(3, is_default(SINK));
    assert(!rename(BIN "normal", controller));
    assert(!kill(helper, SIGCONT));
    g_autoptr(Snapshot) newer = observed("ready", p.first, NULL);
    g_assert_cmpstr(binding(active), !=, binding(newer));
    same_path(SINK, original, true);
    assert(*field(newer, "impulse") && file_count(RUNTIME "/ir-*") == 1);
    interrupt_edit(binding(newer), "ir", IR_B);
    stop(app);
    await("pending", p.first);
    app = play_stream(PLAY, NULL, NULL);
    await("failed", p.first);
    detached();
    assert(file_count(RUNTIME "/ir-*") == 2);
    select_sink(p.b);
    await("ready", p.second);
    assert(!file_count(RUNTIME "/ir-*") && access(CANDIDATE, F_OK) && errno == ENOENT);
    puts("Interrupted verification, superseded helper and interrupted IR replacement passed");
    conflicts(&p, host, app);
}

static void source_ports(int64_t ports[2])
{
    g_autoptr(Json) g = graph();
    int out = id_of(node(g, OUT)), count = 0;
    EACH_OBJECT(g, obj) {
        if (!kind(obj, "Port") || number(obj, "/info/props/node.id") != out) continue;
        assert(count < 2);
        ports[count++] = serial(obj);
    }
    assert(count == 2 && ports[0] != ports[1]);
}

static void restarts(void)
{
    pid_t server = start_server(48000), policy = start_policy();
    Outputs p = outputs();
    pid_t host = START(engine, "--follow", p.server);
    g_autoptr(Snapshot) initial = observed("pending", p.first, NULL);
    apply(binding(initial), "trim", "0.25");
    pid_t app = play_stream(PLAY, NULL, NULL);
    await("ready", p.first);
    int64_t ports[2], next[2];
    source_ports(ports);
    stop(policy);
    detached();
    assert(!waitpid(host, NULL, WNOHANG));
    policy = start_policy();
    g_autoptr(Snapshot) restored = observed("ready", NULL, NULL);
    check(restored, "route", field(initial, "route"), "target", field(initial, "target"), "trim_scale", "0.25");
    g_assert_cmpstr(binding(restored), !=, binding(initial));
    source_ports(next);
    for (int i = 0; i < 2; i++) assert(next[i] != ports[0] && next[i] != ports[1]);
    active_path(SINK, true);
    stop(server);
    assert(finish(host, 3) == 1);
    finish(policy, 4);
    finish(app, 4);
    server = start_server(44100);
    policy = start_policy();
    Outputs fresh = outputs();
    g_autofree char *status = ctl("status");
    EQ(status, "inactive");
    reject(NULL, field(initial, "route"), "deactivate");
    assert(finish(START(engine, "--follow", p.server), 3) == 1);
    g_autofree char *route = ctl("follow");
    await("pending", fresh.first);
    app = play_stream(PLAY, NULL, NULL);
    g_autoptr(Snapshot) active = observed("ready", fresh.first, NULL);
    check(active, "rate", "44100", "trim_scale", "0.25");
    force_clock("rate", 32000);
    await("failed", NULL);
    detached();
    apply(route, "deactivate");
    stop(app);
    stop(policy);
    stop(server);
    puts("Policy reattachment, server loss, stale cookie, 44.1 kHz restart and unsupported change passed");
}

static void unavailable(void)
{
    const char *conf = ".config/pipewire/pipewire.conf.d/no-profiler.conf";
    for (int rate = 32000; rate <= 48000; rate += 16000) {
        if (rate == 48000) write_text(conf, "context.properties = { module.profiler = false }");
        pid_t server = start_server(rate), policy = start_policy();
        Outputs p = outputs();
        if (rate == 48000) {
            g_autoptr(Json) g = graph();
            EACH_OBJECT(g, obj) assert(!kind(obj, "Profiler"));
        }
        g_autofree char *route = ctl("follow");
        await("pending", p.first);
        pid_t app = play_stream(PLAY, NULL, NULL);
        await("failed", p.first);
        detached();
        apply(route, "deactivate");
        stop(app);
        stop(policy);
        stop(server);
    }
    assert(!unlink(conf));
    puts("Unsupported clock and unavailable profiler both prevented release");
}

static void cost(void)
{
    numbered();
    for (int follow = 0; follow < 2; follow++) {
        printf("Resources: %s\n", follow ? "follow" : "pinned");
        Session s;
        s.server = start_server(48000);
        s.policy = start_policy();
        Outputs p = outputs();
        /* The second host recalls the first one's checkpoint with fresh services. */
        g_autofree char *route = follow ? ctl("follow") : ctl("activate", "--device", p.first);
        g_autoptr(Snapshot) idle = follow ? observed("pending", p.first, NULL) : NULL;
        const char *key = follow ? binding(idle) : route;
        if (!follow) {
            apply(key, "trim", "0.5");
            apply(key, "eq", BANDS);
            apply(key, "ir", IR_A);
        }
        pid_t host = host_pid(), app = play_stream(PLAY, NULL, "numbered.raw");
        Path original = active_path(SINK, true);
        matched(key, 7, "verify");
        driver(48000, 512);
        sample_load("active", s, host, 6);
        same_path(SINK, original, true);
        stop(app);
        g_usleep(5500000);
        g_autoptr(Json) g = graph();
        EQ(text(node(g, SINK), "/info/state"), "suspended");
        EQ(text(node(g, SPARE), "/info/state"), "suspended");
        EQ(text(node(g, EFFECT), "/info/state"), "suspended");
        assert(node(g, OUT) && !running(g, OUT));
        /* Let D-Bus workers retire before comparing per-thread scheduler totals. */
        g_usleep(16000000);
        g_autofree char *helpers = children(host);
        EQ(helpers, "");
        sample_load("idle", s, host, 6);
        apply(route, "deactivate");
        stop(s.policy);
        stop(s.server);
    }
}

static void stereo_switch(void) { automatic(false); }
static void matrix_switch(void) { automatic(true); }

typedef struct { const char *name; void (*run)(void); bool own_services; } Suite;

static const Suite *suite(const char *name)
{
    static const Suite cases[] = {
        {"engine", stereo_switch, false}, {"matrix", matrix_switch, false}, {"storage", checkpoints, false},
        {"notifications", notifications, false}, {"gain", gain_recovery, false}, {"recovery", recovery, false},
        {"connectors", connectors, false}, {"faults", faults, false}, {"restarts", restarts, true},
        {"unavailable", unavailable, true}, {"cost", cost, true},
    };
    for (size_t i = 0; i < G_N_ELEMENTS(cases); i++)
        if (!strcmp(name, cases[i].name)) return &cases[i];
    g_error("Unknown follow suite: %s", name);
}

int main(int argc, char **argv)
{
    test_init();
    follow_records();
    char *defaults[] = {"engine", "storage", NULL};
    char **names = argc > 1 ? argv + 1 : defaults;
    for (int i = 0; names[i]; i++) suite(names[i]);
    write_wav(IR_A, 48000, (Tap[4800]){{16384, 8192}}, 4800);
    write_wav(IR_B, 48000, (Tap[4800]){{8192, 16384}}, 4800);
    pid_t bus = private_bus();
    for (int i = 0; names[i]; i++) {
        const Suite *test = suite(names[i]);
        printf("Follow: %s\n", test->name);
        /* Do not restore another suite's saved default or output settings. */
        g_autofree char *state = g_strdup_printf("/tmp/%s/state", test->name);
        g_autofree char *config = g_strdup_printf("/tmp/%s/config", test->name);
        g_autofree char *data = g_strdup_printf("/tmp/%s/data", test->name);
        assert(!setenv("XDG_STATE_HOME", state, 1) && !setenv("XDG_CONFIG_HOME", config, 1) &&
               !setenv("XDG_DATA_HOME", data, 1));
        if (test->own_services) {
            test->run();
            continue;
        }
        pid_t server = start_server(48000), policy = start_policy();
        off_t offset = file_size("session.log");
        test->run();
        stop(policy);
        stop(server);
        diagnostics(test->name, offset);
    }
    stop(bus);
    return 0;
}
