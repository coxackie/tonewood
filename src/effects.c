#define _GNU_SOURCE
#include "effects.h"
#include <spa/param/props.h>
#include <spa/pod/builder.h>
#include <spa/utils/json.h>
#include <endian.h>
#include <fcntl.h>
#include <float.h>
#include <math.h>
#include <inttypes.h>
#include <locale.h>
#include <sndfile.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>
#include <wchar.h>
#include <wctype.h>

/* Imports need UTF-8 even when the controller runs in the C locale. */
void impulse_label(char *out, size_t size, const char *name)
{
    locale_t utf8 = newlocale(LC_CTYPE_MASK, "C.UTF-8", NULL);
    *out = 0;
    if (!utf8)
        return;
    locale_t previous = uselocale(utf8);
    while (*name && size > 1) {
        wchar_t ch;
        size_t n = mbrtowc(&ch, name, size - 1, &(mbstate_t){0});
        if (n >= size || !iswprint(ch)) {
            *out++ = ' ';
            name += n >= size ? 1 : n;
            size--;
        } else {
            memcpy(out, name, n);
            out += n;
            name += n;
            size -= n;
        }
    }
    *out = 0;
    uselocale(previous);
    freelocale(utf8);
}

bool set_ir_mix(struct chain *c, const char *value)
{
    if (!value) {
        c->ir_mix = *c->impulse ? 100 : 0;
        return true;
    }
    return *c->impulse && *value && strlen(value) <= 3 && !value[strspn(value, "0123456789")] &&
           (*value != '0' || !value[1]) && spa_atou32(value, &c->ir_mix, 10) && c->ir_mix <= 100;
}

/* Compile each curve into the same explicit grid accepted by `graphic`.
 * Gains are cuts in dB, low to high. No automatic gain compensation. */
#define PEAK(hz, db) "pk:" #hz ":" #db ":1.41421356"
#define GRID(a,b,c,d,e,f,g,h,i,j) \
    PEAK(31.25,a) "," PEAK(62.5,b) "," PEAK(125,c) "," PEAK(250,d) "," PEAK(500,e) "," \
    PEAK(1000,f) "," PEAK(2000,g) "," PEAK(4000,h) "," PEAK(8000,i) "," PEAK(16000,j)
static const struct graphic_curve curves[] = {
    { "flat",          GRID(   0,    0,    0,    0,    0,    0,    0,    0,    0,    0) },
    { "warm",          GRID(   0,    0,    0,    0, -0.4, -0.8, -1.2, -1.6,   -2, -2.2) },
    { "deep-warm",     GRID(   0,    0,    0, -0.3,   -1, -1.9, -2.7, -3.4,   -4, -4.5) },
    { "bright",        GRID(-2.2,   -2, -1.7, -1.3, -0.9, -0.5, -0.2,    0,    0,    0) },
    { "vocal-clarity", GRID(-2.5, -2.2,   -2, -1.5, -0.8, -0.3,    0,    0, -1.3,   -2) },
    { "bass",          GRID(   0,    0, -0.5, -1.9, -2.5, -2.5, -2.5, -2.6, -2.9, -3.2) },
    { "soft-treble",   GRID(   0,    0,    0,    0,    0,    0, -0.2, -1.5,   -3, -1.4) },
    { "v-shaped",      GRID(   0, -0.2, -0.8, -1.6, -2.2, -2.4, -1.9,   -1, -0.3,    0) },
};
#undef GRID
#undef PEAK

const struct graphic_curve *graphic_curve(const char *id)
{
    for (unsigned i = 0; i < SPA_N_ELEMENTS(curves); i++)
        if (spa_streq(id, curves[i].id)) return &curves[i];
    return NULL;
}

bool list_graphic_presets(void)
{
    for (unsigned i = 0; i < SPA_N_ELEMENTS(curves); i++)
        printf("%s\t%s\n", curves[i].id, curves[i].bands);
    return fflush(stdout) == 0 && !ferror(stdout);
}

/* Files are relative to the locked private runtime directory. Never load
 * executable graph descriptions from disk; rebuild from bounded values. */
