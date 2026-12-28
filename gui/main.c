#include "client.h"
#include "equalizer.h"
#include "gain.h"
#include "preferences.h"
#include <math.h>

struct view {
    GtkBuilder *ui;
    GtkWindow *window;
    GtkScale *mix, *width, *balance;
    GtkWidget *edit_focus; /* Weak: rebuilding a menu can destroy its focused item. */
    struct snapshot *state;
    char *pending, *edit_sent, *edit_next[EDIT_COUNT];
    enum edit_stage edit_stage; /* The in-flight command, independent of the visible tab or dialog. */
    AdwDialog *editor;
    GDataInputStream *watch;
    guint refresh_id;
    gboolean dirty, picking;
};

static GtkWidget *widget(struct view *v, const char *id)
{
    return GTK_WIDGET(gtk_builder_get_object(v->ui, id));
}

static void toast(struct view *v, const char *text)
{
    AdwToast *message = adw_toast_new(text);
    adw_toast_set_use_markup(message, FALSE);
    adw_toast_overlay_add_toast(ADW_TOAST_OVERLAY(widget(v, "overlay")), message);
}

static void enable_action(struct view *v, const char *name, gboolean enabled)
{
    GActionMap *app = G_ACTION_MAP(gtk_window_get_application(v->window));
    g_simple_action_set_enabled(G_SIMPLE_ACTION(g_action_map_lookup_action(app, name)), enabled);
}


static gboolean active_route(const struct snapshot *s)
{
    return s && !g_str_equal(field(s, "route"), "inactive");
}

static gboolean following(const struct snapshot *s)
{
    return g_str_equal(field(s, "mode"), "follow");
}

static const char *edit_route(const struct snapshot *s)
{
    return field(s, following(s) ? "binding" : "route");
}

static void preset_menu(GtkWidget *button, GPtrArray *labels)
{
    g_autoptr(GMenu) menu = g_menu_new();
    for (guint i = 0; labels && i < labels->len; i++) {
        const char *name = g_ptr_array_index(labels, i);
        /* Popover menus interpret underscores as mnemonic markers. */
        g_auto(GStrv) parts = g_strsplit(name, "_", -1);
        g_autofree char *label = g_strjoinv("__", parts);
        g_autoptr(GMenuItem) item = g_menu_item_new(label, NULL);
        g_menu_item_set_action_and_target(item, "app.load", "s", name);
        g_menu_append_item(menu, item);
    }
    gtk_menu_button_set_menu_model(GTK_MENU_BUTTON(button), G_MENU_MODEL(menu));
}


static const char *follow_status(const char *state)
{
    if (g_str_equal(state, "waiting"))
        return "Waiting for a system output";
    if (g_str_equal(state, "unsupported"))
        return "Unsupported output. Choose a stereo output in system settings.";
    if (g_str_equal(state, "conflict"))
        return "Another filter or exclusive stream is active. Close it to continue.";
    if (g_str_equal(state, "switching"))
        return "Switching outputs…";
    if (g_str_equal(state, "verifying") || g_str_equal(state, "linking"))
        return "Preparing playback…";
    return "Could not prepare this output. Stop playback and turn off System Output.";
}

static void show_route(struct view *v, gboolean active, gboolean recovery, const char *error)
{
    struct snapshot *s = v->state;
    GtkWidget *row = widget(v, "route");
    const char *mode = field(s, "mode");
    const char *title = !s ? "Output Status Unavailable" : !active || following(s) ? "System Output" :
        g_str_equal(mode, "explicit") ? "Selected Streams Only" : g_str_equal(mode, "device") ? "Entire Output" : "Playback";
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
    adw_switch_row_set_active(ADW_SWITCH_ROW(row), active);
    gtk_widget_set_sensitive(row, s != NULL);
    /* An externally started fixed route can differ from the desktop default. */
    const char *name = s ? g_hash_table_lookup(s->outputs, field(s, active ? "target" : "default_output")) : NULL;
    if (!active) {
        adw_action_row_set_subtitle(ADW_ACTION_ROW(row), !s ? error : name ? name : "No system output available");
        return;
    }
    gboolean running = g_str_equal(field(s, "check"), "cached");
    const char *state = field(s, "follow");
    const char *status = running ? "Running" : "Idle";
    if (enabled(s, "restart_required")) status = "Engine restart required";
    else if (enabled(s, "route_error")) status = "Playback error. Stop playback and check the output.";
    else if (following(s) && !g_str_equal(state, "ready") && !g_str_equal(state, "pending"))
        status = follow_status(state);
    else if (recovery) status = *field(s, "bypass") ? "Effect change interrupted" : "Settings unavailable";
    g_autoptr(GString) subtitle = g_string_new(name);
    if (name) g_string_append(subtitle, " · ");
    g_string_append(subtitle, status);
    if (enabled(s, "bypass") && !recovery)
        g_string_append(subtitle, " · Bypassed");
    const char *other = g_hash_table_lookup(s->outputs, field(s, "other_output"));
    if (other)
        g_string_append_printf(subtitle, "\nAnother output is running: %s", other);
    else if (!running && !recovery && g_str_equal(mode, "explicit"))
        g_string_append(subtitle, "\nSend streams to “tonewood”.");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(row), subtitle->str);
}

static gboolean show_headroom_hint(const struct snapshot *s)
{
    return !enabled(s, "bypass") &&
           (!enabled(s, "trim") || g_ascii_strtod(field(s, "trim_scale"), NULL) >= 1);
}

static gboolean can_load(const struct snapshot *s)
{
    return enabled(s, "bypass") || g_str_equal(field(s, "check"), "pending");
}

static void show_presets(struct view *v, gboolean editable)
{
    struct snapshot *s = v->state;
    const char *name = field(s, "current_preset");
    GtkWidget *load = widget(v, "load");
    gboolean any = s && s->presets->len;
    g_autofree char *label = *name ? g_strconcat(name, enabled(s, "preset_modified") ? " (Modified)" : "", NULL) :
        g_strdup(any ? "Select a Preset" : "No Saved Presets");
    gtk_label_set_text(GTK_LABEL(widget(v, "preset-name")), label);
    /* Only a confirmed snapshot moves the menu's selection marker. */
    GActionMap *app = G_ACTION_MAP(gtk_window_get_application(v->window));
    g_simple_action_set_state(G_SIMPLE_ACTION(g_action_map_lookup_action(app, "load")), g_variant_new_string(name));
    preset_menu(load, s ? s->presets : NULL);
    gtk_widget_set_sensitive(widget(v, "presets"), editable);
    gtk_widget_set_sensitive(load, any && can_load(s));
    gtk_widget_set_visible(widget(v, "load-hint"), editable && any && !can_load(s));
}

static gboolean show_stereo(struct view *v, gboolean editable)
{
    struct snapshot *s = v->state;
    const struct stereo *t = s && s->has_stereo ? &s->stereo : NULL;
    GtkWidget *row = widget(v, "stereo-tools");
    gtk_widget_set_sensitive(row, editable && t);
    gtk_switch_set_active(GTK_SWITCH(widget(v, "stereo")), t && enabled(s, "stereo"));
    slider_display(v->width, t ? t->width : 100);
    slider_display(v->balance, t ? t->balance : 0);
    gtk_widget_set_sensitive(widget(v, "reset-stereo"), t && !g_str_equal(field(s, "stereo_settings"), STEREO_NEUTRAL));
    char *details[5] = {0};
    unsigned n = 0;
    if (t) {
        if (!t->width) details[n++] = "Mono";
        if (t->swap) details[n++] = "Swapped";
        if (t->left_us || t->right_us) details[n++] = "Delay";
        if (t->invert_left || t->invert_right) details[n++] = "Inverted polarity";
    }
    g_autofree char *text = g_strjoinv(" · ", details);
    adw_action_row_set_subtitle(ADW_ACTION_ROW(row), editable && !t ? "Unavailable" : text);
    return t && enabled(s, "stereo");
}

