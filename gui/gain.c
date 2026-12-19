#include "gain.h"
#include <math.h>

struct slider {
    void (*apply)(gpointer);
    void (*settled)(gpointer);
    gpointer data;
    double value;
    guint button, pressed, moving;
    gboolean typing;
};

static struct slider *binding(GtkScale *scale)
{
    return g_object_get_data(G_OBJECT(scale), "slider");
}

double slider_value(GtkScale *scale)
{
    return binding(scale)->value;
}

gboolean gain_editing(GtkScale *scale)
{
    struct slider *g = binding(scale);
    return g->button || g->moving || g->typing;
}

void gain_display(GtkScale *scale, double linear)
{
    struct slider *g = binding(scale);
    double db = linear > 0 && linear < 1 ? 20 * log10(linear) : 0;
    /* Set the comparison value before GTK synchronously updates both widgets. */
    g->value = round(db * 10) / 10;
    gtk_adjustment_configure(gtk_range_get_adjustment(GTK_RANGE(scale)), g->value, MIN(-60, floor(db)), 0, 0.1, 1, 0);
}

static void commit(GtkScale *scale)
{
    struct slider *g = binding(scale);
    double value = gtk_range_get_value(GTK_RANGE(scale));
    value = gtk_range_get_round_digits(GTK_RANGE(scale)) ? round(value * 10) / 10 : round(value);
    if (!g->button && !g->moving && value != g->value) {
        g->value = value;
        g->apply(g->data);
    }
}

static void move(GtkScale *scale)
{
    struct slider *g = binding(scale);
    g->moving = g->pressed;
}

static void cancel(GtkScale *scale)
{
    struct slider *g = binding(scale);
    if (g->button || g->moving) {
        g->button = g->moving = 0;
        gtk_range_set_value(GTK_RANGE(scale), g->value);
        if (g->settled)
            g->settled(g->data);
    }
}

static void text_changed(GtkSpinButton *spin, GtkScale *scale)
{
    struct slider *g = binding(scale);
    char text[32];
    g_snprintf(text, sizeof text, "%.1f", gtk_spin_button_get_value(spin));
    g->typing = (gtk_widget_get_state_flags(GTK_WIDGET(spin)) & GTK_STATE_FLAG_FOCUS_WITHIN) &&
                !g_str_equal(text, gtk_editable_get_text(GTK_EDITABLE(spin)));
    if (!g->typing)
        g->settled(g->data);
}

static void focus_changed(GtkWidget *widget, GtkStateFlags previous, GtkScale *scale)
{
    struct slider *g = binding(scale);
    gboolean focused = gtk_widget_get_state_flags(widget) & GTK_STATE_FLAG_FOCUS_WITHIN;
    if (GTK_IS_SPIN_BUTTON(widget) && !focused && g->typing) {
        g->typing = FALSE;
        g->settled(g->data);
    }
    /* A key release after Tab goes to the new focus, not this widget. */
    if (!focused && (previous & GTK_STATE_FLAG_FOCUS_WITHIN)) {
        g->pressed = 0;
        if (g->button)
            g->moving = 0;
        else if (g->moving)
            cancel(scale);
    }
}

/* Observe without claiming GTK's gestures. Capture includes the spin's buttons:
 * GTK can confirm typed text and then step (or repeat) in the same press. */
static void input_event(GtkScale *scale, GdkEventType type, guint code)
{
    struct slider *g = binding(scale);
    switch (type) {
    case GDK_BUTTON_PRESS:
    case GDK_TOUCH_BEGIN:
        if (!g->button)
            g->button = code;
        return;
    case GDK_BUTTON_RELEASE:
    case GDK_TOUCH_END:
        if (g->button != code)
            return;
        g->button = 0;
        break;
    case GDK_KEY_PRESS:
        g->pressed = code;
        return;
    case GDK_KEY_RELEASE:
        if (g->pressed == code)
            g->pressed = 0;
        if (!g->moving || g->moving != code)
            return;
        g->moving = 0;
        break;
    case GDK_TOUCH_CANCEL:
    case GDK_GRAB_BROKEN:
        cancel(scale);
        return;
    default:
        return;
    }
    commit(scale);
    if (g->settled)
        g->settled(g->data);
}

