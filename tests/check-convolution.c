/* Synthetic IR layouts, import, storage, resampling and live mix changes. */
#include "eq.h"
#include <fcntl.h>

enum { FLOATING = 1, EXTENSIBLE = 2, TRUNCATED = 4, TAPS = 16384 };
typedef struct { int frame; double value[4]; } Row;
#define ROWS(...) ((const Row[]){ __VA_ARGS__, { .frame = -1 } })

static void little_endian(char *p, uint32_t value, int width)
{
    value = GUINT32_TO_LE(value);
    memcpy(p, &value, width);
}

/* Keep the fixture independent of libsndfile's choice of headers and rounding.
 * For truncation only the outer RIFF size follows the shortened file. */
static void kernel(int rate, int channels, int bits, int flags, int frames, const Row *taps)
{
    const Row matrix[] = {
        { 0, { .5, 0, 0, .25 } }, { 17, { 0, -.125, .375, 0 } },
        { 519, { .125, .25, -.0625, -.25 } }, { frames - 1, { .0625, -.03125, .125, -.125 } },
        { .frame = -1 }
    };
    int width = bits / 8, stride = channels * width, tag = flags & FLOATING ? 3 : 1;
    int fmt = flags & EXTENSIBLE ? 40 : 16, header = 28 + fmt;
    int size = header + frames * stride;
    g_autofree char *wav = g_malloc0(size);
    char *data = wav + header;
    if (flags & TRUNCATED) size -= 16;
    memcpy(wav, "RIFF", 4);
    little_endian(wav + 4, size - 8, 4);
    memcpy(wav + 8, "WAVEfmt ", 8);
    little_endian(wav + 16, fmt, 4);
    little_endian(wav + 20, flags & EXTENSIBLE ? 0xfffe : tag, 2);
    little_endian(wav + 22, channels, 2);
    little_endian(wav + 24, rate, 4);
    little_endian(wav + 28, rate * stride, 4);
    little_endian(wav + 32, stride, 2);
    little_endian(wav + 34, bits, 2);
    if (flags & EXTENSIBLE) {
        little_endian(wav + 36, 22, 2);
        little_endian(wav + 38, bits, 2);
        little_endian(wav + 44, tag, 4);
        memcpy(wav + 48, "\x00\x00\x10\x00\x80\x00\x00\xaa\x00\x38\x9b\x71", 12);
    }
    memcpy(data - 8, "data", 4);
    little_endian(data - 4, frames * stride, 4);
    for (const Row *row = taps ? taps : matrix; row->frame >= 0; row++) {
        assert(row->frame < frames && channels <= 4);
        for (int i = 0; i < channels; i++) {
            uint32_t sample;
            if (flags & FLOATING) {
                float f = row->value[i];
                assert(width == sizeof f);
                memcpy(&sample, &f, sizeof sample);
            } else {
                sample = (int32_t)ldexp(row->value[i], bits - 1);
            }
            little_endian(data + row->frame * stride + i * width, sample, width);
        }
    }
    assert(g_file_set_contents(ROOM, wav, size, NULL));
}

static Snapshot *selected_ir(const char *mix)
{
    Snapshot *s = snapshot();
    EQ(field(s, "ir"), "1");
    EQ(field(s, "ir_mix"), mix);
    return s;
}

static void pulses(int rate)
{
    g_assert_cmpint(finish(start_cmd(NULL, "in.raw", ARGS(BIN "impulse")), 3), ==, 0);
    capture(rate, EFFECT, false);
}

