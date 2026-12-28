/* Drive real GTK widgets against private Broadway and PipeWire servers. */
#include "test.h"
#include "graph.h"
#include "audio.h"
#include "eq.h"
#include <gio/gio.h>
#include <glob.h>
#include <poll.h>
#include <sndfile.h>
#include <sys/pidfd.h>
#include <sys/wait.h>

#define APPEARANCE "/tmp/appearance/tonewood"
#define PREFS APPEARANCE "/gtk.conf"
#define SETTINGS APPEARANCE "/settings.conf"
#define SELECTION RUNTIME "/selection"
#define CHECKPOINTS "/tmp/.config/tonewood/outputs/*/last.conf"
#define SOURCE "/tmp/Room <L & R>.irs"

static void check_file(const char *path, const char *expected)
{
    g_autofree char *data = NULL;
    gsize size;
    assert(g_file_get_contents(path, &data, &size, NULL));
    g_assert_cmpmem(data, size, expected, strlen(expected));
}

static void appearance(const char *step, const char *config)
{
    const char *contrast = !strcmp(step, "appearance-contrast") ?
        "ADW_DEBUG_HIGH_CONTRAST=1" : "ADW_DEBUG_HIGH_CONTRAST=0";
    pid_t pid = spawn_fds(-1, 1, 2, ARGS("env", config, "G_DEBUG=fatal-warnings",
                          "ADW_DEBUG_ACCENT_COLOR=teal", contrast, "./offline-test", step));
    g_assert_cmpint(finish(pid, 5), ==, 0);
}

static void offline(void)
{
    DO("make", "-s", "PREFIX=/tmp/.local", "install-gui");
    assert(file_contains(".local/share/applications/io.github.coxackie.Tonewood.desktop",
                         "Icon=io.github.coxackie.Tonewood\n"));
    assert(file_contains(".local/share/licenses/tonewood-gtk/LICENSE", "Version 3, 29 June 2007"));
    g_autofree char *notice = read_text("gui/Geezer-LICENSE");
    check_file(".local/share/licenses/tonewood-gtk/Geezer-LICENSE", notice);
    /* The client resolves its sibling controller via /proc/self/exe. */
    DO("cp", BIN "gui-test", "offline-test");
    const char *config = "XDG_CONFIG_HOME=/tmp/appearance";
    appearance("appearance", config);
    struct stat st;
    assert(!stat(APPEARANCE, &st) && (st.st_mode & 0777) == 0700);
    assert(!stat(PREFS, &st) && (st.st_mode & 0777) == 0600);
    const char *dark = "[appearance]\ncolor-style=dark\naccent-color=orange\n";
    const char *defaults = "[appearance]\ncolor-style=system\naccent-color=system\n";
    check_file(PREFS, dark);
    write_text(SETTINGS, "controller-owned");
    appearance("appearance-contrast", config);
    appearance("appearance-saved", config);
    check_file(PREFS, defaults);
    const char *invalid = "[appearance]\ncolor-style=unknown\naccent-color=invalid\n";
    write_text(PREFS, invalid);
    appearance("appearance-invalid", config);
    check_file(PREFS, invalid);
    assert(!unlink(PREFS) && !mkdir(PREFS, 0700));
    appearance("appearance-failure", config);
    check_file(SETTINGS, "controller-owned");

    const char *relative = "XDG_CONFIG_HOME=relative-config";
    const char *fallback = "/tmp/.config/tonewood/gtk.conf";
    appearance("appearance", relative);
    check_file(fallback, dark);
    appearance("appearance-saved", relative);
    check_file(fallback, defaults);
    assert(access("relative-config/tonewood/gtk.conf", F_OK) && errno == ENOENT);
    assert(!unlink(fallback));
    puts("GTK: offline preferences, swatches, EQ colors, High Contrast, persistence, fallback and save failure passed");
}

