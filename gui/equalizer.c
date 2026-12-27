#include "equalizer.h"
#include <math.h>

struct layer {
    GtkWidget *plot, *preamp;
    struct response confirmed;
};

struct editor {
    AdwDialog *dialog;
    struct layer fixed, custom;
    GtkGrid *graphic, *grid;
    GtkStack *pages;
    GtkWidget *label, *add, *cancel, *accept, *reset, *legend;
    GtkDropDown *preset;
    GtkCheckButton *combined;
    AdwWindowTitle *title;
    gboolean manual, selecting;
    unsigned rate;
    char *shown, *initial;
    int count;
    ApplyEdit apply;
    gpointer data;
};

/* Keep the snapshot's precision without padding every localized field with zeros. */
static gboolean display_number(GtkSpinButton *spin)
{
    char text[G_ASCII_DTOSTR_BUF_SIZE];
    double value = gtk_spin_button_get_value(spin);
    double tenth = round(value * 10) / 10;
    g_snprintf(text, sizeof text, "%.9g", (float)value == (float)tenth ? tenth : value);
    gtk_editable_set_text(GTK_EDITABLE(spin), text);
    return TRUE;
}

static void set_number(GtkSpinButton *spin, const char *value)
{
    g_object_set_data_full(G_OBJECT(spin), "original", g_strdup(value), g_free);
    gtk_spin_button_set_value(spin, g_ascii_strtod(value, NULL));
}

static GtkWidget *number(const char *value, double min, double max, double step, int width)
{
    GtkWidget *w = gtk_spin_button_new_with_range(min, max, step);
    GtkSpinButton *spin = GTK_SPIN_BUTTON(w);
    gtk_editable_set_width_chars(GTK_EDITABLE(w), width);
    gtk_spin_button_set_digits(spin, 9);
    gtk_spin_button_set_update_policy(spin, GTK_UPDATE_IF_VALID);
    g_signal_connect(spin, "output", G_CALLBACK(display_number), NULL);
    set_number(spin, value);
    display_number(spin); /* Also format an initial value equal to the lower bound. */
    return w;
}

/* The hidden tab can hold an unsubmitted draft. Combine only the confirmed
 * settings of that layer, including after a release on the previous tab. */
static struct response confirmed(const struct snapshot *s, gboolean fixed, unsigned rate)
{
    struct response r = {0};
    if (!enabled(s, fixed ? "graphic" : "eq"))
        return r;
    r.rate = rate;
    r.preamp = g_ascii_strtod(field(s, fixed ? "graphic_preamp_db" : "preamp_db"), NULL);
    GPtrArray *bands = fixed ? s->graphic_bands : s->bands;
    for (guint i = 0; i < bands->len; i++) {
        char **f = g_ptr_array_index(bands, i);
        response_add(&r, band_shape(f[0]), g_ascii_strtod(f[1], NULL), g_ascii_strtod(f[2], NULL),
                     g_ascii_strtod(f[3], NULL));
    }
    return r;
}

static void preview_changed(struct editor *e)
{
    struct layer *other = e->manual ? &e->fixed : &e->custom;
    gtk_widget_set_sensitive(GTK_WIDGET(e->combined), other->confirmed.rate != 0);
    gtk_widget_queue_draw(e->manual ? e->custom.plot : e->fixed.plot);
}

static const struct { const char *id, *label; } curves[] = {
    { "flat", "Flat" }, { "warm", "Warm" }, { "deep-warm", "Deep Warm" }, { "bright", "Bright" },
    { "vocal-clarity", "Vocal Clarity" }, { "bass", "Bass" }, { "soft-treble", "Soft Treble" },
    { "v-shaped", "V-Shaped" }, { "custom", "Custom" }
};
enum { FLAT = 0, CUSTOM = G_N_ELEMENTS(curves) - 1 };

static void selecting_curve(struct editor *e, gboolean selecting)
{
    e->selecting = selecting;
    gtk_widget_set_sensitive(GTK_WIDGET(e->graphic), !selecting);
    gtk_widget_set_sensitive(e->fixed.preamp, !selecting);
    gtk_widget_set_sensitive(e->reset, e->manual || !selecting);
}

