/* Independent sample-by-sample reference for the production bass descriptor. */
#include <float.h>
#include <math.h>
#include <string.h>

static const double pi = 3.14159265358979323846;
struct section { double b, a1, a2, u, v; };
struct channel { double band, low; };
struct tracker {
    struct section lp[8];
    double history[16], cosine[16], freq, boost, hz, step, attack, glide;
    int divide, count;
    double a, b, c, mix;
    struct channel channel[2];
};

static void init(struct tracker *s, int rate)
{
    *s = (struct tracker){ .divide = (rate + 250) / 500, .step = pi / rate };
    s->hz = rate / (16.0 * s->divide);
    /* The detector ticks at ~500 Hz but its smoothing uses the audio rate. */
    double dt = 2000.0 / rate;
    s->glide = -expm1(-dt);
    s->attack = -expm1(-dt / 4);
    for (int n = 0; n < 16; ++n) s->cosine[n] = cos(pi * n / 8);
    /* Butterworth sections with unity DC gain, least resonant first. */
    double w = pi * 0.89 / s->divide;
    for (int j = 0; j < 8; ++j) {
        double d = sin(w) * cos(pi * (2*j + 1) / 32);
        s->lp[j] = (struct section){(1 - cos(w)) / (2 * (1 + d)),
                                   -2 * cos(w) / (1 + d), (1 - d) / (1 + d), 0, 0};
    }
}

static void analyse(struct tracker *s, double x, double limit)
{
    for (int i = 0; i < 8; ++i) {
        struct section *p = &s->lp[i];
        double t = p->b * x;
        x = t + p->u;
        p->u = 2 * t - p->a1 * x + p->v;
        p->v = t - p->a2 * x;
    }
    if (++s->count < s->divide) return;
    s->count = 0;
    memmove(s->history + 1, s->history, 15 * sizeof(double));
    s->history[0] = x;
    double mag[9], least = DBL_MAX;
    int best = 0;
    for (int i = 0; i <= 8; ++i) {
        double re = 0, im = 0;
        for (int n = 0; n < 16; ++n) {
            re += s->history[n] * s->cosine[(i*n) & 15];
            im += s->history[n] * s->cosine[(i*n + 4) & 15];
        }
        mag[i] = sqrt(re*re + im*im) + FLT_EPSILON;
        if (mag[i] < least) least = mag[i];
        if (mag[i] > mag[best]) best = i;
    }
    double bin = best;
    if (best > 0 && best < 8) {
        double l = log(mag[best] / mag[best - 1]), r = log(mag[best] / mag[best + 1]);
        if (l + r > 0) bin += (l - r) / (2 * (l + r));
    }
    double target = fmin(limit, 20 * log10(mag[best] / least));
    s->freq += s->glide * (bin * s->hz - s->freq);
    s->boost += s->attack * (target - s->boost);
    /* TPT state-variable bandpass, Q=2. Sum a scaled unit-peak band
     * into each dry channel; retuning never clears integrator state. */
    double k = tan(s->step * s->freq);
    s->a = 1 / (1 + k * (k + 0.5));
    s->b = s->a * k;
    s->c = s->b * k;
    s->mix = 0.5 * expm1(s->boost * log(10.0) / 20);
}

static float bell(struct tracker *s, int channel, double input)
{
    struct channel *p = &s->channel[channel];
    double v = input - p->low;
    double mid = s->a * p->band + s->b * v;
    p->low += 2 * (s->b * p->band + s->c * v);
    p->band = 2 * mid - p->band;
    return (float)(input + s->mix * mid);
}

static void render(int rate, float boost, int frames, float *left, float *right)
{
    struct tracker s;
    init(&s, rate);
    for (int i = 0; i < frames; ++i) {
        analyse(&s, (left[i] + right[i]) * 0.5, boost);
        left[i] = bell(&s, 0, left[i]);
        right[i] = bell(&s, 1, right[i]);
    }
}
