/* Link the real LADSPA module; use the independent offline model as oracle. */
#include <assert.h>
#include <ladspa.h>
#include <stdio.h>
#include "bass-model.c"

enum { FRAMES = 2 * 48000 + 13 };
static float source[2][FRAMES], output[2][FRAMES], expected[2][FRAMES];
static const LADSPA_Descriptor *d;

static void connect_audio(LADSPA_Handle h, float in[2][FRAMES], float out[2][FRAMES], int start)
{
    for (int c = 0; c < 2; ++c) {
        d->connect_port(h, c, in[c] + start);
        d->connect_port(h, c + 2, out[c] + start);
    }
}

static void compare(int rate, float boost)
{
    LADSPA_Handle h = d->instantiate(d, rate);
    assert(h);
    for (int i = 0; i < FRAMES; ++i) {
        double t = (double)i / rate;
        source[0][i] = 0.4 * cos(2*pi*41.2*t) + 0.2 * sin(2*pi*997*t);
        source[1][i] = 0.6 * sin(2*pi*(30 + 38*t)*t) + 0.3 * cos(2*pi*119*t);
    }
    memcpy(expected, source, sizeof source);
    render(rate, boost, FRAMES, expected[0], expected[1]);
    d->connect_port(h, 4, &boost);
    connect_audio(h, source, output, 0);
    d->activate(h);
    d->run(h, FRAMES);
    double worst = 0;
    for (int c = 0; c < 2; ++c) {
        assert(output[c][0] == source[c][0]);
        for (int i = 0; i < FRAMES; ++i) {
            assert(isfinite(output[c][i]));
            worst = fmax(worst, fabs((double)output[c][i] - expected[c][i]));
        }
    }
    printf("%d Hz +%.0f dB: max absolute error vs INTERPOLATE %.3g\n", rate, boost, worst);
    assert(worst < 1e-6);

    /* Restart mid-detector-period and repeat in-place across unrelated block edges. */
    d->activate(h);
    for (int i = 0; i < FRAMES; i += 127) {
        connect_audio(h, source, source, i);
        d->run(h, FRAMES - i < 127 ? FRAMES - i : 127);
    }
    assert(!memcmp(output, source, sizeof output));
    d->cleanup(h);
}

static void lower_maximum(int rate)
{
    LADSPA_Handle h = d->instantiate(d, rate);
    assert(h);
    float boost = 15;
    int tick = (rate + 250) / 500, start = 960 * tick;
    /* Lower the cap just after a detector tick. The next tick falls at a
     * sine peak, where an instantaneous gain change would be most audible. */
    for (int i = 0; i < start + 4 * tick; i++)
        source[0][i] = source[1][i] = 0.0625 * sin(pi * i / (2 * tick));
    d->connect_port(h, 4, &boost);
    connect_audio(h, source, output, 0);
    d->activate(h);
    d->run(h, start);
    boost = 1;
    for (int i = start; i < start + 4 * tick; i += 13) {
        connect_audio(h, source, output, i);
        d->run(h, fmin(13, start + 4 * tick - i));
    }
    for (int i = start; i < start + 4 * tick; i++) {
        assert(output[0][i] == output[1][i]);
        assert(fabs(output[0][i] - output[0][i-1]) < 0.012);
        if (i >= start + 2 * tick)
            assert(fabs(output[0][i] - source[0][i] * pow(10, 1.0/20)) < 0.0001);
    }
    assert(fabs(output[0][start - tick] + 0.0625 * pow(10, 15.0/20)) < 0.0001);
    d->cleanup(h);
}

static void extremes(int rate)
{
    LADSPA_Handle h = d->instantiate(d, rate);
    assert(h);
    float boost = 15;
    d->connect_port(h, 4, &boost);
    connect_audio(h, source, output, 0);
    d->activate(h);
    memset(source, 0, sizeof source);
    for (int i = 0; i < FRAMES; ++i)
        source[0][i] = 0.8 * sin(2*pi*i / (8 * (rate / 500)));
    source[0][0] = NAN;
    source[1][1] = INFINITY;
    source[1][rate] = -INFINITY;
    source[1][rate+1] = FLT_TRUE_MIN;
    for (int pass = 0; pass < 2; ++pass) {
        d->run(h, FRAMES);
        if (!pass) assert(output[0][0] == 0);
        double peak = 0;
        for (int i = 0; i < FRAMES; ++i) {
            assert(isfinite(output[0][i]) && output[1][i] == 0);
            if (i >= FRAMES - rate/4) peak = fmax(peak, fabs(output[0][i]));
        }
        assert(fabs(20 * log10(peak / 0.8) - boost) < 0.01);
        boost = 1;
    }
    memset(source, 0, sizeof source);
    for (int block = 0; block < 12; ++block) {
        d->run(h, FRAMES);
        for (int i = 0; i < FRAMES; ++i)
            assert(output[0][i] == 0 || isnormal(output[0][i]));
    }
    assert(!memcmp(output, source, sizeof output));
    source[0][0] = source[1][0] = FLT_MAX;
    boost = NAN;
    d->run(h, FRAMES);
    for (int i = 0; i < FRAMES; ++i)
        assert(isfinite(output[0][i]) && isfinite(output[1][i]));
    d->cleanup(h);
}

int main(void)
{
    d = ladspa_descriptor(0);
    assert(d && !ladspa_descriptor(1) && d->UniqueID == 0x504b02 && !strcmp(d->Label, "dynamic_bass"));
    assert(d->PortCount == 5 && d->Properties == LADSPA_PROPERTY_HARD_RT_CAPABLE);
    const char *names[] = { "L", "R", "Out L", "Out R", "Boost" };
    for (int i = 0; i < 5; ++i) {
        assert(!strcmp(d->PortNames[i], names[i]));
        assert(d->PortDescriptors[i] == ((i == 4 ? LADSPA_PORT_CONTROL : LADSPA_PORT_AUDIO) |
                                         (i == 2 || i == 3 ? LADSPA_PORT_OUTPUT : LADSPA_PORT_INPUT)));
    }
    LADSPA_PortRangeHint hint = d->PortRangeHints[4];
    assert(hint.HintDescriptor == (LADSPA_HINT_INTEGER | LADSPA_HINT_BOUNDED_BELOW | LADSPA_HINT_BOUNDED_ABOVE));
    assert(hint.LowerBound == 1 && hint.UpperBound == 15);
    assert(!d->instantiate(d, 0) && !d->instantiate(d, 96000));
    for (int rate = 44100; rate <= 48000; rate += 3900) {
        compare(rate, 1);
        compare(rate, 5);
        compare(rate, 15);
        lower_maximum(rate);
        extremes(rate);
    }
    return 0;
}