struct tone_slider {
    const char *stage, *set, *db, *row, *scale;
    int lower, upper, initial;
    gboolean threshold;
};

static const struct tone_slider compression_slider = {
    "compression", "compression_set", "compression_db", "compression-row", "strength", -36, -12, -24, TRUE
};
static const struct tone_slider warmth_slider = {
    "warmth", "warmth_set", "warmth_db", "warmth-row", "drive", -3, 18, 6, FALSE
};
static const struct tone_slider bass_slider = {
    "bass", "bass_set", "bass_db", "bass-row", "boost", 1, 15, 5, FALSE
};

static gboolean show_tone_slider(struct view *v, const struct tone_slider *t, gboolean editable)
{
    const struct snapshot *s = v->state;
    const char *value = field(s, t->db);
    gint64 db;
    gboolean on = enabled(s, t->stage);
    gboolean known = (on || g_str_equal(field(s, t->stage), "0")) &&
                     *value != '+' && !g_str_has_prefix(value, "-0") && (*value != '0' || !value[1]) &&
                     g_ascii_string_to_signed(value, 10, t->lower, t->upper, &db, NULL) &&
                     (enabled(s, t->set) || (!on && db == t->initial && g_str_equal(field(s, t->set), "0")));
    gtk_widget_set_sensitive(widget(v, t->row), editable && known && !enabled(s, "route_error"));
    gtk_switch_set_active(GTK_SWITCH(widget(v, t->stage)), known && on);
    slider_display(GTK_SCALE(widget(v, t->scale)), known ? db : t->initial);
    return known && on;
}

static gboolean show_limiter(struct view *v, gboolean editable)
{
    const struct snapshot *s = v->state;
    const char *value = field(s, "limiter_db");
    char *end;
    double db = g_ascii_strtod(value, &end);
    gboolean on = enabled(s, "limiter");
    gboolean known = (on || g_str_equal(field(s, "limiter"), "0")) &&
                     (enabled(s, "limiter_set") || (!on && db == -1 && g_str_equal(field(s, "limiter_set"), "0"))) &&
                     *value && !*end && db >= -12 && db <= 0 && db == round(db * 10) / 10;
    gtk_widget_set_sensitive(widget(v, "limiter-row"), editable && known && !enabled(s, "route_error"));
    gtk_switch_set_active(GTK_SWITCH(widget(v, "limiter")), known && on);
    slider_display(GTK_SCALE(widget(v, "ceiling")), known ? db : -1);
    return known && on;
}

static const char *const crossfeed_ids[] = { "default", "cmoy", "jmeier" };

static gboolean show_crossfeed(struct view *v)
{
    const char *profile = field(v->state, "crossfeed_profile");
    guint i = 0;
    while (i < G_N_ELEMENTS(crossfeed_ids) && !g_str_equal(profile, crossfeed_ids[i])) i++;
    gboolean on = enabled(v->state, "crossfeed");
    gboolean known = i < G_N_ELEMENTS(crossfeed_ids) && (on || g_str_equal(field(v->state, "crossfeed"), "0"));
    gtk_widget_set_sensitive(widget(v, "crossfeed-row"), known);
    gtk_drop_down_set_selected(GTK_DROP_DOWN(widget(v, "crossfeed-profile")), known ? i : 0);
    gtk_switch_set_active(GTK_SWITCH(widget(v, "crossfeed")), known && on);
    return known && on;
}

static gboolean show_convolver(struct view *v, gboolean expanded)
{
    struct snapshot *s = v->state;
    GtkWidget *row = widget(v, "convolution"), *arrow = widget(v, "mix-arrow");
    gboolean impulse = *field(s, "impulse") != 0;
    const char *value = field(s, "ir_mix");
    guint64 mix;
    gboolean has_mix = impulse && (*value != '0' || !value[1]) &&
                       g_ascii_string_to_unsigned(value, 10, 0, 100, &mix, NULL);
    expanded = has_mix && expanded;
    gtk_widget_set_visible(widget(v, "mix-row"), expanded);
    gtk_widget_set_opacity(arrow, has_mix ? 1 : 0); /* Preserve switch alignment. */
    gtk_image_set_from_icon_name(GTK_IMAGE(arrow), expanded ? "go-up-symbolic" : "go-down-symbolic");
    if (has_mix) {
        slider_display(v->mix, mix);
        gtk_accessible_update_state(GTK_ACCESSIBLE(row), GTK_ACCESSIBLE_STATE_EXPANDED, expanded, -1);
    } else {
        gtk_accessible_reset_state(GTK_ACCESSIBLE(row), GTK_ACCESSIBLE_STATE_EXPANDED);
    }
    const char *name = field(s, "impulse_name");
    g_autoptr(GString) text = g_string_new(!impulse ? "Open a WAV or .irs file" : *name ? name : "Saved impulse");
    const char *channels = field(s, "impulse_channels");
    double rate = g_ascii_strtod(field(s, "impulse_rate"), NULL);
    double frames = g_ascii_strtod(field(s, "impulse_frames"), NULL);
    if (impulse && *channels && rate > 0 && frames > 0)
        g_string_append_printf(text, "\n%s · %g kHz · %s · %.0f ms",
            g_str_equal(channels, "4") ? "True stereo" : g_str_equal(channels, "2") ? "Stereo" : "Mono",
            rate / 1000, field(s, "impulse_encoding"), frames * 1000 / rate);
    if (has_mix && !expanded && mix != 100)
        g_string_append_printf(text, " · %s%% mix", value);
    adw_action_row_set_subtitle(ADW_ACTION_ROW(row), text->str);
    gtk_widget_set_tooltip_text(row, *name ? name : NULL);
    return enabled(s, "ir") && (!has_mix || mix);
}

static void convolver(struct view *v)
{
    if (!*field(v->state, "impulse"))
        gtk_widget_activate_action(widget(v, "convolution"), "app.ir", NULL);
    else
        show_convolver(v, !gtk_widget_get_visible(widget(v, "mix-row")));
}

static void badge(struct view *v, const char *id, guint count)
{
    AdwViewStackPage *page = ADW_VIEW_STACK_PAGE(gtk_builder_get_object(v->ui, id));
    adw_view_stack_page_set_badge_number(page, count);
}

