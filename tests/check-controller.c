/* Disposable controller processes against the real host in a private session. */
#include "chain.h"
#include "policy.h"
#include <fcntl.h>
#include <sys/file.h>
#include <sys/wait.h>

#define SELECTION RUNTIME "/selection"
#define CANDIDATE RUNTIME "/selection.next"
#define IRS RUNTIME "/ir-*"

static void same_links(const char *before)
{
    g_autofree char *after = current_links();
    EQ(after, before);
}

static void status_is(const char *route)
{
    g_autofree char *status = ctl("status");
    if (route) assert(*route && g_str_has_prefix(status, route) && status[strlen(route)] == ' ');
    else EQ(status, "inactive");
}

static void silent_failure(const char *warning, const char *const argv[])
{
    g_autofree char *out = control(argv, 1, warning);
    EQ(out, "");
}

static unsigned fields(const Snapshot *s, const char *const pairs[])
{
    unsigned n = 0;
    for (; *pairs; pairs += 2, n++) {
        const char *value = field(s, pairs[0]);
        if (!value || strcmp(value, pairs[1]))
            g_error("%s: expected '%s', got '%s'", pairs[0], pairs[1], value ? value : "(missing)");
    }
    return n;
}

/* Exact schemas for first use, a fresh explicit route and a lost selection. */
static void defaults(const char *key, const char *route, bool lost)
{
    g_autoptr(Snapshot) s = snapshot();
    if (!route) {
        g_autofree char *out = RUN(controller, "streams");
        EQ(out, "");
        assert(access(RUNTIME, F_OK) < 0 && errno == ENOENT);
    }
    g_autofree char *output = destination();
    if (key) EQ(output, key);
    assert(g_hash_table_size(s->outputs) == 1 && g_hash_table_contains(s->outputs, output) && !s->presets->len);
    unsigned n = fields(s, ARGS("version", "1", "default_output", output, "route", route ? route : "inactive",
                               "preferred_mode", "explicit", "last_preset", "", "last_settings", route ? "1" : "0"));
    if (route)
        n += fields(s, ARGS("target", output, "mode", "explicit", "rate", "0",
                           "engine_protocol", ENGINE_PROTOCOL, "controller_protocol", ENGINE_PROTOCOL,
                           "check", lost ? "unavailable" : "pending", "recovery", lost ? "1" : "0"));
    if (route && !lost)
        n += fields(s, ARGS("bypass", "0", "trim", "0", "eq", "0", "ir", "0", "trim_scale", "0",
                           "preamp_db", "0", "bands", "", "impulse", "", "impulse_name", "",
                           "graphic", "0", "graphic_preset", "", "graphic_preamp_db", "0", "graphic_bands", "",
                           "compression", "0", "compression_set", "0", "compression_db", "-24",
                           "current_preset", "", "preset_modified", "0",
                           "stereo", "0", "stereo_set", "0", "stereo_settings", "100:0:0:0:0:0:0",
                           "crossfeed", "0", "crossfeed_set", "0", "crossfeed_profile", "default",
                           "limiter", "0", "limiter_set", "0", "limiter_db", "-1.0",
                           "warmth", "0", "warmth_set", "0", "warmth_db", "6",
                           "bass", "0", "bass_set", "0", "bass_db", "5"));
    g_assert_cmpuint(g_hash_table_size(s->fields), ==, n);
}

static void install_room(const char *route, int rate)
{
    write_reflections(ROOM, rate);
    apply(route, "ir", ROOM);
    assert(!unlink(ROOM));
}

static Impulse *footprint(Session s)
{
    g_autofree char *route = activate();
    measure(48000, EFFECT, true, 1);
    apply(route, "eq", BANDS);
    install_room(route, 48000);
    Impulse *cold = impulse(48000, NULL);
    pid_t pids[] = {s.server, s.policy, host_pid()};
    idle(pids, 3, 3);
    printf("  Host private: %d KiB\n", private_kib(pids[2]));
    for (int i = 0; i < 5; i++) status_is(route);
    int before[3];
    for (int i = 0; i < 3; i++) before[i] = private_kib(pids[i]);
    for (int i = 0; i < 50; i++) status_is(route);
    g_usleep(300000);
    printf("  Private change after 50 reattachments, server/policy/host KiB:");
    for (int i = 0; i < 3; i++) printf(" %+d", private_kib(pids[i]) - before[i]);
    puts("");
    deactivate(route);
    return cold;
}

