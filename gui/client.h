#pragma once

#include <gtk/gtk.h>

#include "../src/bands.h"
#include "../src/stereo.h"
enum edit_stage { EDIT_GRAPHIC, EDIT_EQ, EDIT_STEREO, EDIT_COUNT };

struct snapshot {
    char **records;
    GHashTable *fields, *outputs;
    GPtrArray *presets; /* Names borrow storage from records. */
    GPtrArray *bands, *graphic_bands; /* Validated kind/hz/dB/Q string vectors, preserving precision. */
    gboolean has_stereo;
    struct stereo stereo;
};

struct snapshot *parse_snapshot(const char *text);
void free_snapshot(struct snapshot *s);
const char *field(const struct snapshot *s, const char *key);
gboolean enabled(const struct snapshot *s, const char *key);
GSubprocess *start_controller(const char *first, const char *second, const char *third, const char *fourth, GError **error);
