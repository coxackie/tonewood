/* Private stereo sample limiter. PipeWire owns one instance per graph and
 * all connected buffers. Keep the envelope across blocks, not activations. */
#include <ladspa.h>
#include <math.h>
#include <stdlib.h>

const char limiter_protocol[] = ENGINE_PROTOCOL;

enum { LEFT, RIGHT, OUT_L, OUT_R, CEILING, PORTS };
struct limiter {
    LADSPA_Data *ports[PORTS];
    double level, release;
};

static LADSPA_Handle create(const LADSPA_Descriptor *descriptor, unsigned long rate)
{
    (void)descriptor;
    if (!rate) return NULL;
    struct limiter *state = calloc(1, sizeof *state);
    if (state) state->release = -expm1(-10.0 / rate); /* 100 ms time constant */
    return state;
}

static void connect_port(LADSPA_Handle instance, unsigned long index, LADSPA_Data *buffer)
{
    struct limiter *state = instance;
    state->ports[index] = buffer;
}

static void reset(LADSPA_Handle instance)
{
    struct limiter *state = instance;
    state->level = 0;
}

static void process(LADSPA_Handle instance, unsigned long frames)
{
    struct limiter *state = instance;
    LADSPA_Data **port = state->ports;
    double ceiling = *port[CEILING], level = state->level;
    if (!(ceiling >= 0.25 && ceiling <= 1)) ceiling = 1;
    for (unsigned long i = 0; i < frames; ++i) {
        double l = port[LEFT][i], r = port[RIGHT][i];
        if (!isfinite(l)) l = 0;
        if (!isfinite(r)) r = 0;
        double target = ceiling;
        if (fabs(l) > target) target = fabs(l);
        if (fabs(r) > target) target = fabs(r);
        /* Rise immediately; during recovery approach the current peak, not
         * silence. One reduction for the pair preserves the stereo image. */
        if (level > target) level -= (level - target) * state->release;
        else level = target;
        double scale = ceiling / level;
        port[OUT_L][i] = l * scale;
        port[OUT_R][i] = r * scale;
    }
    state->level = level;
}

const LADSPA_Descriptor *ladspa_descriptor(unsigned long index)
{
    static const LADSPA_PortDescriptor ports[PORTS] = {
        LADSPA_PORT_INPUT | LADSPA_PORT_AUDIO, LADSPA_PORT_INPUT | LADSPA_PORT_AUDIO,
        LADSPA_PORT_OUTPUT | LADSPA_PORT_AUDIO, LADSPA_PORT_OUTPUT | LADSPA_PORT_AUDIO,
        LADSPA_PORT_INPUT | LADSPA_PORT_CONTROL
    };
    static const char *const names[PORTS] = { "L", "R", "Out L", "Out R", "Ceiling" };
    static const LADSPA_PortRangeHint hints[PORTS] = {
        [CEILING] = { LADSPA_HINT_BOUNDED_BELOW | LADSPA_HINT_BOUNDED_ABOVE | LADSPA_HINT_DEFAULT_1, 0.25f, 1 }
    };
    static const LADSPA_Descriptor descriptor = {
        .UniqueID = 0x504b01, .Label = "sample_limiter", .Name = "Stereo Sample Limiter",
        .Maker = "", .Copyright = "Tonewood contributors", .Properties = LADSPA_PROPERTY_HARD_RT_CAPABLE,
        .PortCount = PORTS, .PortDescriptors = ports, .PortNames = names, .PortRangeHints = hints,
        .instantiate = create, .connect_port = connect_port, .activate = reset, .run = process, .cleanup = free
    };
    return index == 0 ? &descriptor : NULL;
}
