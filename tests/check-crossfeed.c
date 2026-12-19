/* Production crossfeed against the independent libbs2b reference. */
#include "eq.h"
#include <fcntl.h>
#include <sys/wait.h>

static void check(int rate, const char *profile, const char *mode)
{
    printf("  %d Hz %s (%s): ", rate, profile, mode);
    fflush(stdout);
    g_assert_cmpint(finish(start_cmd(NULL, "in.raw", ARGS(BIN "crossfeed", mode)), 2), ==, 0);
    capture(rate, EFFECT, false);
    g_autofree char *hz = g_strdup_printf("%d", rate);
    int fd = open("out.raw", O_RDONLY);
    assert(fd >= 0);
    pid_t pid = spawn_fds(fd, 1, 2, ARGS(BIN "crossfeed", mode, hz, profile));
    close(fd);
    g_assert_cmpint(finish(pid, 2), ==, 0);
}

static void selected(bool enabled, const char *profile, const char *const extra[])
{
    g_autoptr(Snapshot) s = snapshot();
    EQ(field(s, "crossfeed"), enabled ? "1" : "0");
    EQ(field(s, "crossfeed_profile"), profile);
    for (size_t i = 0; extra && extra[i]; i += 2) EQ(field(s, extra[i]), extra[i + 1]);
}

#define FLAG "crossfeed_enabled=1\n"
#define CMOY "crossfeed_profile=cmoy\n"

static void rejections(const char *route)
{
    g_autofree char *before = NULL, *after = NULL;
    size_t n, m;
    assert(g_file_get_contents(RUNTIME "/selection", &before, &n, NULL));
    reject(NULL, route, "crossfeed");
    reject(NULL, route, "crossfeed", "on", "cmoy");
    const char *bad[] = { "", "1", "CMOY", "jmeier ", " default", "on\n", "700:45", "unknown" };
    for (size_t i = 0; i < G_N_ELEMENTS(bad); i++) reject(NULL, route, "crossfeed", bad[i]);

    g_autofree char *saved = read_text(PRESETS "/Enabled.conf");
    const char *invalid[] = { FLAG, CMOY, CMOY FLAG, FLAG CMOY CMOY,
                             "crossfeed_enabled=2\n" CMOY, FLAG "crossfeed_profile=on\n" };
    for (size_t i = 0; i < G_N_ELEMENTS(invalid); i++) {
        g_autoptr(GString) broken = g_string_new(saved);
        assert(g_string_replace(broken, FLAG CMOY, invalid[i], 0) == 1);
        write_text(PRESETS "/broken.conf", broken->str);
        assert(!chmod(PRESETS "/broken.conf", 0600));
        reject(NULL, route, "load", "broken");
    }
    assert(!unlink(PRESETS "/broken.conf"));
    assert(g_file_get_contents(RUNTIME "/selection", &after, &m, NULL));
    g_assert_cmpmem(before, n, after, m);
    assert(access(RUNTIME "/selection.next", F_OK) && errno == ENOENT);
    g_autoptr(GString) legacy = g_string_new(saved);
    assert(g_string_replace(legacy, FLAG CMOY, "", 0) == 1);
    write_text(PRESETS "/Legacy.conf", legacy->str);
    assert(!chmod(PRESETS "/Legacy.conf", 0600));
}

static void presets(void)
{
    Session s = session(48000);
    g_autofree char *route = activate();
    selected(false, "default", NULL);
    apply(route, "crossfeed", "on");
    selected(true, "default", NULL);
    apply(route, "crossfeed", "cmoy");
    apply(route, "save", "Enabled");
    apply(route, "crossfeed", "jmeier");
    selected(true, "jmeier", ARGS("preset_modified", "1"));
    apply(route, "crossfeed", "off");
    reject(NULL, route, "recall");
    apply(route, "save", "Disabled");
    assert(file_contains(PRESETS "/Disabled.conf", "crossfeed_enabled=0\ncrossfeed_profile=jmeier\n"));
    apply(route, "bypass");
    rejections(route);
    apply(route, "load", "Enabled");
    selected(true, "cmoy", ARGS("bypass", "1"));
    apply(route, "load", "Legacy");
    selected(false, "default", ARGS("preset_modified", "0", "crossfeed_set", "0"));
    apply(route, "crossfeed", "on");
    selected(true, "default", ARGS("preset_modified", "1"));
    apply(route, "crossfeed", "off");
    selected(false, "default", ARGS("preset_modified", "0", "crossfeed_set", "1"));
    apply(route, "crossfeed", "cmoy");
    apply(route, "crossfeed", "off");
    selected(false, "cmoy", ARGS("preset_modified", "1"));
    apply(route, "load", "Disabled");
    selected(false, "jmeier", ARGS("preset_modified", "0"));
    apply(route, "restore");
    measure(48000, EFFECT, false, 1);
    apply(route, "crossfeed", "on");
    selected(true, "jmeier", ARGS("preset_modified", "1"));
    check(48000, "jmeier", "plain");
    apply(route, "bypass");
    apply(route, "load", "Enabled");
    selected(true, "cmoy", ARGS("preset_modified", "0"));
    measure(48000, EFFECT, false, 1);
    apply(route, "restore");
    deactivate(route);

    g_autofree char *key = destination(), *resumed = ctl("resume", "--device", key);
    selected(true, "cmoy", ARGS("bypass", "0"));
    check(48000, "cmoy", "hot");
    deactivate(resumed);
    end_session(s);
    puts("  Rejections, disabled and legacy presets, bypass and fixed resume passed");
}