static void curve_changed(struct editor *e)
{
    guint i = gtk_drop_down_get_selected(e->preset);
    if (!e->apply || !gtk_widget_get_sensitive(GTK_WIDGET(e->preset)) ||
        !gtk_widget_get_mapped(GTK_WIDGET(e->dialog)) || i >= G_N_ELEMENTS(curves))
        return;
    gtk_widget_set_sensitive(GTK_WIDGET(e->preset), FALSE);
    selecting_curve(e, TRUE);
    e->apply(e->dialog, EDIT_GRAPHIC, curves[i].id, e->data);
}

static GtkWidget *curve_row(struct editor *e)
{
    GtkBox *row = g_object_new(GTK_TYPE_BOX, "spacing", 12, "halign", GTK_ALIGN_CENTER, NULL);
    GtkStringList *names = gtk_string_list_new(NULL);
    for (guint i = 0; i < CUSTOM; i++)
        gtk_string_list_append(names, curves[i].label);
    e->preset = GTK_DROP_DOWN(gtk_drop_down_new(G_LIST_MODEL(names), NULL));
    gtk_widget_set_tooltip_text(GTK_WIDGET(e->preset), "Built-ins use a 0 dB preamp and may sound louder.\n"
                                                       "Choose Custom to restore your last 10-Band settings.");
    g_signal_connect_swapped(e->preset, "notify::selected", G_CALLBACK(curve_changed), e);
    GtkWidget *label = gtk_label_new_with_mnemonic("Cu_rve");
    gtk_label_set_mnemonic_widget(GTK_LABEL(label), GTK_WIDGET(e->preset));
    gtk_box_append(row, label);
    gtk_box_append(row, GTK_WIDGET(e->preset));
    return GTK_WIDGET(row);
}

static void show_curve(struct editor *e, const char *id, gboolean saved)
{
    guint selected = FLAT;
    for (guint i = 0; i < G_N_ELEMENTS(curves); i++)
        if (g_str_equal(id, curves[i].id))
            selected = i;
    GListModel *names = gtk_drop_down_get_model(e->preset);
    gboolean available = saved || selected == CUSTOM;
    g_signal_handlers_block_by_func(e->preset, curve_changed, e);
    if (available && g_list_model_get_n_items(names) == CUSTOM)
        gtk_string_list_append(GTK_STRING_LIST(names), curves[CUSTOM].label);
    else if (!available && g_list_model_get_n_items(names) > CUSTOM)
        gtk_string_list_remove(GTK_STRING_LIST(names), CUSTOM);
    gtk_drop_down_set_selected(e->preset, selected);
    g_signal_handlers_unblock_by_func(e->preset, curve_changed, e);
}

void equalizer_update(AdwDialog *dialog, const struct snapshot *s, gboolean graphic_queued)
{
    struct editor *e = g_object_get_data(G_OBJECT(dialog), "equalizer");
    unsigned hz = g_ascii_strtoull(field(s, "rate"), NULL, 10);
    e->rate = hz >= 44100 ? hz : 48000; /* Keep editable centres below Nyquist. */
    g_autofree char *text = g_strdup_printf("Preview at %g kHz", hz / 1000.0);
    adw_window_title_set_subtitle(e->title, hz >= 44100 ? text : "Preview assumes 48 kHz");
    e->fixed.confirmed = confirmed(s, TRUE, e->rate);
    e->custom.confirmed = confirmed(s, FALSE, e->rate);
    /* A manual confirmation may arrive mid-drag. Only a named selection
     * replaces the editable grid, with graphic gestures suspended until now. */
    if (e->selecting) {
        const char *db = field(s, "graphic_preamp_db");
        graphic_set_bands(e->graphic, s->graphic_bands);
        set_number(GTK_SPIN_BUTTON(e->fixed.preamp), db);
        g_free(e->shown);
        e->shown = g_strconcat(db, "@", field(s, "graphic_bands"), NULL);
        selecting_curve(e, FALSE);
    }
    if (!graphic_queued) {
        show_curve(e, field(s, "graphic_preset"), *field(s, "graphic_custom_bands") != 0);
        gtk_widget_set_sensitive(GTK_WIDGET(e->preset), TRUE);
    }
    preview_changed(e);
}