static void switch_preferences(void)
{
    assert(!access(BIN "systemctl", X_OK));
    write_text("login-state", "disabled\n");
    g_autofree char *uuid = RUN("dbus-uuidgen");
    g_autofree char *account = g_strdup_printf("test:x:%u:%u::/tmp:/bin/sh\n", getuid(), getgid());
    write_text("/etc/passwd", account);
    write_text("/etc/machine-id", uuid);
    /* GTestDBus clears XDG_RUNTIME_DIR on both up and down. Keep the private Broadway socket visible. */
    g_autofree char *runtime = g_strdup(g_getenv("XDG_RUNTIME_DIR"));
    g_autoptr(GTestDBus) bus = g_test_dbus_new(G_TEST_DBUS_NONE);
    g_test_dbus_up(bus);
    assert(g_setenv("XDG_RUNTIME_DIR", runtime, TRUE));
    pid_t pid = spawn_fds(-1, 1, 2, ARGS("env", "PATH=" BIN, "XDG_CONFIG_HOME=/tmp/preferences",
                                        "G_DEBUG=fatal-criticals", BIN "gui-test", "preferences"));
    g_assert_cmpint(finish(pid, 6), ==, 0);
    g_test_dbus_down(bus);
    assert(g_setenv("XDG_RUNTIME_DIR", runtime, TRUE));
    check_file("login-calls", "show\nshow\nenable\nshow\nshow\nshow\ndisable\nshow\nshow\ndisable\nshow\nshow\nshow\n");
    check_file("preferences/tonewood/bypass-guard", "disabled\n");
    assert(access("preferences/tonewood/gtk.conf", F_OK) && errno == ENOENT);
    puts("GTK: Preferences launch and reactivation, login, bypass guard, failed saves and CLI changes passed");
}

/* Count observers across the namespace, including any orphaned by a dead GUI. */
static pid_t watcher(void)
{
    g_autoptr(GDir) proc = g_dir_open("/proc", 0, NULL);
    assert(proc);
    pid_t found = 0;
    const char *entry;
    while ((entry = g_dir_read_name(proc))) {
        gint64 pid;
        if (!g_ascii_string_to_signed(entry, 10, 2, G_MAXINT, &pid, NULL)) continue;
        g_autofree char *path = g_build_filename("/proc", entry, "cmdline", NULL);
        g_autofree char *args = NULL;
        gsize size;
        if (!g_file_get_contents(path, &args, &size, NULL) || !g_str_has_suffix(args, "tonewoodctl")) continue;
        size_t offset = strlen(args) + 1;
        if (size < offset + sizeof "watch" || memcmp(args + offset, "watch", sizeof "watch")) continue;
        assert(!found);
        found = pid;
    }
    return found;
}

static void lose_watch(pid_t pid)
{
    /* Never signal a process based on its command line alone. */
    int fd = pidfd_open(pid, 0);
    g_autofree char *exe = g_strdup_printf("/proc/%d/exe", pid);
    struct stat actual, expected;
    assert(fd >= 0 && !stat(exe, &actual) && !stat(controller, &expected));
    assert(actual.st_dev == expected.st_dev && actual.st_ino == expected.st_ino);
    assert(!pidfd_send_signal(fd, SIGKILL, NULL, 0));
    close(fd);
}

static FILE *subscribe(pid_t *pid, const char *const argv[])
{
    int fds[2];
    assert(!pipe(fds));
    *pid = spawn_fds(-1, fds[1], 2, argv);
    close(fds[1]);
    FILE *events = fdopen(fds[0], "r");
    /* A read-ahead past 'ready' could hide a notification from poll(). */
    assert(events && !setvbuf(events, NULL, _IONBF, 0));
    return events;
}

static char *event(FILE *events, const char *step, int seconds)
{
    struct pollfd p = { .fd = fileno(events), .events = POLLIN };
    if (poll(&p, 1, seconds * 1000) != 1) g_error("No response for %s", step);
    char line[64];
    if (!fgets(line, sizeof line, events)) {
        assert(feof(events));
        return NULL;
    }
    assert(g_str_has_suffix(line, "\n"));
    return g_strdup(g_strchomp(line));
}

