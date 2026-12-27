/* Live trim and master switches, interrupted edits and publication failures. */
#include "eq.h"
#include <sys/inotify.h>
#include <sys/wait.h>

#define SELECTION RUNTIME "/selection"
#define CANDIDATE RUNTIME "/selection.next"
#define IRS RUNTIME "/ir-*"
#define EPS 1e-6

static char *trimmed_route(int quantum)
{
    char *route = activate();
    if (quantum) force_clock("quantum", quantum);
    g_autofree char *report = ctl(route, "trim", "0.25");
    assert(strstr(report, "headroom=unverified"));
    return route;
}

static void mismatch(const char *route, const char *extra)
{
    g_autofree char *report = control(ARGS(controller, route, "verify"), 1, NULL);
    if (!strstr(report, "check=mismatch") || (extra && !strstr(report, extra)))
        g_error("Expected mismatch %s in %s", extra ? extra : "", report);
}

static void stop_player(pid_t play)
{
    stop(play);
    WAIT(3, is_routed());
}

static void no_candidate(void)
{
    assert(access(CANDIDATE, F_OK) < 0 && errno == ENOENT);
}

static Json *volumes(void)
{
    g_autoptr(Json) g = graph();
    Json *settings = json_object_new_object();
    const char *names[] = { SINK, EFFECT, OUT };
    for (size_t i = 0; i < G_N_ELEMENTS(names); i++) {
        Json *props = at(node(g, names[i]), "/info/params/Props");
        assert(props);
        Json *values = json_object_new_object();
        EACH_OBJECT(props, prop) {
            json_object_object_foreach(prop, key, value) {
                if (strcasestr(key, "volume") || strcasestr(key, "mute"))
                    json_object_object_add(values, key, json_object_get(value));
            }
        }
        assert(json_object_object_length(values));
        json_object_object_add(settings, names[i], values);
    }
    return settings;
}

static void same_volumes(Json *original)
{
    g_autoptr(Json) current = volumes();
    assert(json_object_equal(original, current));
}

static const Frame dc = { .125f, -.0625f };

static void write_dc(int count)
{
    g_autofree Frame *data = g_new(Frame, count);
    for (int i = 0; i < count; i++) data[i] = dc;
    write_frames(data, count);
}

static Playback play_dc(int rate)
{
    return playback(rate, EFFECT, true, ARGS("in.raw"));
}

/* Check channel tracking over the entire capture, not just the measurement window.
 * The lost-IR case instead checks each channel's gain independently. */
static Frame *finish_dc(Playback p, double threshold, size_t count, bool paired)
{
    finish_playback(p);
    size_t n, onset = 0;
    g_autofree Frame *data = recording(&n);
    if (paired)
        for (size_t i = 0; i < n; i++) assert(data[i].l == -2 * data[i].r);
    while (onset < n && data[onset].l <= threshold) onset++;
    size_t start = onset + p.rate / 8;
    assert(start + count <= n);
    return g_memdup2(data + start, count * sizeof *data);
}

typedef struct {
    double min, max, peak;
    int up, down;
    bool up_after_down;
} Levels;

static Levels levels(const Frame *samples, int count)
{
    Levels s = { .min = samples[0].l, .max = samples[0].l };
    for (int i = 1; i < count; i++) {
        double x = samples[i].l, step = x - samples[i-1].l;
        s.min = fmin(s.min, x);
        s.max = fmax(s.max, x);
        s.peak = fmax(s.peak, fabs(step));
        if (step > EPS) {
            s.up++;
            if (s.down) s.up_after_down = true;
        } else if (step < -EPS) s.down++;
    }
    return s;
}

static void ramps(int rate, int quantum)
{
    Session s = session(rate);
    g_autofree char *route = trimmed_route(quantum);
    g_autoptr(Json) original = volumes();
    write_dc(2 * rate);
    Playback p = play_dc(rate);
    g_usleep(300000);
    const char *values[] = { "off", "on", "0.5" };
    for (size_t i = 0; i < G_N_ELEMENTS(values); i++) {
        check_match(ARGS(controller, route, "trim", values[i]), i ? 4 : 0, "headroom=unity-or-less");
        g_usleep(170000);
    }
    int count = 7 * rate / 4 - rate / 8;
    g_autofree Frame *samples = finish_dc(p, .01, count, true);
    Levels l = levels(samples, count);
    assert(samples[0].l == .03125 && samples[count-1].l == .0625 && l.max == .125);
    int steps = l.up + l.down;
    printf("  %d Hz, quantum %d: %d steps, peak %.7f FS\n", rate, quantum, steps, l.peak);
    assert(abs(steps - 3 * (rate / 50)) <= 3 && l.peak < .00011 && l.min == .03125);
    same_volumes(original);
    deactivate(route);
    end_session(s);
}