bool load_chain(const char *file, const char *route, struct chain *c)
{
    char buf[CONFIG_BYTES];
    if (!read_private_text(AT_FDCWD, file, buf))
        return false;
    struct pw_properties *p = pw_properties_new_string_checked(buf, strlen(buf), NULL);
    if (!p)
        return false;
    const char *bands = pw_properties_get(p, "bands"), *ir = pw_properties_get(p, "impulse");
    const char *graphic = pw_properties_get(p, "graphic_bands");
    const char *curve = pw_properties_get(p, "graphic_preset");
    *c = (struct chain){.curve = curve ? graphic_curve(curve) : NULL};
    const char *key = pw_properties_get(p, "route"), *label = pw_properties_get(p, "impulse_name");
    const char *preset = pw_properties_get(p, "preset");
    const char *output = pw_properties_get(p, "output");
    const char *stereo = pw_properties_get(p, "stereo");
    const char *mix = pw_properties_get(p, "ir_mix");
    const char *profile = pw_properties_get(p, "crossfeed");
    c->crossfeed = crossfeed_profile(profile);
    const char *ceiling = pw_properties_get(p, "limiter_db");
    const char *bass = pw_properties_get(p, "bass_db");
    const char *compression = pw_properties_get(p, "compression_db");
    const char *warmth = pw_properties_get(p, "warmth_db");
    bool valid = p->dict.n_items == 7u + !!label + !!preset + !!output + !!stereo + !!mix + !!profile +
                                   !!ceiling + !!bass + !!compression + (warmth ? 2u : 0u) + (graphic ? 3u : 0u) + !!curve &&
        (!curve || (c->curve && graphic)) &&
        key && (!route || spa_streq(route, key)) &&
        (!output || strlen(output) < sizeof c->output) &&
        pw_properties_fetch_uint32(p, "enabled", &c->enabled) == 0 && c->enabled < (1u << STAGES) &&
        ((stereo && *stereo) ? parse_stereo(stereo, &(struct stereo){0}) : !(c->enabled & (1u << STEREO))) &&
        (c->crossfeed || ((!profile || !*profile) && !(c->enabled & (1u << CROSSFEED)))) &&
        (ceiling ? set_ceiling(c, ceiling) : !(c->enabled & (1u << LIMITER))) &&
        (bass ? set_bass(c, bass) : !(c->enabled & (1u << BASS))) &&
        (!warmth || (pw_properties_fetch_bool(p, "warmth_enabled", &c->warmth_enabled) == 0 && set_warmth(c, warmth))) &&
        (compression ? set_compression(c, compression) : !(c->enabled & (1u << COMPRESSION))) &&
        pw_properties_fetch_bool(p, "bypass", &c->bypass) == 0 &&
        spa_atof(pw_properties_get(p, "trim"), &c->trim) && c->trim >= 0 && c->trim <= 1 &&
        spa_atof(pw_properties_get(p, "preamp_db"), &c->preamp_db) &&
        c->preamp_db >= -24 && c->preamp_db <= 0 &&
        (!graphic || (strlen(graphic) < sizeof c->graphic_bands &&
                      pw_properties_fetch_bool(p, "graphic_enabled", &c->graphic_enabled) == 0 &&
                      spa_atof(pw_properties_get(p, "graphic_preamp_db"), &c->graphic_preamp_db) &&
                      c->graphic_preamp_db >= -24 && c->graphic_preamp_db <= 0 &&
                      (*graphic ? graphic_layout(graphic) : (!c->graphic_enabled || c->curve) && !c->graphic_preamp_db))) &&
        bands && strlen(bands) < sizeof c->bands && ir && strlen(ir) < sizeof c->impulse &&
        (!label || strlen(label) < sizeof c->impulse_name) && (!preset || strlen(preset) < sizeof c->preset);
    if (valid) {
        strcpy(c->output, output ? output : "");
        strcpy(c->stereo, stereo ? stereo : "");
        strcpy(c->bands, bands);
        strcpy(c->graphic_bands, graphic ? graphic : "");
        strcpy(c->impulse, ir);
        strcpy(c->impulse_name, label ? label : "");
        strcpy(c->preset, preset ? preset : "");
        valid = set_ir_mix(c, mix) && valid_chain(c);
    }
    pw_properties_free(p);
    return valid;
}