static void change_default(const char *name)
{
    /* Change the effective key, not the policy preference. */
    g_autofree char *value = g_strdup_printf("{\"name\":\"%s\"}", name);
    DO("pw-metadata", "-n", "default", "0", "default.audio.sink", value, "Spa:String:JSON");
    WAIT(3, is_default(name));
}

static bool switch_output(const char *request)
{
    if (!strcmp(request, "default-spare")) change_default(SPARE);
    else if (!strcmp(request, "default-original")) change_default(SINK);
    else return false;
    return true;
}

static bool playing(const char *target)
{
    g_autoptr(Json) g = graph();
    return running(g, target) && links(g, PLAY, target) == 2;
}

static bool stopped(const char *target, bool follow)
{
    g_autoptr(Json) g = graph();
    if (!node(g, target) || running(g, target)) return false;
    return follow ? !links(g, NULL, NULL) : links(g, NULL, NULL) == 2 && stereo(g, OUT, SINK);
}

static void play(FILE *events, const char *target, bool follow)
{
    /* Keep the same stream alive across watch updates and running A/B/A changes. */
    pid_t pid = player(48000, "/dev/zero", PLAY, target);
    WAIT(3, playing(target));
    for (;;) {
        g_autofree char *request = event(events, target, 7);
        assert(request && waitpid(pid, NULL, WNOHANG) == 0);
        if (!strcmp(request, "stop")) break;
        if (!follow || !switch_output(request)) g_error("Unexpected playback event: %s", request);
    }
    stop(pid);
    WAIT(3, stopped(target, follow));
    if (follow) expect("follow", "pending");
}

static void gui(const char *step)
{
    pid_t pid;
    FILE *events = subscribe(&pid, ARGS("env", "G_DEBUG=fatal-criticals", BIN "gui-test", step));
    for (;;) {
        g_autofree char *request = event(events, step, 20);
        if (!request) break;
        pid_t observer = watcher();
        assert(observer > 1);
        if (!strcmp(request, "lose-watch")) {
            lose_watch(observer);
        } else if (!strcmp(request, "add")) {
            add_sink(SPARE, 1, NULL);
        } else if (!strcmp(request, "bluetooth")) {
            add_sink(SPARE, 1, "device.api = bluez5 api.bluez5.address = \"02:00:00:00:00:AB\" "
                               "api.bluez5.profile = a2dp-sink");
            change_default(SPARE);
        } else if (!strcmp(request, "hdmi")) {
            add_sink(SPARE, 1, "device.profile.name = hdmi-stereo");
        } else if (!strcmp(request, "play-spare") || !strcmp(request, "play-effects")) {
            play(events, !strcmp(request, "play-spare") ? SPARE : EFFECT,
                 !strcmp(step, "follow") || !strcmp(step, "resume"));
        } else if (!strcmp(request, "reconnect")) {
            add_sink(SINK, 1000, NULL);
        } else if (!strcmp(request, "remove") || !strcmp(request, "disconnect")) {
            g_autoptr(Json) g = graph();
            destroy_id(id_of(node(g, !strcmp(request, "disconnect") ? SINK : SPARE)));
        } else if (!switch_output(request)) {
            g_error("%s: unexpected GTK event: %s", step, request);
        }
    }
    fclose(events);
    int status = finish(pid, 4);
    if (status) g_error("GTK %s: status %d", step, status);
    WAIT(3, !watcher());
}

static void gui_death(void)
{
    pid_t pid;
    FILE *events = subscribe(&pid, ARGS(BIN "gui-test", "hotplug"));
    g_autofree char *first = event(events, "hotplug", 7);
    EQ(first, "add");
    assert(watcher() > 1);
    assert(!kill(pid, SIGKILL) && finish(pid, 3) == -SIGKILL);
    fclose(events);
    WAIT(3, !watcher());
}

static void server_loss(Session s)
{
    pid_t pid;
    FILE *events = subscribe(&pid, ARGS(controller, "watch"));
    g_autofree char *first = event(events, "watch", 4);
    EQ(first, "ready");
    measure(48000, SINK, true, 1);
    struct pollfd p = { .fd = fileno(events), .events = POLLIN };
    if (poll(&p, 1, 200)) g_error("Ordinary playback invalidated outputs");
    end_session(s);
    g_assert_cmpint(finish(pid, 4), ==, 1);
    fclose(events);
    puts("Controller: ignored unrelated player churn and reported server loss");
}

