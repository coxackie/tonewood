#include "audio.h"
#include <fcntl.h>
#include <sndfile.h>

_Static_assert(sizeof(Frame) == 8 && sizeof(Tap) == 2 * sizeof(short), "packed stereo samples");

void write_wav(const char *path, int rate, const Tap *taps, int count)
{
    SF_INFO info = { .samplerate = rate, .channels = 2, .format = SF_FORMAT_WAV | SF_FORMAT_PCM_16 };
    SNDFILE *file = sf_open(path, SFM_WRITE, &info);
    if (!file || sf_writef_short(file, (const short *)taps, count) != count)
        g_error("%s: %s", path, sf_strerror(file));
    assert(!sf_close(file));
}

void room(const char *route, const Tap *taps, int count)
{
    write_wav(ROOM, 48000, taps, count);
    apply(route, "ir", ROOM);
    assert(!unlink(ROOM));
}

void write_frames(const Frame *data, size_t count)
{
    assert(g_file_set_contents("in.raw", (const char *)data, count * sizeof *data, NULL));
}

Frame *recording(size_t *count)
{
    char *raw;
    size_t bytes;
    assert(g_file_get_contents("out.raw", &raw, &bytes, NULL) && bytes && !(bytes % sizeof(Frame)));
    Frame *data = (Frame *)raw;
    *count = bytes / sizeof *data;
    for (size_t i = 0; i < *count; i++)
        if (!(fabs(data[i].l) < 1 && fabs(data[i].r) < 1))
            g_error("Clipped or non-finite capture at %zu: %g, %g", i, data[i].l, data[i].r);
    return data;
}

/* Resolve both channels in one graph before making the first link. */
static bool connect_ports(const char *src, bool monitor, const char *left, const char *right)
{
    g_autoptr(Json) g = graph();
    int fl = port_id(g, src, "out", "FL", monitor), fr = port_id(g, src, "out", "FR", monitor);
    int l = port_id(g, left, "in", "FL", false), r = port_id(g, right, "in", "FR", false);
    if (fl < 0 || fr < 0 || l < 0 || r < 0) return false;
    link_ports(fl, l);
    link_ports(fr, r);
    return true;
}

static bool monitoring(void)
{
    g_autoptr(Json) g = graph();
    if (!running(g, REC) || !stereo(g, SINK, REC)) return false;
    int sink = id_of(node(g, SINK)), rec = id_of(node(g, REC)), outputs = 0, inputs = 0;
    EACH_OBJECT(g, port) {
        if (!kind(port, "Port")) continue;
        int64_t owner = number(port, "/info/props/node.id");
        if (owner == sink && json_object_get_boolean(at(port, "/info/props/port.monitor"))) outputs++;
        if (owner == rec && !g_strcmp0(text(port, "/info/props/port.direction"), "in")) inputs++;
    }
    assert(outputs == 2 && inputs == 2);
    return true;
}

#define CAT(hz) "pw-cat", "--raw", "--format", "f32", "--rate", hz, \
                "--channels", "2", "--channel-map", "FL,FR", "--latency", "512"

pid_t recorder(int rate)
{
    /* Smart policy can redirect a targeted monitor to the pre-effect sink. */
    g_autofree char *hz = g_strdup_printf("%d", rate);
    pid_t pid = start_cmd(NULL, "out.raw", ARGS(CAT(hz), "-r", "--target", "0", "-P",
                          "{ node.name = " REC " stream.capture.sink = true }", "-"));
    WAIT(3, connect_ports(SINK, true, REC, REC));
    WAIT(3, monitoring());
    return pid;
}

static pid_t play_fd(int rate, int fd, const char *name, const char *target)
{
    g_autofree char *hz = g_strdup_printf("%d", rate);
    g_autofree char *props = g_strdup_printf("{ node.name = %s }", name);
    const char *const *args = target ? ARGS(CAT(hz), "-p", "--target", target, "-P", props, "-")
                                     : ARGS(CAT(hz), "-p", "-P", props, "-");
    pid_t pid = spawn_fds(fd, -1, -1, args);
    close(fd);
    return pid;
}

pid_t player(int rate, const char *input, const char *name, const char *target)
{
    int fd = open(input, O_RDONLY);
    assert(fd >= 0);
    return play_fd(rate, fd, name, target);
}