static char *explicit_route(void)
{
    status_is(NULL);
    g_autofree char *key = destination();
    reject(NULL, "activate", "--explicit", "0:0");
    char *route = ctl("activate", "--explicit", key);
    status_is(route);
    defaults(key, route, false);
    silent_failure(NULL, ARGS(controller, "streams", "extra"));
    silent_failure(NULL, ARGS(controller, route, "streams"));
    reject(NULL, "activate", "--device", key);
    reject(NULL, key, "deactivate");
    apply(route, "trim", "0.5");
    measure(48000, EFFECT, false, .5);
    measure(48000, SINK, true, 1);
    apply(route, "bypass");
    measure(48000, EFFECT, false, 1);
    apply(route, "restore");
    measure(48000, EFFECT, false, .5);

    assert(!finish(start_cmd(NULL, "client.raw", ARGS(BIN "frames", "generate", "192000")), 2));
    pid_t play = player(48000, "client.raw", PLAY, EFFECT);
    Path original = active_path(SINK, true);
    g_usleep(350000);
    apply(route, "deactivate");
    assert(active_path(SINK, false).play == original.play);
    g_autoptr(Json) g = graph();
    assert(links(g, NULL, NULL) == 2 && stereo(g, PLAY, SINK));
    stop(play);
    WAIT(3, !has_node(PLAY));
    check_clean();
    return route;
}

static void foreign(void)
{
    g_autofree char *key = destination();
    g_autoptr(Json) before = graph();
    int64_t target = serial(node(before, SINK));
    g_autofree char *args = g_strdup_printf(
        "capture.props = { node.name = " EFFECT " media.class = Audio/Sink "
        "audio.position = [ FL FR ] priority.session = 1 state.restore-props = false "
        "filter.smart = true filter.smart.targetable = true filter.smart.target = { object.serial = \"%" G_GINT64_FORMAT "\" } } "
        "playback.props = { node.name = " OUT " target.object = %" G_GINT64_FORMAT " audio.position = [ FL FR ] "
        "node.passive = true node.dont-fallback = true node.linger = true node.dont-reconnect = false "
        "node.dont-move = true stream.dont-remix = true state.restore-props = false state.restore-target = false }",
        target, target);
    pid_t owner = START(BIN "reference", args);
    WAIT(3, is_routed());
    pid_t play = play_stream(PLAY, EFFECT, NULL);
    active_path(SINK, true);
    g_autoptr(Json) g = graph();
    g_autofree char *route = g_strdup_printf("%u:%" G_GINT64_FORMAT, cookie(g), serial(node(g, EFFECT)));
    g_autofree char *path = link_signature(g);
    reject(NULL, "activate", "--explicit", key);
    reject(NULL, "status");
    silent_failure("ownership", ARGS(controller, "snapshot"));
    silent_failure("ownership", ARGS(controller, "streams"));
    reject(NULL, route, "trim", "0.5");
    reject(NULL, route, "deactivate");
    assert(waitpid(owner, NULL, WNOHANG) == 0);
    same_links(path);
    stop(play);
    WAIT(3, is_routed());
    measure(48000, EFFECT, true, 1);
    stop(owner);
    WAIT(3, !has_node(EFFECT));
    check_clean();
}

static bool opened_runtime(pid_t reader)
{
    assert(waitpid(reader, NULL, WNOHANG) == 0);
    g_autofree char *path = g_strdup_printf("/proc/%d/fd", reader);
    g_autoptr(GDir) dir = g_dir_open(path, 0, NULL);
    assert(dir);
    const char *name;
    while ((name = g_dir_read_name(dir))) {
        g_autofree char *fd = g_build_filename(path, name, NULL);
        g_autofree char *target = g_file_read_link(fd, NULL);
        if (!g_strcmp0(target, RUNTIME)) return true;
    }
    return false;
}

static void snapshot_contention(const char *route)
{
    int fd = open(RUNTIME, O_DIRECTORY);
    assert(fd >= 0 && !flock(fd, LOCK_EX | LOCK_NB));
    int out = creat("snapshot.out", 0600), err = creat("snapshot.err", 0600);
    assert(out >= 0 && err >= 0);
    pid_t reader = spawn_fds(-1, out, err, ARGS(controller, "snapshot"));
    close(out);
    close(err);
    /* The reader must already be waiting when the non-queueing write fails. */
    WAIT(3, opened_runtime(reader));
    silent_failure("busy", ARGS(controller, route, "bypass"));
    assert(waitpid(reader, NULL, WNOHANG) == 0);
    close(fd);
    g_assert_cmpint(finish(reader, 3), ==, 0);
    g_autofree char *error = read_text("snapshot.err"), *data = read_text("snapshot.out");
    EQ(error, "");
    g_auto(GStrv) lines = g_strsplit(data, "\n", -1);
    g_autofree char *expected = g_strconcat("route\t", route, NULL);
    assert(g_strv_contains((const char *const *)lines, expected));
    assert(g_strv_contains((const char *const *)lines, "bypass\t0"));
}

