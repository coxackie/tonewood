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

static const double tolerance = 1e-5;

static int matches(struct frame x, double left, double right)
{
    return fabs(x.l - left) < tolerance && fabs(x.r - right) < tolerance;
}

struct hits { unsigned l, r; };

static void compare(struct hits *hits, struct frame f, double l, double r)
{
    hits->l += fabs(f.l - l) < tolerance;
    hits->r += fabs(f.r - r) < tolerance;
}

/* Only after a fixed EQ + room mismatch. Compare active audio after the filter
 * history settles, never the silent tail. +q means capture[i] matches reference[i+q]. */
static void evidence(unsigned since, bool last, struct frame f, double l, double r)
{
    enum { MIN_Q = 128, QUANTA = 4, MAX_Q = MIN_Q << (QUANTA - 1) };
    static struct point { struct frame got; double l, r; } ring[MAX_Q];
    static struct hits zero, aligned, ahead[QUANTA], behind[QUANTA];
    static unsigned silent, checked;
    zero.l += f.l == 0;
    zero.r += f.r == 0;
    silent += !f.l && !f.r;
    if (since >= HISTORY + MAX_Q) {
        checked++;
        compare(&aligned, f, l, r);
        for (unsigned j = 0, q = MIN_Q; j < QUANTA; j++, q *= 2) {
            const struct point *prev = &ring[(since - q) % MAX_Q];
            compare(&ahead[j], prev->got, l, r);
            compare(&behind[j], f, prev->l, prev->r);
        }
    }
    ring[since % MAX_Q] = (struct point){f, l, r};
    if (!last) return;
    fprintf(stderr, "  Payload zeros from mismatch L/R/stereo: %u/%u/%u\n", zero.l, zero.r, silent);
    if (!checked) return;
    fprintf(stderr, "  Settled matches L/R over %u frames, reference offset 0: %u/%u",
            checked, aligned.l, aligned.r);
    for (unsigned j = 0, q = MIN_Q; j < QUANTA; j++, q *= 2)
        fprintf(stderr, "; +%u: %u/%u, -%u: %u/%u", q, ahead[j].l, ahead[j].r, q, behind[j].l, behind[j].r);
    fputc('\n', stderr);
}

static int verify(unsigned count, bool expect_both)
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
    unsigned i = 0, first = count + HISTORY;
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
        if (expect_both && i < first && !(mask & (1 << 3))) {
            first = i;
            fprintf(stderr, "  EQ + room frame %u: got %.9g, %.9g; expected %.9g, %.9g\n", i, f.l, f.r, bl, br);
        }
        if (i >= first && i < count) evidence(i - first, i + 1 == count, f, bl, br);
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
        return verify(n, false);
    if (strcmp(argv[1], "verify-both") == 0)
        return verify(n, true);
    return 1;
}