/* The envelope belongs on the private output leg, after all effects. Neither
 * sink's volume controls participate. A literal null removes the test graph. */
static void envelope(const char *stage)
{
    g_autoptr(Json) g = graph();
    g_autofree char *id = g_strdup_printf("%d", id_of(node(g, OUT)));
    g_autoptr(Json) value = stage ? json_object_new_string(stage) : NULL;
    g_autofree char *props = g_strdup_printf("{\"params\":[\"audioconvert.filter-graph.0\",%s]}",
        value ? json_object_to_json_string_ext(value, JSON_C_TO_STRING_PLAIN) : "null");
    DO("pw-cli", "set-param", id, "Props", props);
}

static void ramp(double start, double stop)
{
    /* PipeWire 1.6.12 starts the accumulator at zero and clamps literal controls
     * to zero. Drive a unit ramp from Notify ports, then scale it for both legs. */
    g_autofree char *stage = g_strdup_printf(
        "{\"nodes\":["
        "{\"type\":\"builtin\",\"label\":\"linear\",\"name\":\"seconds\",\"control\":{\"Add\":0.02}},"
        "{\"type\":\"builtin\",\"label\":\"linear\",\"name\":\"unit\",\"control\":{\"Add\":1.0}},"
        "{\"type\":\"builtin\",\"label\":\"ramp\",\"name\":\"clock\"},"
        "{\"type\":\"builtin\",\"label\":\"linear\",\"name\":\"fade\",\"control\":{\"Mult\":%.9g,\"Add\":%.9g}},"
        "{\"type\":\"builtin\",\"label\":\"mult\",\"name\":\"left\"},"
        "{\"type\":\"builtin\",\"label\":\"mult\",\"name\":\"right\"}],"
        "\"links\":[{\"output\":\"seconds:Notify\",\"input\":\"clock:Duration (s)\"},"
        "{\"output\":\"unit:Notify\",\"input\":\"clock:Stop\"},{\"output\":\"clock:Out\",\"input\":\"fade:In\"},"
        "{\"output\":\"fade:Out\",\"input\":\"left:In 2\"},{\"output\":\"fade:Out\",\"input\":\"right:In 2\"}],"
        "\"inputs\":[\"left:In 1\",\"right:In 1\"],\"outputs\":[\"left:Out\",\"right:Out\"]}", stop - start, start);
    envelope(stage);
    g_usleep(60000);
}

enum { FRAMES = 42000 }; /* 6000..48000 after onset at 48 kHz */

static void switch_chain(const char *route, const char *action, double floor)
{
    bool restore = !strcmp(action, "restore"), fade = !isnan(floor);
    Playback p = play_dc(48000);
    g_usleep(400000);
    if (fade) ramp(1, floor);
    matched(route, restore ? 5 : 0, action);
    if (fade) {
        ramp(floor, 1);
        envelope(NULL);
    }
    g_autofree Frame *samples = finish_dc(p, .001, FRAMES, true);
    Levels l = levels(samples, FRAMES);
    double dry = dc.l, wet = dry / 8;
    assert(fabs(samples[0].l - (restore ? dry : wet)) < EPS);
    assert(fabs(samples[FRAMES-1].l - (restore ? wet : dry)) < EPS);
    assert(l.min >= 0 && l.max <= dry);
    int dip = 0, zeros = 0;
    for (int i = 0; i < FRAMES; i++) {
        double x = samples[i].l;
        /* A multi-slot switch may expose trim alone for one quantum. */
        if (!fade) assert(fabs(x - wet) < EPS || fabs(x - dry) < EPS || fabs(x - dry / 4) < EPS);
        dip += x < wet - EPS;
        zeros += x == 0;
    }
    printf("  %s floor=%g: step %.7f FS, min %.7f, %.2f ms below wet level, %d zero frames\n",
           action, floor, l.peak, l.min, dip / 48., zeros);
    if (fade) {
        assert(fabs(l.min - wet * floor) < EPS && (zeros == 0) == (floor > 0));
        assert(l.peak < .002);
    } else assert(l.peak >= .093749 && l.peak <= .109376);
}