bool discard_chain(const char *file, const char *route, const char *keep)
{
    /* The locked runtime owns the marker, but only a validated record
     * establishes ownership of a separate impulse. */
    struct chain c;
    bool valid = load_chain(file, route, &c);
    if (unlink(file) < 0 && errno != ENOENT) {
        fprintf(stderr, "tonewoodctl: could not retire runtime file %s\n", file);
        return false;
    }
    if (valid && *c.impulse && !spa_streq(c.impulse, keep))
        unlink(c.impulse);
    return true;
}

bool save_chain(const char *file, const char *route, const struct chain *c)
{
    char tmp[] = "selection-XXXXXX", label[2 * sizeof c->impulse_name + 1];
    if (!valid_metadata(c) || strpbrk(c->bands, "\"\\\r\n") || strpbrk(c->graphic_bands, "\"\\\r\n") ||
        spa_json_encode_string(label, sizeof label, c->impulse_name) >= (int)sizeof label)
        return false;
    int fd = mkstemp(tmp);
    if (fd < 0)
        return false;
    FILE *out = fdopen(fd, "w");
    if (!out) {
        close(fd);
        goto failed;
    }
    fprintf(out, "route = \"%s\"\noutput = \"%s\"\nenabled = %u\nbypass = %s\ntrim = %.9g\n"
            "preamp_db = %.9g\nbands = \"%s\"\nimpulse = \"%s\"\nimpulse_name = %s\n",
            route, c->output, c->enabled, c->bypass ? "true" : "false", c->trim, c->preamp_db,
            c->bands, c->impulse, label);
    if (*c->impulse && c->ir_mix != 100) fprintf(out, "ir_mix = %u\n", c->ir_mix);
    fprintf(out, "preset = \"%s\"\ngraphic_enabled = %s\ngraphic_preamp_db = %.9g\ngraphic_bands = \"%s\"\n",
            c->preset, c->graphic_enabled ? "true" : "false", c->graphic_preamp_db, c->graphic_bands);
    if (c->curve) fprintf(out, "graphic_preset = %s\n", c->curve->id);
    fprintf(out, "crossfeed = \"%s\"\nstereo = \"%s\"\n", crossfeed_name(c->crossfeed), c->stereo);
    if (c->limiter_set) fprintf(out, "limiter_db = %.1f\n", c->limiter_db);
    if (c->bass_db) fprintf(out, "bass_db = %u\n", c->bass_db);
    if (c->compression_db) fprintf(out, "compression_db = %d\n", c->compression_db);
    if (c->warmth_set)
        fprintf(out, "warmth_enabled = %s\nwarmth_db = %d\n", c->warmth_enabled ? "true" : "false", c->warmth_db);
    if (finish_text(out, CONFIG_BYTES) && rename(tmp, file) == 0)
        return true;
failed:
    unlink(tmp);
    return false;
}

/* The caller closes *file even on a rejected header. Snapshots stop here;
 * only imports and graph installation need to read the samples. */
