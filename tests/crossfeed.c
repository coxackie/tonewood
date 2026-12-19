/* One uninterrupted libbs2b pass, independent of graph coefficients and quanta. */
#include <assert.h>
#include <bs2b.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { GAP = 4096, FRAMES = 6 * GAP };
static float reference[2 * FRAMES], capture[4 * FRAMES][2];

static void filter(int rate, const char *profile, float *samples, int frames)
{
    uint32_t level = !strcmp(profile, "default") ? BS2B_DEFAULT_CLEVEL :
                     !strcmp(profile, "cmoy") ? BS2B_CMOY_CLEVEL :
                     !strcmp(profile, "jmeier") ? BS2B_JMEIER_CLEVEL : 0;
    assert(level && (rate == 44100 || rate == 48000));
    t_bs2bdp state = bs2b_open();
    assert(state);
    bs2b_set_srate(state, rate);
    bs2b_set_level(state, level);
    bs2b_cross_feed_f(state, samples, frames);
    bs2b_close(state);
}

static int compare(double tolerance)
{
    int bytes = fread(capture, 1, sizeof capture, stdin);
    int count = bytes / sizeof *capture, first = 0;
    while (first < count && fabs(capture[first][0]) < .01 && fabs(capture[first][1]) < .01)
        first++;
    if (!feof(stdin) || bytes % sizeof *capture || count - first < FRAMES - GAP) {
        fprintf(stderr, "Missing impulse or incomplete capture: %d bytes, onset %d\n", bytes, first);
        return EXIT_FAILURE;
    }
    double worst = 0;
    int frame = first, channel = 0;
    float expected = 0;
    for (int i = 0; i < count; i++) {
        int k = i - first + GAP;
        for (int ch = 0; ch < 2; ch++) {
            float ref = k >= 0 && k < FRAMES ? reference[2*k + ch] : 0;
            double error = fabs((double)capture[i][ch] - ref);
            if (!isfinite(error) || error > worst) {
                worst = error;
                frame = i;
                channel = ch;
                expected = ref;
            }
        }
    }
    printf("max error %.3g FS\n", worst);
    if (!(worst < tolerance)) {
        fprintf(stderr, "Frame %d %s: got %.9g, expected %.9g (limit %.3g FS)\n",
                frame - first, channel ? "FR" : "FL", capture[frame][channel], expected, tolerance);
        return EXIT_FAILURE;
    }
    return 0;
}

int main(int argc, char **argv)
{
    assert(argc == 2 || argc == 4);
    if (argc == 4 && !strcmp(argv[1], "kernel")) {
        float pulse[2 * 256] = {0, .5f};
        filter(atoi(argv[2]), argv[3], pulse, 256);
        for (int i = 0; i < 256; i++) printf("%.9g\n", 2 * pulse[2*i + 1]);
        return 0;
    }
    bool chain = !strcmp(argv[1], "chain"), hot = !strcmp(argv[1], "hot");
    assert(chain || hot || !strcmp(argv[1], "plain"));
    reference[2 * GAP] = .375f;
    reference[3 * GAP + 1] = -.25f;
    for (int i = 2 * GAP; i < 3 * GAP; i++) {
        reference[2*i] = i < 5 * GAP / 2 ? -.484375f : .484375f;
        reference[2*i + 1] = .484375f;
    }
    for (int i = 3 * GAP; i < 5 * GAP; i++) {
        reference[2*i] = .25 * sin(.039 * i) + .0625;
        reference[2*i + 1] = .1875 * cos(.21 * i) - .125 * sin(.011 * i);
    }
    if (argc == 2) {
        if (hot) for (int i = 0; i < 2 * FRAMES; i++) reference[i] *= 2;
        return fwrite(reference, sizeof reference, 1, stdout) != 1;
    }
    /* Half trim, flat EQ and unequal one-tap IRs precede crossfeed. Only
     * the final Stereo Tools stage inverts the left speaker. */
    if (chain) {
        for (int i = 0; i < FRAMES; i++) {
            reference[2*i] *= .25f;
            reference[2*i + 1] *= .125f;
        }
    }
    filter(atoi(argv[2]), argv[3], reference, FRAMES);
    /* Keep libbs2b below its clamp. The doubled step must overshoot in the
     * float graph even though both input channels remain below full scale. */
    float peak = 0;
    for (int i = 0; i < 2 * FRAMES; i++) {
        assert(fabs(reference[i]) < 1);
        if (hot) reference[i] *= 2;
        if (chain && !(i % 2)) reference[i] = -reference[i];
        peak = fmaxf(peak, fabsf(reference[i]));
    }
    assert(!hot || peak > 1);
    return compare(hot ? 4e-6 : 2e-6);
}
