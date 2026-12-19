/* Stereo sample limiter: whole-stream reference, storage and live recovery. */
#include "plugin-cost.h"

#define MODULE BIN "sample-limiter.so"
#define MISSING "private sample limiter unavailable"

static void audio(int rate, const char *db, const char *width)
{
    g_assert_cmpint(finish(start_cmd(NULL, "in.raw", ARGS(BIN "peak")), 2), ==, 0);
    capture(rate, EFFECT, false);
    g_autofree char *hz = g_strdup_printf("%d", rate);
    FILE *in = fopen("out.raw", "rb");
    assert(in);
    pid_t check = spawn_fds(fileno(in), STDOUT_FILENO, -1, ARGS(BIN "peak", hz, db, width));
    fclose(in);
    g_assert_cmpint(finish(check, 3), ==, 0);
}

static void selected(bool on, const char *db, bool configured)
{
    g_autoptr(Snapshot) s = snapshot();
    EQ(field(s, "limiter"), on ? "1" : "0");
    EQ(field(s, "limiter_set"), configured ? "1" : "0");
    EQ(field(s, "limiter_db"), db);
}

#define FLAG "limiter_enabled=1\n"
#define LEVEL "limiter_db=-2.4\n"
#define BAD PRESETS "/Bad.conf"

static void invalid(const char *route)
{
    g_autofree char *before = read_text(RUNTIME "/selection");
    const char *bad[] = { "", "NaN", "-inf", "0.1", "-12.1", "-2dB", " -1", "-3.45", "1e-2", "00", "-1\n" };
    for (size_t i = 0; i < G_N_ELEMENTS(bad); ++i)
        reject(NULL, route, "limiter", bad[i]);

    g_autofree char *preset = read_text(PRESETS "/Limited.conf");
    const char *broken[] = { FLAG, LEVEL, LEVEL FLAG, FLAG FLAG LEVEL, FLAG "limiter_db=1\n" };
    for (size_t i = 0; i < G_N_ELEMENTS(broken); ++i) {
        g_autoptr(GString) text = g_string_new(preset);
        assert(g_string_replace(text, FLAG LEVEL, broken[i], 0) == 1);
        write_text(BAD, text->str);
        assert(!chmod(BAD, 0600));
        reject(NULL, route, "load", "Bad");
    }
    g_autofree char *after = read_text(RUNTIME "/selection");
    EQ(before, after);
    assert(access(RUNTIME "/selection.next", F_OK) && errno == ENOENT);
    g_autoptr(GString) legacy = g_string_new(preset);
    assert(g_string_replace(legacy, FLAG LEVEL, "", 0) == 1);
    write_text(BAD, legacy->str);
    apply(route, "load", "Bad");
    selected(false, "-1.0", false);
}

static void stored(void)
{
    Session s = session(48000);
    g_autofree char *route = activate();
    selected(false, "-1.0", false);
    apply(route, "limiter", "on");
    selected(true, "-1.0", true);
    apply(route, "limiter", "-2.4");
    apply(route, "save", "Limited");
    apply(route, "limiter", "off");
    selected(false, "-2.4", true);
    expect("preset_modified", "1");
    reject(NULL, route, "recall");
    apply(route, "save", "Off");
    invalid(route);
    apply(route, "bypass");
    apply(route, "load", "Limited");
    selected(true, "-2.4", true);
    expect("bypass", "1");
    measure(48000, EFFECT, false, 1);
    apply(route, "load", "Off");
    selected(false, "-2.4", true);
    apply(route, "limiter", "on");
    apply(route, "restore");
    deactivate(route);

    g_autofree char *key = destination();
    g_autofree char *resumed = ctl("resume", "--device", key);
    selected(true, "-2.4", true);
    audio(48000, "-2.4", "1");
    deactivate(resumed);
    assert(!rename(MODULE, "hidden"));
    reject(MISSING, "resume", "--device", key);
    g_autofree char *status = ctl("status");
    EQ(status, "inactive");
    g_autofree char *dry = activate();
    reject(MISSING, dry, "limiter", "on");
    selected(false, "-1.0", false);
    measure(48000, EFFECT, false, 1);
    deactivate(dry);
    assert(!rename("hidden", MODULE));
    end_session(s);
    puts("  Invalid inputs, presets, disabled settings, bypass, startup and missing module passed");
}