/* Compare the real preview, an independent filter model and one stereo capture
 * on the same grid. The preview excludes both preamp and the -6 dB trim. */
static void preview_response(int rate, const char *label, const Profile *profile, bool boosts)
{
    enum { POINTS = 481 + 80 };
    double hz[POINTS], db[POINTS];
    int count = frequency_grid(profile, hz);
    capture_curve(rate, hz, count, db, false);

    FILE *in = tmpfile(), *out = tmpfile();
    assert(in && out);
    for (int i = 0; i < profile->count; i++) {
        const Band *b = &profile->bands[i];
        int type = !strcmp(b->kind, "PK") ? 0 : !strcmp(b->kind, "LSC") ? 1 : 2;
        if (type == 2) EQ(b->kind, "HSC");
        assert(fprintf(in, "%d %.17g %.17g %.17g\n", type, b->hz, b->gain, b->q) > 0);
    }
    rewind(in);
    g_autofree char *rate_arg = g_strdup_printf("%d", rate);
    char values[POINTS][G_ASCII_DTOSTR_BUF_SIZE];
    const char *args[POINTS + 4] = { BIN "gui-test", "predict", rate_arg };
    for (int i = 0; i < count; i++)
        args[3 + i] = g_ascii_dtostr(values[i], sizeof values[i], hz[i]);
    pid_t pid = spawn_fds(fileno(in), fileno(out), 2, args);
    g_assert_cmpint(finish(pid, 3), ==, 0);
    fclose(in);
    rewind(out);
    int peak = 0, worst = 0;
    double max_error = 0;
    for (int i = 0; i < count; i++) {
        double preview;
        assert(fscanf(out, "%lf", &preview) == 1 && isfinite(preview));
        double expected = expected_db(rate, hz[i], profile);
        double predicted = preview + profile->preamp;
        double error = fabs(db[i] - (expected - 6));
        if (fabs(predicted - expected) >= 1e-8 || fabs(predicted - 6 - db[i]) >= .1 || error >= .1)
            g_error("%s at %g Hz: preview %.12g, model %.12g, measured with trim %.12g dB",
                    label, hz[i], predicted, expected, db[i]);
        if (db[i] > db[peak]) peak = i;
        if (error > max_error) {
            max_error = error;
            worst = i;
        }
        if (boosts && (hz[i] == 1000 || hz[i] == 2000))
            printf("  Adjacent +3 dB boosts at %g Hz before attenuation: %.4f dB\n", hz[i], db[i] + 10.5);
    }
    char extra;
    assert(fscanf(out, " %c", &extra) == EOF && feof(out));
    fclose(out);
    printf("  %d Hz %s + preamp + trim: peak %+.4f dB at %.1f Hz; max error %.5f dB at %.1f Hz\n",
           rate, label, db[peak], hz[peak], max_error, hz[worst]);
}

static void layer_responses(int rate, const char *route)
{
    /* Expected settings come from the edits, not the reported snapshot. */
    Profile graphic = { .preamp = -4.5, .count = 10 };
    Profile both = { .preamp = -3 - 4.5, .count = 11, .bands = {{ "PK", 1000, 2.75, 1 }} };
    for (int i = 0; i < graphic.count; i++) {
        graphic.bands[i] = (Band){ "PK", ldexp(31.25, i), i == 5 || i == 6 ? 3 : 0, M_SQRT2 };
        both.bands[i + 1] = graphic.bands[i];
    }
    preview_response(rate, "GUI combined", &both, false);
    apply(route, "eq", "off");
    preview_response(rate, "GUI ten-band", &graphic, true);
    apply(route, "graphic", "off");
}

static char *explicit_route(void)
{
    g_autofree char *key = destination();
    return ctl("activate", "--explicit", key);
}