static void live(void)
{
    Session s = session(48000);
    g_autofree char *route = activate();
    pid_t play = busy_player();
    g_autoptr(Json) before = graph();
    g_autofree char *path = link_signature(before);
    const char *spec[] = { "on", "cmoy", "jmeier", "off", "on" };
    for (size_t i = 0; i < G_N_ELEMENTS(spec); i++) {
        int mask = strcmp(spec[i], "off") ? 16 : 0;
        matched(route, mask, "crossfeed", spec[i]);
        check_match(ARGS(controller, route, "verify"), mask, mask ? "headroom=review" : "headroom=unity-or-less");
    }
    apply(route, "trim", "0.5");
    apply(route, "eq", "pk:1000:0:1");
    room(route, &(Tap){16384, 8192}, 1);
    /* Unlike a swap, inverting one side does not commute with crossfeed. */
    apply(route, "stereo", "100:0:0:0:0:1:0");
    apply(route, "crossfeed", "cmoy");
    matched(route, 31, "verify");
    change_graph(2, NULL);
    g_autofree char *report = control(ARGS(controller, route, "verify"), 1, NULL);
    assert(strstr(report, "observed=15 unknown=0 check=mismatch"));
    matched(route, 31, "restore");
    matched(route, 0, "bypass");
    assert(waitpid(play, NULL, WNOHANG) == 0);
    g_autoptr(Json) after = graph();
    g_autofree char *current = link_signature(after);
    EQ(path, current);
    stop(play);
    WAIT(3, is_routed());
    apply(route, "restore");
    check(48000, "cmoy", "chain");
    deactivate(route);
    end_session(s);
}

static void cost(void)
{
    Session s = session(48000);
    g_autofree char *route = activate();
    force_clock("quantum", 512);
    pid_t host = host_pid();
    const char *spec[] = { "off", "default" };
    for (size_t i = 0; i < G_N_ELEMENTS(spec); i++) {
        printf("Crossfeed %s:\n", spec[i]);
        apply(route, "crossfeed", spec[i]);
        pid_t play = busy_player();
        matched(route, strcmp(spec[i], "off") ? 16 : 0, "verify");
        driver(48000, 512);
        playing_cost(host);
        stop(play);
        idle(&host, 1, 3);
    }
    /* Keep FR bleed out of the direct FL timing marks in both runs. */
    apply(route, "stereo", "100:100:0:0:0:0:0");
    g_autofree char *raw = RUN(BIN "crossfeed", "kernel", "48000", "default");
    double kernel[256];
    char *p = raw;
    for (size_t i = 0; i < G_N_ELEMENTS(kernel); i++) {
        char *end;
        kernel[i] = g_ascii_strtod(p, &end);
        assert(end != p && isfinite(kernel[i]));
        p = end;
    }
    assert(!*g_strstrip(p));
    int wet = latency(48000, kernel, G_N_ELEMENTS(kernel));
    apply(route, "crossfeed", "off");
    int dry = latency(48000, (double[]){1}, 1);
    printf("  Added by crossfeed: %d frames\n", wet - dry);
    g_assert_cmpint(wet, ==, dry);
    deactivate(route);
    end_session(s);
}

int main(int argc, char **argv)
{
    test_init();
    if (argc == 2 && !strcmp(argv[1], "--cost")) {
        cost();
        return 0;
    }
    if (argc != 1 && (argc != 2 || strcmp(argv[1], "--audio"))) {
        fputs("usage: sh tests/run-isolated crossfeed [--audio | --cost]\n", stderr);
        return 1;
    }
    const int rates[] = { 48000, 44100 };
    const char *profiles[] = { "default", "cmoy", "jmeier" };
    for (size_t i = 0; i < G_N_ELEMENTS(rates); i++) {
        Session s = session(rates[i]);
        g_autofree char *route = activate();
        for (size_t j = 0; j < G_N_ELEMENTS(profiles); j++) {
            apply(route, "crossfeed", profiles[j]);
            check(rates[i], profiles[j], "plain");
        }
        deactivate(route);
        end_session(s);
    }
    if (argc == 1) {
        presets();
        live();
    }
}
