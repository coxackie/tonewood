/* Independent matrix and timing reference. Align the first nonzero event
 * against either channel, then check every frame, including silence. */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

enum { GAP = 4096, EVENTS = 5, LENGTH = GAP * (EVENTS + 2) };
static const float pulse[EVENTS][2] = {
    {.25f, 0}, {0, -.25f}, {.25f, .25f}, {.25f, -.25f}, {-.125f, .0625f}
};
static float audio[4 * LENGTH][2];
static double expected[LENGTH][2];

int main(int argc, char **argv)
{
    if (argc == 1) {
        for (int i = 0; i < EVENTS; i++)
            for (int ch = 0; ch < 2; ch++)
                audio[(i + 1) * GAP][ch] = pulse[i][ch];
        assert(fwrite(audio, sizeof *audio, LENGTH, stdout) == LENGTH);
        return 0;
    }
    assert(argc == 7);
    for (int ch = 0; ch < 2; ch++) {
        double left = atof(argv[1 + 2 * ch]), right = atof(argv[2 + 2 * ch]);
        int delay = atoi(argv[5 + ch]);
        assert(delay >= 0 && delay < GAP);
        for (int i = 0; i < EVENTS; i++)
            expected[i * GAP + delay][ch] = left * pulse[i][0] + right * pulse[i][1];
    }
    int count = fread(audio, sizeof *audio, 4 * LENGTH, stdin);
    assert(feof(stdin) && count > EVENTS * GAP);
    int start = 0, first = 0;
    while (start < count && !audio[start][0] && !audio[start][1]) start++;
    while (first < LENGTH && !expected[first][0] && !expected[first][1]) first++;
    int offset = start - first;
    assert(first < LENGTH && offset >= 0 && offset + EVENTS * GAP < count);
    double worst = 0;
    for (int i = 0; i < count; i++) {
        for (int ch = 0; ch < 2; ch++) {
            int k = i - offset;
            double ref = k >= 0 && k < LENGTH ? expected[k][ch] : 0;
            double error = fabs(audio[i][ch] - ref);
            if (!(error < 1e-6)) {
                fprintf(stderr, "Frame %d channel %d: got %.9g expected %.9g\n", k, ch, audio[i][ch], ref);
                return EXIT_FAILURE;
            }
            if (error > worst) worst = error;
        }
    }
    printf("maximum error %.3g FS\n", worst);
    return 0;
}