static void draw(GtkDrawingArea *area, cairo_t *cr, int width G_GNUC_UNUSED, int height G_GNUC_UNUSED, gpointer data)
{
    struct editor *e = data;
    gboolean fixed = GTK_WIDGET(area) == e->fixed.plot;
    struct layer *current = fixed ? &e->fixed : &e->custom;
    struct layer *other = fixed ? &e->custom : &e->fixed;
    struct response r = { .rate = e->rate };
    if (gtk_check_button_get_active(e->combined) && other->confirmed.rate)
        r = other->confirmed;
    r.preamp += gtk_spin_button_get_value(GTK_SPIN_BUTTON(current->preamp));
    if (fixed) {
        graphic_response(e->graphic, &r);
    } else {
        /* Read confirmed widget values without committing partially typed text. */
        for (int row = 1; row <= e->count; row++) {
            GtkDropDown *type = GTK_DROP_DOWN(gtk_grid_get_child_at(e->grid, 0, row));
            double values[3];
            for (int i = 0; i < 3; i++)
                values[i] = gtk_spin_button_get_value(GTK_SPIN_BUTTON(gtk_grid_get_child_at(e->grid, i + 1, row)));
            response_add(&r, gtk_drop_down_get_selected(type), values[0], values[1], values[2]);
        }
    }
    response_draw(&r, fixed ? e->graphic : NULL, GTK_WIDGET(area), cr);
}

static void redraw_on_change(GtkWidget *control, GtkWidget *plot)
{
    g_signal_connect_object(control, "value-changed", G_CALLBACK(gtk_widget_queue_draw), plot, G_CONNECT_SWAPPED);
}

static GtkWidget *plot_new(struct editor *e, GtkWidget *preamp)
{
    GtkWidget *area = gtk_drawing_area_new();
    gtk_widget_set_can_target(area, FALSE);
    gtk_widget_add_css_class(area, "accent");
    gtk_widget_add_css_class(area, "caption");
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(area), draw, e, NULL);
    redraw_on_change(preamp, area);
    return area;
}

/* Compare the displayed draft, including unconfirmed typing. Reading it must
 * not round imported values, commit a spin button or consult the other tab. */
static char *draft_text(struct editor *e)
{
    GString *text = g_string_new(gtk_editable_get_text(GTK_EDITABLE(e->custom.preamp)));
    for (int row = 1; row <= e->count; row++) {
        GtkDropDown *type = GTK_DROP_DOWN(gtk_grid_get_child_at(e->grid, 0, row));
        g_string_append_printf(text, ";%u", gtk_drop_down_get_selected(type));
        for (int col = 1; col <= 3; col++) {
            GtkWidget *cell = gtk_grid_get_child_at(e->grid, col, row);
            g_string_append_c(text, ':');
            g_string_append(text, gtk_editable_get_text(GTK_EDITABLE(cell)));
        }
    }
    return g_string_free(text, FALSE);
}

static void edit_labels(struct editor *e)
{
    gboolean clean = adw_dialog_get_can_close(e->dialog);
    gtk_button_set_label(GTK_BUTTON(e->cancel), !e->manual ? "_Close" : clean ? "_Cancel" : "_Discard");
    gtk_label_set_text(GTK_LABEL(e->legend), "Solid: with preamp  ·  Dashed: without preamp");
}

static void draft_changed(struct editor *e)
{
    if (!e->initial) return;
    g_autofree char *text = draft_text(e);
    gboolean clean = g_str_equal(text, e->initial);
    if (clean == adw_dialog_get_can_close(e->dialog)) return;
    adw_dialog_set_can_close(e->dialog, clean);
    GtkWidget *page = gtk_stack_get_child_by_name(e->pages, "parametric");
    gtk_stack_page_set_title(gtk_stack_get_page(e->pages, page), clean ? "Parametric" : "Parametric (Edited)");
    edit_labels(e);
}

static void review_draft(struct editor *e)
{
    gtk_stack_set_visible_child_name(e->pages, "parametric");
    gtk_label_set_text(GTK_LABEL(e->legend), "Apply or discard your parametric changes to close.");
}

static void dismiss(struct editor *e)
{
    if (e->manual)
        adw_dialog_force_close(e->dialog); /* Explicit Cancel or Discard. */
    else
        adw_dialog_close(e->dialog);
}

static void rows_changed(struct editor *e)
{
    gboolean gains = FALSE;
    for (int row = 1; row <= e->count && !gains; row++)
        gains = gtk_widget_get_visible(gtk_grid_get_child_at(e->grid, 2, row));
    gtk_widget_set_visible(gtk_grid_get_child_at(e->grid, 2, 0), gains);
    gtk_widget_queue_draw(e->custom.plot);
    gtk_widget_set_sensitive(e->add, e->count < MAX_BANDS);
    gtk_widget_set_sensitive(gtk_grid_get_child_at(e->grid, 4, 1), e->count > 1);
    draft_changed(e);
}