static bool locked(int fd)
{
    if (flock(fd, LOCK_EX | LOCK_NB)) {
        assert(errno == EWOULDBLOCK);
        return true;
    }
    assert(!flock(fd, LOCK_UN));
    return false;
}

static void interrupted(pid_t server, const char *route)
{
    int fd = open(RUNTIME, O_DIRECTORY);
    assert(fd >= 0);
    g_autofree char *path = current_links();
    /* Stall discovery with the command lock held, not with a guessed delay. */
    assert(!kill(server, SIGSTOP));
    pid_t client = START(controller, "status");
    WAIT(3, locked(fd));
    gint64 start = g_get_monotonic_time();
    silent_failure("busy", ARGS(controller, "snapshot"));
    double elapsed = (g_get_monotonic_time() - start) / 1e6;
    assert(!kill(client, SIGKILL) && finish(client, 2) == -SIGKILL);
    assert(!kill(server, SIGCONT));
    close(fd);
    printf("  Snapshot refused persistent contention after %.3f s\n", elapsed);
    assert(elapsed >= .45 && elapsed < 2);
    status_is(route);
    same_links(path);
}

static void deactivate_clean(const char *route)
{
    deactivate(route);
    g_autoptr(GDir) dir = g_dir_open(RUNTIME, 0, NULL);
    assert(dir && !g_dir_read_name(dir));
}

static void recovery(pid_t server)
{
    g_autofree char *key = destination();
    const char *const *args = ARGS(controller, "activate", "--explicit", key);
    pid_t a = start_cmd(NULL, "first", args), b = start_cmd(NULL, "second", args);
    int first = finish(a, 9), second = finish(b, 9);
    assert((first == 0 && second == 1) || (first == 1 && second == 0));
    g_autofree char *route = read_text(first ? "second" : "first");
    g_autofree char *loser = read_text(first ? "first" : "second");
    EQ(loser, "");
    assert(*g_strchomp(route));
    snapshot_contention(route);
    interrupted(server, route);
    install_room(route, 48000);
    g_autofree char *ir = one_file(IRS);
    const char *unrelated = RUNTIME "/ir-ABCDEF";
    write_text(unrelated, "unrelated");
    assert(!kill(host_pid(), SIGKILL));
    WAIT(3, !has_node(EFFECT));
    status_is(NULL);
    g_autofree char *resumed = ctl("resume", "--explicit", key);
    assert(strcmp(resumed, route) && access(ir, F_OK) < 0 && errno == ENOENT);
    g_autofree char *kept = read_text(unrelated);
    EQ(kept, "unrelated");
    g_autoptr(Snapshot) restored = snapshot();
    EQ(field(restored, "ir"), "1");
    g_autofree char *copy = g_build_filename(RUNTIME, field(restored, "impulse"), NULL);
    assert(g_file_test(copy, G_FILE_TEST_IS_REGULAR) && !unlink(unrelated));
    reject(NULL, route, "deactivate");

    g_autoptr(Json) g = graph();
    destroy_id(id_of(node(g, SINK)));
    WAIT(3, !has_node(EFFECT));
    add_sink(SINK, 1000, "node.virtual = true node.description = \"Café\\tUSB\\nAudio\" node.nick = Other");
    WAIT(3, is_default(SINK));
    reject(NULL, "activate", "--device", key);
    g_autofree char *fresh = destination();
    assert(strcmp(fresh, key));
    g_autoptr(Snapshot) outputs = snapshot();
    assert(g_hash_table_size(outputs->outputs) == 1);
    EQ(g_hash_table_lookup(outputs->outputs, fresh), "Café USB Audio");
    g_autofree char *current = ctl("activate", "--explicit", fresh);
    reject(NULL, resumed, "deactivate");
    g_autofree char *saved = read_text(SELECTION);
    g_autoptr(GString) damaged = g_string_new(saved);
    assert(g_string_replace(damaged, "\nbands = \"\"", "\nbands = \"pk:\\t100:\\n0:1\"", 0) == 1);
    write_text(SELECTION, damaged->str);
    defaults(fresh, current, true);
    reject(NULL, current, "restore");
    /* Numeric fields allow leading tabs, but a newline invalidates the entire layer. */
    assert(g_string_replace(damaged, "\\n0:1", "\\t0:1", 1) == 1);
    write_text(SELECTION, damaged->str);
    expect("bands", "pk: 100: 0:1");
    assert(!unlink(SELECTION));
    defaults(fresh, current, true);
    reject(NULL, current, "trim", "0.5");
    reject(NULL, current, "restore");
    assert(access(SELECTION, F_OK) < 0 && errno == ENOENT);
    deactivate_clean(current);
    puts("Concurrent activation, interrupted controller, host and target loss verified");
}