static void recall_eq(void)
{
    /* New fixed-rate server, same GUI-authored preset, no display. */
    Session s = session(44100);
    g_autofree char *route = explicit_route();
    apply(route, "load", "Desk 1");
    layer_responses(44100, route);
    apply(route, "autoeq", PROFILE);
    Profile imported = parse_profile(PROFILE, 44100);
    preview_response(44100, "AutoEq peaks and shelves", &imported, false);
    apply(route, "deactivate");
    end_session(s);
}

static bool two_outputs(void)
{
    g_autoptr(Snapshot) s = snapshot();
    return g_hash_table_size(s->outputs) == 2;
}

static void inactive(void)
{
    add_sink(SPARE, 1, NULL);
    WAIT(3, two_outputs());
    gui("defaults");
    assert(access(RUNTIME, F_OK) && errno == ENOENT);
    check_clean();
    puts("GTK: System Output tracks the desktop default while off without starting an engine");
    gui("open");
    gui("hotplug");
    assert(access(RUNTIME, F_OK) && errno == ENOENT);
    check_clean();
}

static void configured(const char *route)
{
    g_autoptr(Snapshot) s = snapshot();
    EQ(field(s, "route"), route);
    EQ(field(s, "mode"), "explicit");
    EQ(field(s, "trim"), "1");
    EQ(field(s, "eq"), "1");
    EQ(field(s, "graphic"), "1");
    EQ(field(s, "bands"), "pk:1000:2.75:1");
    EQ(field(s, "preamp_db"), "-3");
    g_auto(GStrv) bands = g_strsplit(field(s, "graphic_bands"), ",", -1);
    assert(bands && g_strv_length(bands) == 10);
    EQ(field(s, "graphic_preamp_db"), "-4.5");
    EQ(field(s, "bypass"), "1");
    assert(s->presets->len == 1);
    EQ(g_ptr_array_index(s->presets, 0), "Desk 1");
}

static void unchanged(pid_t owner, const char *links_before)
{
    assert(host_pid() == owner);
    g_autofree char *after = current_links();
    EQ(after, links_before);
}

static void fixed_route(bool eq_only)
{
    /* Opening the GUI must attach to the CLI route without converting it. */
    g_autofree char *route = explicit_route();
    gui("configure");
    configured(route);
    pid_t owner = host_pid();
    g_autofree char *links_before = current_links();
    if (!eq_only) {
        struct stat before, after;
        assert(!stat(SELECTION, &before));
        gui("open");
        gui("active");
        unchanged(owner, links_before);
        assert(!stat(SELECTION, &after) && before.st_mtim.tv_sec == after.st_mtim.tv_sec &&
               before.st_mtim.tv_nsec == after.st_mtim.tv_nsec);
        puts("GTK: other output, routed playback and Verify Controls followed watch updates during bypass");
        measure(48000, EFFECT, false, 1);
    }
    gui("edit");
    unchanged(owner, links_before);
    layer_responses(48000, route);
    if (eq_only) {
        apply(route, "deactivate");
        return;
    }
    double gain = measure(48000, EFFECT, false, NAN);
    assert(fabs(gain - pow(10, -6.0 / 20)) < 1e-7);
    DO("cp", "--preserve=mode", SELECTION, SELECTION ".next");
    gui("recover");
    assert(access(SELECTION ".next", F_OK) && errno == ENOENT);
    assert(!unlink(SELECTION));
    gui("deactivate");
    check_clean();
}

static void kernel(void)
{
    const float taps[16384][4] = {
        [0] = { .5, 0, 0, .25 }, [17] = { 0, -.125, .375, 0 },
        [519] = { .125, .25, -.0625, -.25 }, [16383] = { .0625, -.03125, .125, -.125 }
    };
    SF_INFO info = { .samplerate = 48000, .channels = 4, .format = SF_FORMAT_WAV | SF_FORMAT_PCM_32 };
    SNDFILE *file = sf_open(SOURCE, SFM_WRITE, &info);
    if (!file || sf_writef_float(file, taps[0], 16384) != 16384)
        g_error("%s: %s", SOURCE, sf_strerror(file));
    assert(!sf_close(file));
}