static void live(void)
{
    Session s = session(48000);
    g_autofree char *route = activate();
    force_clock("quantum", 512);
    const double unity[] = { 1 };
    assert(latency(48000, unity, 1) == 0);
    apply(route, "limiter", "on");
    assert(latency(48000, unity, 1) == 0);
    pid_t play = busy_player(), pid = host_pid();
    g_autofree char *maps = g_strdup_printf("/proc/%d/maps", pid);
    g_autoptr(Json) initial = graph();
    g_autofree char *path = link_signature(initial);
    const char *values[] = { "-12", "-0.1", "0", "off", "on" };
    for (size_t i = 0; i < G_N_ELEMENTS(values); ++i) {
        int mask = !strcmp(values[i], "off") ? 0 : 32;
        matched(route, mask, "limiter", values[i]);
        matched(route, mask, "verify");
        assert(file_contains(maps, "sample-limiter.so")); /* Pinned even without a slot. */
    }
    /* Same name and ports, wrong ceiling: presence alone is not a match. */
    change_graph(0, "{\"nodes\":[{\"type\":\"ladspa\",\"plugin\":\"sample-limiter\",\"label\":\"sample_limiter\","
                    "\"name\":\"limiter\",\"control\":{\"Ceiling\":0.5}}],\"inputs\":[\"limiter:L\",\"limiter:R\"],"
                    "\"outputs\":[\"limiter:Out L\",\"limiter:Out R\"]}");
    g_autofree char *wrong = control(ARGS(controller, route, "verify"), 1, NULL);
    assert(strstr(wrong, "observed=0 unknown=1 check=mismatch"));
    matched(route, 32, "restore");
    apply(route, "trim", "0.8");
    apply(route, "eq", "pk:1300:6:1");
    room(route, &(Tap){ 16384, 8192 }, 1);
    apply(route, "crossfeed", "default");
    apply(route, "stereo", "150:0:0:0:0:0:0");
    matched(route, 63, "verify");
    matched(route, 63, "restore");
    change_graph(0, NULL);
    g_autofree char *removed = control(ARGS(controller, route, "verify"), 1, NULL);
    assert(strstr(removed, "observed=31 unknown=0 check=mismatch"));
    matched(route, 63, "restore");
    matched(route, 0, "bypass");
    matched(route, 63, "restore");
    matched(route, 0, "bypass");
    assert(waitpid(play, NULL, WNOHANG) == 0);
    g_autoptr(Json) final = graph();
    g_autofree char *after = link_signature(final);
    EQ(path, after);
    stop(play);
    WAIT(3, is_routed());
    measure(48000, EFFECT, false, 1);
    apply(route, "restore");
    idle(&pid, 1, 3);
    deactivate(route);
    end_session(s);
}

static void resume(void)
{
    Session s = session(48000);
    g_autofree char *key = destination();
    g_autofree char *route = ctl("resume", "--device", key);
    pid_t play = busy_player();
    matched(route, 63, "verify");
    assert(!rename(MODULE, "hidden"));
    matched(route, 0, "bypass");
    reject(MISSING, route, "restore");
    selected(true, "0.0", true);
    expect("bypass", "1");
    apply(route, "limiter", "off");
    matched(route, 31, "restore");
    stop(play);
    deactivate(route);
    assert(!rename("hidden", MODULE));
    end_session(s);
    puts("  Six-stage startup, bypass and recovery without the module passed");
}

int main(int argc, char **argv)
{
    test_init();
    assert(!setenv("LADSPA_PATH", "/nonexistent", 1));
    if (argc == 2 && !strcmp(argv[1], "--cost")) {
        plugin_cost("limiter", 32);
        return 0;
    }
    assert(argc == 1);
    const int rates[] = { 48000, 44100 };
    for (size_t i = 0; i < G_N_ELEMENTS(rates); ++i) {
        Session s = session(rates[i]);
        g_autofree char *route = activate();
        apply(route, "limiter", "on");
        audio(rates[i], "-1", "1");
        apply(route, "limiter", "0");
        audio(rates[i], "0", "1");
        apply(route, "limiter", "-12.0");
        apply(route, "stereo", "200:0:0:0:0:0:0");
        audio(rates[i], "-12", "2");
        deactivate(route);
        end_session(s);
    }
    stored();
    live();
    resume();
}