static gboolean capture(GtkEventControllerLegacy *controller G_GNUC_UNUSED, GdkEvent *event, GtkScale *scale)
{
    GdkEventType type = gdk_event_get_event_type(event);
    guint code = type == GDK_KEY_PRESS || type == GDK_KEY_RELEASE ? gdk_key_event_get_keycode(event) :
                 type == GDK_BUTTON_PRESS || type == GDK_BUTTON_RELEASE ? gdk_button_event_get_button(event) :
                 GDK_BUTTON_PRIMARY;
    input_event(scale, type, code);
    return GDK_EVENT_PROPAGATE;
}

static void watch(GtkWidget *widget, GtkScale *scale, const char *label)
{
    g_autoptr(GListModel) controllers = gtk_widget_observe_controllers(widget);
    for (guint i = 0; i < g_list_model_get_n_items(controllers); i++) {
        g_autoptr(GtkEventController) ctl = g_list_model_get_item(controllers, i);
        if (GTK_IS_EVENT_CONTROLLER_SCROLL(ctl))
            gtk_event_controller_set_propagation_phase(ctl, GTK_PHASE_NONE);
    }
    GtkEventController *events = gtk_event_controller_legacy_new();
    gtk_event_controller_set_propagation_phase(events, GTK_PHASE_CAPTURE);
    g_signal_connect_object(events, "event", G_CALLBACK(capture), scale, 0);
    gtk_widget_add_controller(widget, events);
    focus_changed(widget, 0, scale);
    g_signal_connect_object(widget, "state-flags-changed", G_CALLBACK(focus_changed), scale, 0);
    g_signal_connect_object(widget, "unmap", G_CALLBACK(cancel), scale, G_CONNECT_SWAPPED);
    gtk_accessible_update_property(GTK_ACCESSIBLE(widget), GTK_ACCESSIBLE_PROPERTY_LABEL, label, -1);
}

static void bind_slider(GtkScale *scale, const char *label, void (*apply)(gpointer),
                        void (*settled)(gpointer), gpointer data)
{
    struct slider *g = g_new0(struct slider, 1);
    g->apply = apply;
    g->settled = settled;
    g->data = data;
    g->value = gtk_range_get_value(GTK_RANGE(scale));
    g_object_set_data_full(G_OBJECT(scale), "slider", g, g_free);
    watch(GTK_WIDGET(scale), scale, label);
    g_signal_connect_swapped(scale, "move-slider", G_CALLBACK(move), scale);
}

void slider_display(GtkScale *scale, double value)
{
    binding(scale)->value = value;
    gtk_range_set_value(GTK_RANGE(scale), value);
}

void integer_slider_setup(GtkScale *scale, const char *label, void (*apply)(gpointer),
                          void (*settled)(gpointer), gpointer data)
{
    bind_slider(scale, label, apply, settled, data);
    gtk_range_set_round_digits(GTK_RANGE(scale), 0);
    g_signal_connect_swapped(scale, "value-changed", G_CALLBACK(commit), scale);
}

void db_slider_setup(GtkScale *scale, GtkSpinButton *spin, const char *label, double lower, double initial,
                     void (*apply)(gpointer), void (*settled)(gpointer), gpointer data)
{
    gtk_adjustment_configure(gtk_range_get_adjustment(GTK_RANGE(scale)), initial, lower, 0, 0.1, 1, 0);
    bind_slider(scale, label, apply, settled, data);
    gtk_scale_set_draw_value(scale, !spin);
    gtk_range_set_round_digits(GTK_RANGE(scale), 1);
    if (!spin) {
        g_signal_connect_swapped(scale, "value-changed", G_CALLBACK(commit), scale);
        return;
    }
    gtk_spin_button_configure(spin, gtk_range_get_adjustment(GTK_RANGE(scale)), 0, 1);
    gtk_spin_button_set_numeric(spin, TRUE);
    gtk_spin_button_set_update_policy(spin, GTK_UPDATE_IF_VALID);
    gtk_spin_button_set_snap_to_ticks(spin, TRUE);
    watch(GTK_WIDGET(spin), scale, label);
    g_signal_connect_object(spin, "changed", G_CALLBACK(text_changed), scale, 0);
    g_signal_connect_object(spin, "change-value", G_CALLBACK(move), scale, G_CONNECT_SWAPPED);
    g_signal_connect_object(spin, "value-changed", G_CALLBACK(commit), scale, G_CONNECT_SWAPPED);
}
