/* Slider presentation and click-through hints adapted from Geezer's
 * equaliser_ui.c and control_hint.c (MIT, see Geezer-LICENSE). */
#include "equalizer.h"
#include <math.h>

/* A popover owns a native surface. Keep it click-through even when GTK
 * recalculates its input region after the text or allocation changes. */
typedef GtkPopover HintBubble;
typedef GtkPopoverClass HintBubbleClass;
G_DEFINE_TYPE(HintBubble, hint_bubble, GTK_TYPE_POPOVER)

static void bubble_allocate(GtkWidget *widget, int width, int height, int baseline)
{
    GTK_WIDGET_CLASS(hint_bubble_parent_class)->size_allocate(widget, width, height, baseline);
    GdkSurface *surface = gtk_native_get_surface(GTK_NATIVE(widget));
    if (surface) {
        cairo_region_t *empty = cairo_region_create();
        gdk_surface_set_input_region(surface, empty);
        cairo_region_destroy(empty);
    }
}

static void hint_bubble_class_init(HintBubbleClass *klass)
{
    GTK_WIDGET_CLASS(klass)->size_allocate = bubble_allocate;
}

static void hint_bubble_init(HintBubble *bubble)
{
    GtkWidget *label = gtk_label_new(NULL);
    /* Reserve the sign before the first edit so GTK doesn't dismiss the popup. */
    gtk_label_set_width_chars(GTK_LABEL(label), 8);
    gtk_popover_set_child(bubble, label);
    gtk_accessible_update_state(GTK_ACCESSIBLE(bubble), GTK_ACCESSIBLE_STATE_HIDDEN, TRUE, -1);
}

/* The grid owns this state. Borrow mapped scales only until unmap. */
struct hints {
    GSList *eligible;
    GtkWidget *bubble;
    void (*release)(gpointer);
    gpointer data;
    gboolean key_move;
};

static void gain_changed(GtkRange *range, struct hints *h)
{
    double value = gtk_range_get_value(range);
    double gain = round(value * 10) / 10;
    if (value != gain)
        gtk_range_set_value(range, gain);
    char text[32];
    g_snprintf(text, sizeof text, "%s%.1f dB", gain > 0 ? "+" : gain < 0 ? "−" : "", fabs(gain));
    gtk_accessible_update_property(GTK_ACCESSIBLE(range), GTK_ACCESSIBLE_PROPERTY_VALUE_TEXT, text, -1);
    if (h->bubble && gtk_widget_get_parent(h->bubble) == GTK_WIDGET(range))
        gtk_label_set_text(GTK_LABEL(gtk_popover_get_child(GTK_POPOVER(h->bubble))), text);
}

static void show_hint(struct hints *h, GtkWidget *widget)
{
    if (h->bubble) {
        if (gtk_widget_get_parent(h->bubble) == widget)
            return;
        GtkWidget *old = g_steal_pointer(&h->bubble);
        gtk_widget_set_visible(old, FALSE);
        gtk_widget_unparent(old);
    }
    if (!widget)
        return;
    h->bubble = g_object_new(hint_bubble_get_type(), "position", GTK_POS_TOP, "autohide", FALSE,
                             "has-arrow", FALSE, "can-focus", FALSE, "can-target", FALSE, NULL);
    gtk_widget_set_parent(h->bubble, widget);
    gain_changed(GTK_RANGE(widget), h);
    gtk_popover_popup(GTK_POPOVER(h->bubble));
}

static GtkStateFlags interest(GtkStateFlags flags)
{
    return flags & GTK_STATE_FLAG_INSENSITIVE ? 0 :
           flags & (GTK_STATE_FLAG_PRELIGHT | GTK_STATE_FLAG_FOCUS_WITHIN | GTK_STATE_FLAG_ACTIVE);
}

static void hint_state(GtkWidget *widget, GtkStateFlags previous, struct hints *h)
{
    GtkStateFlags now = interest(gtk_widget_get_state_flags(widget));
    if (!gtk_widget_get_mapped(widget) || interest(previous) == now)
        return;
    if (!now || (now & ~interest(previous))) {
        h->eligible = g_slist_remove(h->eligible, widget);
        if (now)
            h->eligible = g_slist_prepend(h->eligible, widget);
    }
    show_hint(h, h->eligible ? h->eligible->data : NULL);
}

static void hint_map(GtkWidget *widget, struct hints *h)
{
    hint_state(widget, 0, h);
}

static void hint_unmap(GtkWidget *widget, struct hints *h)
{
    h->eligible = g_slist_remove(h->eligible, widget);
    if (h->bubble && gtk_widget_get_parent(h->bubble) == widget)
        show_hint(h, NULL);
}

static void move_slider(struct hints *h)
{
    h->key_move = TRUE;
}

static void key_released(struct hints *h, guint key G_GNUC_UNUSED, guint code G_GNUC_UNUSED, GdkModifierType state)
{
    /* Releasing Shift during a fine drag is not a completed adjustment. */
    if (h->key_move && !(state & GDK_BUTTON1_MASK))
        h->release(h->data);
    h->key_move = FALSE;
}