static void show_effects(struct view *v, gboolean editable)
{
    struct snapshot *s = v->state;
    double scale = g_ascii_strtod(field(s, "trim_scale"), NULL);
    guint count = s && s->bands ? s->bands->len : 0;
    gboolean graphic = *field(s, "graphic_bands") != 0;
    const char *stages[] = { "trim", "graphic", "eq", "ir" };
    gboolean configured[] = { scale > 0, graphic, count != 0, *field(s, "impulse") != 0 };
    for (unsigned i = 0; i < G_N_ELEMENTS(stages); i++) {
        GtkWidget *toggle = widget(v, stages[i]);
        gtk_switch_set_active(GTK_SWITCH(toggle), enabled(s, stages[i]));
        gtk_widget_set_sensitive(toggle, configured[i]);
    }
    gboolean compression = show_tone_slider(v, &compression_slider, editable);
    gain_display(GTK_SCALE(widget(v, "level")), scale);
    gboolean warmth = show_tone_slider(v, &warmth_slider, editable);
    gboolean bass = show_tone_slider(v, &bass_slider, editable);
    g_autoptr(GString) eq = g_string_new(NULL);
    if (graphic)
        g_string_append_printf(eq, "10-Band · %g dB preamp", g_ascii_strtod(field(s, "graphic_preamp_db"), NULL));
    if (count)
        g_string_append_printf(eq, "%sParametric · %u %s · %g dB preamp", graphic ? "\n" : "",
                               count, count == 1 ? "band" : "bands", g_ascii_strtod(field(s, "preamp_db"), NULL));
    adw_action_row_set_subtitle(ADW_ACTION_ROW(widget(v, "equalizer")), eq->len ? eq->str : "Edit bands and preamps");
    gboolean wet = show_convolver(v, gtk_widget_get_visible(widget(v, "mix-row")));
    gboolean crossfeed = show_crossfeed(v);
    gboolean stereo = show_stereo(v, editable);
    gboolean limiting = show_limiter(v, editable);
    gtk_widget_set_sensitive(widget(v, "effects"), editable);
    gboolean processing = warmth || bass || enabled(s, "graphic") || enabled(s, "eq") || wet || crossfeed ||
                          (stereo && s->stereo.width > 100);
    gboolean bypassed = editable && enabled(s, "bypass");
    gboolean badges = editable && !bypassed && !enabled(s, "route_error");
    badge(v, "tone-page", badges ? warmth + bass + enabled(s, "graphic") + enabled(s, "eq") + enabled(s, "ir") : 0);
    badge(v, "spatial-page", badges ? crossfeed + stereo : 0);
    badge(v, "levels-page", badges ? compression + enabled(s, "trim") + limiting : 0);
    adw_preferences_group_set_description(ADW_PREFERENCES_GROUP(widget(v, "effects")),
        editable && processing && show_headroom_hint(s) ? "Lower Input Gain in Levels to leave room for boosts." : NULL);
    GtkWidget *bypass = widget(v, "bypass");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(bypass), bypassed);
    gtk_widget_set_tooltip_text(bypass, bypassed ? "Resume selected effects." :
        "Bypass all effects, including gain and limiting. Volume may rise.");
    gboolean quieter = compression || (enabled(s, "trim") && scale < 1) || processing || stereo || limiting;
    gtk_widget_set_tooltip_text(widget(v, "route"), editable && !bypassed && quieter ?
        "Switching off may raise the volume." : NULL);
}

static void busy(struct view *v, gboolean loading)
{
    struct snapshot *s = v->state;
    gboolean selected = !loading && *field(s, "bypass") && !g_str_equal(field(s, "check"), "unavailable");
    gboolean editable = selected && !enabled(s, "recovery");
    GtkWidget *page = widget(v, "page"), *bypass = widget(v, "bypass");
    GtkWidget *focus = gtk_window_get_focus(v->window);
    /* Disabling controls drops keyboard focus for the edit and its snapshot. */
    if (loading && focus && (focus == bypass || gtk_widget_is_ancestor(focus, page)))
        g_set_weak_pointer(&v->edit_focus, focus);
    gtk_widget_set_visible(widget(v, "spinner"), loading);
    gtk_widget_set_sensitive(page, !loading);
    gtk_widget_set_sensitive(bypass, editable);
    gtk_widget_set_sensitive(widget(v, "recovery"), !loading);
    gboolean named = editable && *field(s, "current_preset");
    enable_action(v, "refresh", !loading);
    enable_action(v, "autoeq", editable);
    enable_action(v, "ir", editable);
    enable_action(v, "verify", editable && !enabled(s, "route_error") && g_str_equal(field(s, "check"), "cached"));
    enable_action(v, "restore", selected);
    enable_action(v, "bypass", editable);
    enable_action(v, "load", editable && can_load(s) && s->presets->len);
    enable_action(v, "save", editable);
    enable_action(v, "save-as", editable);
    enable_action(v, "rename", named);
    enable_action(v, "delete", named);
    if (!loading && v->edit_focus) {
        GtkWidget *control = v->edit_focus;
        g_clear_weak_pointer(&v->edit_focus);
        if (!gtk_window_get_focus(v->window) && gtk_widget_get_mapped(control) && gtk_widget_is_sensitive(control))
            gtk_widget_grab_focus(control);
    }
}

static void update(struct view *v, struct snapshot *s, const char *error)
{
    gboolean active = active_route(s);
    gboolean recovery = enabled(s, "recovery");
    gboolean missing = g_str_equal(field(s, "check"), "unavailable");
    if (!g_str_equal(field(s, "impulse"), field(v->state, "impulse")))
        gtk_widget_set_visible(widget(v, "mix-row"), FALSE);
    g_clear_pointer(&v->state, free_snapshot);
    v->state = s;
    AdwBanner *banner = ADW_BANNER(widget(v, "recovery"));
    gboolean restart = enabled(s, "restart_required");
    adw_banner_set_title(banner, restart && following(s) ? "Stop playback, then turn System Output off and on to restart the engine." :
        restart ? "Stop playback and restart the engine with tonewoodctl to keep this routing mode." :
        missing ? "Stop playback, then turn off the output switch." :
        "Stop playback before recovering the last confirmed effects.");
    adw_banner_set_button_label(banner, missing ? NULL : "Recover…");
    adw_banner_set_revealed(banner, restart || (recovery && !(missing && following(s))));
    show_route(v, active, recovery, error);
    show_presets(v, active && !recovery);
    show_effects(v, active && !recovery);
    if (v->editor && g_object_get_data(G_OBJECT(v->editor), "equalizer") && gtk_widget_get_mapped(GTK_WIDGET(v->editor)))
        equalizer_update(v->editor, s, v->edit_next[EDIT_GRAPHIC] != NULL);
    busy(v, FALSE);
}

static void request(struct view *v, const char *command, const char *value);
static void refresh(struct view *v);

static gboolean editing(struct view *v)
{
    return v->picking || adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(v->window)) ||
           gain_editing(v->mix) || gain_editing(v->width) || gain_editing(v->balance) ||
           gain_editing(GTK_SCALE(widget(v, compression_slider.scale))) || gain_editing(GTK_SCALE(widget(v, "level"))) ||
           gain_editing(GTK_SCALE(widget(v, warmth_slider.scale))) || gain_editing(GTK_SCALE(widget(v, bass_slider.scale))) ||
           gain_editing(GTK_SCALE(widget(v, "ceiling")));
}

static gboolean refresh_outputs(gpointer data)
{
    struct view *v = data;
    v->refresh_id = 0;
    /* Never replace the route or destination underneath an open editor. */
    if (v->dirty && !v->pending && gtk_window_get_application(v->window) && !editing(v))
        refresh(v);
    return G_SOURCE_REMOVE;
}

static void schedule_refresh(gpointer data)
{
    struct view *v = data;
    /* Coalesce hot-plug bursts. */
    if (v->dirty && !v->refresh_id)
        v->refresh_id = g_timeout_add(120, refresh_outputs, v);
}

static const char *const commands[EDIT_COUNT] = { [EDIT_GRAPHIC] = "graphic", [EDIT_EQ] = "eq", [EDIT_STEREO] = "stereo" };

static void send_edit(struct view *v, enum edit_stage stage, char *spec)
{
    v->edit_stage = stage;
    v->edit_sent = spec;
    request(v, commands[stage], spec);
}

static void apply_edit(AdwDialog *dialog, enum edit_stage stage, const char *spec, gpointer data)
{
    struct view *v = data;
    if (v->editor != dialog || !gtk_widget_get_mapped(GTK_WIDGET(dialog)))
        return;
    /* Coalesce only within a stage. Apply can follow a queued slider release
     * before even the first graphic command has been confirmed. */
    if (v->edit_sent) {
        gboolean unchanged = v->edit_stage == stage && g_str_equal(spec, v->edit_sent);
        g_set_str(&v->edit_next[stage], unchanged ? NULL : spec);
    } else if (!v->pending) {
        send_edit(v, stage, g_strdup(spec));
    }
}

static void clear_edits(struct view *v)
{
    g_clear_pointer(&v->edit_sent, g_free);
    for (unsigned i = 0; i < EDIT_COUNT; i++)
        g_clear_pointer(&v->edit_next[i], g_free);
}

static void stop_editing(struct view *v)
{
    clear_edits(v);
    AdwDialog *dialog = v->editor;
    g_clear_weak_pointer(&v->editor);
    if (dialog && gtk_widget_get_mapped(GTK_WIDGET(dialog)))
        adw_dialog_force_close(dialog);
}

