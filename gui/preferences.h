#pragma once

#include <gtk/gtk.h>

/* The main window owns the appearance settings and the lazily built dialog. */
void preferences_init(GtkWindow *window);
void preferences_show(GtkWindow *window, const char *page);