static const char *ir_header(int fd, SNDFILE **file, SF_INFO *info, const char **encoding)
{
    struct stat st;
    uint32_t riff[3];
    if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_size > IR_BYTES ||
        pread(fd, riff, sizeof riff, 0) != sizeof riff || memcmp(riff, "RIFF", 4) ||
        memcmp(riff + 2, "WAVE", 4) || le32toh(riff[1]) != st.st_size - 8)
        return "expected a complete RIFF/WAVE file (up to 2 MiB)";
    *file = sf_open_fd(fd, SFM_READ, info, SF_FALSE);
    int type = info->format & SF_FORMAT_TYPEMASK;
    if (!*file || (type != SF_FORMAT_WAV && type != SF_FORMAT_WAVEX))
        return "cannot decode WAV or WAV Extensible header";
    int bytes;
    switch (info->format & SF_FORMAT_SUBMASK) {
    case SF_FORMAT_PCM_16: *encoding = "PCM16"; bytes = 2; break;
    case SF_FORMAT_PCM_24: *encoding = "PCM24"; bytes = 3; break;
    case SF_FORMAT_PCM_32: *encoding = "PCM32"; bytes = 4; break;
    case SF_FORMAT_FLOAT:  *encoding = "Float32"; bytes = 4; break;
    default: return "expected PCM16, PCM24, PCM32 or Float32";
    }
    if (info->channels != 1 && info->channels != 2 && info->channels != 4)
        return "expected mono, stereo or four-channel true stereo (LL, LR, RL, RR)";
    if (info->samplerate != 44100 && info->samplerate != 48000)
        return "expected a 44.1 or 48 kHz impulse";
    if (info->frames <= 0 || info->frames > 2 * info->samplerate)
        return "expected a nonempty impulse up to two seconds long";
    /* libsndfile can repair a truncated frame count on open. */
    SF_CHUNK_INFO data = {.id = "data", .id_size = 4};
    SF_CHUNK_ITERATOR *it = sf_get_chunk_iterator(*file, &data);
    if (!it || sf_get_chunk_size(it, &data) || data.datalen != info->frames * info->channels * bytes)
        return "incomplete WAV sample data";
    return NULL;
}

void print_ir_format(const char *impulse)
{
    int fd = open(impulse, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0)
        return;
    SF_INFO info = {0};
    SNDFILE *file = NULL;
    const char *encoding;
    if (!ir_header(fd, &file, &info, &encoding))
        printf("impulse_channels\t%d\nimpulse_rate\t%d\nimpulse_frames\t%d\nimpulse_encoding\t%s\n",
               info.channels, info.samplerate, (int)info.frames, encoding);
    if (file) sf_close(file);
    close(fd);
}

unsigned inspect_ir(int fd, bool report)
{
    SF_INFO info = {0};
    SNDFILE *file = NULL;
    const char *encoding;
    const char *error = ir_header(fd, &file, &info, &encoding);
    double sum[2] = {0};
    if (!error) {
        double samples[512 * 4];
        sf_count_t count = 0, n;
        while ((n = sf_readf_double(file, samples, 512)) > 0) {
            count += n;
            /* Alternate destinations: LL + RL on the left, LR + RR on the right. */
            for (sf_count_t i = 0; i < n * info.channels; i++)
                sum[info.channels == 1 ? 0 : i % 2] += fabs(samples[i]);
        }
        if (info.channels == 1) sum[1] = sum[0];
        if (count != info.frames || sf_error(file))
            error = "could not read the complete impulse";
        else if (!(sum[0] <= FLT_MAX && sum[1] <= FLT_MAX))
            error = "non-finite or out-of-range impulse";
        else if (!sum[0] || !sum[1])
            error = "impulse would silence an output channel";
    }
    if (file && sf_close(file)) error = "cannot close impulse";
    if (error) {
        fprintf(stderr, "tonewoodctl: %s\n", error);
        return 0;
    }
    if (report)
        fprintf(stderr, "tonewoodctl: note: %d Hz %s %s impulse, max output absolute sum %.9g before EQ or trim; "
                "PipeWire resamples the IR if the graph rate differs\n", info.samplerate, encoding,
                info.channels == 4 ? "true stereo (LL, LR, RL, RR)" : info.channels == 2 ? "stereo" : "mono",
                SPA_MAX(sum[0], sum[1]));
    return info.channels;
}

bool copy_ir(int in, char *tmp)
{
    struct stat st;
    if (in < 0 || fstat(in, &st) < 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 || st.st_size > IR_BYTES) {
        if (in >= 0) close(in);
        fputs("tonewoodctl: choose a readable, nonempty impulse file up to 2 MiB\n", stderr);
        return false;
    }
    char buf[16384];
    int out = mkstemp(tmp);
    bool ok = out >= 0;
    for (off_t left = ok ? st.st_size : 0; left > 0;) {
        ssize_t n = read(in, buf, SPA_MIN((off_t)sizeof buf, left));
        if (n <= 0 || write(out, buf, n) != n) {
            ok = false;
            break;
        }
        left -= n;
    }
    close(in);
    if (out < 0)
        return false;
    ok = ok && fchmod(out, 0400) == 0 && lseek(out, 0, SEEK_SET) == 0 && inspect_ir(out, false);
    if (close(out) < 0 || !ok) {
        unlink(tmp);
        return false;
    }
    return true;
}