char *live_path(const char *target, int rate)
{
    g_autoptr(Json) g = graph();
    bool direct = !strcmp(target, SINK);
    /* A direct player can coexist with a passive, non-running filter. */
    bool routed = !direct || node(g, EFFECT);
    g_autofree char *out = g_strconcat(direct ? EFFECT : target, ".out", NULL);
    if (links(g, NULL, NULL) != (routed ? 6 : 4) || !stereo(g, PLAY, target) ||
        !stereo(g, SINK, REC) || (routed && !stereo(g, out, SINK)))
        return NULL;

    const char *names[] = { PLAY, REC, SINK, target, out };
    for (int i = 0; i < (direct ? 3 : 5); i++) {
        if (!running(g, names[i])) return NULL;
        Json *fmt = at(node(g, names[i]), "/info/params/Format/0");
        if (!fmt) return NULL;
        Json *position = at(fmt, "/position");
        assert(number(fmt, "/channels") == 2 && json_object_is_type(position, json_type_array));
        assert(json_object_array_length(position) == 2);
        EQ(text(fmt, "/position/0"), "FL");
        EQ(text(fmt, "/position/1"), "FR");
        /* Only rate-following module streams may omit the rate. */
        if (i < 3 || at(fmt, "/rate")) g_assert_cmpint(number(fmt, "/rate"), ==, rate);
    }

    g_autoptr(GPtrArray) path = g_ptr_array_new_with_free_func(g_free);
    EACH_OBJECT(g, obj)
        if (kind(obj, "Node"))
            g_ptr_array_add(path, g_strdup_printf("%s %" G_GINT64_FORMAT,
                            text(obj, "/info/props/node.name"), serial(obj)));
    g_ptr_array_sort_values(path, (GCompareFunc)g_strcmp0);
    g_ptr_array_add(path, link_signature(g));
    g_ptr_array_add(path, NULL);
    return g_strjoinv("\n", (char **)path->pdata);
}

Playback playback(int rate, const char *target, bool via_default, const char *const tracks[])
{
    Playback p = { .recorder = recorder(rate), .rate = rate, .target = target };
    const char *selection = via_default ? NULL : target;
    if (tracks) {
        size_t n = 0;
        while (tracks[n]) n++;
        g_autofree const char **args = g_new(const char *, n + 3);
        args[0] = "cat";
        args[1] = "--";
        memcpy(args + 2, tracks, (n + 1) * sizeof *tracks);
        int fds[2];
        assert(!pipe(fds));
        p.feeder = spawn_fds(-1, fds[1], -1, args);
        close(fds[1]);
        p.player = play_fd(rate, fds[0], PLAY, selection);
    } else {
        p.player = player(rate, "in.raw", PLAY, selection);
    }
    WAIT(3, (p.path = live_path(target, rate)));
    return p;
}

static void drain(pid_t play, pid_t rec, pid_t feeder)
{
    g_assert_cmpint(finish(play, feeder ? 6 : 4), ==, 0);
    if (feeder) g_assert_cmpint(finish(feeder, 2), ==, 0);
    g_usleep(100000);
    stop(rec);
}

void finish_playback(Playback p)
{
    g_autofree char *path = live_path(p.target, p.rate);
    EQ(path, p.path);
    g_free(p.path);
    drain(p.player, p.recorder, p.feeder);
}

void capture(int rate, const char *target, bool via_default)
{
    finish_playback(playback(rate, target, via_default, NULL));
}

double measure(int rate, const char *target, bool via_default, double expected)
{
    g_autofree char *count = g_strdup_printf("%d", rate / 2);
    g_assert_cmpint(finish(start_cmd(NULL, "in.raw", ARGS(BIN "frames", "generate", count)), 2), ==, 0);
    capture(rate, target, via_default);
    FILE *in = fopen("out.raw", "rb"), *changes = tmpfile();
    assert(in && changes);
    pid_t verify = spawn_fds(fileno(in), fileno(changes), -1, ARGS(BIN "frames", "verify", count));
    g_assert_cmpint(finish(verify, 2), ==, 0);
    rewind(changes);
    unsigned first;
    double gain;
    char extra;
    assert(fscanf(changes, "%u %lf %c", &first, &gain, &extra) == 2 && feof(changes));
    assert(first == 0 && isfinite(gain) && gain > 0);
    fclose(in);
    fclose(changes);
    printf("  %d Hz %s%s: %s frames, gain %.9g\n", rate, via_default ? "default -> " : "", target, count, gain);
    if (!isnan(expected)) g_assert_cmpfloat(gain, ==, expected);
    return gain;
}