static gboolean same_selection(struct view *v, const struct snapshot *s)
{
    return g_str_equal(field(s, "route"), field(v->state, "route")) &&
           g_str_equal(field(s, "binding"), field(v->state, "binding")) &&
           g_str_equal(field(s, "target"), field(v->state, "target")) &&
           g_str_equal(field(s, "current_preset"), field(v->state, "current_preset")) &&
           !enabled(s, "recovery") && !enabled(s, "route_error");
}

static gboolean edit_confirmed(struct view *v, const struct snapshot *s)
{
    if (!same_selection(v, s) || !enabled(s, commands[v->edit_stage]))
        return FALSE;
    if (v->edit_stage == EDIT_STEREO)
        return s->has_stereo && g_str_equal(field(s, "stereo_settings"), v->edit_sent);
    gboolean graphic = v->edit_stage == EDIT_GRAPHIC;
    const char *bands = strchr(v->edit_sent, '@');
    if (!bands)
        return graphic && g_str_equal(field(s, "graphic_preset"), v->edit_sent);
    const char *db = field(s, graphic ? "graphic_preamp_db" : "preamp_db");
    return (!graphic || g_str_equal(field(s, "graphic_preset"), "custom")) &&
           g_str_equal(field(s, graphic ? "graphic_bands" : "bands"), bands + 1) &&
           (float)g_ascii_strtod(db, NULL) == (float)g_ascii_strtod(v->edit_sent, NULL);
}

static void playback_preferences(GtkWindow *window)
{
    preferences_show(window, "general");
}

/* Translate only known diagnostics for display. The next snapshot determines state. */
static const char *pause_guidance(const char *command, const char *error)
{
    gboolean bypass = g_str_equal(command, "bypass");
    if (!bypass && !g_str_equal(command, "restore"))
        return NULL;
    if (strstr(error, "tonewoodctl: pause playback before bypassing or restoring multiple effects"))
        return bypass ? "Bypassing multiple effects can cause a sudden change in volume. Pause all audio and try again." :
                        "Restoring multiple effects can cause a sudden change in volume. Pause all audio and try again.";
    if (strstr(error, "tonewoodctl: current processing not confirmed; pause playback before recovery"))
        return "The current effects could not be confirmed. Pause all audio before recovering them.";
    if (strstr(error, "tonewoodctl: cannot read the bypass guard setting; pause playback first"))
        return "The bypass preference could not be read. Pause all audio and try again.";
    return NULL;
}

static void finished(struct view *v, const char *output, const char *error)
{
    if (!gtk_window_get_application(v->window))
        return;
    if (g_str_equal(v->pending, "snapshot")) {
        struct snapshot *s = error ? NULL : parse_snapshot(output);
        if (v->edit_sent && !edit_confirmed(v, s)) {
            stop_editing(v);
            toast(v, "Settings not confirmed. Check the route before editing again.");
        } else if (v->editor && (!s || !same_selection(v, s) ||
                   (g_object_get_data(G_OBJECT(v->editor), "stereo-editor") && !s->has_stereo))) {
            stop_editing(v);
        }
        update(v, s, error ? error : "Invalid controller snapshot. Refresh to retry.");
        g_clear_pointer(&v->pending, g_free);
        g_clear_pointer(&v->edit_sent, g_free);
        for (unsigned i = 0; i < EDIT_COUNT; i++) {
            if (v->edit_next[i]) {
                send_edit(v, i, g_steal_pointer(&v->edit_next[i]));
                break;
            }
        }
        schedule_refresh(v);
        return;
    }
    if (error) {
        if (v->edit_sent)
            stop_editing(v);
        const char *guidance = pause_guidance(v->pending, error);
        const char *title = guidance ? "Pause Playback First" :
                            g_str_equal(v->pending, "verify") ? "Controls Not Verified" : "Change Not Confirmed";
        AdwAlertDialog *alert = ADW_ALERT_DIALOG(adw_alert_dialog_new(title, guidance ? guidance : error));
        adw_alert_dialog_add_response(alert, "close", "_Close");
        if (guidance) {
            adw_alert_dialog_add_response(alert, "preferences", "_Preferences");
            g_signal_connect_object(alert, "response::preferences", G_CALLBACK(playback_preferences),
                                    v->window, G_CONNECT_SWAPPED);
        }
        adw_dialog_present(ADW_DIALOG(alert), GTK_WIDGET(v->window));
    } else if (g_str_equal(v->pending, "verify"))
        toast(v, "Controls matched during playback");
    else if (g_str_equal(v->pending, "current-save") || g_str_equal(v->pending, "current-replace"))
        toast(v, "Preset saved");
    g_clear_pointer(&v->pending, g_free);
    refresh(v);
}

static void completed(GObject *source, GAsyncResult *result, gpointer data)
{
    struct view *v = data;
    GSubprocess *process = G_SUBPROCESS(source);
    g_autoptr(GError) error = NULL;
    g_autofree char *out = NULL, *err = NULL;
    if (!g_subprocess_communicate_utf8_finish(process, result, &out, &err, &error)) {
        finished(v, NULL, error->message);
        return;
    }
    g_strstrip(err);
    if (!g_subprocess_get_successful(process)) {
        finished(v, NULL, *err ? err : "Controller failed. Refresh to check the route.");
        return;
    }
    if (*err && gtk_window_get_application(v->window)) {
        /* Headroom and IR notes already have contextual hints. Do not
         * suppress storage warnings accompanying the very same edit. */
        g_auto(GStrv) lines = g_strsplit(err, "\n", -1);
        for (char **p = lines; *p; p++) {
            if (g_str_has_prefix(*p, "tonewoodctl: note: "))
                g_debug("%s", *p);
            else
                toast(v, *p);
        }
    }
    finished(v, out, NULL);
}

static void request_full(struct view *v, const char *command, const char *value, const char *extra)
{
    if (v->pending)
        return;
    v->pending = g_strdup(command);
    busy(v, TRUE);
    const char *first = edit_route(v->state), *second = command;
    if (g_str_equal(command, "snapshot") || g_str_equal(command, "follow")) {
        v->dirty = FALSE;
        first = command;
        second = NULL;
    } else if (g_str_equal(command, "deactivate")) {
        first = field(v->state, "route");
    }
    g_autoptr(GError) error = NULL;
    g_autoptr(GSubprocess) process = start_controller(first, second, value, extra, &error);
    if (process)
        g_subprocess_communicate_utf8_async(process, NULL, NULL, completed, v);
    else
        finished(v, NULL, error->message);
}

static void request(struct view *v, const char *command, const char *value)
{
    request_full(v, command, value, NULL);
}

static void notified(GObject *source, GAsyncResult *result, gpointer data)
{
    struct view *v = data;
    g_autofree char *line = g_data_input_stream_read_line_finish(G_DATA_INPUT_STREAM(source), result, NULL, NULL);
    if (!gtk_window_get_application(v->window))
        return;
    gboolean starting = g_strcmp0(v->pending, "watch") == 0;
    if (g_strcmp0(line, starting ? "ready" : "changed") == 0) {
        g_data_input_stream_read_line_async(v->watch, G_PRIORITY_DEFAULT, NULL, notified, v);
    } else {
        /* After an established watch ends, the queued refresh resubscribes.
         * If that startup fails, take one snapshot and wait for manual Refresh. */
        g_clear_object(&v->watch);
        if (starting) toast(v, "Output monitoring stopped. Refresh to reconnect.");
    }
    if (starting) {
        g_clear_pointer(&v->pending, g_free);
        request(v, "snapshot", NULL);
    } else {
        v->dirty = TRUE;
        schedule_refresh(v);
    }
}

