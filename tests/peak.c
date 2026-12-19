/* Independent whole-stream check, including release across buffer boundaries. */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

enum { N = 48000, MAX = 3 * N };
static float signal[N][2], capture[MAX][2];

int main(int argc, char **argv)
{
    assert(argc == 1 || argc == 4);
    for (int i = 0; i < N; ++i) {
        signal[i][0] = .18 * sin(i * .071);
        signal[i][1] = .09 * cos(i * .133);
    }
    signal[0][0] = .125f;
    signal[1023][0] = -2.5f;
    signal[1024][1] = 1.2f;
    signal[18013][1] = 3.5f;
    for (int i = 36500; i < 37600; ++i)
        signal[i][0] *= 12;
    if (argc == 1) {
        float silence[4096][2] = {0};
        assert(fwrite(silence, sizeof silence, 1, stdout) == 1);
        assert(fwrite(signal, sizeof signal, 1, stdout) == 1);
        assert(fwrite(silence, sizeof silence, 1, stdout) == 1);
        return 0;
    }
    double ceiling = pow(10, atof(argv[2]) / 20), width = atof(argv[3]);
    double decay = exp(-10.0 / atoi(argv[1])), excess = 0, error = 0, peak = 0;
    size_t n = fread(capture, sizeof *capture, MAX, stdin), first = 0;
    assert(n < MAX && feof(stdin));
    while (first < n && !capture[first][0] && !capture[first][1]) ++first;
    assert(first + N < n);
    for (int i = 0; i < N; ++i) {
        double mid = (signal[i][0] + signal[i][1]) / 2;
        double side = width * (signal[i][0] - signal[i][1]) / 2;
        double over = fmax(0, fabs(mid) + fabs(side) - ceiling);
        excess = over + decay * fmax(0, excess - over);
        for (int channel = 0; channel < 2; ++channel) {
            double sample = capture[first+i][channel];
            double expected = (mid + (channel ? -side : side)) / (1 + excess / ceiling);
            assert(isfinite(sample));
            error = fmax(error, fabs(sample - expected));
            peak = fmax(peak, fabs(sample));
        }
    }
    for (size_t i = first + N; i < n; ++i) assert(!capture[i][0] && !capture[i][1]);
    printf("  %s Hz, %s dBFS, width %s: peak %.7f, max error %.3g FS\n", argv[1], argv[2], argv[3], peak, error);
    assert(error < 1e-6 && fabs(peak - ceiling) < 1e-6);
}
