/* Stereo Tools: independent matrix, delay, persistence and live recovery checks. */
#include "eq.h"
#include <fcntl.h>
#include <sys/wait.h>

#define NEUTRAL "100:0:0:0:0:0:0"
#define COMBINED "150:-25:1:0:1000:0:1"

static void check(int rate, const char *const m[4], int left, int right)
{
    printf("  %d Hz: (%s, %s, %s, %s), delays %d/%d frames: ", rate, m[0], m[1], m[2], m[3], left, right);
    fflush(stdout);
    g_assert_cmpint(finish(start_cmd(NULL, "in.raw", ARGS(BIN "stereo")), 2), ==, 0);
    capture(rate, EFFECT, false);
    g_autofree char *l = g_strdup_printf("%d", left), *r = g_strdup_printf("%d", right);
    int fd = open("out.raw", O_RDONLY);
    assert(fd >= 0);
    pid_t pid = spawn_fds(fd, 1, 2, ARGS(BIN "stereo", m[0], m[1], m[2], m[3], l, r));
    close(fd);
    g_assert_cmpint(finish(pid, 2), ==, 0);
}

static void rejections(const char *route, const char *name)
{
    g_autofree char *before = NULL, *after = NULL;
    size_t n, m;
    assert(g_file_get_contents(RUNTIME "/selection", &before, &n, NULL));
    const char *bad[] = { "", "100", "-1:0:0:0:0:0:0", "201:0:0:0:0:0:0", "100:101:0:0:0:0:0",
        "100:-101:0:0:0:0:0", "100:0:2:0:0:0:0", "100:0:0:-1:0:0:0", "100:0:0:0:20001:0:0",
        "100:0:0:0:0:2:0", "100:0:0:0:0:0:2", "0" NEUTRAL, NEUTRAL ":0", NEUTRAL "\n",
        "999999999999999999999:0:0:0:0:0:0" };
    for (size_t i = 0; i < G_N_ELEMENTS(bad); i++) reject(NULL, route, "stereo", bad[i]);

    g_autofree char *path = g_strconcat(PRESETS "/", name, ".conf", NULL);
    g_autofree char *saved = read_text(path);
    const char *settings = strstr(saved, "stereo_settings=");
    assert(settings);
    for (int i = 0; i < 4; i++) {
        g_autoptr(GString) broken = g_string_new(saved);
        switch (i) {
        case 0: assert(g_string_replace(broken, COMBINED, "0:0:1:0:0:1:2", 0) == 1); break;
        case 1: assert(g_string_replace(broken, "stereo_enabled=1", "stereo_enabled=2", 0) == 1); break;
        case 2: g_string_truncate(broken, settings - saved); break;
        case 3: g_string_append(broken, "stereo_enabled=0\n"); break;
        }
        write_text(PRESETS "/broken.conf", broken->str);
        assert(!chmod(PRESETS "/broken.conf", 0600));
        reject(NULL, route, "load", "broken");
    }
    assert(!unlink(PRESETS "/broken.conf"));
    assert(g_file_get_contents(RUNTIME "/selection", &after, &m, NULL));
    g_assert_cmpmem(before, n, after, m);
    assert(access(RUNTIME "/selection.next", F_OK) && errno == ENOENT);
}