static void refresh(struct view *v)
{
    if (!v->watch && !v->pending) {
        g_autoptr(GSubprocess) process = start_controller("watch", NULL, NULL, NULL, NULL);
        if (process) {
            /* Subscribe before the first snapshot so enumeration has no blind window. */
            v->pending = g_strdup("watch");
            busy(v, TRUE);
            v->watch = g_data_input_stream_new(g_subprocess_get_stdout_pipe(process));
            g_data_input_stream_read_line_async(v->watch, G_PRIORITY_DEFAULT, NULL, notified, v);
            return;
        }
        toast(v, "Could not start output monitoring");
    }
    request(v, "snapshot", NULL);
}

static void toggled(GObject *toggle, GParamSpec *property, struct view *v)
{
    (void)property;
    /* Snapshot rendering also notifies controls, but never dispatches edits. */
    if (v->pending || !gtk_widget_is_sensitive(GTK_WIDGET(toggle)))
        return;
    if (toggle == G_OBJECT(widget(v, "route"))) {
        gboolean on = adw_switch_row_get_active(ADW_SWITCH_ROW(toggle));
        if (v->state && on != active_route(v->state))
            request(v, on ? "follow" : "deactivate", NULL);
    } else if (GTK_IS_DROP_DOWN(toggle)) {
        guint i = gtk_drop_down_get_selected(GTK_DROP_DOWN(toggle));
        if (i < G_N_ELEMENTS(crossfeed_ids)) request(v, "crossfeed", crossfeed_ids[i]);
    } else if (GTK_IS_TOGGLE_BUTTON(toggle))
        request(v, gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(toggle)) ? "bypass" : "restore", NULL);
    else
        request(v, gtk_buildable_get_buildable_id(GTK_BUILDABLE(toggle)),
                gtk_switch_get_active(GTK_SWITCH(toggle)) ? "on" : "off");
}

/* A command completion can still require a snapshot while a dialog is open. */
static void bind_dialog(struct view *v, GObject *dialog)
{
    g_object_set_data_full(dialog, "route", g_strdup(edit_route(v->state)), g_free);
    g_object_set_data_full(dialog, "preset", g_strdup(field(v->state, "current_preset")), g_free);
}

static gboolean dialog_current(struct view *v, GObject *dialog)
{
    if (g_str_equal(g_object_get_data(dialog, "route"), edit_route(v->state)) &&
        g_str_equal(g_object_get_data(dialog, "preset"), field(v->state, "current_preset")))
        return TRUE;
    toast(v, "Output or preset changed. Check the selection and try again.");
    return FALSE;
}

static void respond(AdwAlertDialog *dialog, const char *id, struct view *v)
{
    if (g_str_equal(id, "cancel") || !dialog_current(v, G_OBJECT(dialog)))
        return;
    GtkWidget *input = adw_alert_dialog_get_extra_child(dialog);
    const char *name = g_object_get_data(G_OBJECT(dialog), "preset");
    if (input)
        request_full(v, g_str_equal(id, "rename") ? "current-rename" : "current-save",
                     name, gtk_editable_get_text(GTK_EDITABLE(input)));
    else if (g_str_equal(id, "delete"))
        request(v, "current-delete", name);
    else
        request(v, id, NULL);
}

static void prompt(struct view *v, const char *title, const char *body, GtkWidget *input,
                   const char *id, const char *accept)
{
    AdwAlertDialog *dialog = ADW_ALERT_DIALOG(adw_alert_dialog_new(title, body));
    adw_alert_dialog_add_response(dialog, "cancel", "_Cancel");
    adw_alert_dialog_set_close_response(dialog, "cancel");
    if (g_str_equal(id, "restore") && enabled(v->state, "recovery"))
        adw_alert_dialog_add_response(dialog, "bypass", "_Bypass All");
    adw_alert_dialog_add_response(dialog, id, accept);
    adw_alert_dialog_set_response_appearance(dialog, id, g_str_equal(id, "delete") ?
        ADW_RESPONSE_DESTRUCTIVE : ADW_RESPONSE_SUGGESTED);
    if (input) {
        adw_alert_dialog_set_extra_child(dialog, input);
        adw_alert_dialog_set_default_response(dialog, id);
    }
    bind_dialog(v, G_OBJECT(dialog));
    g_signal_connect(dialog, "response", G_CALLBACK(respond), v);
    adw_dialog_present(ADW_DIALOG(dialog), GTK_WIDGET(v->window));
}


static void recover(struct view *v)
{
    gboolean interrupted = enabled(v->state, "recovery");
    prompt(v, interrupted ? "Recover Effects?" : "Reapply Effects?", interrupted ?
           "Stop playback first. Reapply the last confirmed effects or bypass everything, including gain and limiting. Volume may rise." :
           "Stop playback first. Reapplying the selected effects turns off bypass. Volume may rise.",
           NULL, "restore", "_Reapply");
}

static void apply_gain(gpointer data)
{
    struct view *v = data;
    double db = slider_value(GTK_SCALE(widget(v, "level")));
    char scale[G_ASCII_DTOSTR_BUF_SIZE];
    request(v, "trim", g_ascii_formatd(scale, sizeof scale, "%.9g", pow(10, db / 20)));
}

static void apply_integer_db(struct view *v, const struct tone_slider *t)
{
    GtkWidget *scale = widget(v, t->scale);
    if (!gtk_widget_is_sensitive(scale))
        return;
    char value[4];
    g_snprintf(value, sizeof value, "%d", (int)slider_value(GTK_SCALE(scale)));
    request(v, t->stage, value);
}

static void apply_compression(gpointer data)
{
    apply_integer_db(data, &compression_slider);
}

static void apply_warmth(gpointer data)
{
    apply_integer_db(data, &warmth_slider);
}

static void apply_bass(gpointer data)
{
    apply_integer_db(data, &bass_slider);
}

static void apply_limiter(gpointer data)
{
    struct view *v = data;
    GtkWidget *ceiling = widget(v, "ceiling");
    if (!gtk_widget_is_sensitive(ceiling))
        return;
    double db = slider_value(GTK_SCALE(ceiling));
    char value[G_ASCII_DTOSTR_BUF_SIZE];
    request(v, "limiter", g_ascii_formatd(value, sizeof value, "%.1f", db == 0 ? 0 : db));
}

static void equalizer(struct view *v)
{
    if (!gtk_widget_is_sensitive(widget(v, "equalizer")))
        return;
    AdwDialog *editor = edit_equalizer(GTK_WIDGET(v->window), v->state, show_headroom_hint(v->state), apply_edit, v);
    g_set_weak_pointer(&v->editor, editor);
}

/* Each dialog owns its controls. Never read a subsequent output’s widgets from
 * a late release or focus change while the old dialog is closing. */
struct stereo_editor {
    struct view *view;
    AdwDialog *dialog;
    AdwSpinRow *left, *right;
    AdwSwitchRow *swap, *invert_left, *invert_right;
};

static void apply_stereo(gpointer data)
{
    struct stereo_editor *e = data;
    struct view *v = e->view;
    if (v->editor != e->dialog || !gtk_widget_get_mapped(GTK_WIDGET(e->dialog)))
        return;
    struct stereo t = {
        .width = v->state->stereo.width, .balance = v->state->stereo.balance,
        .swap = adw_switch_row_get_active(e->swap),
        .left_us = lround(adw_spin_row_get_value(e->left) * 1000),
        .right_us = lround(adw_spin_row_get_value(e->right) * 1000),
        .invert_left = adw_switch_row_get_active(e->invert_left),
        .invert_right = adw_switch_row_get_active(e->invert_right)
    };
    char spec[STEREO_BYTES];
    if (format_stereo(spec, &t) && (v->edit_sent || !g_str_equal(field(v->state, "stereo_settings"), spec)))
        apply_edit(e->dialog, EDIT_STEREO, spec, v);
}

static void apply_position(gpointer data)
{
    struct view *v = data;
    if (!gtk_widget_is_sensitive(widget(v, "stereo-sliders")))
        return;
    struct stereo t = v->state->stereo;
    t.width = slider_value(v->width);
    t.balance = slider_value(v->balance);
    char spec[STEREO_BYTES];
    if (format_stereo(spec, &t))
        request(v, "stereo", spec);
}