static void check(int rate, const char *path, const char *mix)
{
    pulses(rate);
    int fd = open("out.raw", O_RDONLY);
    assert(fd >= 0);
    pid_t pid = spawn_fds(fd, 1, 2, ARGS(BIN "impulse", path, mix));
    close(fd);
    g_assert_cmpint(finish(pid, 3), ==, 0);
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
    reject(NULL, route, "ir-mix");
    reject(NULL, route, "ir-mix", "50", "1");
    const char *bad[] = { "", "-1", "-0", "+1", "00", "01", "101", "1.0", "1e1", "0x10", " 1", "1 ", "1\n",
                          "50%", "on", "off", "99999999999999999999" };
    for (size_t i = 0; i < G_N_ELEMENTS(bad); i++) reject(NULL, route, "ir-mix", bad[i]);
    kernel(48000, 3, 32, 0, TAPS, ROWS({0, {.5, .5, .5}}));
    reject("mono, stereo", route, "ir", ROOM);
    kernel(48000, 4, 8, 0, TAPS, NULL);
    reject("PCM16", route, "ir", ROOM);
    kernel(32000, 4, 32, 0, TAPS, NULL);
    reject("44.1 or 48", route, "ir", ROOM);
    kernel(48000, 4, 32, 0, 96001, NULL);
    reject("two seconds", route, "ir", ROOM);
    g_autofree char *oversized = g_malloc0((1 << 21) + 1);
    assert(g_file_set_contents(ROOM, oversized, (1 << 21) + 1, NULL));
    reject("2 MiB", route, "ir", ROOM);
    kernel(48000, 4, 32, 0, TAPS, ROWS({0, {.5, 0, -.5, 0}}));
    reject("silence", route, "ir", ROOM);
    kernel(48000, 4, 32, TRUNCATED, TAPS, NULL);
    reject("incomplete", route, "ir", ROOM);
    kernel(48000, 4, 32, FLOATING, TAPS, ROWS({0, {.5, 0, NAN, .25}}));
    reject("non-finite", route, "ir", ROOM);
    kernel(48000, 4, 32, FLOATING, TAPS, ROWS({0, {.5, INFINITY, 0, .25}}));
    reject("non-finite", route, "ir", ROOM);

    g_dir_rewind(dir);
    while ((name = g_dir_read_name(dir))) {
        g_autofree char *path = g_strconcat(RUNTIME "/", name, NULL);
        g_autoptr(GBytes) current = read_bytes(path);
        GBytes *original = g_hash_table_lookup(before, path);
        assert(original && g_bytes_equal(original, current));
        g_hash_table_remove(before, path);
    }
    assert(!g_hash_table_size(before));
    puts("  Rejected invalid layouts, encoding, size, rate, length, truncation, silent output and NaN/Inf");
}

static void resampled(const char *route, int rate)
{
    int source = rate == 48000 ? 44100 : 48000;
    kernel(source, 4, 32, 0, TAPS, ROWS({0, {.125, .125, .125, .125}}, {source / 20, {.75, -.25, .5, -.625}}));
    apply(route, "ir", ROOM);
    g_autofree char *hz = g_strdup_printf("%d", source);
    expect("impulse_rate", hz);
    pulses(rate);
    size_t n, start = 0;
    g_autofree Frame *data = recording(&n);
    while (start < n && fabs(data[start].l) <= .025) start++;
    assert(n - start >= 20480 + 4096);
    for (int i = 0; i < 4; i++) {
        const Frame *window = data + start + (i / 2) * 20480;
        int peak = 0;
        double value = 0;
        for (int j = 0; j < 4096; j++) {
            double x = i % 2 ? window[j].r : window[j].l;
            if (fabs(x) > fabs(value)) {
                peak = j;
                value = x;
            }
        }
        g_assert_cmpint(abs(peak - rate / 20), <=, 2);
        assert((value > 0) == (i == 0 || i == 3));
    }
    printf("  %d → %d Hz: all four signs and 50 ms separations passed\n", source, rate);
}

static bool same_level(Frame sample, Frame expected)
{
    return nearbyint(sample.l * 1e5) == expected.l * 1e5 && nearbyint(sample.r * 1e5) == expected.r * 1e5;
}

