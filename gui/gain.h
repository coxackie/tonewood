#pragma once

#include <gtk/gtk.h>

/* Bind once; the scale owns its binding. Keep data alive for the widget lifetime.
 * Read only completed gestures, even when another control is being dragged. */
double slider_value(GtkScale *scale);
void integer_slider_setup(GtkScale *scale, const char *label, void (*apply)(gpointer),
                          void (*settled)(gpointer), gpointer data);
void slider_display(GtkScale *scale, double value);

/* Show tenths of a decibel on the scale itself or a linked spin button. */
void db_slider_setup(GtkScale *scale, GtkSpinButton *spin, const char *label, double lower, double initial,
                     void (*apply)(gpointer), void (*settled)(gpointer), gpointer data);

/* Use for all controller updates. Zero (unset) displays as unity, without applying. */
void gain_display(GtkScale *scale, double linear);

/* Defer background refreshes during gestures and unconfirmed text edits. */
gboolean gain_editing(GtkScale *scale);