static void remove_band(GtkButton *button, struct editor *e)
{
    int row;
    gtk_grid_query_child(e->grid, GTK_WIDGET(button), NULL, &row, NULL, NULL);
    gtk_grid_remove_row(e->grid, row);
    e->count--;
    rows_changed(e);
}

static void type_changed(GtkDropDown *menu, GParamSpec *change, struct editor *e)
{
    int row;
    gtk_grid_query_child(e->grid, GTK_WIDGET(menu), NULL, &row, NULL, NULL);
    enum shape type = gtk_drop_down_get_selected(menu);
    GtkSpinButton *hz = GTK_SPIN_BUTTON(gtk_grid_get_child_at(e->grid, 1, row));
    GtkWidget *gain = gtk_grid_get_child_at(e->grid, 2, row);
    GtkSpinButton *q = GTK_SPIN_BUTTON(gtk_grid_get_child_at(e->grid, 3, row));
    gboolean adjustable = has_gain(type);
    gtk_widget_set_visible(gain, adjustable);
    gtk_spin_button_set_range(hz, adjustable ? 1e-9 : 20, adjustable ? 22049.999 : 20000);
    gtk_spin_button_set_range(q, BAND_MIN_Q, max_q(type));
    gtk_widget_set_tooltip_text(GTK_WIDGET(q), adjustable ? "Q" : type == NOTCH ?
        "Higher Q removes a narrower range of frequencies." : "Higher Q can boost sound near the cutoff.");
    /* Only a user change should replace the saved Q. Never inherit a notch's Q at a cutoff. */
    if (change && !adjustable) {
        set_number(GTK_SPIN_BUTTON(gain), "0");
        set_number(q, type == NOTCH ? "10" : PASS_Q);
    }
    rows_changed(e);
}

static void append_band(struct editor *e, char *const *f)
{
    if (e->count == MAX_BANDS)
        return;
    static char *const flat[] = { "pk", "1000", "0", "1" };
    if (!f)
        f = flat;
    const char *types[] = { "Peak", "Low shelf", "High shelf", "High-pass", "Low-pass", "Notch", NULL };
    static_assert(G_N_ELEMENTS(types) == SHAPES + 1);
    GtkWidget *type = gtk_drop_down_new_from_strings(types);
    gtk_drop_down_set_selected(GTK_DROP_DOWN(type), band_shape(f[0]));
    gtk_widget_set_hexpand(type, TRUE);
    GtkWidget *remove = gtk_button_new_from_icon_name("list-remove-symbolic");
    gtk_widget_add_css_class(remove, "flat");
    g_signal_connect(remove, "clicked", G_CALLBACK(remove_band), e);
    GtkWidget *cells[] = { type, number(f[1], 1e-9, 22049.999, 1, 8),
                           number(f[2], -BAND_MAX_DB, BAND_MAX_DB, 0.1, 6),
                           number(f[3], BAND_MIN_Q, BAND_MAX_Q, 0.01, 6), remove };
    const char *labels[] = { "Filter", "Frequency (Hz)", "Gain (dB)", "Q", "Remove Band" };
    int row = e->count + 1;
    for (int col = 0; col < 5; col++) {
        if (row == 1 && col < 4)
            gtk_grid_attach(e->grid, gtk_label_new(labels[col]), col, 0, 1, 1);
        if (col > 0 && col < 4) {
            redraw_on_change(cells[col], e->custom.plot);
            g_signal_connect_swapped(cells[col], "notify::text", G_CALLBACK(draft_changed), e);
        }
        gtk_widget_set_tooltip_text(cells[col], labels[col]);
        gtk_grid_attach(e->grid, cells[col], col, row, 1, 1);
    }
    e->count = row; /* Attaching a spin button can synchronously notify draft_changed(). */
    type_changed(GTK_DROP_DOWN(type), NULL, e);
    g_signal_connect(type, "notify::selected", G_CALLBACK(type_changed), e);
}

static void add_band(struct editor *e)
{
    append_band(e, NULL);
    gtk_widget_grab_focus(gtk_grid_get_child_at(e->grid, 0, e->count));
}