bool edit_chain(struct chain *c, const char *command, const char *value)
{
    if (!value) {
        if (!spa_streq(command, "bypass") && !spa_streq(command, "restore"))
            return false;
        c->bypass = spa_streq(command, "bypass");
        return true;
    }
    if (spa_streq(command, "autoeq"))
        return import_autoeq(value, c);
    if (spa_streq(command, "ir-mix")) {
        if (!set_ir_mix(c, value)) return false;
        c->enabled |= 1u << IR;
        return true;
    }

    if (spa_streq(command, "warmth")) {
        c->warmth_enabled = !spa_streq(value, "off");
        if (!c->warmth_enabled) return true;
        if (!spa_streq(value, "on")) return set_warmth(c, value);
        c->warmth_db = selected_warmth(c);
        c->warmth_set = true;
        return true;
    }
    bool graphic = spa_streq(command, "graphic");
    unsigned i = spa_streq(command, "trim") ? TRIM : (graphic || spa_streq(command, "eq")) ? EQ :
                 spa_streq(command, "ir") ? IR : spa_streq(command, "stereo") ? STEREO :
                 spa_streq(command, "crossfeed") ? CROSSFEED : spa_streq(command, "limiter") ? LIMITER :
                 spa_streq(command, "bass") ? BASS : spa_streq(command, "compression") ? COMPRESSION : STAGES;
    if (i == STAGES)
        return false;
    if (spa_streq(value, "off")) {
        if (graphic) c->graphic_enabled = false;
        else c->enabled &= ~(1u << i);
        return true;
    }
    if (graphic && !spa_streq(value, "on")) {
        c->curve = graphic_curve(value);
        if (c->curve || spa_streq(value, "custom")) {
            c->graphic_enabled = true;
            return c->curve || *c->graphic_bands;
        }
    }
    if (i == STEREO && !*c->stereo)
        strcpy(c->stereo, STEREO_NEUTRAL);
    if (i == LIMITER) {
        if (spa_streq(value, "on")) {
            c->limiter_db = selected_ceiling(c);
            c->limiter_set = true;
        } else if (!set_ceiling(c, value)) return false;
    } else if (i == BASS) {
        if (spa_streq(value, "on")) c->bass_db = selected_bass(c);
        else if (!set_bass(c, value)) return false;
    } else if (i == COMPRESSION) {
        if (spa_streq(value, "on")) c->compression_db = selected_compression(c);
        else if (!set_compression(c, value)) return false;
    } else if (i == CROSSFEED) {
        c->crossfeed = spa_streq(value, "on") ? selected_crossfeed(c) : crossfeed_profile(value);
        if (!c->crossfeed) return false;
    } else if (!spa_streq(value, "on")) {
        if (i == STEREO) {
            if (!*value || strlen(value) >= sizeof c->stereo) return false;
            strcpy(c->stereo, value);
        }
        if (i == TRIM && (!spa_atof(value, &c->trim) || !(c->trim > 0 && c->trim <= 1)))
            return false;
        if (i == IR) {
            strcpy(c->impulse, "ir-XXXXXX");
            if (*value != '/' || !copy_ir(open(value, O_RDONLY | O_NONBLOCK | O_NOFOLLOW), c->impulse))
                return false;
            c->ir_mix = 100;
            impulse_label(c->impulse_name, sizeof c->impulse_name, strrchr(value, '/') + 1);
        }
        if (i == EQ) {
            const char *at = strchr(value, '@');
            float *preamp = graphic ? &c->graphic_preamp_db : &c->preamp_db;
            *preamp = 0;
            if (at) {
                char gain[32];
                size_t n = at - value;
                if (!n || n >= sizeof gain)
                    return false;
                memcpy(gain, value, n);
                gain[n] = '\0';
                if (!spa_atof(gain, preamp))
                    return false;
                value = at + 1;
            }
            if (!*value || strlen(value) >= BAND_BYTES)
                return false;
            strcpy(graphic ? c->graphic_bands : c->bands, value);
        }
    }
    if (graphic) c->graphic_enabled = true;
    else c->enabled |= 1u << i;
    return true;
}

