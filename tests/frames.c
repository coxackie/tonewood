/* Generate or verify a stereo float32 stream, allowing silence around the payload. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct frame { float left, right; };
_Static_assert(sizeof(struct frame) == 8, "expected packed stereo floats");

static struct frame sample(unsigned i)
{
    /* The difference encodes gain; either channel also identifies the exact
     * frame. All values and test gains are exactly representable in float32. */
    float left = (131072 + i) * 0x1p-21f;
    return (struct frame){ left, left - 0.25f };
}

static int generate(unsigned count)
{
    const struct frame padding[8192] = {0};
    if (fwrite(padding, sizeof padding, 1, stdout) != 1)
        return 1;
    for (unsigned i = 0; i < count; i++) {
        struct frame f = sample(i);
        if (fwrite(&f, sizeof f, 1, stdout) != 1)
            return 1;
    }
    return fwrite(padding, sizeof padding, 1, stdout) != 1 || fflush(stdout) != 0;
}

static int verify(unsigned count)
{
    struct frame f;
    unsigned i = 0, errors = 0;
    float previous = 0;
    size_t bytes;
    while ((bytes = fread(&f, 1, sizeof f, stdin)) == sizeof f) {
        if ((i == 0 || i == count) && f.left == 0 && f.right == 0)
            continue;
        float gain = (f.left - f.right) * 4;
        struct frame expected = sample(i);
        if (i >= count || !isfinite(gain) || gain <= 0 ||
            f.left != expected.left * gain || f.right != expected.right * gain) {
            if (++errors <= 3)
                fprintf(stderr, "frame %u: got %.9g, %.9g; dry %.9g, %.9g\n",
                        i, f.left, f.right, expected.left, expected.right);
        } else if (gain != previous) {
            printf("%u %.9g\n", i, (double)gain);
            previous = gain;
        }
        i++;
    }
    if (ferror(stdin) || bytes || i != count || errors) {
        fprintf(stderr, "frames: %u/%u, mismatches: %u, trailing bytes: %zu\n",
                i, count, errors, bytes);
        return 1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc != 3)
        return 1;
    unsigned long count = strtoul(argv[2], NULL, 10);
    if (count == 0 || count > 393216)
        return 1;
    if (strcmp(argv[1], "generate") == 0)
        return generate((unsigned)count);
    if (strcmp(argv[1], "verify") == 0)
        return verify((unsigned)count);
    return 1;
}