static void append_number(GString *spec, GtkWidget *widget)
{
    GtkSpinButton *spin = GTK_SPIN_BUTTON(widget);
    const char *original = g_object_get_data(G_OBJECT(spin), "original");
    double value = gtk_spin_button_get_value(spin);
    char text[G_ASCII_DTOSTR_BUF_SIZE];
    g_string_append(spec, (float)value == (float)g_ascii_strtod(original, NULL) ? original :
                    g_ascii_formatd(text, sizeof text, "%.9g", value));
}

static void submit(struct editor *e)
{
    if (!e->manual || !e->apply)
        return;
    gtk_spin_button_update(GTK_SPIN_BUTTON(e->custom.preamp));
    g_autoptr(GString) spec = g_string_new(NULL);
    append_number(spec, e->custom.preamp);
    g_string_append_c(spec, '@');

    for (int row = 1; row <= e->count; row++) {
        GtkDropDown *type = GTK_DROP_DOWN(gtk_grid_get_child_at(e->grid, 0, row));
        if (row > 1)
            g_string_append_c(spec, ',');
        g_string_append(spec, band_kinds[gtk_drop_down_get_selected(type)]);
        for (int col = 1; col <= 3; col++) {
            g_string_append_c(spec, ':');
            GtkWidget *cell = gtk_grid_get_child_at(e->grid, col, row);
            if (gtk_widget_get_visible(cell))
                gtk_spin_button_update(GTK_SPIN_BUTTON(cell));
            append_number(spec, cell);
        }
    }
    g_autoptr(AdwDialog) dialog = g_object_ref(e->dialog);
    e->apply(dialog, EDIT_EQ, spec->str, e->data);
    adw_dialog_force_close(dialog);
}

static void apply_graphic(struct editor *e, gboolean released)
{
    if (e->selecting)
        return;
    g_autoptr(GString) spec = g_string_new(NULL);
    append_number(spec, e->fixed.preamp);
    g_string_append_c(spec, '@');
    if (released)
        graphic_append(e->graphic, spec);
    else /* A preamp edit must not commit an unfinished slider drag. */
        g_string_append(spec, strchr(e->shown, '@') + 1);
    if (g_set_str(&e->shown, spec->str) && e->apply && gtk_widget_get_mapped(GTK_WIDGET(e->dialog))) {
        /* A preset must not supersede the last queued Custom values. */
        gtk_widget_set_sensitive(GTK_WIDGET(e->preset), FALSE);
        show_curve(e, "custom", FALSE);
        e->apply(e->dialog, EDIT_GRAPHIC, spec->str, e->data);
    }
}

static void released(gpointer data)
{
    apply_graphic(data, TRUE);
}

static void preamp_changed(struct editor *e)
{
    apply_graphic(e, FALSE);
}

static void reset_equalizer(struct editor *e)
{
    if (e->manual) {
        for (int row = 1; row <= e->count; row++) {
            GtkDropDown *type = GTK_DROP_DOWN(gtk_grid_get_child_at(e->grid, 0, row));
            if (!has_gain(gtk_drop_down_get_selected(type)))
                gtk_drop_down_set_selected(type, PEAK);
            gtk_spin_button_set_value(GTK_SPIN_BUTTON(gtk_grid_get_child_at(e->grid, 2, row)), 0);
        }
        gtk_spin_button_set_value(GTK_SPIN_BUTTON(e->custom.preamp), 0);
    } else if (gtk_drop_down_get_selected(e->preset) != CUSTOM) {
        /* Resetting a built-in must not overwrite the saved Custom curve. */
        gtk_drop_down_set_selected(e->preset, FLAT);
    } else {
        graphic_reset(e->graphic);
        g_signal_handlers_block_by_func(e->fixed.preamp, preamp_changed, e);
        gtk_spin_button_set_value(GTK_SPIN_BUTTON(e->fixed.preamp), 0);
        g_signal_handlers_unblock_by_func(e->fixed.preamp, preamp_changed, e);
        released(e);
    }
}

static void switch_view(GtkStack *pages, GParamSpec *pspec G_GNUC_UNUSED, struct editor *e)
{
    e->manual = g_str_equal(gtk_stack_get_visible_child_name(pages), "parametric");
    gtk_widget_set_visible(e->fixed.preamp, !e->manual);
    gtk_widget_set_visible(e->custom.preamp, e->manual);
    gtk_label_set_mnemonic_widget(GTK_LABEL(e->label), e->manual ? e->custom.preamp : e->fixed.preamp);
    gtk_widget_set_visible(e->add, e->manual);
    gtk_widget_set_sensitive(e->reset, e->manual || !e->selecting);
    edit_labels(e);
    gtk_widget_set_visible(e->accept, e->manual);
    adw_dialog_set_default_widget(e->dialog, e->manual ? e->accept : NULL);
    preview_changed(e);
}