static void live(const char *route)
{
    room(route, &(Tap){16384, 8192}, 1);
    apply(route, "trim", "0.5");
    apply(route, "eq", "pk:1000:0:1");
    /* Swap after convolution. Reloading this delay would insert a silent gap. */
    apply(route, "stereo", "100:0:1:1000:1000:0:0");
    g_autofree Frame *signal = g_new(Frame, 96000);
    for (int i = 0; i < 96000; i++) signal[i] = (Frame){.25f, -.5f};
    write_frames(signal, 96000);
    Playback p = playback(48000, EFFECT, true, ARGS("in.raw"));
    const char *mix[] = { "50", "0", "100" };
    for (size_t i = 0; i < G_N_ELEMENTS(mix); i++) {
        g_usleep(250000);
        apply(route, "ir-mix", mix[i]);
        snapshot_free(selected_ir(mix[i]));
        matched(route, strcmp(mix[i], "0") ? 15 : 14, "verify");
    }
    finish_playback(p);
    size_t n, onset = 0, seen = 0;
    g_autofree Frame *data = recording(&n);
    while (onset < n && data[onset].r <= .01) onset++;
    assert(n - onset >= 96000 - 4800);
    const Frame levels[] = { {-.0625, .0625}, {-.15625, .09375}, {-.25, .125}, {-.0625, .0625} };
    for (size_t i = onset + 4800; i < onset + 96000 - 4800; i++) {
        if (seen && same_level(data[i], levels[seen - 1])) continue;
        if (seen >= G_N_ELEMENTS(levels) || !same_level(data[i], levels[seen]))
            g_error("Unexpected level at frame %zu: %g, %g", i - onset, data[i].l, data[i].r);
        seen++;
    }
    g_assert_cmpuint(seen, ==, G_N_ELEMENTS(levels));
}

static void matrix(int rate, const char *mix)
{
    g_autofree char *route = activate();
    kernel(rate, 4, 32, 0, TAPS, NULL);
    g_autoptr(GBytes) original = read_bytes(ROOM);
    g_free(control(ARGS(controller, route, "ir", ROOM), 0, "max output absolute sum 1.25 "));
    g_autoptr(Snapshot) imported = selected_ir("100");
    EQ(field(imported, "impulse_channels"), "4");
    EQ(field(imported, "impulse_frames"), "16384");
    EQ(field(imported, "impulse_encoding"), "PCM32");
    EQ(field(imported, "impulse_rate"), rate == 48000 ? "48000" : "44100");
    if (strcmp(mix, "100")) apply(route, "ir-mix", mix);
    check(rate, ROOM, mix);
    g_autofree char *name = g_strdup_printf("Matrix %d %s", rate, mix);
    apply(route, "save", name);
    assert(!unlink(ROOM));
    apply(route, "bypass");
    measure(rate, EFFECT, true, 1);
    apply(route, "ir", "off");
    expect("ir_mix", mix);
    apply(route, "ir-mix", "1");
    g_autoptr(Snapshot) changed = selected_ir("1");
    EQ(field(changed, "bypass"), "1");
    EQ(field(changed, "preset_modified"), "1");
    measure(rate, EFFECT, true, 1);
    apply(route, "ir", "off");
    apply(route, "load", name);
    g_autoptr(Snapshot) loaded = selected_ir(mix);
    EQ(field(loaded, "bypass"), "1");
    EQ(field(loaded, "preset_modified"), "0");
    apply(route, "restore");
    g_autofree char *path = g_build_filename(RUNTIME, field(loaded, "impulse"), NULL);
    check(rate, path, mix);
    deactivate(route);

    g_autofree char *key = destination(), *resumed = ctl("resume", "--device", key);
    g_autoptr(Snapshot) fixed = selected_ir(mix);
    EQ(field(fixed, "impulse_channels"), "4");
    EQ(field(fixed, "preset_modified"), "0");
    g_autofree char *private = g_build_filename(RUNTIME, field(fixed, "impulse"), NULL);
    g_autoptr(GBytes) stored = read_bytes(private);
    assert(g_bytes_equal(original, stored));
    check(rate, private, mix);
    deactivate(resumed);
    printf("  %d, %s%% mix: bypass, named preset, original bytes and fixed startup passed\n", rate, mix);
}