static void unchanged(const char *path, GBytes *original)
{
    g_autoptr(GBytes) current = read_bytes(path);
    assert(original && g_bytes_equal(original, current));
}

static void rejections(const char *route)
{
    g_autoptr(GHashTable) before = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)g_bytes_unref);
    g_autoptr(GDir) dir = g_dir_open(RUNTIME, 0, NULL);
    assert(dir);
    const char *name;
    while ((name = g_dir_read_name(dir))) {
        char *path = g_strconcat(RUNTIME "/", name, NULL);
        g_hash_table_insert(before, path, read_bytes(path));
    }
    g_autoptr(GString) many = g_string_new("pk:100:1:1");
    for (int i = 1; i < 33; i++) g_string_append(many, ",pk:100:1:1");
    const char *eq[] = {"bogus", "lp:500:4:1", "pk:22050:0:1", "ls:50:25:1", "pk:42:nan:1", "hs:1000:2:0",
                        "pk:4:1:1,", "pk:400:2:1e", many->str, "@" BANDS, "nan@" BANDS, "1@" BANDS,
                        "-25@" BANDS, "-7@", "-7@@" BANDS};
    for (size_t i = 0; i < G_N_ELEMENTS(eq); i++) reject(NULL, route, "eq", eq[i]);
    const char *graphic[] = {"on", BANDS, GRAPHIC ",pk:18000:0:1.41", "1@" GRAPHIC,
                             "-24.1@" GRAPHIC, "nan@" GRAPHIC, "-3@@" GRAPHIC};
    for (size_t i = 0; i < G_N_ELEMENTS(graphic); i++) reject(NULL, route, "graphic", graphic[i]);
    const char *edits[][2] = {{",pk:16000:-3:1.4142135623730951", ""}, {"pk:", "ls:"}, {"31.25:", "31:"},
                              {"1.4142135623730951", "1.41"}, {":1.5:", ":1.55:"}, {":-3:", ":-12.1:"}, {":2:", ":12.1:"}};
    for (size_t i = 0; i < G_N_ELEMENTS(edits); i++) {
        g_autoptr(GString) grid = g_string_new(GRAPHIC);
        assert(g_string_replace(grid, edits[i][0], edits[i][1], 1) == 1);
        reject(NULL, route, "graphic", grid->str);
    }
    const char *trim[] = {"0", "-1", "1.1", "nan", "inf", "0.5foo"};
    for (size_t i = 0; i < G_N_ELEMENTS(trim); i++) reject(NULL, route, "trim", trim[i]);
    reject(NULL, route, "ir", ROOM);
    write_text(ROOM, "not a WAV");
    reject(NULL, route, "ir", ROOM);
    g_autofree char *ir = one_file(IRS);
    GBytes *wav = g_hash_table_lookup(before, ir);
    assert(wav && g_bytes_get_size(wav) > 1000);
    assert(g_file_set_contents(ROOM, g_bytes_get_data(wav, NULL), 1000, NULL));
    reject(NULL, route, "ir", ROOM);
    write_wav(ROOM, 48000, &(Tap){0, 1}, 1);
    reject(NULL, route, "ir", ROOM);
    write_wav(ROOM, 32000, &(Tap){1, 1}, 1);
    reject(NULL, route, "ir", ROOM);
    g_autofree Tap *long_ir = g_new(Tap, 88201);
    for (int i = 0; i < 88201; i++) long_ir[i] = (Tap){1, 1};
    write_wav(ROOM, 44100, long_ir, 88201);
    reject(NULL, route, "ir", ROOM);
    assert(!unlink(ROOM));
    g_dir_rewind(dir);
    while ((name = g_dir_read_name(dir))) {
        g_autofree char *path = g_strconcat(RUNTIME "/", name, NULL);
        unchanged(path, g_hash_table_lookup(before, path));
        g_hash_table_remove(before, path);
    }
    assert(!g_hash_table_size(before));
}