static void trim_ramps(const char *route)
{
    Playback p = play_dc(48000);
    g_usleep(300000);
    apply(route, "trim", "off");
    g_usleep(200000);
    matched(route, 5, "trim", "on");
    g_autofree Frame *samples = finish_dc(p, .001, FRAMES, true);
    Levels l = levels(samples, FRAMES);
    assert(l.min >= .015625 - EPS && l.max <= .0625 + EPS);
    assert(abs(l.up - 960) <= 1 && abs(l.down - 960) <= 1 && !l.up_after_down);
    assert(l.peak < .00005);
    printf("  Trim only: %d up / %d down, max step %.7f FS, no dip\n", l.up, l.down, l.peak);
}

static void lost_attenuation(const char *route)
{
    Playback p = play_dc(48000);
    g_usleep(350000);
    change_graph(3, "{\"nodes\":[{\"type\":\"builtin\",\"name\":\"left\",\"label\":\"convolver\","
                    "\"config\":{\"filename\":\"/tmp/absent.wav\",\"channel\":0}},"
                    "{\"type\":\"builtin\",\"name\":\"right\",\"label\":\"convolver\","
                    "\"config\":{\"filename\":\"/tmp/absent.wav\",\"channel\":1}}],"
                    "\"inputs\":[\"left:In\",\"right:In\"],\"outputs\":[\"left:Out\",\"right:Out\"]}");
    mismatch(route, "observed=4 unknown=0 check=mismatch");
    g_usleep(200000);
    matched(route, 5, "restore");
    g_autofree Frame *samples = finish_dc(p, .001, FRAMES, false);
    for (int ch = 0; ch < 2; ch++) {
        int doubled = 0;
        for (int i = 0; i < FRAMES; i++) {
            double gain = ch ? samples[i].r / dc.r : samples[i].l / dc.l;
            assert(fabs(gain - .125) < EPS || fabs(gain - .25) < EPS);
            if (!i || i == FRAMES-1) assert(fabs(gain - .125) < EPS);
            doubled += gain > .24;
        }
        assert(doubled > 6000);
    }
    puts("  Lost IR: gain doubled from 0.125 to 0.25, trim survived; restored 0.125");
}

static void transitions(void)
{
    Session s = session(48000);
    g_autofree char *route = trimmed_route(0);
    room(route, &(Tap){16384, 16384}, 1);
    write_dc(60000);
    g_autoptr(Json) original = volumes();
    const double floors[] = { NAN, 0, 1. / 128 };
    for (size_t i = 0; i < G_N_ELEMENTS(floors); i++) {
        switch_chain(route, "bypass", floors[i]);
        switch_chain(route, "restore", floors[i]);
        same_volumes(original);
    }
    trim_ramps(route);
    lost_attenuation(route);
    same_volumes(original);
    deactivate(route);
    end_session(s);
}

/* Include hidden staging files and compare the binary IR as well as the selection. */
static GHashTable *runtime_files(void)
{
    GHashTable *files = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)g_bytes_unref);
    g_autoptr(GDir) dir = g_dir_open(RUNTIME, 0, NULL);
    assert(dir);
    const char *name;
    while ((name = g_dir_read_name(dir))) {
        char *path = g_build_filename(RUNTIME, name, NULL);
        g_hash_table_insert(files, path, read_bytes(path));
    }
    return files;
}

static void same_runtime(GHashTable *before)
{
    g_autoptr(GHashTable) after = runtime_files();
    assert(g_hash_table_size(after) == g_hash_table_size(before));
    GHashTableIter iter;
    gpointer path, original;
    g_hash_table_iter_init(&iter, before);
    while (g_hash_table_iter_next(&iter, &path, &original)) {
        GBytes *current = g_hash_table_lookup(after, path);
        assert(current && g_bytes_equal(original, current));
    }
}

static void guard(const char *action, const char *expected)
{
    g_autofree char *reply = RUN(controller, "bypass-guard", action);
    EQ(reply, expected);
}

/* Wait for downstream frames, not a command-duration estimate. Check a settled
 * block, or every frame since the previous block when no change is allowed. */
