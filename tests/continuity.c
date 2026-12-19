/* Offline reference for uninterrupted stereo playback, including the tail.
 * The source is reproducible without keeping long recordings in memory. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { HISTORY = 8192, EQ_TAPS = 384 };
struct frame { float l, r; };
_Static_assert(sizeof(struct frame) == 8, "requires packed float32 stereo");

static float sample(void)
{
    static uint32_t state = 1;
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    float amplitude = (32768 + (state & 32767)) * 0x1p-19f;
    return state >> 31 ? amplitude : -amplitude;
}

static struct frame next(void)
{
    float left = sample();
    return (struct frame){left, sample()};
}

static int generate(unsigned count)
{
    const struct frame padding[HISTORY] = {0};
    if (fwrite(padding, sizeof padding, 1, stdout) != 1)
        return 1;
    for (unsigned i = 0; i < count; i++) {
        struct frame f = next();
        if (fwrite(&f, sizeof f, 1, stdout) != 1)
            return 1;
    }
    return fwrite(padding, sizeof padding, 1, stdout) != 1 || fflush(stdout) != 0;
}

static int matches(struct frame x, double left, double right)
{
    return fabs(x.l - left) < 1e-5 && fabs(x.r - right) < 1e-5;
}

static int verify(unsigned count)
{
    static struct frame dry[HISTORY], eq[HISTORY], room[HISTORY];
    float tone[EQ_TAPS];
    unsigned taps[32], ntaps = 0;
    FILE *ref = fopen("reference.raw", "rb");
    if (!ref || fread(tone, sizeof tone, 1, ref) != 1 ||
        fread(room, sizeof room, 1, ref) != 1)
        return 1;
    fclose(ref);
    for (unsigned i = 0; i < HISTORY; i++) {
        if (room[i].l == 0 && room[i].r == 0)
            continue;
        if (ntaps == sizeof taps / sizeof *taps)
            return 1;
        taps[ntaps++] = i;
    }
    struct frame f;
    unsigned i = 0;
    size_t bytes;
    while ((bytes = fread(&f, 1, sizeof f, stdin)) == sizeof f) {
        if (!(fabsf(f.l) < 1 && fabsf(f.r) < 1))
            return 1;
        if (!i && matches(f, 0, 0))
            continue;
        if (i >= count + HISTORY) {
            if (!matches(f, 0, 0))
                return 1;
            continue;
        }
        unsigned k = i % HISTORY;
        dry[k] = i < count ? next() : (struct frame){0};
        /* Use the independently measured tone impulse, not a second IIR
         * implementation. Reflection delays are known from the fixture. */
        double l = 0, r = 0;
        for (unsigned j = 0; j < EQ_TAPS; j++) {
            struct frame x = dry[(k + HISTORY - j) % HISTORY];
            l += tone[j] * x.l;
            r += tone[j] * x.r;
        }
        eq[k] = (struct frame){l, r};
        double rl = 0, rr = 0, bl = 0, br = 0;
        for (unsigned j = 0; j < ntaps; j++) {
            unsigned t = taps[j], p = (k + HISTORY - t) % HISTORY;
            rl += room[t].l * dry[p].l;
            rr += room[t].r * dry[p].r;
            bl += room[t].l * eq[p].l;
            br += room[t].r * eq[p].r;
        }
        /* Return all matching states per frame, since more than one can
         * legitimately match during silence. Dry must be bit-exact. */
        int mask = (f.l == dry[k].l && f.r == dry[k].r) |
                   (matches(f, l, r) << 1) | (matches(f, rl, rr) << 2) |
                   (matches(f, bl, br) << 3);
        if (putchar(mask) == EOF)
            return 1;
        i++;
    }
    if (bytes || ferror(stdin) || i != count + HISTORY) {
        fprintf(stderr, "short or incomplete capture: %u / %u frames\n", i, count + HISTORY);
        return 1;
    }
    return fflush(stdout) != 0;
}

int main(int argc, char **argv)
{
    if (argc != 3)
        return 1;
    unsigned long n = strtoul(argv[2], NULL, 10);
    if (!n || n > 48000 * 120)
        return 1;
    if (strcmp(argv[1], "generate") == 0)
        return generate(n);
    if (strcmp(argv[1], "verify") == 0)
        return verify(n);
    return 1;
}
