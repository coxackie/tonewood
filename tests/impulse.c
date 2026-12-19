/* Compare both downstream channels with the original IR for left, right and
 * simultaneous impulses. Independent of the controller and its graph builder. */
#include <assert.h>
#include <math.h>
#include <sndfile.h>
#include <stdio.h>
#include <stdlib.h>

enum { WINDOW = 20480, EVENTS = 3 };
static const float pulses[EVENTS][2] = {{.5f, 0}, {0, -.25f}, {.125f, .25f}};
static float audio[8 * WINDOW][2];
static double reference[EVENTS * WINDOW][2];

int main(int argc, char **argv)
{
    if (argc == 1) {
        for (int i = 0; i < EVENTS; i++)
            for (int j = 0; j < 2; j++)
                audio[WINDOW / 2 + i * WINDOW][j] = pulses[i][j];
        size_t count = (EVENTS + 1) * WINDOW;
        assert(fwrite(audio, sizeof *audio, count, stdout) == count);
        return 0;
    }
    assert(argc == 2 || argc == 3);
    int mix = argc == 3 ? atoi(argv[2]) : 100;
    assert(mix >= 0 && mix <= 100);
    double wet = mix / 100.0;
    SF_INFO info = {0};
    SNDFILE *file = sf_open(argv[1], SFM_READ, &info);
    assert(file && info.frames > 0 && info.frames < WINDOW);
    assert(info.channels == 1 || info.channels == 2 || info.channels == 4);
    for (int i = 0; i < info.frames; i++) {
        double h[4];
        assert(sf_readf_double(file, h, 1) == 1);
        for (int event = 0; event < EVENTS; event++) {
            double l = pulses[event][0], r = pulses[event][1];
            double *out = reference[event * WINDOW + i];
            out[0] = l * h[0] + (info.channels == 4 ? r * h[2] : 0);
            out[1] = info.channels == 4 ? l * h[1] + r * h[3] : r * h[info.channels - 1];
            /* The dry pulse stays at frame zero, even for a delayed IR. */
            for (int ch = 0; ch < 2; ch++)
                out[ch] = wet * out[ch] + (i == 0 ? (1 - wet) * pulses[event][ch] : 0);
        }
    }
    assert(sf_close(file) == 0);
    int count = fread(audio, sizeof *audio, 8 * WINDOW, stdin);
    assert(feof(stdin) && count > EVENTS * WINDOW);
    /* Align on the first direct peak rather than trimming quiet leading taps. */
    int peak = 0, first = 0;
    for (int i = 0; i < info.frames; i++)
        if (fabs(reference[i][0]) > fabs(reference[peak][0])) peak = i;
    assert(fabs(reference[peak][0]) > .001);
    while (first < count && fabs(audio[first][0]) < .5 * fabs(reference[peak][0])) first++;
    int found = first;
    for (int i = first; i < count && i < first + info.frames; i++)
        if (fabs(audio[i][0]) > fabs(audio[found][0])) found = i;
    int offset = found - peak;
    assert(offset >= 0 && count >= offset + EVENTS * WINDOW);
    double worst = 0;
    for (int i = 0; i < count; i++) {
        for (int j = 0; j < 2; j++) {
            int k = i - offset;
            double expected = k >= 0 && k < EVENTS * WINDOW ? reference[k][j] : 0;
            double error = fabs(audio[i][j] - expected);
            assert(isfinite(error));
            if (error > worst) worst = error;
        }
    }
    printf("  IR channels: %d at %d Hz, %d taps, %d%% mix: max output error %.3g FS\n",
           info.channels, info.samplerate, (int)info.frames, mix, worst);
    fflush(stdout);
    assert(worst < 2e-6);
    return EXIT_SUCCESS;
}