bool build_graphs(const struct chain *c, struct graphs *g, unsigned changed, unsigned modules)
{
    unsigned channels = 0;
    /* Observation, bypass and removing effects must not need an intact file. */
    unsigned installs = changed & active_stages(c);
    if ((installs & ~modules) & (1u << LIMITER)) {
        fputs("tonewoodctl: private sample limiter unavailable\n", stderr);
        return false;
    }
    if ((installs & c->enabled & ~modules) & (1u << BASS)) {
        fputs("tonewoodctl: private dynamic bass unavailable\n", stderr);
        return false;
    }
    if (installs & (1u << IR)) {
        if (!valid_impulse(c->impulse))
            return false;
        int fd = open(c->impulse, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
        if (fd < 0)
            return false;
        channels = inspect_ir(fd, true);
        close(fd);
        if (!channels)
            return false;
    }
    return graph_text(c, g, channels);
}

int submit(struct pw_node *node, const struct graphs *graphs, unsigned changed)
{
    uint64_t storage[4096];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(storage, sizeof storage);
    struct spa_pod_frame props, params;
    spa_pod_builder_push_object(&b, &props, SPA_TYPE_OBJECT_Props, SPA_PARAM_Props);
    spa_pod_builder_prop(&b, SPA_PROP_params, 0);
    spa_pod_builder_push_struct(&b, &params);
    if (!changed) {
        /* A suspended adapter can publish stale controls even on resume.
         * Reassert the already-false lock to refresh, never to unlock. */
        spa_pod_builder_string(&b, "audioconvert.filter-graph.disable");
        spa_pod_builder_bool(&b, false);
    }
    if (changed == (1u << COMPRESSION) && graphs->adjust_compression) {
        /* Replacing a live detector would briefly restore full volume. */
        spa_pod_builder_string(&b, "floor:Min");
        spa_pod_builder_float(&b, graphs->mult[COMPRESSION]);
        spa_pod_builder_string(&b, "ratio:Mult");
        spa_pod_builder_float(&b, graphs->mult[COMPRESSION]);
        changed = 0;
    }
    if (changed == (1u << BASS) && graphs->adjust_bass) {
        spa_pod_builder_string(&b, BASS_BOOST);
        spa_pod_builder_int(&b, graphs->bass_db);
        changed = 0;
    }
    if (changed == (1u << BASS) && graphs->adjust_warmth) {
        spa_pod_builder_string(&b, WARMTH_LEFT);
        spa_pod_builder_float(&b, graphs->warmth_mix);
        spa_pod_builder_string(&b, WARMTH_RIGHT);
        spa_pod_builder_float(&b, graphs->warmth_mix);
        changed = 0;
    }
    /* Only clears are batched. PipeWire can process between keys in one
     * request, so remove processing first and the output limiter last. */
    unsigned groups[] = { changed & ~PROTECTION, changed & (1u << TRIM), changed & (1u << LIMITER) };
    for (unsigned group = 0; group < SPA_N_ELEMENTS(groups); group++) {
        for (unsigned slot = 0; slot < GRAPH_SLOTS; slot++) {
            unsigned i = stage_at_slot[slot];
            if (!(groups[group] & (1u << i)))
                continue;
            char key[64];
            snprintf(key, sizeof key, "audioconvert.filter-graph.%u", slot);
            spa_pod_builder_string(&b, key);
            if (*graphs->text[i])
                spa_pod_builder_string(&b, graphs->text[i]);
            else
                spa_pod_builder_none(&b);
        }
    }
    spa_pod_builder_pop(&b, &params);
    struct spa_pod *pod = spa_pod_builder_pop(&b, &props);
    return pod ? pw_node_set_param(node, SPA_PARAM_Props, 0, pod) : -ENOSPC;
}