static void reset_stereo(struct view *v)
{
    request(v, "stereo", STEREO_NEUTRAL);
}

static void reset_one(GtkButton *button, GtkAdjustment *a)
{
    gtk_adjustment_set_value(a, GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "neutral")));
}

static void update_reset(GtkAdjustment *a, GtkWidget *button)
{
    int neutral = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "neutral"));
    /* A series of 0.1 ms steps can leave a fraction of a microsecond at zero. */
    gtk_widget_set_sensitive(button, lround((gtk_adjustment_get_value(a) - neutral) * 1000) != 0);
}

static GtkWidget *reset_button(GtkAdjustment *a, int neutral, const char *tip)
{
    GtkWidget *button = gtk_button_new_from_icon_name("edit-undo-symbolic");
    gtk_widget_add_css_class(button, "flat");
    gtk_widget_set_valign(button, GTK_ALIGN_CENTER);
    gtk_widget_set_tooltip_text(button, tip);
    gtk_accessible_update_property(GTK_ACCESSIBLE(button), GTK_ACCESSIBLE_PROPERTY_LABEL, tip, -1);
    g_object_set_data(G_OBJECT(button), "neutral", GINT_TO_POINTER(neutral));
    g_signal_connect_object(button, "clicked", G_CALLBACK(reset_one), a, 0);
    g_signal_connect_object(a, "value-changed", G_CALLBACK(update_reset), button, 0);
    update_reset(a, button);
    return button;
}

static void add_reset(GtkWidget *toggle, GtkAdjustment *a, int initial, const char *tip)
{
    gtk_box_insert_child_after(GTK_BOX(gtk_widget_get_parent(toggle)), reset_button(a, initial, tip),
                               gtk_widget_get_prev_sibling(toggle));
}

static char *format_threshold(GtkScale *scale G_GNUC_UNUSED, double value, gpointer data G_GNUC_UNUSED)
{
    return g_strdup_printf("−%.0f dBFS", fabs(value));
}

static char *format_tone_db(GtkScale *scale G_GNUC_UNUSED, double value, gpointer data G_GNUC_UNUSED)
{
    return g_strdup_printf("%s%.0f dB", value > 0 ? "+" : value < 0 ? "−" : "", fabs(value));
}

static void setup_tone_slider(struct view *v, const struct tone_slider *t, const char *label,
                              const char *tip, void (*apply)(gpointer))
{
    GtkScale *scale = GTK_SCALE(widget(v, t->scale));
    GtkAdjustment *a = gtk_range_get_adjustment(GTK_RANGE(scale));
    if (t->threshold)
        gtk_widget_set_direction(GTK_WIDGET(scale), GTK_TEXT_DIR_LTR);
    gtk_scale_set_format_value_func(scale, t->threshold ? format_threshold : format_tone_db, NULL, NULL);
    gtk_adjustment_configure(a, t->initial, t->lower, t->upper, 1, 1, 0);
    integer_slider_setup(scale, label, apply, schedule_refresh, v);
    add_reset(widget(v, t->stage), a, t->initial, tip);
}

static void widening_hint(GtkRange *range, GtkWidget *hint)
{
    gtk_widget_set_visible(hint, gtk_range_get_value(range) > 100);
}

static void percent(GtkRange *range, GtkLabel *label)
{
    char text[16];
    g_snprintf(text, sizeof text, "%.0f%%", gtk_range_get_value(range));
    gtk_label_set_text(label, text);
}

static GtkGrid *slider_grid(void)
{
    return g_object_new(GTK_TYPE_GRID, "margin-start", 12, "margin-end", 12, "column-spacing", 6,
                        "margin-top", 6, "margin-bottom", 6, "row-spacing", 6, NULL);
}

static void add_percent_slider(GtkGrid *grid, int row, GtkScale *scale, const char *title, int neutral, const char *tip)
{
    GtkBox *labels = GTK_BOX(gtk_box_new(GTK_ORIENTATION_VERTICAL, 3));
    gtk_widget_set_valign(GTK_WIDGET(labels), GTK_ALIGN_CENTER);
    GtkLabel *number = g_object_new(GTK_TYPE_LABEL, "width-chars", 5, "xalign", 0., NULL);
    gtk_widget_add_css_class(GTK_WIDGET(number), "caption");
    gtk_widget_add_css_class(GTK_WIDGET(number), "dim-label");
    gtk_box_append(labels, g_object_new(GTK_TYPE_LABEL, "label", title, "xalign", 0., NULL));
    gtk_box_append(labels, GTK_WIDGET(number));
    gtk_widget_set_direction(GTK_WIDGET(scale), GTK_TEXT_DIR_LTR);
    gtk_widget_set_hexpand(GTK_WIDGET(scale), TRUE);
    gtk_widget_set_size_request(GTK_WIDGET(scale), 160, -1);
    gtk_scale_set_has_origin(scale, FALSE);
    percent(GTK_RANGE(scale), number);
    g_signal_connect_object(scale, "value-changed", G_CALLBACK(percent), number, 0);
    GtkWidget *reset = reset_button(gtk_range_get_adjustment(GTK_RANGE(scale)), neutral, tip);
    gtk_grid_attach(grid, GTK_WIDGET(labels), 0, row, 1, 1);
    gtk_grid_attach(grid, GTK_WIDGET(scale), 1, row, 1, 1);
    gtk_grid_attach(grid, reset, 2, row, 1, 1);
}

static void apply_mix(gpointer data)
{
    struct view *v = data;
    char value[4];
    g_snprintf(value, sizeof value, "%.0f", slider_value(v->mix));
    request(v, "ir-mix", value);
}

static void setup_mix(struct view *v)
{
    GtkGrid *grid = slider_grid();
    v->mix = GTK_SCALE(gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 100, 1));

    add_percent_slider(grid, 0, v->mix, "Mix", 100, "Reset Convolver Mix to 100%");
    integer_slider_setup(v->mix, "Convolver mix in percent, 0 for original, 100 for processed",
                         apply_mix, schedule_refresh, v);
    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(widget(v, "mix-row")), GTK_WIDGET(grid));
}

static GtkScale *stereo_slider(struct view *v, GtkGrid *grid, gboolean width)
{
    int centre = width ? 100 : 0;
    GtkScale *scale = GTK_SCALE(gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, centre - 100, centre + 100, 1));
    gtk_scale_add_mark(scale, centre - 100, GTK_POS_BOTTOM, width ? "Mono" : "Left");
    gtk_scale_add_mark(scale, centre, GTK_POS_BOTTOM, width ? "Original" : "Centre");
    gtk_scale_add_mark(scale, centre + 100, GTK_POS_BOTTOM, width ? "Wide" : "Right");
    gtk_range_set_value(GTK_RANGE(scale), centre);
    add_percent_slider(grid, width ? 0 : 1, scale, width ? "Width" : "Balance", centre,
                       width ? "Reset Width to 100%" : "Reset Balance to Centre");
    integer_slider_setup(scale, width ? "Width in percent, 0 for mono, 100 for original" :
                                      "Balance in percent, negative for left, positive for right", apply_position, schedule_refresh, v);
    return scale;
}

static AdwSwitchRow *stereo_switch(struct stereo_editor *e, const char *title, gboolean active)
{
    AdwSwitchRow *row = g_object_new(ADW_TYPE_SWITCH_ROW, "title", title, "active", active, NULL);
    g_signal_connect_swapped(row, "notify::active", G_CALLBACK(apply_stereo), e);
    return row;
}