static void encoding(const char *route, const char *expected)
{
    apply(route, "ir", ROOM);
    expect("impulse_encoding", expected);
    check(48000, ROOM, "100");
}

static void layouts(int rate)
{
    Session s = session(rate);
    g_autofree char *route = activate();
    expect("ir_mix", NULL);
    reject(NULL, route, "ir-mix", "50");
    if (rate == 48000) {
        kernel(rate, 4, 32, 0, 96000, NULL);
        apply(route, "ir", ROOM);
        rejections(route);
        kernel(rate, 1, 24, 0, TAPS, ROWS({0, {.37501}}, {1025, {-.12501}}));
        encoding(route, "PCM24");
        kernel(rate, 2, 32, FLOATING, TAPS, ROWS({0, {.5, -.125}}));
        encoding(route, "Float32");
        kernel(rate, 4, 16, EXTENSIBLE, TAPS, NULL);
        encoding(route, "PCM16");
        kernel(rate, 4, 32, FLOATING | EXTENSIBLE, TAPS, NULL);
        encoding(route, "Float32");
    }
    resampled(route, rate);
    /* Delayed mono must not shift dry; inverted right cancels exactly at 50%. */
    for (int channels = 1; channels <= 2; channels++) {
        const char *mix = channels == 1 ? "63" : "50";
        kernel(rate, channels, 32, 0, TAPS, channels == 1 ? ROWS({37, {-.75}}, {1025, {.125}}) :
                                                         ROWS({0, {.5, -1}}, {519, {-.125, 0}}));
        apply(route, "ir", ROOM);
        snapshot_free(selected_ir("100"));
        apply(route, "ir", "off");
        apply(route, "ir-mix", mix);
        snapshot_free(selected_ir(mix));
        check(rate, ROOM, mix);
    }
    apply(route, "ir-mix", "0");
    snapshot_free(selected_ir("0"));
    check(rate, ROOM, "0");
    if (rate == 48000) live(route);
    deactivate(route);
    matrix(rate, "100");
    matrix(rate, "37");
    end_session(s);
}

static void cost(int channels, const char *mix)
{
    Session s = session(48000);
    g_autofree char *route = activate();
    force_clock("quantum", 512);
    /* Only FR traverses the graph. Delay RL to keep the direct FL timing marks intact. */
    kernel(48000, channels, 32, 0, TAPS, ROWS({0, {.5, channels == 2 ? .25 : .125, 0, .25}},
                                             {TAPS - 1, {.0625, .0625, .0625, .0625}}));
    apply(route, "ir", ROOM);
    if (strcmp(mix, "100")) apply(route, "ir-mix", mix);
    snapshot_free(selected_ir(mix));
    printf("%d paths, %d taps, %s%% mix:\n", channels, TAPS, mix);
    double wet = atoi(mix) / 100.0, gain = 1 - wet + wet * .25;
    latency(48000, &gain, 1);
    pid_t host = host_pid(), play = busy_player();
    matched(route, 1, "verify");
    driver(48000, 512);
    playing_cost(host);
    stop(play);
    idle(&host, 1, 3);
    deactivate(route);
    end_session(s);
}

int main(int argc, char **argv)
{
    test_init();
    if (argc == 2 && !strcmp(argv[1], "--cost")) {
        for (int channels = 2; channels <= 4; channels += 2) {
            cost(channels, "100");
            cost(channels, "50");
        }
    } else if (argc > 1) {
        Session s = session(48000);
        g_autofree char *route = activate();
        for (int i = 1; i < argc; i++) {
            apply(route, "ir", argv[i]);
            g_autoptr(Snapshot) info = snapshot();
            EQ(field(info, "impulse_rate"), "48000");
            assert(field(info, "impulse_encoding") && field(info, "impulse_channels"));
            printf("%s %s %s 48000\n", argv[i], field(info, "impulse_encoding"), field(info, "impulse_channels"));
            check(48000, argv[i], "100");
        }
        deactivate(route);
        end_session(s);
    } else {
        layouts(48000);
        layouts(44100);
    }
}
