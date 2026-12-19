#pragma once

#include <adwaita.h>
#include "client.h"

/* One frame of the EQ preview, independent of the audio graph. */
struct response {
    double rate, preamp;
    int count;
    struct band { enum shape type; double centre, a, q; } bands[MAX_BANDS + GRAPHIC_BANDS];
};
void response_add(struct response *r, enum shape type, double hz, double gain, double q);
double response_db(const struct response *r, double hz);
void response_draw(const struct response *r, GtkGrid *graphic, GtkWidget *area, cairo_t *cr);

/* Retains the snapshot's validated graphic filters. Empty starts flat. */
GtkGrid *graphic_new(GPtrArray *bands, void (*release)(gpointer), gpointer data);
void graphic_set_bands(GtkGrid *grid, GPtrArray *bands);
void graphic_append(GtkGrid *grid, GString *spec);
void graphic_reset(GtkGrid *grid);
void graphic_response(GtkGrid *grid, struct response *r);

/* The window owns the dialog. data must outlive it; spec is borrowed only during apply. */
typedef void (*ApplyEdit)(AdwDialog *dialog, enum edit_stage stage, const char *spec, gpointer data);
AdwDialog *edit_equalizer(GtkWidget *parent, const struct snapshot *s, gboolean headroom_hint,
                          ApplyEdit apply, gpointer data);
void equalizer_update(AdwDialog *dialog, const struct snapshot *s, gboolean graphic_queued);