static size_t steady_dc(double gain, size_t first)
{
    struct stat st;
    assert(!stat("out.raw", &st));
    size_t end = st.st_size / sizeof(Frame) + WINDOW;
    WAIT(3, !stat("out.raw", &st) && st.st_size / sizeof(Frame) >= end);
    size_t n;
    g_autofree Frame *samples = recording(&n);
    assert(first < end && end <= n);
    for (size_t i = first ? first : end - 1024; i < end; i++)
        if (fabs(samples[i].l - dc.l * gain) > TOLERANCE || fabs(samples[i].r - dc.r * gain) > TOLERANCE)
            g_error("Frame %zu: expected gain %g, got %g/%g", i, gain, samples[i].l, samples[i].r);
    return end;
}

static void refused(const char *key, bool bypassed, double gain)
{
    g_autoptr(GHashTable) before = runtime_files();
    g_autofree char *checkpoint = one_file("/tmp/.config/tonewood/outputs/*/last.conf");
    g_autofree char *dir = g_path_get_dirname(checkpoint);
    /* A stage followed by cleanup or an identical re-publication must fail too. */
    int fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    unsigned writes = IN_CREATE | IN_DELETE | IN_MOVE | IN_MODIFY;
    assert(fd >= 0 && inotify_add_watch(fd, RUNTIME, writes) >= 0 && inotify_add_watch(fd, dir, writes) >= 0);
    size_t first = steady_dc(gain, 0);
    if (!bypassed) reject("pause playback", key, "bypass");
    reject("pause playback", key, "restore");
    steady_dc(gain, first);
    char events[4096];
    assert(read(fd, events, sizeof events) < 0 && errno == EAGAIN && !close(fd));
    same_runtime(before);
    expect("bypass", bypassed ? "1" : "0");
}

static Playback guard_play(int rate, bool follow, const char *key, int mask)
{
    Playback p = playback(rate, EFFECT, true, NULL);
    if (follow) snapshot_free(observed("ready", NULL, NULL));
    matched(key, mask, "verify");
    return p;
}

static void guard_pause(Playback p, bool follow, const char *key, const char *action)
{
    g_autofree char *path = live_path(EFFECT, p.rate);
    EQ(path, p.path);
    g_free(p.path);
    stop(p.recorder);
    stop(p.player);
    if (follow) snapshot_free(observed("pending", NULL, NULL));
    else WAIT(3, is_routed());
    if (action) {
        g_autofree char *report = ctl(key, action);
        assert(strstr(report, "check=pending"));
        no_candidate();
    }
}

static void guarded_switches(int rate, const char *key, bool follow)
{
    const double eq = pow(10., -6. / 20), wet = 1.5 * eq;
    g_autoptr(Json) original = volumes();
    guard("status", "enabled\n");
    Playback p = guard_play(rate, follow, key, 3);
    refused(key, false, wet);
    matched(key, 3, "verify");
    guard_pause(p, follow, key, "bypass");

    p = guard_play(rate, follow, key, 0);
    refused(key, true, 1);
    matched(key, 0, "verify");
    guard_pause(p, follow, key, "restore");

    p = guard_play(rate, follow, key, 3);
    steady_dc(wet, 0);
    /* Zero mix retains the IR. Both EQ layers share one graph; trim and limiter
     * don't count for admission but must disappear and return with that graph. */
    matched(key, 2, "ir-mix", "0");
    matched(key, 6, "trim", ".5");
    matched(key, 38, "limiter", "-1");
    /* An unsafe preference must not silently grant even a simple live switch. */
    const char *guard_path = "/tmp/.config/tonewood/bypass-guard";
    assert(!chmod(guard_path, 0644));
    refused(key, false, eq / 2);
    assert(!chmod(guard_path, 0600));
    matched(key, 0, "bypass");
    expect("graphic", "1");
    expect("ir", "1");
    expect("ir_mix", "0");
    steady_dc(1, 0);
    matched(key, 38, "restore");
    steady_dc(eq / 2, 0);

    /* Kill a reapply before commit: matching controls alone are not sufficient. */
    interrupt_edit(key, "restore", NULL);
    g_autofree char *report = control(ARGS(controller, key, "verify"), 1, NULL);
    assert(strstr(report, "observed=38 unknown=0 check=matched recovery=required"));
    refused(key, false, eq / 2);
    expect("recovery", "1");
    guard_pause(p, follow, key, "restore");

    p = guard_play(rate, follow, key, 38);
    steady_dc(eq / 2, 0);
    /* An unrecognised graph is unsafe even when every selected control matches. */
    change_graph(1, "{\"type\":\"builtin\",\"name\":\"foreign\",\"label\":\"linear\",\"control\":{\"Mult\":0.5}}");
    refused(key, false, eq / 4);
    mismatch(key, "observed=38 unknown=1 check=mismatch");
    change_graph(1, NULL);
    change_graph(6, NULL);
    refused(key, false, eq);
    mismatch(key, "observed=34 unknown=0 check=mismatch");
    guard("disable", "disabled\n");
    matched(key, 38, "restore");
    matched(key, 6, "limiter", "off");
    matched(key, 2, "trim", "off");
    matched(key, 3, "ir-mix", "100");
    matched(key, 0, "bypass");
    steady_dc(1, 0);
    matched(key, 3, "restore");
    steady_dc(wet, 0);
    same_volumes(original);
    guard_pause(p, follow, key, NULL);
    printf("  %d Hz %s: guarded switches, interrupted reapply, lost trim and disabled live recovery passed\n",
           rate, follow ? "Follow" : "fixed");
}