#define GRAPH(...) #__VA_ARGS__
static const char missing_ir[] = GRAPH({
    "nodes": [
        {"type":"builtin", "name":"left", "label":"convolver",
         "config":{"filename":"/tmp/missing-response.wav", "channel":0}},
        {"type":"builtin", "name":"right", "label":"convolver",
         "config":{"filename":"/tmp/missing-response.wav", "channel":1}}],
    "inputs":["left:In", "right:In"], "outputs":["left:Out", "right:Out"]
});

static void mismatch(const char *const argv[], const char *expected)
{
    g_autofree char *report = control(argv, 1, NULL);
    if (!strstr(report, expected)) g_error("Expected %s in %s", expected, report);
}

static void failures(const char *route, const Impulse *cold)
{
    pid_t play = busy_player();
    apply(route, "trim", "0.25");
    matched(route, 7, "verify");
    change_graph(3, missing_ir);
    mismatch(ARGS(controller, route, "verify"), "observed=6 unknown=0 check=mismatch");
    g_autoptr(GBytes) previous = read_bytes(SELECTION);
    mismatch(ARGS(controller, route, "trim", "0.5"), "check=mismatch");
    unchanged(SELECTION, previous);
    g_autofree char *status = ctl("status");
    assert(strstr(status, "recovery=required"));
    g_autoptr(Snapshot) s = snapshot();
    fields(s, ARGS("recovery", "1", "trim_scale", "0.25", "check", "cached"));
    active_path(SINK, true);
    g_autofree char *streams = RUN(controller, "streams");
    assert(g_regex_match_simple("^unknown\t\t[^\t\r\n]+\n\\z", streams, 0, 0));
    assert(!access(CANDIDATE, F_OK));
    unchanged(SELECTION, previous);
    reject(NULL, route, "eq", "off");
    matched(route, 7, "restore");
    assert(access(CANDIDATE, F_OK) < 0 && errno == ENOENT);
    active_path(SINK, true);
    g_autofree char *restored = RUN(controller, "streams");
    assert(g_regex_match_simple("^through\t[^\t\r\n]+\t[^\t\r\n]+\n\\z", restored, 0, 0));

    change_graph(4, NULL);
    write_wav(ROOM, 48000, &(Tap){1, 1}, 1);
    mismatch(ARGS(controller, route, "ir", ROOM), "check=mismatch");
    mismatch(ARGS(controller, route, "verify"), "observed=5 unknown=0 check=mismatch");
    assert(!unlink(ROOM) && file_count(IRS) == 2);
    matched(route, 7, "restore");
    assert(file_count(IRS) == 1);
    stop(play);
    WAIT(3, is_routed());
    g_autofree Impulse *scaled = g_new(Impulse, 1);
    for (int i = 0; i < WINDOW; i++) {
        scaled->l[i] = .25 * cold->l[i];
        scaled->r[i] = .25 * cold->r[i];
    }
    g_free(impulse(48000, scaled));

    play = busy_player();
    g_autofree char *ir = one_file(IRS);
    assert(!unlink(ir));
    g_autofree char *selected = ctl("status");
    assert(strstr(selected, "ir=on"));
    matched(route, 0, "bypass");
    reject(NULL, route, "restore");
    check_match(ARGS(controller, route, "verify"), 0, "bypass=on");
    apply(route, "ir", "off");
    matched(route, 6, "restore");
    stop(play);
    WAIT(3, is_routed());
}

static void downstream(const char *route, int rate, int mode)
{
    static const int masks[] = {0, 2, 1, 3};
    int count = 2 * rate;
    payload(count);
    Playback p = playback(rate, EFFECT, true, TRACKS);
    g_usleep(550000); /* Verify during the non-silent payload. */
    g_autofree char *status = ctl("status"), *hz = g_strdup_printf("%d", rate);
    g_autofree char *target = g_strdup_printf("target_rate=%d ", rate);
    assert(strstr(status, "check=cached") && strstr(status, target));
    g_autoptr(Snapshot) s = snapshot();
    fields(s, ARGS("route", route, "mode", "device", "check", "cached", "rate", hz, "recovery", "0",
                   "bands", BANDS, "bypass", mode == DRY ? "1" : "0", "eq", mode == REVERB ? "0" : "1"));
    assert(field(s, "target") && g_hash_table_contains(s->outputs, field(s, "target")));
    if (mode == DRY) fields(s, ARGS("trim", "0", "trim_scale", "0.25", "ir", "1"));
    for (int i = 0; i < 2; i++) matched(route, masks[mode], "verify");
    finish_playback(p);
    g_free(verify_payload(count, mode));
    printf("  %d Hz, mask %d: %d stereo frames + tail verified\n", rate, masks[mode], count);
}

