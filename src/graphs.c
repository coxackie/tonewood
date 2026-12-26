#define _GNU_SOURCE
#include "effects.h"
#include "bands.h"
#include <spa/utils/json.h>
#include <inttypes.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <sys/stat.h>


const unsigned stage_at_slot[] = { LIMITER, STEREO, CROSSFEED, IR, EQ, BASS, TRIM, COMPRESSION };
static_assert(SPA_N_ELEMENTS(stage_at_slot) == GRAPH_SLOTS);


bool module_path(char *path, size_t size, const char *name)
{
    struct stat st;
    return sibling_path(path, size, name) && !strchr(path, ':') &&
           lstat(path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size && access(path, R_OK) == 0;
}

bool set_ceiling(struct chain *c, const char *value)
{
    if (!value) return false;
    const char *number = value + (*value == '-');
    size_t digits = strspn(number, "0123456789");
    const char *end = number + digits;
    float db;
    if (!digits || digits > 2 || (digits > 1 && *number == '0') ||
        (*end && (*end != '.' || strspn(end + 1, "0123456789") != 1 || end[2])) ||
        !spa_atof(value, &db) || !(db >= -12 && db <= 0)) return false;
    c->limiter_db = db == 0 ? 0 : db;
    c->limiter_set = true;
    return true;
}

static bool valid_drive(int db)
{
    return db >= -3 && db <= 18;
}

bool set_warmth(struct chain *c, const char *value)
{
    int32_t db;
    char canonical[4];
    if (!value || strlen(value) > 2 || !spa_atoi32(value, &db, 10) || !valid_drive(db)) return false;
    snprintf(canonical, sizeof canonical, "%d", db);
    if (!spa_streq(canonical, value)) return false;
    c->warmth_db = db;
    c->warmth_set = true;
    return true;
}

unsigned selected_bass(const struct chain *c)
{
    return c->bass_db ? c->bass_db : 5;
}

bool set_bass(struct chain *c, const char *value)
{
    unsigned db;
    if (!value || !*value || *value == '0' || strlen(value) > 2 ||
        value[strspn(value, "0123456789")] || !spa_atou32(value, &db, 10) || db > 15)
        return false;
    c->bass_db = db;
    return true;
}

static bool valid_threshold(int db)
{
    return db >= -36 && db <= -12;
}

bool set_compression(struct chain *c, const char *value)
{
    int32_t db;
    if (!value || *value != '-' || strlen(value) != 3 || !spa_atoi32(value, &db, 10) || !valid_threshold(db))
        return false;
    c->compression_db = db;
    return true;
}

bool finish_text(FILE *out, size_t size)
{
    /* fmemopen needs room for the terminating NUL even after a successful flush. */
    long n = fflush(out) == 0 && !ferror(out) ? ftell(out) : -1;
    return fclose(out) == 0 && n > 0 && (size_t)n < size;
}

/* Smooth the greater instantaneous channel power, not the sum of the
 * waveforms. For 2:1 downward compression the shared amplitude multiplier
 * is the fourth root of threshold power divided by floored signal power. */
static bool compression_graph(int db, struct graphs *g)
{
    float threshold = g->mult[COMPRESSION] = pow(10, db / 10.0);
    size_t size = sizeof g->text[COMPRESSION];
    FILE *out = fmemopen(g->text[COMPRESSION], size, "w");
    if (!out) return false;
    fputs("{ nodes=[ { type=builtin label=copy name=l } { type=builtin label=copy name=r } "
          "{ type=builtin label=mult name=ll } { type=builtin label=mult name=rr } "
          "{ type=builtin label=max name=power } ", out);
    for (int i = 0; i < 3; i++) {
        fprintf(out, "{ type=builtin label=bq_raw name=avg%d config={ coefficients=[ ", i);
        for (int r = 0; r < 2; r++) {
            int rate = r ? 48000 : 44100;
            /* Round the 12 ms pole first to retain unity DC gain in float. */
            float pole = exp(-1 / (0.012 * rate));
            fprintf(out, "{ rate=%d b0=%.9g b1=0 b2=0 a0=1 a1=%.9g a2=0 } ", rate, 1 - pole, -pole);
        }
        fputs("] } } ", out);
    }
    fprintf(out, "{ type=builtin label=clamp name=floor control={ Min=%.9g Max=100 } } "
            "{ type=builtin label=recip name=inv } { type=builtin label=linear name=ratio control={ Mult=%.9g } } "
            "{ type=builtin label=sqrt name=root } { type=builtin label=sqrt name=gain } "
            "{ type=builtin label=mult name=ol } { type=builtin label=mult name=or } ] links=[ ", threshold, threshold);
    fputs("{ output=\"l:Out\" input=\"ll:In 1\" } { output=\"l:Out\" input=\"ll:In 2\" } "
          "{ output=\"r:Out\" input=\"rr:In 1\" } { output=\"r:Out\" input=\"rr:In 2\" } "
          "{ output=\"ll:Out\" input=\"power:In 1\" } { output=\"rr:Out\" input=\"power:In 2\" } "
          "{ output=\"l:Out\" input=\"ol:In 1\" } { output=\"gain:Out\" input=\"ol:In 2\" } "
          "{ output=\"r:Out\" input=\"or:In 1\" } { output=\"gain:Out\" input=\"or:In 2\" } ", out);
    const char *path[] = { "power", "avg0", "avg1", "avg2", "floor", "inv", "ratio", "root", "gain" };
    for (unsigned i = 1; i < SPA_N_ELEMENTS(path); i++)
        fprintf(out, "{ output=\"%s:Out\" input=\"%s:In\" } ", path[i - 1], path[i]);
    fputs("] inputs=[ \"l:In\" \"r:In\" ] outputs=[ \"ol:Out\" \"or:Out\" ] }", out);
    return finish_text(out, size);
}

/* Keep the dry path intact. Limit excitation before squaring to suppress
 * aliasing; split at 2 kHz to avoid multiplying distant notes together.
 * The 300 Hz high-pass removes DC and low beats only from the wet path. */
static bool tone_graph(const struct chain *c, struct graphs *g)
{
    bool bass = c->enabled & (1u << BASS);
    size_t size = sizeof g->text[BASS];
    FILE *out = fmemopen(g->text[BASS], size, "w");
    if (!out) return false;
    fputs("{ nodes=[ ", out);
    if (bass) {
        g->bass_db = c->bass_db;
        fprintf(out, "{ type=ladspa plugin=dynamic-bass label=dynamic_bass name=bass control={ Boost=%u } } ", c->bass_db);
    }
    if (c->warmth_enabled) {
        /* At 0 dB, a half-scale 1 kHz sine produces H2 at −35 dBc. */
        g->warmth_mix = 0.07793882 * pow(10, c->warmth_db / 20.0);
        for (int b = 0; b < 2; b++) {
            const char *pass = b ? "highpass" : "lowpass";
            /* Butterworth Qs in ascending order: 2nd, 8th and 4th order. */
            fprintf(out, "{ type=builtin label=param_eq name=band%d config={ filters=[ "
                    "{ type=bq_highpass freq=560 q=0.70710678 } "
                    "{ type=bq_lowpass freq=6000 q=0.50979558 } { type=bq_lowpass freq=6000 q=0.60134489 } "
                    "{ type=bq_lowpass freq=6000 q=0.89997622 } { type=bq_lowpass freq=6000 q=2.56291545 } "
                    "{ type=bq_%s freq=2000 q=0.5411961 } { type=bq_%s freq=2000 q=1.30656296 } ] } } ", b, pass, pass);
        }
        fputs("{ type=builtin label=param_eq name=ac config={ filters=[ { type=bq_highpass freq=300 q=0.70710678 } ] } } ", out);
        for (const char *p = "LR"; *p; p++)
            fprintf(out, "{ type=builtin label=copy name=in%c } { type=builtin label=mult name=sq0%c } "
                    "{ type=builtin label=mult name=sq1%c } { type=builtin label=mixer name=sum%c } "
                    "{ type=builtin label=mixer name=warm%c control={ \"Gain 2\"=%.9g } } ", *p, *p, *p, *p, *p, g->warmth_mix);
        fputs("] links=[ ", out);
        for (int i = 1; i <= 2; i++) {
            char ch = i == 1 ? 'L' : 'R';
            for (int b = 0; b < 2; b++) {
                fprintf(out, "{ output=\"in%c:Out\" input=\"band%d:In %d\" } ", ch, b, i);
                for (int k = 1; k <= 2; k++)
                    fprintf(out, "{ output=\"band%d:Out %d\" input=\"sq%d%c:In %d\" } ", b, i, b, ch, k);
                fprintf(out, "{ output=\"sq%d%c:Out\" input=\"sum%c:In %d\" } ", b, ch, ch, b + 1);
            }
            fprintf(out, "{ output=\"sum%c:Out\" input=\"ac:In %d\" } { output=\"in%c:Out\" input=\"warm%c:In 1\" } "
                    "{ output=\"ac:Out %d\" input=\"warm%c:In 2\" } ", ch, i, ch, ch, i, ch);
            if (bass) fprintf(out, "{ output=\"warm%c:Out\" input=\"bass:%c\" } ", ch, ch);
        }
    }
    fputs(c->warmth_enabled ? "] inputs=[ \"inL:In\" \"inR:In\" ] " : "] inputs=[ \"bass:L\" \"bass:R\" ] ", out);
    fputs(bass ? "outputs=[ \"bass:Out L\" \"bass:Out R\" ] }" : "outputs=[ \"warmL:Out\" \"warmR:Out\" ] }", out);
    return finish_text(out, size);
}

/* A NULL stream validates a retained but inactive layer or probes an import. */
static bool write_bands(FILE *out, const char *bands, bool graphic)
{
    static const char *const types[] = { "peaking", "lowshelf", "highshelf", "highpass", "lowpass", "notch" };
    static_assert(SPA_N_ELEMENTS(types) == SHAPES);
    char copy[BAND_BYTES];
    if (strlen(bands) >= sizeof copy || strpbrk(bands, "\"\\\r\n")) return false;
    char *rest = strcpy(copy, bands);
    unsigned count = 0;
    bool rounded = false;
    while (rest) {
        double hz, db, q;
        char *band = strsep(&rest, ","), *kind = strsep(&band, ":");
        enum shape type = band_shape(kind);
        if (count >= (graphic ? GRAPHIC_BANDS : MAX_BANDS) || !spa_atod(strsep(&band, ":"), &hz) ||
            !spa_atod(strsep(&band, ":"), &db) || !spa_atod(band, &q) || !valid_band(type, hz, db, q))
            return false;
        if (!count) rounded = hz == 31;
        if (graphic && !graphic_band(count, rounded, kind, hz, db, q)) return false;
        count++;
        if (out) fprintf(out, "{ type = bq_%s freq = %.9g gain = %.9g q = %.9g } ",
                         types[type], (float)hz, (float)db, (float)q);
    }
    return !graphic || count == GRAPHIC_BANDS;
}

bool graphic_layout(const char *bands)
{
    return write_bands(NULL, bands, true);
}

static bool write_layers(FILE *out, const struct chain *c)
{
    const char *fixed = selected_graphic(c);
    return (!*c->bands || write_bands(c->enabled & (1u << EQ) ? out : NULL, c->bands, false)) &&
           (!*fixed || write_bands(c->graphic_enabled ? out : NULL, fixed, true)) &&
           (!c->curve || !*c->graphic_bands || graphic_layout(c->graphic_bands));
}

static bool equalizer(const struct chain *c, struct graphs *g)
{
    if (!(active_stages(c) & (1u << EQ)))
        return write_layers(NULL, c);
    float gain = (c->enabled & (1u << EQ) ? c->preamp_db : 0) + (c->graphic_enabled ? graphic_preamp(c) : 0);
    size_t size = sizeof g->text[EQ];
    FILE *out = fmemopen(g->text[EQ], size, "w");
    if (!out) return false;
    fputs("{ nodes = [ { type = builtin name = eq label = param_eq config = { filters = [ ", out);
    /* Match PipeWire's AutoEq loader once for the entire cascade. */
    if (gain != 0)
        fprintf(out, "{ type = bq_highshelf freq = 0 gain = %.9g q = 1 } ", gain);
    if (!write_layers(out, c) || fflush(out) || ferror(out)) {
        fclose(out);
        return false;
    }
    /* Tag the actual enabled filters, not the retained settings of a disabled layer. */
    uint64_t hash = 14695981039346656037ULL;
    for (const char *p = g->text[EQ]; *p; p++)
        hash = (hash ^ (unsigned char)*p) * 1099511628211ULL;
    snprintf(g->marker[EQ], sizeof g->marker[EQ], "eq-%016" PRIx64, hash);
    fprintf(out, "] } } { type = builtin label = linear name = %s } ] "
            "inputs = [ \"eq:In 1\" \"eq:In 2\" ] outputs = [ \"eq:Out 1\" \"eq:Out 2\" ] }", g->marker[EQ]);
    return finish_text(out, size);
}

bool valid_impulse(const char *ir)
{
    return strlen(ir) == 9 && !strncmp(ir, "ir-", 3) &&
           strspn(ir + 3, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") == 6;
}

static bool convolution(const struct chain *c, struct graphs *g)
{
    unsigned channels = g->ir_channels, paths = SPA_MAX(2u, channels);
    size_t size = sizeof g->text[IR];
    char path[PATH_MAX], quoted[PATH_MAX];
    if ((channels != 1 && channels != 2 && channels != 4) || !realpath(c->impulse, path) ||
        spa_json_encode_string(quoted, sizeof quoted, path) >= (int)sizeof quoted)
        return false;
    FILE *out = fmemopen(g->text[IR], size, "w");
    if (!out)
        return false;
    fputs("{ nodes = [ ", out);
    for (unsigned i = 0; i < paths; i++)
        fprintf(out, "{ type = builtin label = convolver name = c%u config = { filename = %s "
                "channel = %u resample_quality = 14 } } ", i, quoted, channels == 1 ? 0 : i);
    fprintf(out, "{ type = builtin label = linear name = %s } ", g->marker[IR]);
    if (channels == 4 || c->ir_mix < 100) {
        /* JDSP order LL, LR, RL, RR. Scale each wet path and add the original
         * input once per output, without compensating for delay in the IR. */
        double wet = c->ir_mix / 100.0;
        for (unsigned i = 0; i < 2; i++)
            fprintf(out, "{ type=builtin label=copy name=in%u } { type=builtin label=mixer name=out%u "
                    "control={ \"Gain 1\"=%.9g \"Gain 2\"=%.9g \"Gain 3\"=%.9g } } ",
                    i, i, wet, channels == 4 ? wet : 1 - wet, 1 - wet);
        fputs("] links = [ ", out);
        for (unsigned i = 0; i < paths; i++)
            fprintf(out, "{ output = \"in%u:Out\" input = \"c%u:In\" } "
                    "{ output = \"c%u:Out\" input = \"out%u:In %u\" } ", channels == 4 ? i / 2 : i, i, i, i % 2, 1 + i / 2);
        if (c->ir_mix < 100)
            for (unsigned i = 0; i < 2; i++)
                fprintf(out, "{ output=\"in%u:Out\" input=\"out%u:In %u\" } ", i, i, 1 + paths / 2);
        fputs("] inputs = [ \"in0:In\" \"in1:In\" ] outputs = [ \"out0:Out\" \"out1:Out\" ] }", out);
    } else {
        fputs("] inputs = [ \"c0:In\" \"c1:In\" ] outputs = [ \"c0:Out\" \"c1:Out\" ] }", out);
    }
    return finish_text(out, size);
}

/* Fixed libbs2b 3.1.0 responses, 44100 then 48000 Hz. Each row is
 * gain*a0_hi, gain*a1_hi, -b1_hi, gain*a0_lo, -b1_lo. PipeWire subtracts
 * feedback. Check the actual float graph against libbs2b in tests/crossfeed.c. */
struct crossfeed_coeff {
    double direct_b0, direct_b1, direct_a1, cross_b0, cross_a1;
};
static const struct {
    const char *name;
    struct crossfeed_coeff coeff[2];
} profiles[] = {
    { .name = "" },
    { "default", {{.787519277, -.7047073458, -.8678601363, .03543411466, -.9050789513},
                  {.7893818462, -.7128690458, -.8779114209, .03268515091, -.9124428864}} },
    { "cmoy",    {{.816249713, -.7298536491, -.8703033318, .03169039595, -.9050789513},
                  {.8179535631, -.7381379659, -.8801818446, .02923186833, -.9124428864}} },
    { "jmeier",  {{.8659027144, -.7762434358, -.8803079617, .02219371185, -.9115495665},
                  {.8671190246, -.7843255757, -.8894736072, .0204661913, -.9184343969}} }
};

unsigned crossfeed_profile(const char *name)
{
    for (unsigned i = 1; i < SPA_N_ELEMENTS(profiles); i++)
        if (spa_streq(name, profiles[i].name)) return i;
    return 0;
}

const char *crossfeed_name(unsigned profile)
{
    return profiles[profile].name;
}

static bool crossfeed_graph(unsigned profile, struct graphs *g)
{
    char *marker = g->marker[CROSSFEED];
    snprintf(marker, sizeof g->marker[CROSSFEED], "crossfeed-%s", crossfeed_name(profile));
    size_t size = sizeof g->text[CROSSFEED];
    FILE *out = fmemopen(g->text[CROSSFEED], size, "w");
    if (!out) return false;
    fprintf(out, "{ nodes=[ { type=builtin label=linear name=%s } ", marker);
    for (int i = 0; i < 2; i++) {
        fprintf(out, "{ type=builtin label=copy name=in%d } { type=builtin label=mixer name=out%d } ", i, i);
        for (int opposite = 0; opposite < 2; opposite++) {
            fprintf(out, "{ type=builtin label=bq_raw name=b%d%d config={ coefficients=[ ", i, opposite);
            for (int r = 0; r < 2; r++) {
                const struct crossfeed_coeff *k = &profiles[profile].coeff[r];
                fprintf(out, "{ rate=%d b0=%.10g b1=%.10g b2=0 a0=1 a1=%.10g a2=0 } ",
                        r ? 48000 : 44100, opposite ? k->cross_b0 : k->direct_b0,
                        opposite ? 0 : k->direct_b1, opposite ? k->cross_a1 : k->direct_a1);
            }
            fputs("] } } ", out);
        }
    }
    fputs("] links=[ ", out);
    for (int i = 0; i < 2; i++)
        for (int j = 0; j < 2; j++)
            fprintf(out, "{ output=\"in%d:Out\" input=\"b%d%d:In\" } { output=\"b%d%d:Out\" input=\"out%d:In %d\" } ",
                    i, i, j, i, j, i ^ j, j + 1);
    fputs("] inputs=[ \"in0:In\" \"in1:In\" ] outputs=[ \"out0:Out\" \"out1:Out\" ] }", out);
    return finish_text(out, size);
}

static bool stereo_graph(const struct stereo *t, const char *spec, struct graphs *g)
{
    char *marker = g->marker[STEREO];
    snprintf(marker, sizeof g->marker[STEREO], "stereo-%s", spec);
    for (char *p = marker; *p; p++)
        if (*p == ':') *p = '_';
    g->width = t->width;
    FILE *out = fmemopen(g->text[STEREO], sizeof g->text[STEREO], "w");
    if (!out) return false;
    fprintf(out, "{ nodes = [ { type=builtin label=linear name=%s } "
            "{ type=builtin label=copy name=l } { type=builtin label=copy name=r } ", marker);
    /* Preserve mid, scale side. Swapping negates side; balance, polarity
     * and timing belong to the physical outputs, not the input channels. */
    double side = (t->swap ? -t->width : t->width) / 100.0;
    int delay[] = {t->left_us, t->right_us};
    for (int i = 0; i < 2; i++) {
        double level = 1 - SPA_MAX(i ? -t->balance : t->balance, 0) / 100.0;
        if (i ? t->invert_right : t->invert_left) level = -level;
        double w = i ? -side : side;
        fprintf(out, "{ type=builtin label=mixer name=m%d control={ \"Gain 1\"=%.9g \"Gain 2\"=%.9g } } ",
                i, level * (1 + w) / 2, level * (1 - w) / 2);
        /* The delay line clamps to capacity minus one sample. Only the
         * common delay is latency; the difference is intentional. */
        if (delay[i])
            fprintf(out, "{ type=builtin label=delay name=d%d config={ max-delay=0.021 latency=%.9g } "
                    "control={ \"Delay (s)\"=%.9g } } ", i, SPA_MIN(delay[0], delay[1]) / 1e6, delay[i] / 1e6);
    }
    fputs("] links = [ ", out);
    for (int i = 0; i < 2; i++) {
        fprintf(out, "{ output=\"l:Out\" input=\"m%d:In 1\" } { output=\"r:Out\" input=\"m%d:In 2\" } ", i, i);
        if (delay[i]) fprintf(out, "{ output=\"m%d:Out\" input=\"d%d:In\" } ", i, i);
    }
    fprintf(out, "] inputs=[ \"l:In\" \"r:In\" ] outputs=[ \"%c0:Out\" \"%c1:Out\" ] }",
            delay[0] ? 'd' : 'm', delay[1] ? 'd' : 'm');
    return finish_text(out, sizeof g->text[STEREO]);
}

bool graph_text(const struct chain *c, struct graphs *g, unsigned ir_channels)
{
    struct stereo t;
    if (c->enabled >= (1u << STAGES) || c->ir_mix > 100 || !(c->trim >= 0 && c->trim <= 1) ||
        !(c->preamp_db >= -24 && c->preamp_db <= 0) || (c->preamp_db && !*c->bands) ||
        ((c->enabled & (1u << TRIM)) && !c->trim) ||
        ((c->enabled & (1u << EQ)) && !*c->bands) ||
        !(c->graphic_preamp_db >= -24 && c->graphic_preamp_db <= 0) ||
        (c->graphic_enabled && !*selected_graphic(c)) || (c->graphic_preamp_db && !*c->graphic_bands) ||
        ((c->enabled & (1u << IR)) && !valid_impulse(c->impulse)) ||
        c->crossfeed >= SPA_N_ELEMENTS(profiles) || ((c->enabled & (1u << CROSSFEED)) && !c->crossfeed) ||
        (c->limiter_set ? !(c->limiter_db >= -12 && c->limiter_db <= 0) : (c->enabled & (1u << LIMITER))) ||
        c->bass_db > 15 || ((c->enabled & (1u << BASS)) && !c->bass_db) ||
        (c->warmth_set ? !valid_drive(c->warmth_db) : (c->warmth_enabled || c->warmth_db)) ||
        (c->compression_db ? !valid_threshold(c->compression_db) : (c->enabled & (1u << COMPRESSION))) ||
        ((*c->stereo || (c->enabled & (1u << STEREO))) && !parse_stereo(c->stereo, &t)))
        return false;
    if (!g) return write_layers(NULL, c);
    *g = (struct graphs){.mult = {[IR] = 1, [EQ] = 1, [TRIM] = c->trim, [STEREO] = 1, [CROSSFEED] = 1},
                         .ir_channels = ir_channels};
    /* Validate edits even when bypassed. The disconnected linear controls
     * expose graph identity in Props, outside the explicit stereo path. */
    if (!equalizer(c, g)) return false;
    if (c->bypass) return true;
    if ((c->enabled & (1u << COMPRESSION)) && !compression_graph(c->compression_db, g))
        return false;
    if ((c->enabled & (1u << CROSSFEED)) && !crossfeed_graph(c->crossfeed, g))
        return false;
    if ((c->enabled & (1u << STEREO)) && !stereo_graph(&t, c->stereo, g))
        return false;
    if (c->enabled & (1u << LIMITER)) {
        strcpy(g->marker[LIMITER], "limiter");
        g->mult[LIMITER] = powf(10, c->limiter_db / 20);
        snprintf(g->text[LIMITER], sizeof g->text[LIMITER],
                 "{ nodes=[ { type=ladspa plugin=sample-limiter label=sample_limiter name=limiter "
                 "control={ Ceiling=%.9g } } ] inputs=[ \"limiter:L\" \"limiter:R\" ] "
                 "outputs=[ \"limiter:Out L\" \"limiter:Out R\" ] }", g->mult[LIMITER]);
    }
    if ((active_stages(c) & (1u << BASS)) && !tone_graph(c, g))
        return false;
    if (c->enabled & (1u << TRIM)) {
        strcpy(g->marker[TRIM], "trim");
        snprintf(g->text[TRIM], sizeof g->text[TRIM], "{ nodes = [ { type = builtin label = linear "
                 "name = trim control = { Mult = %.9g } } ] }", c->trim);
    }
    if (active_stages(c) & (1u << IR)) {
        if (c->ir_mix == 100)
            strcpy(g->marker[IR], c->impulse);
        else
            snprintf(g->marker[IR], sizeof g->marker[IR], "%s-%u", c->impulse, c->ir_mix);
        if (ir_channels)
            return convolution(c, g);
    }

    return true;
}