static AdwSpinRow *delay_row(struct stereo_editor *e, gboolean left, int us)
{
    GtkAdjustment *a = gtk_adjustment_new(us / 1000.0, 0, 20, 0.1, 1, 0);
    AdwSpinRow *row = ADW_SPIN_ROW(adw_spin_row_new(a, 0, 3));
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), left ? "Left Delay (ms)" : "Right Delay (ms)");
    adw_action_row_add_suffix(ADW_ACTION_ROW(row), reset_button(a, 0, left ? "Reset Left Delay to 0 ms" :
                                                                            "Reset Right Delay to 0 ms"));
    adw_spin_row_set_numeric(row, TRUE);
    adw_spin_row_set_update_policy(row, GTK_UPDATE_IF_VALID);
    g_signal_connect_swapped(row, "notify::value", G_CALLBACK(apply_stereo), e);
    return row;
}

static void setup_position(struct view *v)
{
    GtkGrid *sliders = slider_grid();
    v->width = stereo_slider(v, sliders, TRUE);
    v->balance = stereo_slider(v, sliders, FALSE);
    GtkWidget *hint = gtk_label_new("Widening can raise peaks by up to 6.02 dB at 200% width.");
    gtk_label_set_wrap(GTK_LABEL(hint), TRUE);
    gtk_label_set_xalign(GTK_LABEL(hint), 0);
    gtk_widget_add_css_class(hint, "caption");
    widening_hint(GTK_RANGE(v->width), hint);
    g_signal_connect_object(v->width, "value-changed", G_CALLBACK(widening_hint), hint, 0);
    gtk_grid_attach(sliders, hint, 0, 2, 3, 1);
    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(widget(v, "stereo-sliders")), GTK_WIDGET(sliders));
}

static void stereo_tools(struct view *v)
{
    if (!gtk_widget_is_sensitive(widget(v, "stereo-tools")))
        return;
    const struct stereo *t = &v->state->stereo;
    struct stereo_editor *e = g_new0(struct stereo_editor, 1);
    e->view = v;
    AdwToolbarView *view = ADW_TOOLBAR_VIEW(adw_toolbar_view_new());
    e->dialog = g_object_new(ADW_TYPE_DIALOG, "title", "Advanced Stereo", "child", view,
                             "content-width", 460, "content-height", 480, NULL);
    g_object_set_data_full(G_OBJECT(e->dialog), "stereo-editor", e, g_free);
    adw_toolbar_view_add_top_bar(view, adw_header_bar_new());
    AdwPreferencesPage *page = ADW_PREFERENCES_PAGE(adw_preferences_page_new());
    AdwPreferencesGroup *group = ADW_PREFERENCES_GROUP(adw_preferences_group_new());
    e->swap = stereo_switch(e, "Swap Left and Right", t->swap);
    e->left = delay_row(e, TRUE, t->left_us);
    e->right = delay_row(e, FALSE, t->right_us);
    e->invert_left = stereo_switch(e, "Invert Left Polarity", t->invert_left);
    e->invert_right = stereo_switch(e, "Invert Right Polarity", t->invert_right);
    adw_preferences_group_add(group, GTK_WIDGET(e->swap));
    adw_preferences_page_add(page, group);
    group = ADW_PREFERENCES_GROUP(adw_preferences_group_new());
    adw_preferences_group_set_description(group,
        "Delay the nearer speaker so sound from both speakers arrives together. Allow 1 ms for every 34 cm of difference.");
    adw_preferences_group_add(group, GTK_WIDGET(e->left));
    adw_preferences_group_add(group, GTK_WIDGET(e->right));
    adw_preferences_page_add(page, group);
    group = ADW_PREFERENCES_GROUP(adw_preferences_group_new());
    adw_preferences_group_set_description(group,
        "Inverting polarity reverses a speaker’s motion. Leave both off unless a speaker is wired backwards.");
    adw_preferences_group_add(group, GTK_WIDGET(e->invert_left));
    adw_preferences_group_add(group, GTK_WIDGET(e->invert_right));
    adw_preferences_page_add(page, group);
    adw_toolbar_view_set_content(view, GTK_WIDGET(page));

    g_set_weak_pointer(&v->editor, e->dialog);
    adw_dialog_present(e->dialog, GTK_WIDGET(v->window));
}

static void file_ready(GObject *source, GAsyncResult *result, gpointer data)
{
    struct view *v = data;
    g_autoptr(GError) error = NULL;
    g_autoptr(GFile) file = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(source), result, &error);
    if (!gtk_window_get_application(v->window))
        return;
    v->picking = FALSE;
    schedule_refresh(v);
    if (file) {
        if (!dialog_current(v, source)) return;
        g_autofree char *path = g_file_get_path(file);
        if (path)
            request(v, g_object_get_data(source, "command"), path);
        else
            toast(v, "Choose a local file");
    } else if (!g_error_matches(error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_DISMISSED)) {
        toast(v, error->message);
    }
}

static void open_file(struct view *v, const char *command)
{
    gboolean eq = g_str_equal(command, "autoeq");
    g_autoptr(GtkFileDialog) dialog = gtk_file_dialog_new();
    gtk_file_dialog_set_title(dialog, eq ? "Import Equaliser Profile" : "Open Impulse Response");
    gtk_file_dialog_set_accept_label(dialog, "Apply");
    bind_dialog(v, G_OBJECT(dialog));
    g_object_set_data(G_OBJECT(dialog), "command", eq ? "autoeq" : "ir");
    v->picking = TRUE;
    gtk_file_dialog_open(dialog, v->window, NULL, file_ready, v);
}

static void name_preset(struct view *v, gboolean rename)
{
    GtkWidget *entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(entry), "Preset name");
    gtk_entry_set_max_length(GTK_ENTRY(entry), 64);
    gtk_entry_set_activates_default(GTK_ENTRY(entry), TRUE);
    if (rename)
        gtk_editable_set_text(GTK_EDITABLE(entry), field(v->state, "current_preset"));
    prompt(v, rename ? "Rename Preset" : "Save New Preset", "Use letters, numbers, spaces, hyphens or underscores.",
           entry, rename ? "rename" : "save", rename ? "_Rename" : "_Save");
}

static void save(struct view *v)
{
    const char *name = field(v->state, "current_preset");
    if (*name)
        request(v, "current-replace", name);
    else
        name_preset(v, FALSE);
}

static const struct {
    const char *action, *key, *title;
} shortcuts[] = {
    { "app.bypass", "<Control>b", "Bypass or Resume Effects" },
    { "app.save", "<Control>s", "Save Preset" },
    { "app.save-as", "<Control><Shift>s", "Save Preset As…" },
    { "app.refresh", "<Control>r", "Refresh Outputs and Settings" },
    { "app.preferences", "<Control>comma", "Preferences" },
    { "app.shortcuts", "<Control>question", "Keyboard Shortcuts" },
    { "app.quit", "<Control>q", "Close Window" }
};

static void show_shortcuts(struct view *v)
{
    AdwPreferencesDialog *dialog = g_object_new(ADW_TYPE_PREFERENCES_DIALOG, "title", "Keyboard Shortcuts",
        "search-enabled", FALSE, "content-width", 420, "content-height", 490, NULL);
    AdwPreferencesPage *page = ADW_PREFERENCES_PAGE(adw_preferences_page_new());
    AdwPreferencesGroup *group = ADW_PREFERENCES_GROUP(adw_preferences_group_new());
    for (guint i = 0; i < G_N_ELEMENTS(shortcuts); i++) {
        guint key;
        GdkModifierType mods;
        gtk_accelerator_parse(shortcuts[i].key, &key, &mods);
        g_autofree char *label = gtk_accelerator_get_label(key, mods);
        GtkWidget *row = g_object_new(ADW_TYPE_ACTION_ROW, "title", shortcuts[i].title, NULL);
        adw_action_row_add_suffix(ADW_ACTION_ROW(row), gtk_label_new(label));
        adw_preferences_group_add(group, row);
    }
    adw_preferences_page_add(page, group);
    adw_preferences_dialog_add(dialog, page);
    adw_dialog_present(ADW_DIALOG(dialog), GTK_WIDGET(v->window));
}