static void bypass_guard(int rate)
{
    Session s = session(rate);
    write_dc(20 * rate);
    guard("status", "disabled\n");
    g_autofree char *fixed = activate();
    apply(fixed, "eq", "-6@pk:1000:0:1");
    apply(fixed, "graphic", "flat");
    /* The IR alone boosts DC above both dry and the complete chain. */
    const Tap taps[] = { {24576, 24576}, {24576, 24576} };
    write_wav(ROOM, rate, taps, G_N_ELEMENTS(taps));
    apply(fixed, "ir", ROOM);
    assert(!unlink(ROOM));
    guard("enable", "enabled\n");
    guarded_switches(rate, fixed, false);
    deactivate(fixed);

    /* Follow must recall the same two-graph checkpoint while detached. */
    guard("enable", "enabled\n");
    g_autofree char *route = ctl("follow");
    g_autoptr(Snapshot) idle = observed("pending", NULL, NULL);
    guarded_switches(rate, field(idle, "binding"), true);
    deactivate(route);
    end_session(s);
}

static const Tap replacement = {8192, 16384};

static void publication(const char *route)
{
    const char *unrelated = RUNTIME "/ir-ABCDEF";
    write_text(unrelated, "unrelated");
    const char *actions[] = { "bypass", "restore" };
    for (size_t i = 0; i < G_N_ELEMENTS(actions); i++) {
        g_autofree char *old = setting("impulse");
        assert(old && *old);
        g_autofree char *path = g_build_filename(RUNTIME, old, NULL);
        g_autoptr(GString) candidate = g_string_new_take(read_text(SELECTION));
        assert(g_string_replace(candidate, old, "ir-ABCDEF", 0));
        g_string_append(candidate, "ir_mix = 101\n");
        write_text(CANDIDATE, candidate->str);
        assert(!chmod(CANDIDATE, 0600));
        expect("recovery", "1");
        reject("incomplete", route, "trim", "0.5");
        apply(route, actions[i]);
        no_candidate();
        expect("recovery", "0");
        g_autofree char *kept = read_text(unrelated);
        EQ(kept, "unrelated");
        assert(g_file_test(path, G_FILE_TEST_IS_REGULAR));
        apply(route, "trim", "0.25");
    }
    assert(!unlink(unrelated) && !mkdir(CANDIDATE, 0700));
    reject("could not retire", route, "restore");
    expect("recovery", "1");
    assert(!rmdir(CANDIDATE));

    apply(route, "save", "Room");
    apply(route, "bypass");
    write_wav(ROOM, 48000, &replacement, 1);
    g_autoptr(GHashTable) before = runtime_files();
    const char *edits[][2] = { { "ir", ROOM }, { "load", "Room" } };
    for (size_t i = 0; i < G_N_ELEMENTS(edits); i++) {
        g_auto(Result) failed = command(ARGS("env", "FAIL_SELECTION=1", BIN "interrupt", route,
                                             edits[i][0], edits[i][1]), 5);
        assert(failed.status == 1 && strstr(failed.err, "could not publish"));
        same_runtime(before);
    }
    assert(!unlink(ROOM));
    apply(route, "restore");
    puts("  Malformed and unremovable markers, bypassed IR and preset publication failure passed");
}