Impulse *impulse(int rate, const Impulse *expected)
{
    /* Separated, opposite-polarity pulses expose swaps and crosstalk. */
    g_autofree Frame *signal = g_new0(Frame, 4 * WINDOW);
    signal[WINDOW].l = .5f;
    signal[2 * WINDOW].r = -.25f;
    write_frames(signal, 4 * WINDOW);
    capture(rate, EFFECT, true);
    size_t n, first = 0;
    g_autofree Frame *data = recording(&n);
    while (first < n && fabs(data[first].l) <= 1e-7) first++;
    assert(n - first >= 2 * WINDOW);
    size_t middle = first + WINDOW;
    for (size_t i = 0; i < n; i++) {
        if (i >= middle) assert(fabs(data[i].l) < TOLERANCE);
        if (i < middle || i >= middle + WINDOW) assert(fabs(data[i].r) < TOLERANCE);
    }
    Impulse *measured = g_new(Impulse, 1);
    double error = 0;
    for (int i = 0; i < WINDOW; i++) {
        measured->l[i] = 2 * data[first + i].l;
        measured->r[i] = -4 * data[middle + i].r;
        if (expected) {
            assert(isfinite(expected->l[i]) && isfinite(expected->r[i]));
            error = fmax(error, fabs(measured->l[i] - expected->l[i]));
            error = fmax(error, fabs(measured->r[i] - expected->r[i]));
        }
    }
    if (expected) {
        printf("  %d Hz: max absolute tap/tail error %.3g\n", rate, error);
        assert(error < TOLERANCE);
    }
    return measured;
}

/* Input-direction latency propagates back to the player's processed port. */
static int player_latency(Json *g)
{
    Json *port = object_id(g, port_id(g, PLAY, "out", "FR", false));
    Json *params = at(port, "/info/params/Latency"), *input = NULL;
    assert(json_object_is_type(params, json_type_array));
    EACH_OBJECT(params, p) {
        const char *direction = text(p, "/direction");
        assert(direction);
        if (strcmp(direction, "Input")) continue;
        assert(!input);
        input = p;
    }
    assert(input && number(input, "/maxNs") == 0);
    Json *quantum = at(input, "/minQuantum");
    assert(json_object_is_type(quantum, json_type_double) || json_object_is_type(quantum, json_type_int));
    double q = json_object_get_double(quantum);
    int64_t frames = number(input, "/minRate");
    assert(isfinite(q) && q >= 0 && frames >= 0 && frames <= G_MAXINT && frames == number(input, "/maxRate"));
    printf("  Player: %g Q + %" G_GINT64_FORMAT " frames\n", q, frames);
    return frames;
}

/* FL and FR share one clock and monitor. Only FR passes through the effect. */
static int timing(int rate, const double *kernel, int count, int *reported)
{
    enum { SPACING = 12001, PULSES = 4 };
    int length = (kernel ? rate / 3 + 2 * WINDOW : rate / 2) + (PULSES - 1) * SPACING;
    g_autofree Frame *signal = g_new0(Frame, length);
    for (int i = 0; i < PULSES; i++) signal[rate / 3 + i * SPACING] = (Frame){ .5f, .5f };
    write_frames(signal, length);
    pid_t rec = recorder(rate);
    pid_t play = player(rate, "in.raw", PLAY, "0");
    WAIT(3, connect_ports(PLAY, false, SINK, EFFECT));
    if (reported) g_usleep(120000);
    g_autoptr(Json) g = graph();
    assert(links(g, NULL, NULL) == 6 && links(g, PLAY, SINK) == 1 && links(g, PLAY, EFFECT) == 1 &&
           stereo(g, OUT, SINK) && stereo(g, SINK, REC));
    if (reported) *reported = player_latency(g);
    driver(rate, 512);
    drain(play, rec, 0);

    size_t n;
    g_autofree Frame *data = recording(&n);
    assert(n <= G_MAXINT - WINDOW);
    int peak = 0, marks = 0, last = 0, lag = 0;
    for (int j = 1; j < count; j++)
        if (fabs(kernel[j]) > fabs(kernel[peak])) peak = j;
    assert(!kernel || fabs(kernel[peak]) > 0);
    for (int i = 0; i < (int)n; i++) {
        if (data[i].l != .5f) continue;
        assert(marks < PULSES && (!marks || i - last == SPACING));
        last = i;
        int pos = i - (kernel ? 2048 : 1024), end = i + (kernel ? WINDOW : 2048);
        assert(pos >= 0 && end <= (int)n);
        for (int j = pos + 1; j < end; j++)
            if (fabs(data[j].r) > fabs(data[pos].r)) pos = j;
        int start = pos - peak;
        if (kernel) {
            assert(start >= 0 && count <= (int)n - start);
            for (int j = 0; j < count; j++)
                assert(fabs(2 * data[start + j].r - kernel[j]) < TOLERANCE);
        } else {
            assert(data[pos].r > .1);
            if (!marks) printf("  Reshaped peak %.6f\n", data[pos].r);
        }
        if (marks) g_assert_cmpint(start - i, ==, lag);
        lag = start - i;
        marks++;
    }
    assert(marks == PULSES);
    printf("  Path %d frames (%.3f ms), peak at %d frames vs direct, %d pulses\n",
           lag, 1000.0 * lag / rate, lag + peak, marks);
    return lag;
}

int latency(int rate, const double *kernel, int count)
{
    assert(kernel && count > 0);
    return timing(rate, kernel, count, NULL);
}

int pulse_timing(int rate, int *reported)
{
    assert(reported);
    return timing(rate, NULL, 0, reported);
}