static void analytic_eq(int rate)
{
    g_autofree Impulse *tone = tone_reference(rate);
    Profile profile = TONE_PROFILE;
    double hz[481 + G_N_ELEMENTS(profile.bands)], error = 0;
    int n = frequency_grid(&profile, hz);
    for (int i = 0; i < n; i++) {
        double measured = spectrum_db(tone->l, WINDOW, rate, hz[i]);
        error = fmax(error, fabs(measured - expected_db(rate, hz[i], &profile)));
    }
    printf("  %d Hz EQ vs analytic response: %.6f dB max error\n", rate, error);
    assert(error < .03);
}

static char *combined(Session s, const char *previous, int rate, const Impulse *cold)
{
    char *route = activate();
    assert(strcmp(previous, route));
    reject(NULL, previous, "trim", "0.2");
    reject(NULL, previous, "deactivate");
    const char *stages[] = {"trim", "eq", "graphic", "ir"};
    for (size_t i = 0; i < G_N_ELEMENTS(stages); i++) reject(NULL, route, stages[i], "on");
    g_autofree char *path = current_links();
    apply(route, "eq", BANDS);
    g_autofree char *pending = control(ARGS(controller, route, "verify"), 1, "start playback");
    assert(strstr(pending, "check=pending"));
    analytic_eq(rate);
    downstream(route, rate, TONE);
    install_room(route, rate);
    if (rate == 48000) {
        rejections(route);
        g_free(impulse(rate, cold));
    }
    downstream(route, rate, BOTH);
    apply(route, "eq", "off");
    downstream(route, rate, REVERB);
    apply(route, "eq", "on");
    apply(route, "trim", "0.25");
    apply(route, "bypass");
    apply(route, "trim", "off");
    downstream(route, rate, DRY);
    apply(route, "restore");
    downstream(route, rate, BOTH);
    if (rate == 48000) {
        pid_t owner = host_pid();
        idle((pid_t[]){s.server, s.policy, owner}, 3, 3);
        printf("  Host private: %d KiB\n", private_kib(owner));
        failures(route, cold);
    }
    same_links(path);
    deactivate_clean(route);
    return route;
}

static void unsupported_rate(void)
{
    g_autofree char *route = activate();
    payload(32000);
    Playback p = playback(32000, EFFECT, true, TRACKS);
    g_autofree char *status = ctl("status");
    assert(strstr(status, "target_rate=32000 "));
    g_autofree char *streams = RUN(controller, "streams");
    assert(g_regex_match_simple("^unknown\t\t[^\t\r\n]+\n\\z", streams, 0, 0));
    reject("unsupported or unknown destination rate", route, "crossfeed", "default");
    reject("unsupported or unknown destination rate", route, "limiter", "on");
    reject(NULL, route, "eq", BANDS);
    reject(NULL, route, "graphic", GRAPHIC);
    matched(route, 0, "bypass");
    finish_playback(p);
    g_free(verify_payload(32000, DRY));
    deactivate(route);
    puts("Unsupported active rate rejected; dry bypass verified");
}

int main(void)
{
    test_init();
    g_autofree char *version = RUN("env", "-i", controller, "--version");
    EQ(version, "tonewoodctl " APP_VERSION "\n");
    Session s = session(48000);
    defaults(NULL, NULL, false);
    measure(48000, SINK, true, 1);
    idle((pid_t[]){s.server, s.policy}, 2, 3);
    g_autofree Impulse *cold = footprint(s);
    g_autofree char *first = explicit_route();
    g_autofree char *previous = combined(s, first, 48000, cold);
    foreign();
    recovery(s.server);
    end_session(s);
    s = session(44100);
    g_free(combined(s, previous, 44100, NULL));
    end_session(s);
    s = session(32000);
    unsupported_rate();
    end_session(s);
    silent_failure("cannot connect", ARGS(controller, "streams"));
}