static GtkWidget *slider(struct hints *h)
{
    GtkWidget *scale = gtk_scale_new_with_range(GTK_ORIENTATION_VERTICAL, -12, 12, 0.1);
    /* Leave a usable drag target even when the captions fit more tightly. */
    gtk_widget_set_size_request(scale, 44, 140);
    gtk_widget_set_vexpand(scale, TRUE);
    gtk_range_set_inverted(GTK_RANGE(scale), TRUE);
    gtk_scale_set_has_origin(GTK_SCALE(scale), FALSE);
    gtk_scale_add_mark(GTK_SCALE(scale), 0, GTK_POS_LEFT, NULL);
    /* Observe the scale's own click/drag group, without competing for the
     * pointer. Scrolling the page must not edit a gain under the pointer. */
    g_autoptr(GListModel) controllers = gtk_widget_observe_controllers(scale);
    for (guint i = 0; i < g_list_model_get_n_items(controllers); i++) {
        g_autoptr(GtkEventController) ctl = g_list_model_get_item(controllers, i);
        if (GTK_IS_EVENT_CONTROLLER_SCROLL(ctl))
            gtk_event_controller_set_propagation_phase(ctl, GTK_PHASE_NONE);
        else if (GTK_IS_GESTURE_CLICK(ctl))
            g_signal_connect_swapped(ctl, "released", G_CALLBACK(h->release), h->data);
        else if (GTK_IS_EVENT_CONTROLLER_KEY(ctl))
            g_signal_connect_swapped(ctl, "key-released", G_CALLBACK(key_released), h);
    }
    gain_changed(GTK_RANGE(scale), h);
    g_signal_connect(scale, "value-changed", G_CALLBACK(gain_changed), h);
    g_signal_connect_swapped(scale, "move-slider", G_CALLBACK(move_slider), h);
    g_signal_connect(scale, "state-flags-changed", G_CALLBACK(hint_state), h);
    g_signal_connect(scale, "map", G_CALLBACK(hint_map), h);
    g_signal_connect(scale, "unmap", G_CALLBACK(hint_unmap), h);
    return scale;
}

static const char *centres[] = { "31.25", "62.5", "125", "250", "500", "1000", "2000", "4000", "8000", "16000" };
static_assert(G_N_ELEMENTS(centres) == GRAPHIC_BANDS);

void graphic_set_bands(GtkGrid *grid, GPtrArray *bands)
{
    GPtrArray *filters;
    if (bands && bands->len) {
        filters = g_ptr_array_ref(bands);
    } else {
        filters = g_ptr_array_new_with_free_func((GDestroyNotify)g_strfreev);
        for (guint i = 0; i < G_N_ELEMENTS(centres); i++) {
            g_autofree char *flat = g_strdup_printf("pk:%s:0:1.41421356", centres[i]);
            g_ptr_array_add(filters, g_strsplit(flat, ":", 4));
        }
    }
    g_object_set_data_full(G_OBJECT(grid), "filters", filters, (GDestroyNotify)g_ptr_array_unref);
    for (guint i = 0; i < filters->len; i++) {
        char **f = g_ptr_array_index(filters, i);
        double hz = g_ascii_strtod(f[1], NULL);
        g_autofree char *freq = hz < 1000 ? g_strdup_printf("%g", hz) : g_strdup_printf("%gk", hz / 1000);
        g_autofree char *description = g_strdup_printf("%g Hz gain in decibels", hz);
        GtkWidget *scale = gtk_grid_get_child_at(grid, i, 0);
        gtk_accessible_update_property(GTK_ACCESSIBLE(scale), GTK_ACCESSIBLE_PROPERTY_LABEL, description, -1);
        gtk_label_set_text(GTK_LABEL(gtk_grid_get_child_at(grid, i, 1)), freq);
        gtk_range_set_value(GTK_RANGE(scale), g_ascii_strtod(f[2], NULL));
    }
}

GtkGrid *graphic_new(GPtrArray *bands, void (*release)(gpointer), gpointer data)
{
    GtkGrid *grid = g_object_new(GTK_TYPE_GRID, "column-homogeneous", TRUE, "margin-start", 12,
                                 "margin-end", 12, "margin-bottom", 12, NULL);
    gtk_widget_set_direction(GTK_WIDGET(grid), GTK_TEXT_DIR_LTR);
    struct hints *h = g_new0(struct hints, 1);
    h->release = release;
    h->data = data;
    g_object_set_data_full(G_OBJECT(grid), "hints", h, g_free);
    for (guint i = 0; i < GRAPHIC_BANDS; i++) {
        GtkWidget *label = gtk_label_new(NULL);
        gtk_widget_add_css_class(label, "caption");
        gtk_grid_attach(grid, slider(h), i, 0, 1, 1);
        gtk_grid_attach(grid, label, i, 1, 1, 1);
    }
    graphic_set_bands(grid, bands);
    return grid;
}

void graphic_append(GtkGrid *grid, GString *spec)
{
    GPtrArray *filters = g_object_get_data(G_OBJECT(grid), "filters");
    for (guint i = 0; i < filters->len; i++) {
        char **f = g_ptr_array_index(filters, i);
        double gain = gtk_range_get_value(GTK_RANGE(gtk_grid_get_child_at(grid, i, 0)));
        char text[G_ASCII_DTOSTR_BUF_SIZE];
        const char *db = gain == g_ascii_strtod(f[2], NULL) ? f[2] :
                         g_ascii_formatd(text, sizeof text, "%.9g", gain);
        g_string_append_printf(spec, "%spk:%s:%s:%s", i ? "," : "", f[1], db, f[3]);
    }
}

void graphic_response(GtkGrid *grid, struct response *r)
{
    GPtrArray *filters = g_object_get_data(G_OBJECT(grid), "filters");
    for (guint i = 0; i < filters->len; i++) {
        char **f = g_ptr_array_index(filters, i);
        double gain = gtk_range_get_value(GTK_RANGE(gtk_grid_get_child_at(grid, i, 0)));
        response_add(r, PEAK, g_ascii_strtod(f[1], NULL), gain, g_ascii_strtod(f[3], NULL));
    }
}

void graphic_reset(GtkGrid *grid)
{
    for (guint i = 0; i < G_N_ELEMENTS(centres); i++)
        gtk_range_set_value(GTK_RANGE(gtk_grid_get_child_at(grid, i, 0)), 0);
}