static void activate_spare(void)
{
    add_sink(SPARE, 1, NULL);
    g_autoptr(Snapshot) s = snapshot();
    GHashTableIter it;
    gpointer key, label;
    const char *spare = NULL;
    g_hash_table_iter_init(&it, s->outputs);
    while (g_hash_table_iter_next(&it, &key, &label)) {
        if (!strstr(label, SPARE)) continue;
        assert(!spare);
        spare = key;
    }
    assert(spare);
    apply("activate", "--device", spare);
}

static char *other_checkpoint(const char *first)
{
    glob_t files = {0};
    assert(!glob(CHECKPOINTS, 0, NULL, &files) && files.gl_pathc == 2);
    int index = !strcmp(first, files.gl_pathv[0]) ? 0 : 1;
    EQ(files.gl_pathv[index], first);
    char *other = g_strdup(files.gl_pathv[1 - index]);
    globfree(&files);
    return other;
}

static void per_output(void)
{
    kernel();
    g_autofree char *first = one_file(CHECKPOINTS);
    g_autofree char *original = read_text(first);
    activate_spare();
    gui("remember");
    check_file(first, original);
    assert(!unlink(SOURCE));
    g_autoptr(Snapshot) s = snapshot();
    EQ(field(s, "route"), "inactive");
    EQ(field(s, "preferred_mode"), "device");
    EQ(field(s, "last_settings"), "1");
    EQ(field(s, "last_preset"), "Desk 1");
    assert(s->presets->len == 2);
    assert(g_ptr_array_find_with_equal_func(s->presets, "Desk 1", g_str_equal, NULL));
    assert(g_ptr_array_find_with_equal_func(s->presets, "Desk 2", g_str_equal, NULL));
    check_clean();

    g_autofree char *checkpoint = other_checkpoint(first);
    g_autofree char *saved = read_text(checkpoint);
    assert(strlen(saved) > 12);
    g_autofree char *damaged = g_strndup(saved, 12);
    write_text(checkpoint, damaged);
    gui("broken");
    check_clean();
    check_file(checkpoint, damaged);
    write_text(checkpoint, saved);
    gui("resume");
    check_file(first, original);
    check_clean();
    puts("GTK: fixed-route attachment, automatic per-output restore, damaged settings, bypass and private IR passed");
}

static void reconnect(void)
{
    /* Leave a non-bypassed speaker checkpoint for the Bluetooth fallback. */
    g_autofree char *route = explicit_route();
    apply(route, "load", "Desk 1");
    gui("lost");
    WAIT(3, is_default(SINK));
    check_clean();
    gui_death();
    puts("GTK: hot-plug, deferred refresh, target loss, reconnection and observer lifetime passed");
}

int main(int argc, char **argv)
{
    test_init();
    bool appearance_only = argc == 2 && !strcmp(argv[1], "--appearance");
    bool preferences = argc == 2 && !strcmp(argv[1], "--preferences");
    bool eq_only = argc == 2 && !strcmp(argv[1], "--eq");
    assert(argc == 1 || appearance_only || preferences || eq_only);

    pid_t display = START("gtk4-broadwayd", ":7");
    WAIT(3, file_count("/run/phase1/*broadway*"));
    offline();
    if (!appearance_only) switch_preferences();
    if (appearance_only || preferences) {
        stop(display);
        return 0;
    }

    write_eq_fixtures();
    const Tap stereo[4800] = { [0] = { 16384, 8192 }, [4799] = { -2048, 4096 } };
    write_wav("/tmp/stereo.wav", 48000, stereo, G_N_ELEMENTS(stereo));
    Session s = session(48000);
    if (eq_only) gui("open");
    else inactive();
    fixed_route(eq_only);
    if (!eq_only) {
        per_output();
        reconnect();
    }
    gui("follow");
    check_clean();
    puts("GTK: follow without outputs, watch recovery, bound edits, idle Bluetooth fallback, resume and deactivation passed");
    stop(display);
    if (eq_only) end_session(s);
    else server_loss(s);
    recall_eq();
    puts("GTK: independent EQ controls, imports, stale edits, output switching and preset recall passed");
    return 0;
}
