#pragma once

#include "route.h"
#include "stereo.h"
#include <pipewire/pipewire.h>
#include <stdio.h>

/* Only the first STAGES bits are selectable. The adapter runs slots in descending order. */
enum { IR, EQ, TRIM, STEREO, CROSSFEED, LIMITER, BASS, COMPRESSION, STAGES,
       GRAPH_SLOTS = 8, ALL_SLOTS = (1u << GRAPH_SLOTS) - 1,
       PROTECTION = (1u << TRIM) | (1u << LIMITER),
       PRESET_NAME_BYTES = 64, BAND_BYTES = 2048, CONFIG_BYTES = 8192, IR_BYTES = 2 * 1024 * 1024 };
_Static_assert(STAGES <= GRAPH_SLOTS, "no free adapter slot for another effect");
extern const unsigned stage_at_slot[];
#define SELECTION "selection"
#define CANDIDATE "selection.next"

struct graphic_curve { const char *id, *bands; };
struct chain {
    unsigned enabled;
    unsigned ir_mix; /* Wet percent; no impulse has no mix. */
    unsigned crossfeed; /* Index into the fixed profiles; zero means never selected. */
    unsigned bass_db; /* Maximum boost in dB; zero means never selected. */
    int compression_db; /* Negative threshold in dBFS; zero means never selected. */
    bool bypass, limiter_set, graphic_enabled; /* The EQ bit in enabled selects Parametric only. */
    bool warmth_enabled, warmth_set; /* Likewise BASS selects only Dynamic Bass. */
    int warmth_db; /* Zero is a valid intensity, not off. */
    /* A built-in borrows static controller data. The editable graphic fields
     * retain this output's Custom curve underneath it, never a second EQ. */
    const struct graphic_curve *curve;
    float trim, preamp_db, graphic_preamp_db, limiter_db;
    char output[OUTPUT_BYTES]; /* Runtime binding only, never part of a preset. */
    char bands[BAND_BYTES], graphic_bands[BAND_BYTES], impulse[16], stereo[STEREO_BYTES];
    char impulse_name[256], preset[PRESET_NAME_BYTES + 1]; /* Display basename and named base, never IR paths. */
};

const struct graphic_curve *graphic_curve(const char *id);
bool list_graphic_presets(void);

static inline const char *selected_graphic(const struct chain *c)
{
    return c->curve ? c->curve->bands : c->graphic_bands;
}

static inline float graphic_preamp(const struct chain *c)
{
    return c->curve ? 0 : c->graphic_preamp_db;
}

/* At zero mix retain the selection and switch, but do not run an FFT. */
static inline unsigned active_stages(const struct chain *c)
{
    if (c->bypass) return 0;
    unsigned stages = c->enabled | (c->graphic_enabled ? 1u << EQ : 0) | (c->warmth_enabled ? 1u << BASS : 0);
    return c->ir_mix ? stages : stages & ~(1u << IR);
}

struct graphs {
    char text[GRAPH_SLOTS][8192];
    char marker[GRAPH_SLOTS][40];
    float mult[GRAPH_SLOTS], add[GRAPH_SLOTS];
    unsigned ir_channels;
    int bass_db; /* Integer control, zero if the stage is absent. */
    int width; /* Active width in percent, for headroom reporting. */
    float warmth_mix; /* Both wet gains, zero when absent. */
    bool adjust_compression, adjust_warmth, adjust_bass; /* Only after verifying the running graph. */
};


bool set_ceiling(struct chain *c, const char *value);
static inline float selected_ceiling(const struct chain *c)
{
    return c->limiter_set ? c->limiter_db : -1.0f;
}

bool set_compression(struct chain *c, const char *value);
static inline int selected_compression(const struct chain *c)
{
    return c->compression_db ? c->compression_db : -24;
}

#define BASS_BOOST "bass:Boost"
#define WARMTH_LEFT "warmL:Gain 2"
#define WARMTH_RIGHT "warmR:Gain 2"
bool set_warmth(struct chain *c, const char *value);
static inline int selected_warmth(const struct chain *c)
{
    return c->warmth_set ? c->warmth_db : 6;
}
unsigned selected_bass(const struct chain *c);
bool set_bass(struct chain *c, const char *value);

unsigned crossfeed_profile(const char *name);
const char *crossfeed_name(unsigned profile);
static inline unsigned selected_crossfeed(const struct chain *c)
{
    return c->crossfeed ? c->crossfeed : crossfeed_profile("default");
}

unsigned inspect_ir(int fd, bool report);
void print_ir_format(const char *impulse);
bool copy_ir(int source, char *temporary); /* Consumes source. */
/* Close the writer and reject failed, empty or truncated text. */
[[nodiscard]] bool finish_text(FILE *out, size_t size);
bool read_private_text(int dir, const char *file, char buf[CONFIG_BYTES]);
[[nodiscard]] bool publish_private(int dir, const char *file, const char *text, unsigned flags);
bool valid_metadata(const struct chain *c);
bool valid_chain(const struct chain *c);
bool valid_impulse(const char *ir);
bool set_ir_mix(struct chain *c, const char *value);
void impulse_label(char *out, size_t size, const char *name);
void remember(const char *mode, const char *preset);
void print_preferences(const char *output);
int bypass_guard(void); /* 0 off, 1 on, -1 unavailable */
[[nodiscard]] bool configure_guard(const char *command);
/* NULL selects the bound output's checkpoint, never a named preset. */
[[nodiscard]] bool save_preset(const char *name, const struct chain *chain);
[[nodiscard]] bool load_preset(const char *name, struct chain *chain);
/* Presence only: 1 readable private file, 0 absent, -1 unsafe or inaccessible. */
int checkpoint_status(const char *output);
bool preset_matches(const struct chain *c);
[[nodiscard]] bool replace_preset(const char *name, const struct chain *c);
[[nodiscard]] bool rename_preset(const char *from, const char *to);
[[nodiscard]] bool delete_preset(const char *name);
bool list_presets(const char *prefix);
bool graphic_layout(const char *bands);
bool import_autoeq(const char *path, struct chain *chain);
[[nodiscard]] bool load_chain(const char *file, const char *route, struct chain *chain);
[[nodiscard]] bool save_chain(const char *file, const char *route, const struct chain *chain);
[[nodiscard]] bool discard_chain(const char *file, const char *route, const char *keep);
bool edit_chain(struct chain *chain, const char *command, const char *value);
/* The host only needs the native graph descriptions, not libsndfile or storage. */
/* NULL graphs validates settings only, including inactive and hidden EQ layers.
 * Zero channels requests the IR marker only, without touching the file. */
[[nodiscard]] bool graph_text(const struct chain *chain, struct graphs *graphs, unsigned ir_channels);
bool module_path(char *path, size_t size, const char *name);
[[nodiscard]] bool build_graphs(const struct chain *chain, struct graphs *graphs, unsigned changed, unsigned modules);
[[nodiscard]] int submit(struct pw_node *node, const struct graphs *graphs, unsigned changed);