static void action(GSimpleAction *item, GVariant *parameter, gpointer data)
{
    struct view *v = data;
    const char *name = g_action_get_name(G_ACTION(item));
    if (g_str_equal(name, "quit"))
        gtk_window_close(v->window);
    else if (g_str_equal(name, "preferences"))
        preferences_show(v->window, NULL);
    else if (g_str_equal(name, "about"))
        adw_show_about_dialog(GTK_WIDGET(v->window), "application-name", DISPLAY_NAME, "application-icon", APP_ID,
                              "version", APP_VERSION, "license-type", GTK_LICENSE_GPL_3_0_ONLY,
                              "comments", "Audio processing powered by PipeWire. Quitting leaves the route active.", NULL);
    else if (g_str_equal(name, "refresh")) {
        v->dirty = TRUE;
        g_clear_handle_id(&v->refresh_id, g_source_remove);
        refresh_outputs(v);
    } else if (editing(v))
        return;
    else if (g_str_equal(name, "shortcuts"))
        show_shortcuts(v);
    else if (g_str_equal(name, "bypass"))
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(widget(v, "bypass")), !enabled(v->state, "bypass"));
    else if (g_str_equal(name, "save"))
        save(v);
    else if (g_str_equal(name, "autoeq") || g_str_equal(name, "ir"))
        open_file(v, name);
    else if (g_str_equal(name, "restore"))
        recover(v);
    else if (g_str_equal(name, "rename") || g_str_equal(name, "save-as"))
        name_preset(v, g_str_equal(name, "rename"));
    else if (g_str_equal(name, "delete")) {
        g_autofree char *title = g_strdup_printf("Delete “%s”?", field(v->state, "current_preset"));
        prompt(v, title, "Your current effects will not change.", NULL, "delete", "_Delete");
    } else
        request(v, name, parameter ? g_variant_get_string(parameter, NULL) : NULL);
}

static void activate(GtkApplication *app, struct view *v)
{
    if (!v->ui) {
        v->ui = gtk_builder_new_from_resource("/io/github/coxackie/Tonewood/window.ui");
        v->window = GTK_WINDOW(widget(v, "window"));
        gtk_window_set_application(v->window, app);
        gtk_window_set_title(v->window, DISPLAY_NAME);
        preferences_init(v->window);
        const GActionEntry actions[] = {
            { .name = "load", .activate = action, .parameter_type = "s", .state = "''" },
            { .name = "bypass", .activate = action }, { .name = "save", .activate = action },
            { .name = "shortcuts", .activate = action },
            { .name = "refresh", .activate = action },
            { .name = "autoeq", .activate = action }, { .name = "ir", .activate = action },
            { .name = "save-as", .activate = action }, { .name = "rename", .activate = action },
            { .name = "delete", .activate = action },
            { .name = "verify", .activate = action }, { .name = "restore", .activate = action },
            { .name = "preferences", .activate = action },
            { .name = "about", .activate = action }, { .name = "quit", .activate = action }
        };
        g_action_map_add_action_entries(G_ACTION_MAP(app), actions, G_N_ELEMENTS(actions), v);
        g_menu_append(G_MENU(gtk_builder_get_object(v->ui, "app-menu")), "_About " DISPLAY_NAME, "app.about");
        for (guint i = 0; i < G_N_ELEMENTS(shortcuts); i++)
            gtk_application_set_accels_for_action(app, shortcuts[i].action, (const char *[]){ shortcuts[i].key, NULL });
        g_signal_connect_swapped(v->window, "notify::visible-dialog", G_CALLBACK(schedule_refresh), v);
        setup_tone_slider(v, &compression_slider, "Dynamic Compression threshold in dBFS",
                          "Reset Compression Threshold to −24 dBFS", apply_compression);
        db_slider_setup(GTK_SCALE(widget(v, "level")), GTK_SPIN_BUTTON(widget(v, "db")),
                        "Input gain in decibels", -60, 0, apply_gain, schedule_refresh, v);
        setup_tone_slider(v, &warmth_slider, "Harmonic Warmth intensity in decibels",
                          "Reset Intensity to +6 dB", apply_warmth);
        setup_tone_slider(v, &bass_slider, "Dynamic Bass maximum boost in decibels",
                          "Reset Maximum Boost to +5 dB", apply_bass);
        db_slider_setup(GTK_SCALE(widget(v, "ceiling")), NULL,
                        "Output limiter ceiling in dBFS", -12, -1, apply_limiter, schedule_refresh, v);
        add_reset(widget(v, "trim"), gtk_range_get_adjustment(GTK_RANGE(widget(v, "level"))), 0,
                  "Reset Input Gain to 0 dB. Volume may rise.");
        add_reset(widget(v, "limiter"), gtk_range_get_adjustment(GTK_RANGE(widget(v, "ceiling"))), -1,
                  "Reset Output Limiter to −1 dBFS");
        setup_mix(v);
        setup_position(v);

        g_signal_connect_swapped(widget(v, "recovery"), "button-clicked", G_CALLBACK(recover), v);

        g_signal_connect_swapped(widget(v, "equalizer"), "activated", G_CALLBACK(equalizer), v);
        g_signal_connect_swapped(widget(v, "convolution"), "activated", G_CALLBACK(convolver), v);
        g_signal_connect_swapped(widget(v, "advanced"), "clicked", G_CALLBACK(stereo_tools), v);
        g_signal_connect_swapped(widget(v, "reset-stereo"), "clicked", G_CALLBACK(reset_stereo), v);

        g_signal_connect_swapped(widget(v, "save"), "clicked", G_CALLBACK(save), v);

        g_signal_connect(widget(v, "crossfeed-profile"), "notify::selected", G_CALLBACK(toggled), v);
        const char *toggles[] = { "route", compression_slider.stage, "trim", warmth_slider.stage, bass_slider.stage,
                                  "graphic", "eq", "ir", "crossfeed", "stereo", "limiter", "bypass" };
        for (unsigned i = 0; i < G_N_ELEMENTS(toggles); i++) {
            GtkWidget *toggle = widget(v, toggles[i]);
            if (GTK_IS_SWITCH(toggle))
                gtk_accessible_update_property(GTK_ACCESSIBLE(toggle), GTK_ACCESSIBLE_PROPERTY_LABEL,
                                               gtk_widget_get_tooltip_text(toggle), -1);
            g_signal_connect(toggle, "notify::active", G_CALLBACK(toggled), v);
        }
        refresh(v);
    }
    gtk_window_present(v->window);
}

static int command_line(GApplication *app, GApplicationCommandLine *line, struct view *v)
{
    g_application_activate(app);
    if (g_variant_dict_contains(g_application_command_line_get_options_dict(line), "preferences"))
        playback_preferences(v->window);
    return 0;
}

static AdwApplication *create_application(struct view *v)
{
    AdwApplication *app = adw_application_new(APP_ID, G_APPLICATION_HANDLES_COMMAND_LINE);
    g_application_add_main_option(G_APPLICATION(app), "preferences", 0, G_OPTION_FLAG_NONE, G_OPTION_ARG_NONE,
                                  "Open Preferences", NULL);
    g_signal_connect(app, "command-line", G_CALLBACK(command_line), v);
    g_signal_connect(app, "activate", G_CALLBACK(activate), v);
    return app;
}

int main(int argc, char **argv)
{
    struct view v = {0};
    g_set_application_name(DISPLAY_NAME);
    g_autoptr(AdwApplication) app = create_application(&v);
    int result = g_application_run(G_APPLICATION(app), argc, argv);
    g_clear_handle_id(&v.refresh_id, g_source_remove);
    g_clear_object(&v.watch);
    g_clear_weak_pointer(&v.editor);
    g_clear_weak_pointer(&v.edit_focus);
    g_clear_object(&v.ui);
    g_clear_pointer(&v.state, free_snapshot);
    clear_edits(&v);
    g_free(v.pending);
    return result;
}