static void audio(int rate)
{
    static const struct { const char *spec, *matrix[4]; } cases[] = {
        { "0:0:0:0:0:0:0", { ".5", ".5", ".5", ".5" } },
        { "200:0:0:0:0:0:0", { "1.5", "-.5", "-.5", "1.5" } },
        { "100:-100:0:0:0:0:0", { "1", "0", "0", "0" } },
        { "100:100:0:0:0:0:0", { "0", "0", "0", "1" } },
        { "64:30:0:0:0:1:0", { "-.574", "-.126", ".18", ".82" } }
    };
    const char *combined[] = { "-.25", "1.25", "-.9375", ".1875" };
    Session s = session(rate);
    g_autofree char *route = activate();
    g_autoptr(Snapshot) initial = snapshot();
    EQ(field(initial, "stereo"), "0");
    EQ(field(initial, "stereo_set"), "0");
    EQ(field(initial, "stereo_settings"), NEUTRAL);
    g_autofree char *name = g_strdup_printf("Stereo %d", rate), *dry = g_strconcat(name, " dry", NULL);
    apply(route, "save", dry);
    apply(route, "stereo", "on");
    measure(rate, EFFECT, false, 1);
    for (size_t i = 0; i < G_N_ELEMENTS(cases); i++) {
        apply(route, "stereo", cases[i].spec);
        check(rate, cases[i].matrix, 0, 0);
    }
    apply(route, "stereo", "100:0:0:20000:0:0:0");
    check(rate, ARGS("1", "0", "0", "1"), rate / 50, 0);
    g_free(control(ARGS(controller, route, "stereo", COMBINED), 0, "widening"));
    check(rate, combined, 0, rate / 1000);
    apply(route, "save", name);
    apply(route, "stereo", "off");
    g_autoptr(Snapshot) disabled = snapshot();
    EQ(field(disabled, "preset_modified"), "1");
    EQ(field(disabled, "stereo_settings"), COMBINED);
    reject(NULL, route, "recall");
    measure(rate, EFFECT, false, 1);
    apply(route, "bypass");
    rejections(route, name);
    apply(route, "stereo", NEUTRAL);
    expect("preset_modified", "1");
    apply(route, "load", dry);
    expect("stereo_set", "0");
    apply(route, "load", name);
    g_autoptr(Snapshot) loaded = snapshot();
    EQ(field(loaded, "bypass"), "1");
    EQ(field(loaded, "stereo"), "1");
    EQ(field(loaded, "preset_modified"), "0");
    measure(rate, EFFECT, false, 1);
    apply(route, "restore");
    deactivate(route);

    g_autofree char *key = destination(), *resumed = ctl("resume", "--device", key);
    expect("stereo_settings", COMBINED);
    check(rate, combined, 0, rate / 1000);
    apply(resumed, "trim", "0.5");
    apply(resumed, "eq", "pk:1000:0:1");
    /* Unequal diagonal gains distinguish swap before vs after convolution. */
    write_wav(ROOM, rate, &(Tap){16384, 8192}, 1);
    apply(resumed, "ir", ROOM);
    apply(resumed, "stereo", "100:0:1:0:0:0:0");
    check(rate, ARGS("0", ".125", ".25", "0"), 0, 0);
    deactivate(resumed);
    end_session(s);
}

static void live(void)
{
    Session s = session(48000);
    g_autofree char *route = activate();
    pid_t play = busy_player();
    g_autoptr(Json) before = graph();
    g_autofree char *path = link_signature(before);
    const char *spec[] = { COMBINED, "200:0:0:20000:1000:1:0", "off", "on" };
    for (size_t i = 0; i < G_N_ELEMENTS(spec); i++) {
        int mask = strcmp(spec[i], "off") ? 8 : 0;
        matched(route, mask, "stereo", spec[i]);
        check_match(ARGS(controller, route, "verify"), mask, mask ? "headroom=review" : "headroom=unity-or-less");
    }
    change_graph(1, NULL);
    g_autofree char *report = control(ARGS(controller, route, "verify"), 1, NULL);
    assert(strstr(report, "check=mismatch"));
    matched(route, 8, "restore");
    g_autofree char *trim = ctl(route, "trim", "0.5");
    assert(strstr(trim, "check=matched"));
    matched(route, 0, "bypass");
    assert(waitpid(play, NULL, WNOHANG) == 0);
    g_autoptr(Json) after = graph();
    g_autofree char *current = link_signature(after);
    EQ(path, current);
    stop(play);
    deactivate(route);
    end_session(s);
    puts("  Live verification, loss, restore, trim and master bypass kept the route");
}

static void cost(void)
{
    Session s = session(48000);
    g_autofree char *route = activate();
    force_clock("quantum", 512);
    pid_t host = host_pid();
    const char *spec[] = { "off", "125:-20:0:0:0:0:0", "125:-20:0:1000:20000:0:0", "off" };
    for (size_t i = 0; i < G_N_ELEMENTS(spec); i++) {
        printf("Stereo %s:\n", spec[i]);
        apply(route, "stereo", spec[i]);
        pid_t play = busy_player();
        matched(route, strcmp(spec[i], "off") ? 8 : 0, "verify");
        driver(48000, 512);
        playing_cost(host);
        stop(play);
        idle(&host, 1, 3);
    }
    apply(route, "stereo", "100:0:0:0:0:0:1");
    g_assert_cmpint(latency(48000, (double[]){-1}, 1), ==, 0);
    apply(route, "stereo", "100:0:0:0:20000:0:1");
    g_assert_cmpint(latency(48000, (double[]){-1}, 1), ==, 960);
    deactivate(route);
    end_session(s);
}

int main(int argc, char **argv)
{
    test_init();
    if (argc == 2 && !strcmp(argv[1], "--cost")) cost();
    else {
        audio(48000);
        audio(44100);
        live();
    }
}