static void setup_layer(struct editor *e, struct layer *layer, const char *db)
{
    layer->preamp = number(*db ? db : "0", -24, 0, 0.1, 5);
    gtk_widget_set_tooltip_text(layer->preamp, "Lower the level to make room for EQ boosts.\n"
                                               "Unlike Input Gain, this preamp turns off with this EQ layer.");
    layer->plot = plot_new(e, layer->preamp);
}

static void free_editor(gpointer data)
{
    struct editor *e = data;

    g_free(e->shown);
    g_free(e->initial);
    g_free(e);
}

AdwDialog *edit_equalizer(GtkWidget *parent, const struct snapshot *s, gboolean headroom_hint,
                          ApplyEdit apply, gpointer data)
{
    struct editor *e = g_new0(struct editor, 1);
    e->apply = apply;
    e->data = data;
    AdwToolbarView *view = ADW_TOOLBAR_VIEW(adw_toolbar_view_new());
    e->dialog = g_object_new(ADW_TYPE_DIALOG, "title", "Equaliser", "child", view,
                             "content-width", 680, "content-height", 510, NULL);
    g_object_set_data_full(G_OBJECT(e->dialog), "equalizer", e, free_editor);
    AdwHeaderBar *bar = g_object_new(ADW_TYPE_HEADER_BAR, "show-start-title-buttons", FALSE,
                                     "show-end-title-buttons", FALSE, NULL);
    e->title = ADW_WINDOW_TITLE(adw_window_title_new("Equaliser", "Preview assumes 48 kHz"));
    gtk_widget_set_tooltip_text(GTK_WIDGET(e->title), "The preview excludes Input Gain and other effects.");
    adw_header_bar_set_title_widget(bar, GTK_WIDGET(e->title));
    adw_toolbar_view_add_top_bar(view, GTK_WIDGET(bar));
    e->cancel = gtk_button_new_with_mnemonic("_Cancel");
    e->accept = gtk_button_new_with_mnemonic("_Apply");
    gtk_widget_add_css_class(e->accept, "suggested-action");
    adw_header_bar_pack_start(bar, e->cancel);
    adw_header_bar_pack_end(bar, e->accept);

    g_signal_connect_swapped(e->dialog, "close-attempt", G_CALLBACK(review_draft), e);
    g_signal_connect_swapped(e->cancel, "clicked", G_CALLBACK(dismiss), e);
    g_signal_connect_swapped(e->accept, "clicked", G_CALLBACK(submit), e);

    GtkStack *pages = e->pages = GTK_STACK(gtk_stack_new());
    setup_layer(e, &e->fixed, field(s, "graphic_preamp_db"));
    e->graphic = graphic_new(s ? s->graphic_bands : NULL, released, e);
    GtkOverlay *overlay = GTK_OVERLAY(gtk_overlay_new());
    gtk_overlay_set_child(overlay, e->fixed.plot);
    gtk_overlay_add_overlay(overlay, GTK_WIDGET(e->graphic));
    gtk_overlay_set_measure_overlay(overlay, GTK_WIDGET(e->graphic), TRUE);
    for (int i = 0; i < GRAPHIC_BANDS; i++)
        redraw_on_change(gtk_grid_get_child_at(e->graphic, i, 0), e->fixed.plot);
    GtkBox *fixed = GTK_BOX(gtk_box_new(GTK_ORIENTATION_VERTICAL, 6));
    gtk_box_append(fixed, curve_row(e));
    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_widget_set_vexpand(scroll, TRUE);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), GTK_WIDGET(overlay));
    gtk_box_append(fixed, scroll);
    gtk_stack_add_titled(pages, GTK_WIDGET(fixed), "graphic", "10-Band");
    released(e);
    g_signal_connect_swapped(e->fixed.preamp, "value-changed", G_CALLBACK(preamp_changed), e);

    setup_layer(e, &e->custom, field(s, "preamp_db"));
    g_signal_connect_swapped(e->custom.preamp, "notify::text", G_CALLBACK(draft_changed), e);
    e->add = gtk_button_new_from_icon_name("list-add-symbolic");
    gtk_widget_set_tooltip_text(e->add, "Add Band");
    e->grid = g_object_new(GTK_TYPE_GRID, "row-spacing", 6, "column-spacing", 6,
                           "margin-start", 12, "margin-end", 12, "margin-bottom", 12, NULL);
    if (s && s->bands)
        for (guint i = 0; i < s->bands->len; i++)
            append_band(e, g_ptr_array_index(s->bands, i));
    if (!e->count)
        append_band(e, NULL);
    GtkBox *table = GTK_BOX(gtk_box_new(GTK_ORIENTATION_VERTICAL, 6));
    gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(e->custom.plot), 132);
    gtk_box_append(table, e->custom.plot);
    GtkWidget *custom = gtk_scrolled_window_new();
    gtk_widget_set_vexpand(custom, TRUE);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(custom), GTK_WIDGET(e->grid));
    gtk_box_append(table, custom);
    gtk_stack_add_titled(pages, GTK_WIDGET(table), "parametric", "Parametric");

    AdwWrapBox *tabs = g_object_new(ADW_TYPE_WRAP_BOX, "align", 0.5, "child-spacing", 18,
                                    "line-spacing", 6, "margin-bottom", 6, NULL);
    adw_wrap_box_append(tabs, g_object_new(GTK_TYPE_STACK_SWITCHER, "stack", pages, NULL));
    e->combined = GTK_CHECK_BUTTON(gtk_check_button_new_with_label("Combined preview"));
    gtk_widget_set_tooltip_text(GTK_WIDGET(e->combined), "Include the other enabled equaliser’s applied bands and preamp.");
    g_signal_connect_swapped(e->combined, "toggled", G_CALLBACK(preview_changed), e);
    adw_wrap_box_append(tabs, GTK_WIDGET(e->combined));
    adw_toolbar_view_add_top_bar(view, GTK_WIDGET(tabs));
    e->legend = g_object_new(GTK_TYPE_LABEL, "wrap", TRUE, "justify", GTK_JUSTIFY_CENTER, "margin-bottom", 6, NULL);
    gtk_widget_add_css_class(e->legend, "caption");
    gtk_widget_set_tooltip_text(e->legend, "Only the solid line is shown at 0 dB preamp.\n"
                                           "Combined preview includes the other enabled equaliser’s preamp.");
    adw_toolbar_view_add_top_bar(view, e->legend);
    adw_toolbar_view_set_content(view, GTK_WIDGET(pages));

    GtkBox *controls = g_object_new(GTK_TYPE_BOX, "spacing", 6, "margin-start", 12,
                                    "margin-end", 12, "margin-top", 6, "margin-bottom", 12, NULL);
    e->label = gtk_label_new_with_mnemonic("_Preamp (dB)");
    e->reset = gtk_button_new_with_label("Reset");
    gtk_widget_set_tooltip_text(e->reset, "Reset This Tab to Flat");
    gtk_widget_set_hexpand(e->reset, TRUE);
    gtk_widget_set_halign(e->reset, GTK_ALIGN_END);
    g_signal_connect_swapped(e->reset, "clicked", G_CALLBACK(reset_equalizer), e);
    g_signal_connect_swapped(e->add, "clicked", G_CALLBACK(add_band), e);
    gtk_box_append(controls, e->label);
    gtk_box_append(controls, e->fixed.preamp);
    gtk_box_append(controls, e->custom.preamp);
    gtk_box_append(controls, e->reset);
    gtk_box_append(controls, e->add);
    adw_toolbar_view_add_bottom_bar(view, GTK_WIDGET(controls));
    if (headroom_hint) {
        GtkWidget *hint = gtk_label_new("Boosts can clip. Lower Input Gain in Levels to leave headroom.");
        gtk_label_set_wrap(GTK_LABEL(hint), TRUE);
        gtk_widget_add_css_class(hint, "caption");
        gtk_widget_set_margin_bottom(hint, 12);
        adw_toolbar_view_add_bottom_bar(view, hint);
    }

    if (*field(s, "bands") && (!*field(s, "graphic_bands") || (enabled(s, "eq") && !enabled(s, "graphic"))))
        gtk_stack_set_visible_child(pages, GTK_WIDGET(table));
    e->initial = draft_text(e);
    switch_view(pages, NULL, e);
    equalizer_update(e->dialog, s, FALSE);
    g_signal_connect(pages, "notify::visible-child", G_CALLBACK(switch_view), e);
    adw_dialog_present(e->dialog, parent);
    return e->dialog;
}
