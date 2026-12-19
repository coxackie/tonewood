/* Private moving bass bell. PipeWire owns the buffers and one instance per
 * graph. Only the detector is decimated; both channels use its latest tuning. */
#include <float.h>
#include <ladspa.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

const char bass_protocol[] = ENGINE_PROTOCOL;

enum { LEFT, RIGHT, OUT_L, OUT_R, BOOST, PORTS };
struct section { double b, a1, a2, u, v; };
struct channel { double band, low; };
struct bass {
    LADSPA_Data *ports[PORTS];
    struct section lp[8];
    double cosine[16], hz, step, glide, attack;
    int divide, count;
    double history[16], freq, boost, a, b, c, mix, mix_step;
    struct channel channel[2];
};

static LADSPA_Handle create(const LADSPA_Descriptor *descriptor, unsigned long rate)
{
    (void)descriptor;
    if (rate != 44100 && rate != 48000) return NULL;
    struct bass *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    const double pi = 3.14159265358979323846;
    s->divide = (rate + 250) / 500;
    s->hz = rate / (16.0 * s->divide);
    s->step = pi / rate;
    /* Deliberately use audio rate for these detector-rate smoothers. */
    s->glide = -expm1(-2000.0 / rate);
    s->attack = -expm1(-500.0 / rate);
    for (int n = 0; n < 16; ++n) s->cosine[n] = cos(pi * n / 8);
    /* Unity-DC Butterworth sections, least resonant first. */
    double w = pi * 0.89 / s->divide;
    for (int j = 0; j < 8; ++j) {
        double d = sin(w) * cos(pi * (2*j + 1) / 32);
        s->lp[j] = (struct section){ (1 - cos(w)) / (2 * (1 + d)),
                                     -2 * cos(w) / (1 + d), (1 - d) / (1 + d), 0, 0 };
    }
    return s;
}

static void connect_port(LADSPA_Handle instance, unsigned long index, LADSPA_Data *buffer)
{
    struct bass *s = instance;
    s->ports[index] = buffer;
}

static void reset(LADSPA_Handle instance)
{
    struct bass *s = instance;
    for (int i = 0; i < 8; ++i) s->lp[i].u = s->lp[i].v = 0;
    memset(s->history, 0, sizeof s->history);
    memset(s->channel, 0, sizeof s->channel);
    s->count = 0;
    s->freq = s->boost = s->a = s->b = s->c = s->mix = s->mix_step = 0;
}

static double flush(double x)
{
    return fabs(x) < FLT_MIN ? 0 : x;
}

static void tune(struct bass *s, double x, double limit)
{
    /* Scrub decaying double state at detector ticks, well before it can
     * become subnormal, without changing the host's floating-point mode. */
    for (int i = 0; i < 8; ++i) {
        s->lp[i].u = flush(s->lp[i].u);
        s->lp[i].v = flush(s->lp[i].v);
    }
    for (int i = 0; i < 2; ++i) {
        s->channel[i].band = flush(s->channel[i].band);
        s->channel[i].low = flush(s->channel[i].low);
    }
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
    /* Parabolic peak in log magnitude. DC and Nyquist can still win. */
    double bin = best;
    if (best > 0 && best < 8) {
        double l = log(mag[best] / mag[best - 1]), r = log(mag[best] / mag[best + 1]);
        if (l + r > 0) bin += (l - r) / (2 * (l + r));
    }
    double target = fmin(limit, 20 * log10(mag[best] / least));
    s->freq = flush(s->freq + s->glide * (bin * s->hz - s->freq));
    double next = flush(s->boost + s->attack * (target - s->boost));
    s->boost = fmin(next, limit);
    /* Q=2 state-variable bandpass, mixed into dry without resetting either channel. */
    double k = tan(s->step * s->freq);
    s->a = 1 / (1 + k * (k + 0.5));
    s->b = s->a * k;
    s->c = s->b * k;
    /* A lower maximum must not linger in the slow detector. Fade only
     * that reduction over one detector period, independent of block size. */
    double mix = 0.5 * expm1(s->boost * log(10.0) / 20);
    s->mix_step = next > limit ? (mix - s->mix) / s->divide : 0;
    if (next <= limit) s->mix = mix;
}

static float bell(struct bass *s, int channel, double input)
{
    struct channel *p = &s->channel[channel];
    double v = input - p->low;
    double mid = s->a * p->band + s->b * v;
    p->low += 2 * (s->b * p->band + s->c * v);
    p->band = 2 * mid - p->band;
    double y = input + s->mix * mid;
    return fabs(y) > FLT_MAX ? copysign(FLT_MAX, y) : flush(y);
}

static void process(LADSPA_Handle instance, unsigned long frames)
{
    struct bass *s = instance;
    LADSPA_Data **port = s->ports;
    double limit = *port[BOOST];
    if (!(limit >= 1 && limit <= 15) || limit != (int)limit) limit = 1;
    for (unsigned long i = 0; i < frames; ++i) {
        float l = port[LEFT][i], r = port[RIGHT][i];
        if (!isnormal(l)) l = 0;
        if (!isnormal(r)) r = 0;
        double x = 0.5f * l + 0.5f * r;
        for (int j = 0; j < 8; ++j) {
            struct section *p = &s->lp[j];
            double t = p->b * x;
            x = t + p->u;
            p->u = 2 * t - p->a1 * x + p->v;
            p->v = t - p->a2 * x;
        }
        if (++s->count == s->divide) {
            s->count = 0;
            tune(s, x, limit);
        }
        s->mix += s->mix_step;
        port[OUT_L][i] = bell(s, 0, l);
        port[OUT_R][i] = bell(s, 1, r);
    }
}

const LADSPA_Descriptor *ladspa_descriptor(unsigned long index)
{
    static const LADSPA_PortDescriptor ports[PORTS] = {
        LADSPA_PORT_INPUT | LADSPA_PORT_AUDIO, LADSPA_PORT_INPUT | LADSPA_PORT_AUDIO,
        LADSPA_PORT_OUTPUT | LADSPA_PORT_AUDIO, LADSPA_PORT_OUTPUT | LADSPA_PORT_AUDIO,
        LADSPA_PORT_INPUT | LADSPA_PORT_CONTROL
    };
    static const char *const names[PORTS] = { "L", "R", "Out L", "Out R", "Boost" };
    static const LADSPA_PortRangeHint hints[PORTS] = {
        [BOOST] = { LADSPA_HINT_BOUNDED_BELOW | LADSPA_HINT_BOUNDED_ABOVE | LADSPA_HINT_INTEGER, 1, 15 }
    };
    static const LADSPA_Descriptor descriptor = {
        .UniqueID = 0x504b02, .Label = "dynamic_bass", .Name = "Dynamic Bass",
        .Maker = "", .Copyright = "Tonewood contributors", .Properties = LADSPA_PROPERTY_HARD_RT_CAPABLE,
        .PortCount = PORTS, .PortDescriptors = ports, .PortNames = names, .PortRangeHints = hints,
        .instantiate = create, .connect_port = connect_port, .activate = reset, .run = process, .cleanup = free
    };
    return index == 0 ? &descriptor : NULL;
}
