/* One 4-channel monitor: A on FL/FR, B on RL/RR. Decode each pair without
 * assuming either continuity or the gain/IR that was supposed to be loaded. */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdbool.h>
#include <string.h>

enum { DRY, A, B, TRIM_B, MIX_AB, MIX_BA, UNKNOWN, STATES };
static const float scale[][2] = {
    { 1, 1 }, { .25f, .125f }, { .03125f, .0625f },
    { .125f, .125f }, { .125f, .25f }, { .0625f, .03125f }
};

static void generate(void)
{
    /* Split a source frame number over two ten-bit digits. Non-overlapping
     * amplitude ranges distinguish powers of two even after FFT roundoff. */
    for (int i = 0; i < 1024 * 1024; i++) {
        float pair[] = { (1024 + i % 1024) / 4096.f, -(1024 + i / 1024) / 4096.f };
        assert(fwrite(pair, sizeof pair, 1, stdout) == 1);
    }
    assert(fflush(stdout) == 0);
}

static int digit(float value)
{
    float v = value * 4096 - 1024;
    if (!(v > -0.1f && v < 1023.1f) || fabsf(v - roundf(v)) > .1f)
        return -1;
    return (int)roundf(v);
}

static int identify(const float *pair, int *id)
{
    for (int s = DRY; s < UNKNOWN; s++) {
        int low = digit(pair[0] / scale[s][0]), high = digit(-pair[1] / scale[s][1]);
        if (low >= 0 && high >= 0) {
            *id = low + high * 1024;
            return s;
        }
    }
    *id = -1;
    return UNKNOWN;
}

int main(int argc, char **argv)
{
    if (argc == 1) {
        generate();
        return 0;
    }
    bool strict = argc == 4 && !strcmp(argv[3], "strict");
    assert(argc == 3 || strict);
    int expected[2];
    for (int i = 0; i < 2; i++) {
        const char *codes = "DABT";
        const char *s = strchr(codes, argv[i + 1][0]);
        assert(s && *s);
        expected[i] = s - codes;
    }
    int counts[2][STATES] = {0}, prev = -1, dest = -1, switches = 0, overlap = 0;
    int gaps = 0, silent = 0, longest = 0, skipped = 0, back = 0, wrong = 0, worst = 0;
    float frame[4];
    size_t n, position = 0;
    while ((n = fread(frame, 1, sizeof frame, stdin)) == sizeof frame) {
        int active = 0;
        for (int i = 0; i < 2; i++) {
            const float *pair = frame + i * 2;
            if (fabsf(pair[0]) < 1e-6f && fabsf(pair[1]) < 1e-6f)
                continue;
            int id, state = identify(pair, &id);
            counts[i][state]++;
            if (dest >= 0 && dest != i) {
                switches++;
                wrong = 0;
            }
            dest = i;
            if (state != expected[i]) {
                if (strict && !worst)
                    fprintf(stderr, "First wrong frame %zu at %c: %.9g %.9g, state=%d source=%d prior=%d\n",
                            position, 'A' + i, pair[0], pair[1], state, id, prev);
                if (++wrong > worst) worst = wrong;
            } else {
                wrong = 0;
            }
            if (prev >= 0 && id >= 0) {
                int delta = id - prev - 1;
                if (delta > 0) skipped += delta;
                if (strict && delta < 0 && !back)
                    fprintf(stderr, "First non-increasing frame %zu at %c: source=%d prior=%d\n",
                            position, 'A' + i, id, prev);
                if (delta < 0) back -= delta;
            }
            prev = id;
            active++;
        }
        if (strict && active == 2 && !overlap)
            fprintf(stderr, "First overlap at frame %zu: %.9g %.9g / %.9g %.9g\n",
                    position, frame[0], frame[1], frame[2], frame[3]);
        position++;
        if (active) {
            if (active == 2) overlap++;
            if (gaps > longest) longest = gaps;
            silent += gaps;
            gaps = 0;
        } else if (dest >= 0) {
            wrong = 0;
            gaps++;
        }
    }
    assert(n == 0 && !ferror(stdin));
    printf("switches=%d silent=%d longest=%d skipped=%d backwards=%d overlap=%d worst_wrong=%d\n",
           switches, silent, longest, skipped, back, overlap, worst);
    assert(switches >= 12);
    for (int i = 0; i < 2; i++) {
        int *v = counts[i];
        printf("  %c: dry=%d A=%d B=%d trimB=%d mixed=%d/%d unknown=%d\n", 'A'+i, v[DRY], v[A], v[B],
               v[TRIM_B], v[MIX_AB], v[MIX_BA], v[UNKNOWN]);
        assert(v[expected[i]] >= 4096);
    }
    fflush(stdout);
    if (strict) assert(!worst && !overlap && !back);
    return 0;
}