static void ir_recovery(void)
{
    Session s = session(48000);
    g_autofree char *route = trimmed_route(0);
    room(route, &(Tap){16384, 8192}, 1);
    g_autofree char *original = one_file(IRS);
    publication(route);
    pid_t play = busy_player();
    g_autoptr(Json) before = graph();
    g_autofree char *path = link_signature(before);
    write_wav(ROOM, 48000, &replacement, 1);
    interrupt_edit(route, "ir", ROOM);
    assert(!unlink(ROOM));
    assert(file_count(IRS) == 2);
    mismatch(route, NULL);
    matched(route, 5, "restore");
    g_autofree char *restored = one_file(IRS);
    EQ(restored, original);
    interrupt_edit(route, "bypass", NULL);
    mismatch(route, "observed=0 unknown=0 check=mismatch");
    apply(route, "bypass");
    interrupt_edit(route, "restore", NULL);
    mismatch(route, NULL);
    apply(route, "restore");
    matched(route, 5, "verify");
    assert(waitpid(play, NULL, WNOHANG) == 0);
    g_autoptr(Json) after = graph();
    g_autofree char *current = link_signature(after);
    EQ(current, path);
    stop_player(play);
    g_free(impulse(48000, &(Impulse){ .l = {.125}, .r = {.0625} }));
    g_autoptr(GHashTable) files = runtime_files();
    assert(g_hash_table_size(files) == 3 && g_hash_table_contains(files, original) &&
           g_hash_table_contains(files, SELECTION) && g_hash_table_contains(files, RUNTIME "/owner"));
    puts("  Interrupted IR, bypass and restore: original links, impulse and runtime files retained");
    deactivate(route);
    end_session(s);
}

static bool progress_lost(bool rate_change)
{
    g_autoptr(Json) g = graph();
    if (!rate_change) return node(g, EFFECT) && !running(g, EFFECT);
    Json *formats = at(node(g, SINK), "/info/params/Format");
    if (formats) {
        EACH_OBJECT(formats, fmt)
            if (at(fmt, "/rate") && number(fmt, "/rate") == 44100) return true;
    }
    return false;
}

static void lost_progress(bool rate_change)
{
    Session s = session(48000);
    g_autofree char *route = trimmed_route(0);
    g_autoptr(GBytes) before = read_bytes(SELECTION);
    pid_t play = busy_player();
    pid_t client = START("env", "STOP_AFTER_RAMP=1", BIN "interrupt", route, "trim", "0.5");
    g_autofree char *status = g_strdup_printf("/proc/%d/status", client);
    WAIT(3, file_contains(status, "State:\tT"));
    if (rate_change) force_clock("rate", 44100);
    else stop(play);
    WAIT(3, progress_lost(rate_change));
    assert(!kill(client, SIGCONT) && finish(client, 4) == 1);
    g_autoptr(GBytes) after = read_bytes(SELECTION);
    assert(g_bytes_equal(before, after));
    g_autofree char *report = ctl("status");
    assert(strstr(report, "recovery=required"));
    if (rate_change) stop(play);
    WAIT(3, is_routed());
    apply(route, "restore");
    no_candidate();
    printf("  Rejected unfinished ramp after %s\n", rate_change ? "rate change" : "playback stopped");
    deactivate(route);
    end_session(s);
}

static void trim_recovery(void)
{
    Session s = session(48000);
    g_autofree char *route = trimmed_route(0);
    pid_t play = busy_player();
    interrupt_edit(route, "trim", "0.5");
    g_autoptr(Json) g = graph();
    assert(param(node(g, EFFECT), "fade:Mult"));
    mismatch(route, "headroom=unverified");
    matched(route, 4, "restore");
    stop_player(play);
    measure(48000, EFFECT, true, .25);
    puts("  Killed with temporary graph installed: restored original static gain");
    deactivate(route);
    end_session(s);
}

static void no_profiler(void)
{
    const char *fragment = ".config/pipewire/pipewire.conf.d/no-profiler.conf";
    write_text(fragment, "context.properties = { module.profiler = false }");
    Session s = session(48000);
    g_autofree char *route = trimmed_route(0);
    g_autoptr(Json) g = graph();
    EACH_OBJECT(g, obj) assert(!kind(obj, "Profiler"));
    pid_t play = busy_player();
    reject(NULL, route, "trim", "off");
    matched(route, 4, "verify");
    no_candidate();
    stop_player(play);
    apply(route, "trim", "off");
    puts("  No profiler: refused live transition, accepted idle edit");
    deactivate(route);
    end_session(s);
    assert(!unlink(fragment));
}

int main(void)
{
    test_init();
    ramps(48000, 512);
    ramps(44100, 128);
    trim_recovery();
    no_profiler();
    lost_progress(false);
    lost_progress(true);
    ir_recovery();
    transitions();
    bypass_guard(44100);
    bypass_guard(48000);
    return 0;
}
