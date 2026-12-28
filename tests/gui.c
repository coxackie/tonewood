/* Drive the same handlers, builder resource and sibling controller as the application. */
#define _GNU_SOURCE
#include <adwaita.h>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

/* Replace only the platform picker. Exercise the actions, cancellation and
 * asynchronous completion with the same files as the real controller. */
static const char *picked;

static void pick_file(GtkFileDialog *picker, GtkWindow *parent, GCancellable *cancel,
                      GAsyncReadyCallback callback, gpointer data)
{
    g_assert_true(GTK_IS_WINDOW(parent));
    g_autoptr(GTask) result = g_task_new(picker, cancel, callback, data);
    if (picked)
        g_task_return_pointer(result, g_file_new_for_path(picked), g_object_unref);
    else
        g_task_return_new_error(result, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_DISMISSED, "Cancelled");
}

#define gtk_file_dialog_open pick_file
#define gtk_file_dialog_open_finish(picker, result, error) g_task_propagate_pointer(G_TASK(result), error)
#define DISPLAY_NAME "Tonewood Test"
#define DESKTOP_ID "io.github.coxackie.Tonewood"
#define APP_ID DESKTOP_ID ".Test"
#undef APP_VERSION
#define APP_VERSION "test"
#define main application_main
#include "../gui/main.c"
#undef main
#include "../gui/gain.c"

static void settle(struct view *v)
{
    while (v->pending)
        g_main_context_iteration(NULL, TRUE);
    g_assert_nonnull(v->state);
}

static AdwDialog *dialog(struct view *v)
{
    AdwDialog *d = adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(v->window));
    g_assert_nonnull(d);
    return d;
}

static void accept(struct view *v, const char *id)
{
    AdwDialog *d = dialog(v);
    if (id) {
        g_assert_true(adw_alert_dialog_has_response(ADW_ALERT_DIALOG(d), id));
        g_signal_emit_by_name(d, "response", id);
        adw_dialog_force_close(d);
    } else {
        g_signal_emit_by_name(adw_dialog_get_default_widget(d), "clicked");
    }
    g_assert_nonnull(v->pending);
    settle(v);
}

static void click(struct view *v, const char *id)
{
    GtkWidget *w = widget(v, id);
    g_assert_true(gtk_widget_is_sensitive(w));
    g_signal_emit_by_name(w, GTK_IS_BUTTON(w) || ADW_IS_SPLIT_BUTTON(w) ? "clicked" : "activated");
}

static gboolean available(struct view *v, const char *name)
{
    return g_action_group_get_action_enabled(G_ACTION_GROUP(gtk_window_get_application(v->window)), name);
}

static void invoke(struct view *v, const char *name, GVariant *target)
{
    g_assert_true(available(v, name));
    g_action_group_activate_action(G_ACTION_GROUP(gtk_window_get_application(v->window)), name, target);
}

static GMenuModel *menu(struct view *v, const char *id)
{
    return gtk_menu_button_get_menu_model(GTK_MENU_BUTTON(widget(v, id)));
}

static void select_item(struct view *v, const char *id, const char *name, const char *target)
{
    GMenuModel *items = menu(v, id);
    for (int i = 0; i < g_menu_model_get_n_items(items); i++) {
        g_autoptr(GVariant) val = g_menu_model_get_item_attribute_value(items, i, "target", G_VARIANT_TYPE_STRING);
        if (g_str_equal(g_variant_get_string(val, NULL), target)) {
            g_autofree char *action = NULL;
            g_assert_true(g_menu_model_get_item_attribute(items, i, "action", "s", &action));
            g_assert_true(g_str_has_prefix(action, "app."));
            g_assert_cmpstr(action + 4, ==, name);
            invoke(v, name, val);
            return;
        }
    }
    g_assert_not_reached();
}

static const char *output_text(struct view *v)
{
    return adw_action_row_get_subtitle(ADW_ACTION_ROW(widget(v, "route")));
}

static void check_bypass(struct view *v, gboolean bypassed)
{
    GtkWidget *button = widget(v, "bypass");
    g_assert_true(gtk_widget_is_sensitive(button));
    g_assert_cmpint(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(button)), ==, bypassed);
    g_assert_cmpint(enabled(v->state, "bypass"), ==, bypassed);
    g_assert_cmpint(strstr(output_text(v), "Bypassed") != NULL, ==, bypassed);
    gtk_test_accessible_assert_property(button, GTK_ACCESSIBLE_PROPERTY_LABEL, "Bypass All Effects");
    gtk_test_accessible_assert_state(button, GTK_ACCESSIBLE_STATE_PRESSED,
        bypassed ? GTK_ACCESSIBLE_TRISTATE_TRUE : GTK_ACCESSIBLE_TRISTATE_FALSE);
    g_assert_cmpstr(gtk_widget_get_tooltip_text(button), ==, bypassed ? "Resume selected effects." :
                    "Bypass all effects, including gain and limiting. Volume may rise.");
}

static void bypass_click(struct view *v, gboolean bypassed)
{
    GtkWidget *button = widget(v, "bypass");
    check_bypass(v, !bypassed);
    g_assert_true(gtk_widget_grab_focus(button));
    click(v, "bypass");
    g_assert_cmpstr(v->pending, ==, bypassed ? "bypass" : "restore");
    g_assert_false(gtk_widget_is_sensitive(button));
    settle(v);
    g_assert_null(adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(v->window)));
    g_assert_true(gtk_widget_is_focus(button));
    check_bypass(v, bypassed);
}

static void check_switch(struct view *v, const char *title, gboolean on)
{
    GtkWidget *row = widget(v, "route");
    g_assert_true(gtk_widget_is_sensitive(row));
    g_assert_cmpstr(adw_preferences_row_get_title(ADW_PREFERENCES_ROW(row)), ==, title);
    g_assert_cmpint(adw_switch_row_get_active(ADW_SWITCH_ROW(row)), ==, on);
}

static void route_click(struct view *v, const char *command)
{
    GtkWidget *row = widget(v, "route");
    g_assert_true(gtk_widget_is_sensitive(row));
    gboolean before = adw_switch_row_get_active(ADW_SWITCH_ROW(row));
    g_assert_true(gtk_widget_grab_focus(row));
    g_assert_true(gtk_widget_activate(row));
    /* GtkSwitch commits its new state at the end of the toggle animation. */
    while (adw_switch_row_get_active(ADW_SWITCH_ROW(row)) == before)
        g_main_context_iteration(NULL, TRUE);
    g_assert_cmpstr(v->pending, ==, command);
    g_assert_false(available(v, "refresh") || available(v, "save-as"));
    g_assert_false(gtk_widget_is_sensitive(row));
    settle(v);
    g_assert_true(gtk_widget_is_focus(row));
    g_assert_null(adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(v->window)));
}

static gboolean event_timeout(gpointer event)
{
    g_error("No watch update after %s", (const char *)event);
}

/* The Python parent owns the private graph. Never press Refresh here. */
static guint send_event(const char *event)
{
    g_print("%s\n", event);
    fflush(stdout);
    return g_timeout_add(5000, event_timeout, (gpointer)event);
}

static void device_event(struct view *v, const char *event, guint outputs)
{
    guint timeout = send_event(event);
    while (v->pending || !v->state || g_hash_table_size(v->state->outputs) != outputs)
        g_main_context_iteration(NULL, TRUE);
    g_source_remove(timeout);
}

static void field_event(struct view *v, const char *event, const char *key, const char *value)
{
    g_assert_cmpstr(field(v->state, key), !=, value);
    guint timeout = send_event(event);
    while (v->pending || v->dirty || !v->state || !g_str_equal(field(v->state, key), value))
        g_main_context_iteration(NULL, TRUE);
    g_source_remove(timeout);
}

static char *spare_token(struct view *v)
{
    GHashTableIter it;
    gpointer token, label;
    g_hash_table_iter_init(&it, v->state->outputs);
    while (g_hash_table_iter_next(&it, &token, &label))
        if (strstr(label, "test.spare")) return g_strdup(token);
    g_assert_not_reached();
}

static void check_default(struct view *v, const char *name)
{
    check_switch(v, "System Output", FALSE);
    g_assert_cmpstr(field(v->state, "route"), ==, "inactive");
    g_assert_false(gtk_widget_is_sensitive(widget(v, "compression-row")));
    g_assert_false(gtk_widget_is_sensitive(widget(v, "warmth-row")));
    g_assert_false(gtk_widget_is_sensitive(widget(v, "bass-row")));
    g_assert_false(gtk_widget_is_sensitive(widget(v, "stereo-tools")));
    g_assert_cmpstr(output_text(v), ==, g_hash_table_lookup(v->state->outputs, field(v->state, "default_output")));
    g_assert_nonnull(strstr(output_text(v), name));
    g_assert_false(gtk_widget_is_sensitive(widget(v, "effects")) || gtk_widget_is_sensitive(widget(v, "bypass")));
}

static void defaults(struct view *v)
{
    check_default(v, "test.destination");
    g_autofree char *first = g_strdup(field(v->state, "default_output"));
    g_autofree char *spare = spare_token(v);
    field_event(v, "default-spare", "default_output", spare);
    check_default(v, "test.spare");
    field_event(v, "default-original", "default_output", first);
    check_default(v, "test.destination");
    device_event(v, "remove", 1);
}

static void check_playback(struct view *v, gboolean running, const char *other)
{
    GAction *verify = g_action_map_lookup_action(G_ACTION_MAP(gtk_window_get_application(v->window)), "verify");
    g_assert_nonnull(verify);
    g_assert_cmpstr(field(v->state, "check"), ==, running ? "cached" : "pending");
    g_assert_cmpstr(field(v->state, "other_output"), ==, other);
    check_bypass(v, TRUE);
    g_assert_cmpint(g_action_get_enabled(verify), ==, running);
    g_assert_true(available(v, "load") && gtk_widget_is_sensitive(widget(v, "load")));
    const char *subtitle = output_text(v);
    g_assert_nonnull(strstr(subtitle, running ? "Running" : "Idle"));
    g_assert_nonnull(strstr(subtitle, "Bypassed"));
    if (*other)
        g_assert_nonnull(strstr(subtitle, "test.spare"));
}

static void playback(struct view *v)
{
    device_event(v, "hdmi", 2);
    g_autofree char *spare = spare_token(v);
    check_playback(v, FALSE, "");
    field_event(v, "play-spare", "other_output", spare);
    check_playback(v, FALSE, spare);
    g_assert_nonnull(strstr(output_text(v), "HDMI / DisplayPort"));
    field_event(v, "stop", "other_output", "");
    check_playback(v, FALSE, "");
    field_event(v, "play-effects", "check", "cached");
    check_playback(v, TRUE, "");
    field_event(v, "stop", "check", "pending");
    check_playback(v, FALSE, "");
    device_event(v, "remove", 1);
}

static void hotplug(struct view *v)
{
    check_default(v, "test.destination");
    device_event(v, "add", 2);
    check_default(v, "test.destination");
    g_autofree char *second = spare_token(v);
    invoke(v, "about", NULL);
    AdwAboutDialog *about = ADW_ABOUT_DIALOG(dialog(v));
    g_assert_cmpstr(adw_about_dialog_get_version(about), ==, APP_VERSION);
    g_assert_cmpint(adw_about_dialog_get_license_type(about), ==, GTK_LICENSE_GPL_3_0_ONLY);
    g_print("remove\n");
    fflush(stdout);
    while (!v->dirty || v->refresh_id)
        g_main_context_iteration(NULL, TRUE);
    g_assert_true(g_hash_table_contains(v->state->outputs, second));
    adw_dialog_force_close(dialog(v));
    while (v->pending || !v->state || g_hash_table_size(v->state->outputs) != 1)
        g_main_context_iteration(NULL, TRUE);
    check_default(v, "test.destination");
    device_event(v, "add", 2);
    g_assert_false(g_hash_table_contains(v->state->outputs, second));
    check_default(v, "test.destination");
    device_event(v, "remove", 1);
}

static GtkWidget *find_control(GtkWidget *w, GType type, const char *label)
{
    if (g_type_is_a(G_OBJECT_TYPE(w), type) && (!label ||
        (GTK_IS_BUTTON(w) && !g_strcmp0(gtk_button_get_label(GTK_BUTTON(w)), label)) ||
        (GTK_IS_LABEL(w) && g_str_has_prefix(gtk_label_get_text(GTK_LABEL(w)), label)) ||
        !g_strcmp0(gtk_widget_get_tooltip_text(w), label)))
        return w;
    for (GtkWidget *child = gtk_widget_get_first_child(w); child; child = gtk_widget_get_next_sibling(child)) {
        GtkWidget *found = find_control(child, type, label);
        if (found)
            return found;
    }
    return NULL;
}

static void check_color(const GdkRGBA *actual, const GdkRGBA *expected)
{
    g_assert_cmpfloat_with_epsilon(actual->red, expected->red, 0.01);
    g_assert_cmpfloat_with_epsilon(actual->green, expected->green, 0.01);
    g_assert_cmpfloat_with_epsilon(actual->blue, expected->blue, 0.01);
}

/* Check the rendered fill, not a legacy named colour or a CSS class alone. */
static void check_swatch(GtkWidget *label, AdwAccentColor color)
{
    GtkWidget *swatch = gtk_widget_get_prev_sibling(label);
    g_assert_true(gtk_widget_has_css_class(swatch, "accent-swatch"));
    int w = gtk_widget_get_width(swatch), h = gtk_widget_get_height(swatch);
    g_assert_cmpint(w, >=, 14);
    g_assert_cmpint(h, >=, 14);
    g_autoptr(GdkPaintable) paintable = gtk_widget_paintable_new(swatch);
    GtkSnapshot *snapshot = gtk_snapshot_new();
    gdk_paintable_snapshot(paintable, snapshot, w, h);
    g_autoptr(GskRenderNode) node = gtk_snapshot_free_to_node(snapshot);
    g_assert_nonnull(node);
    cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    cairo_t *cr = cairo_create(surface);
    gsk_render_node_draw(node, cr);
    cairo_destroy(cr);
    cairo_surface_flush(surface);
    guint32 pixel = ((guint32 *)(cairo_image_surface_get_data(surface) + h / 2 * cairo_image_surface_get_stride(surface)))[w / 2];
    cairo_surface_destroy(surface);
    GdkRGBA actual = { ((pixel >> 16) & 255) / 255., ((pixel >> 8) & 255) / 255., (pixel & 255) / 255., 1 };
    GdkRGBA expected;
    adw_accent_color_to_rgba(color, &expected);
    check_color(&actual, &expected);
}

static void check_palette(AdwComboRow *row)
{
    const char *names[] = { "System", "Blue", "Teal", "Green", "Yellow", "Orange", "Red", "Pink", "Purple", "Slate" };
    g_assert_cmpuint(g_list_model_get_n_items(adw_combo_row_get_model(row)), ==, G_N_ELEMENTS(names));
    adw_action_row_activate(ADW_ACTION_ROW(row));
    GtkWidget *popover = find_control(GTK_WIDGET(row), GTK_TYPE_POPOVER, NULL);
    gtk_test_widget_wait_for_draw(popover);
    GtkWidget *list = find_control(popover, GTK_TYPE_LIST_VIEW, NULL);
    for (guint i = 0; i < G_N_ELEMENTS(names); i++) {
        GtkWidget *label = find_control(list, GTK_TYPE_LABEL, names[i]);
        g_assert_nonnull(label);
        check_swatch(label, i ? i - 1 : ADW_ACCENT_COLOR_TEAL);
        GtkWidget *check = gtk_widget_get_next_sibling(label);
        g_assert_true(GTK_IS_IMAGE(check));
        g_assert_cmpstr(gtk_image_get_icon_name(GTK_IMAGE(check)), ==, "object-select-symbolic");
        g_assert_cmpint(gtk_widget_get_opacity(check) > 0, ==, i == adw_combo_row_get_selected(row));
    }
    gtk_popover_popdown(GTK_POPOVER(popover));
}

static void check_ink(GtkWidget *plot, AdwAccentColor color, gboolean dark)
{
    GdkRGBA actual, expected;
    gtk_widget_get_color(plot, &actual);
    /* GTK's Oklab conversion may return out-of-gamut channels. The Adwaita
     * reference and the Cairo plot both clip them to the sRGB range. */
    actual.red = CLAMP(actual.red, 0, 1);
    actual.green = CLAMP(actual.green, 0, 1);
    actual.blue = CLAMP(actual.blue, 0, 1);
    adw_accent_color_to_standalone_rgba(color, dark, &expected);
    check_color(&actual, &expected);
}

static void keyboard_shortcuts(struct view *v)
{
    GtkApplication *app = gtk_window_get_application(v->window);
    const char *keys[] = { "<Control>b", "<Control>s", "<Control><Shift>s", "<Control>r",
                           "<Control>comma", "<Control>question", "<Control>q" };
    const char *actions[] = { "app.bypass", "app.save", "app.save-as", "app.refresh", "app.preferences",
                              "app.shortcuts", "app.quit" };
    for (guint i = 0; i < G_N_ELEMENTS(keys); i++) {
        g_auto(GStrv) names = gtk_application_get_actions_for_accel(app, keys[i]);
        g_assert_cmpstr(names[0], ==, actions[i]);
        g_assert_null(names[1]);
    }
    g_assert_false(available(v, "bypass") || available(v, "save"));
    GMenuModel *menu = G_MENU_MODEL(gtk_builder_get_object(v->ui, "app-menu"));
    g_assert_cmpint(g_menu_model_get_n_items(menu), ==, 3);
    g_autofree char *about = NULL;
    g_assert_true(g_menu_model_get_item_attribute(menu, 2, "label", "s", &about));
    g_assert_cmpstr(about, ==, "_About " DISPLAY_NAME);
    invoke(v, "shortcuts", NULL);
    AdwDialog *d = dialog(v);
    g_assert_cmpstr(adw_dialog_get_title(d), ==, "Keyboard Shortcuts");
    g_assert_nonnull(find_control(GTK_WIDGET(d), GTK_TYPE_LABEL, "Save Preset As"));
    g_assert_nonnull(find_control(GTK_WIDGET(d), GTK_TYPE_LABEL, "Ctrl+B"));
    invoke(v, "shortcuts", NULL);
    g_assert_true(dialog(v) == d);
    adw_dialog_force_close(d);
}

static void check_icon(GtkIconTheme *theme, gboolean symbolic, const char *path)
{
    g_autoptr(GtkIconPaintable) icon = gtk_icon_theme_lookup_icon(theme, DESKTOP_ID, NULL,
        symbolic ? 16 : 128, 1, GTK_TEXT_DIR_NONE, symbolic ? GTK_ICON_LOOKUP_FORCE_SYMBOLIC : 0);
    GFile *file = gtk_icon_paintable_get_file(icon);
    g_assert_nonnull(file);
    g_assert_cmpstr(g_file_peek_path(file), ==, path);
}

static void appearance(struct view *v, const char *step)
{
    g_assert_null(v->state);
    g_assert_null(v->watch);
    if (g_str_equal(step, "appearance")) {
        GtkIconTheme *theme = gtk_icon_theme_get_for_display(gtk_widget_get_display(GTK_WIDGET(v->window)));
        check_icon(theme, FALSE, "/tmp/.local/share/icons/hicolor/scalable/apps/" DESKTOP_ID ".svg");
        check_icon(theme, TRUE, "/tmp/.local/share/icons/hicolor/symbolic/apps/" DESKTOP_ID "-symbolic.svg");
        keyboard_shortcuts(v);
    }
    AdwStyleManager *manager = adw_style_manager_get_for_display(gtk_widget_get_display(GTK_WIDGET(v->window)));
    gboolean saved = g_str_equal(step, "appearance-saved") || g_str_equal(step, "appearance-contrast");
    gboolean contrast = g_str_equal(step, "appearance-contrast");
    g_assert_cmpint(adw_style_manager_get_high_contrast(manager), ==, contrast);
    g_assert_cmpint(adw_style_manager_get_accent_color(manager), ==, ADW_ACCENT_COLOR_TEAL);
    g_assert_cmpint(adw_style_manager_get_color_scheme(adw_style_manager_get_default()), ==,
                    saved ? ADW_COLOR_SCHEME_FORCE_DARK : ADW_COLOR_SCHEME_DEFAULT);
    AdwDialog *eq = edit_equalizer(GTK_WIDGET(v->window), NULL, FALSE, NULL, NULL);
    GtkWidget *plot = find_control(GTK_WIDGET(eq), GTK_TYPE_DRAWING_AREA, NULL);
    if (!contrast)
        check_ink(plot, saved ? ADW_ACCENT_COLOR_ORANGE : ADW_ACCENT_COLOR_TEAL, adw_style_manager_get_dark(manager));
    invoke(v, "preferences", NULL);
    AdwDialog *prefs = dialog(v);
    g_assert_true(ADW_IS_PREFERENCES_DIALOG(prefs));
    invoke(v, "preferences", NULL);
    g_assert_true(dialog(v) == prefs);
    GtkWidget *page = GTK_WIDGET(adw_preferences_dialog_get_visible_page(ADW_PREFERENCES_DIALOG(prefs)));
    AdwComboRow *style = ADW_COMBO_ROW(gtk_widget_get_ancestor(find_control(page, GTK_TYPE_LABEL, "Color style"), ADW_TYPE_COMBO_ROW));
    AdwComboRow *accent = ADW_COMBO_ROW(gtk_widget_get_ancestor(find_control(page, GTK_TYPE_LABEL, "Accent color"), ADW_TYPE_COMBO_ROW));
    g_assert_cmpuint(adw_combo_row_get_selected(style), ==, saved ? 2 : 0);
    g_assert_cmpuint(adw_combo_row_get_selected(accent), ==, saved ? 5 : 0);
    if (g_str_equal(step, "appearance-failure")) {
        adw_combo_row_set_selected(accent, 3);
        g_assert_cmpuint(adw_combo_row_get_selected(accent), ==, 0);
        adw_combo_row_set_selected(style, 2);
        g_assert_cmpuint(adw_combo_row_get_selected(style), ==, 0);
        check_ink(plot, ADW_ACCENT_COLOR_TEAL, adw_style_manager_get_dark(manager));
    } else if (contrast) {
        GdkRGBA before, after;
        gtk_widget_get_color(plot, &before);
        adw_combo_row_set_selected(accent, 0);
        gtk_widget_get_color(plot, &after);
        check_color(&before, &after);
        adw_combo_row_set_selected(accent, 5);
    } else if (g_str_equal(step, "appearance")) {
        adw_combo_row_set_selected(style, 1);
        adw_combo_row_set_selected(accent, 5);
        g_assert_false(adw_style_manager_get_dark(manager));
        check_ink(plot, ADW_ACCENT_COLOR_ORANGE, FALSE);
        adw_combo_row_set_selected(style, 2);
        g_assert_true(adw_style_manager_get_dark(manager));
        check_ink(plot, ADW_ACCENT_COLOR_ORANGE, TRUE);
    } else if (saved) {
        adw_combo_row_set_selected(accent, 0);
        adw_combo_row_set_selected(style, 0);
        check_ink(plot, ADW_ACCENT_COLOR_TEAL, adw_style_manager_get_dark(manager));
        g_assert_cmpint(adw_style_manager_get_color_scheme(adw_style_manager_get_default()), ==, ADW_COLOR_SCHEME_DEFAULT);
    }
    adw_dialog_force_close(prefs);
    g_assert_true(dialog(v) == eq);
    invoke(v, "preferences", NULL);
    g_assert_true(ADW_IS_PREFERENCES_DIALOG(dialog(v)));
    if (g_str_equal(step, "appearance")) {
        gtk_test_widget_wait_for_draw(GTK_WIDGET(dialog(v)));
        check_palette(accent);
    }
    adw_dialog_force_close(dialog(v));
    adw_dialog_force_close(eq);
    g_assert_null(v->pending);
}

static void wait_switch(AdwSwitchRow *row, gboolean enabled)
{
    while (!gtk_widget_get_sensitive(GTK_WIDGET(row)))
        g_main_context_iteration(NULL, TRUE);
    g_assert_cmpint(adw_switch_row_get_active(row), ==, enabled);
}

static void guard_command(const char *action, const char *expected)
{
    g_autoptr(GSubprocess) process = start_controller("bypass-guard", action, NULL, NULL, NULL);
    g_autofree char *out = NULL;
    g_assert_nonnull(process);
    g_assert_true(g_subprocess_communicate_utf8(process, NULL, NULL, &out, NULL, NULL));
    g_assert_true(g_subprocess_get_successful(process));
    g_assert_cmpstr(out, ==, expected);
}

static void switch_preferences(struct view *v)
{
    AdwPreferencesDialog *prefs = ADW_PREFERENCES_DIALOG(dialog(v));
    AdwPreferencesPage *page = adw_preferences_dialog_get_visible_page(prefs);
    g_assert_cmpstr(adw_preferences_page_get_title(page), ==, "General");
    GtkWidget *label = find_control(GTK_WIDGET(page), GTK_TYPE_LABEL, "Start at Login");
    AdwSwitchRow *login = ADW_SWITCH_ROW(gtk_widget_get_ancestor(label, ADW_TYPE_SWITCH_ROW));
    label = find_control(GTK_WIDGET(page), GTK_TYPE_LABEL, "Pause for Complex Bypass Changes");
    AdwSwitchRow *guard = ADW_SWITCH_ROW(gtk_widget_get_ancestor(label, ADW_TYPE_SWITCH_ROW));
    GtkWidget *group = gtk_widget_get_ancestor(label, ADW_TYPE_PREFERENCES_GROUP);
    g_assert_cmpstr(adw_preferences_group_get_title(ADW_PREFERENCES_GROUP(group)), ==, "Playback");
    wait_switch(login, FALSE);
    wait_switch(guard, FALSE);
    g_assert_nonnull(strstr(adw_action_row_get_subtitle(ADW_ACTION_ROW(guard)), "bypass or restore"));
    adw_switch_row_set_active(login, TRUE);
    g_assert_false(gtk_widget_get_sensitive(GTK_WIDGET(login)));
    g_assert_true(gtk_widget_get_sensitive(GTK_WIDGET(guard)));
    adw_switch_row_set_active(guard, TRUE);
    g_assert_false(gtk_widget_get_sensitive(GTK_WIDGET(guard)));
    adw_dialog_force_close(dialog(v));
    invoke(v, "preferences", NULL);
    wait_switch(login, TRUE);
    wait_switch(guard, TRUE);
    guard_command("status", "enabled\n");
    adw_switch_row_set_active(guard, FALSE);
    wait_switch(guard, FALSE);
    guard_command("status", "disabled\n");

    /* Neither the write nor its follow-up read can succeed with a directory here. */
    const char *path = "/tmp/preferences/tonewood/bypass-guard";
    g_assert_cmpint(unlink(path), ==, 0);
    g_assert_cmpint(g_mkdir_with_parents(path, 0700), ==, 0);
    adw_switch_row_set_active(guard, TRUE);
    while (adw_switch_row_get_active(guard))
        g_main_context_iteration(NULL, TRUE);
    g_assert_false(gtk_widget_get_sensitive(GTK_WIDGET(guard)));
    g_assert_nonnull(strstr(adw_action_row_get_subtitle(ADW_ACTION_ROW(guard)), "Could not read"));
    g_assert_nonnull(find_control(GTK_WIDGET(dialog(v)), GTK_TYPE_LABEL, "Could not confirm the bypass guard setting"));
    g_assert_cmpint(rmdir(path), ==, 0);

    g_assert_true(g_file_set_contents("/tmp/login-refused", "", 0, NULL));
    adw_switch_row_set_active(login, FALSE);
    wait_switch(login, TRUE);
    g_assert_cmpint(unlink("/tmp/login-refused"), ==, 0);
    adw_switch_row_set_active(login, FALSE);
    wait_switch(login, FALSE);
    adw_dialog_force_close(dialog(v));
    g_assert_true(g_file_set_contents("/tmp/login-state", "enabled\n", -1, NULL));
    invoke(v, "preferences", NULL);
    wait_switch(login, TRUE);
    wait_switch(guard, FALSE);
    adw_preferences_dialog_set_visible_page_name(prefs, "applications");
    guard_command("enable", "enabled\n");
    g_assert_true(g_file_set_contents("/tmp/login-state", "masked\n", -1, NULL));
    /* A second desktop launch must target the existing dialog, not open another window. */
    g_autoptr(GSubprocess) launch = g_subprocess_new(G_SUBPROCESS_FLAGS_NONE, NULL,
                                                    "/proc/self/exe", "--preferences", NULL);
    g_assert_nonnull(launch);
    while (adw_preferences_dialog_get_visible_page(prefs) != page)
        g_main_context_iteration(NULL, TRUE);
    g_assert_true(g_subprocess_wait_check(launch, NULL, NULL));
    g_assert_true(dialog(v) == ADW_DIALOG(prefs));
    while (adw_switch_row_get_active(login))
        g_main_context_iteration(NULL, TRUE);
    g_assert_false(gtk_widget_get_sensitive(GTK_WIDGET(login)));
    g_assert_nonnull(strstr(adw_action_row_get_subtitle(ADW_ACTION_ROW(login)), "systemd"));
    wait_switch(guard, TRUE);
    adw_switch_row_set_active(guard, FALSE);
    wait_switch(guard, FALSE);
    adw_dialog_force_close(dialog(v));
}

static void category(struct view *v, const char *name)
{
    AdwViewStack *pages = ADW_VIEW_STACK(widget(v, "pages"));
    g_assert_true(pages == adw_inline_view_switcher_get_stack(ADW_INLINE_VIEW_SWITCHER(widget(v, "switcher"))));
    adw_view_stack_set_visible_child_name(pages, name);
    g_assert_true(adw_view_stack_get_visible_child(pages) == widget(v, name));
    g_assert_true(gtk_widget_get_mapped(widget(v, name)));
    g_assert_null(v->pending);
}

static void check_badges(struct view *v, guint tone, guint spatial, guint levels)
{
    const guint counts[] = { tone, spatial, levels };
    g_autoptr(GtkSelectionModel) pages = adw_view_stack_get_pages(ADW_VIEW_STACK(widget(v, "pages")));
    g_assert_cmpuint(g_list_model_get_n_items(G_LIST_MODEL(pages)), ==, G_N_ELEMENTS(counts));
    for (guint i = 0; i < G_N_ELEMENTS(counts); i++) {
        g_autoptr(AdwViewStackPage) page = g_list_model_get_item(G_LIST_MODEL(pages), i);
        g_assert_cmpuint(adw_view_stack_page_get_badge_number(page), ==, counts[i]);
    }
}

static void effect_pages(struct view *v)
{
    GtkWidget *bypass = widget(v, "bypass");
    g_assert_nonnull(gtk_widget_get_ancestor(bypass, ADW_TYPE_HEADER_BAR));
    g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(bypass)), ==, "Bypass");
    g_assert_false(gtk_button_get_has_frame(GTK_BUTTON(bypass)));
    check_bypass(v, FALSE);
    GtkWidget *switcher = widget(v, "switcher");
    AdwViewStack *pages = ADW_VIEW_STACK(widget(v, "pages"));
    g_assert_cmpstr(adw_view_stack_get_visible_child_name(pages), ==, "tone");
    g_assert_true(gtk_widget_child_focus(switcher, GTK_DIR_TAB_FORWARD));
    GtkWidget *first = gtk_window_get_focus(v->window);
    g_assert_true(gtk_widget_child_focus(switcher, GTK_DIR_RIGHT));
    g_assert_true(gtk_window_get_focus(v->window) != first);
    const char *names[] = { "tone", "spatial", "levels" };
    const char *rows[][4] = { { "bass-row", "equalizer", "convolution", "warmth-row" },
                              { "crossfeed-row", "stereo-tools", "stereo-sliders" },
                              { "compression-row", "gain", "limiter-row" } };
    const char *shared[] = { "route", "bypass", "load", "save", "switcher" };
    AdwToggleGroup *tabs = ADW_TOGGLE_GROUP(find_control(switcher, ADW_TYPE_TOGGLE_GROUP, NULL));
    g_assert_cmpuint(adw_toggle_group_get_n_toggles(tabs), ==, 3);
    for (guint i = 0; i < G_N_ELEMENTS(names); i++) {
        adw_toggle_group_set_active(tabs, i);
        /* The outgoing page stays mapped until GTK finishes the transition,
         * even with animations disabled. */
        while (adw_view_stack_get_transition_running(pages))
            g_main_context_iteration(NULL, TRUE);
        g_assert_cmpstr(adw_view_stack_get_visible_child_name(pages), ==, names[i]);
        for (guint j = 0; j < G_N_ELEMENTS(shared); j++)
            g_assert_true(gtk_widget_get_mapped(widget(v, shared[j])));
        for (guint j = 0; j < G_N_ELEMENTS(names); j++)
            for (guint k = 0; k < G_N_ELEMENTS(rows[j]) && rows[j][k]; k++)
                g_assert_cmpint(gtk_widget_get_mapped(widget(v, rows[j][k])), ==, i == j);
        int minimum;
        gtk_widget_measure(widget(v, "page"), GTK_ORIENTATION_HORIZONTAL, -1, &minimum, NULL, NULL, NULL);
        g_assert_cmpint(minimum, <=, 360);
        g_assert_null(v->pending);
    }
    g_assert_nonnull(strstr(gtk_widget_get_tooltip_text(widget(v, "gain")), "boosts"));
    g_assert_nonnull(strstr(gtk_widget_get_tooltip_text(widget(v, "limiter-row")), "Input Gain"));
    category(v, "tone");
}

static GtkStack *open_eq(struct view *v, const char *page)
{
    category(v, "tone");
    click(v, "equalizer");
    AdwToolbarView *view = ADW_TOOLBAR_VIEW(adw_dialog_get_child(dialog(v)));
    GtkStack *pages = GTK_STACK(adw_toolbar_view_get_content(view));
    g_assert_cmpstr(gtk_stack_get_visible_child_name(pages), ==, page);
    g_assert_true(adw_dialog_get_can_close(dialog(v)));
    return pages;
}

static GtkGrid *eq_grid(GtkStack *pages)
{
    GtkWidget *child = gtk_stack_get_visible_child(pages);
    GtkWidget *grid = find_control(child, GTK_TYPE_GRID, NULL);
    g_assert_true(GTK_IS_GRID(grid));
    return GTK_GRID(grid);
}

static GtkDropDown *check_curve(GtkStack *pages, guint selected, gboolean custom)
{
    const char *labels[] = { "Flat", "Warm", "Deep Warm", "Bright", "Vocal Clarity", "Bass", "Soft Treble",
                             "V-Shaped", "Custom" };
    GtkWidget *page = gtk_stack_get_visible_child(pages);
    GtkWidget *label = find_control(page, GTK_TYPE_LABEL, "Curve");
    g_assert_nonnull(label);
    GtkDropDown *preset = GTK_DROP_DOWN(gtk_label_get_mnemonic_widget(GTK_LABEL(label)));
    g_assert_true(gtk_widget_is_ancestor(GTK_WIDGET(preset), page));
    GListModel *model = gtk_drop_down_get_model(preset);
    g_assert_cmpuint(g_list_model_get_n_items(model), ==, custom ? 9 : 8);
    for (guint i = 0; i < g_list_model_get_n_items(model); i++)
        g_assert_cmpstr(gtk_string_list_get_string(GTK_STRING_LIST(model), i), ==, labels[i]);
    g_assert_cmpuint(gtk_drop_down_get_selected(preset), ==, selected);
    return preset;
}

static GtkSpinButton *preamp(struct view *v)
{
    GtkLabel *label = GTK_LABEL(find_control(GTK_WIDGET(dialog(v)), GTK_TYPE_LABEL, "Preamp (dB)"));
    GtkWidget *spin = gtk_label_get_mnemonic_widget(label);
    g_assert_true(gtk_widget_get_visible(spin));
    return GTK_SPIN_BUTTON(spin);
}

static GtkCheckButton *combined_preview(struct view *v)
{
    GtkWidget *label = find_control(GTK_WIDGET(dialog(v)), GTK_TYPE_LABEL, "Combined preview");
    g_assert_nonnull(label);
    return GTK_CHECK_BUTTON(gtk_widget_get_ancestor(label, GTK_TYPE_CHECK_BUTTON));
}

static const char parametric[] = "pk:1000:2.75:1";
static const char graphic[] = "pk:31.25:0:1.41421356,pk:62.5:0:1.41421356,pk:125:0:1.41421356,"
    "pk:250:0:1.41421356,pk:500:0:1.41421356,pk:1000:3:1.41421356,pk:2000:3:1.41421356,"
    "pk:4000:0:1.41421356,pk:8000:0:1.41421356,pk:16000:0:1.41421356";

static void release_slider(GtkWidget *scale, gboolean keyboard)
{
    g_autoptr(GListModel) controls = gtk_widget_observe_controllers(scale);
    for (guint i = 0; i < g_list_model_get_n_items(controls); i++) {
        g_autoptr(GtkEventController) ctl = g_list_model_get_item(controls, i);
        if (keyboard && GTK_IS_EVENT_CONTROLLER_KEY(ctl)) {
            g_signal_emit_by_name(ctl, "key-released", GDK_KEY_Up, 0u, 0u);
            return;
        }
        if (!keyboard && GTK_IS_GESTURE_CLICK(ctl)) {
            g_signal_emit_by_name(ctl, "released", 1, 0.0, 0.0);
            return;
        }
    }
    g_assert_not_reached();
}

/* Snapshot only the preview, without the opaque window or slider handles. */
static cairo_surface_t *preview(GtkStack *pages)
{
    GtkWidget *area = find_control(gtk_stack_get_visible_child(pages), GTK_TYPE_DRAWING_AREA, NULL);
    g_assert_nonnull(area);
    g_assert_false(gtk_widget_get_can_target(area));
    int width = gtk_widget_get_width(area), height = gtk_widget_get_height(area);
    g_assert_cmpint(width, >, 0);
    g_assert_cmpint(height, >, 0);
    GtkSnapshot *snapshot = gtk_snapshot_new();
    gtk_widget_snapshot_child(gtk_widget_get_parent(area), area, snapshot);
    g_autoptr(GskRenderNode) node = gtk_snapshot_free_to_node(snapshot);
    g_assert_nonnull(node);
    cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_A8, width, height);
    cairo_t *cr = cairo_create(surface);
    gsk_render_node_draw(node, cr);
    cairo_destroy(cr);
    cairo_surface_flush(surface);
    return surface;
}

/* Sample a nearly flat bass region. Only the solid trace moves with preamp;
 * the dashed reference stays visible even if the solid trace falls off the plot. */
static void check_bass(GtkStack *pages, double gain, double preamp)
{
    cairo_surface_t *surface = preview(pages);
    int height = cairo_image_surface_get_height(surface);
    graphene_point_t zero;
    double scale, limit;
    if (g_str_equal(gtk_stack_get_visible_child_name(pages), "graphic")) {
        GtkWidget *bass = gtk_grid_get_child_at(eq_grid(pages), 0, 0);
        GtkWidget *overlay = gtk_widget_get_parent(GTK_WIDGET(eq_grid(pages)));
        g_assert_true(GTK_IS_OVERLAY(overlay));
        g_assert_cmpint(cairo_image_surface_get_width(surface), ==, gtk_widget_get_width(overlay));
        GdkRectangle rect;
        gtk_range_get_range_rect(GTK_RANGE(bass), &rect);
        g_assert_true(gtk_widget_compute_point(bass, overlay,
            &GRAPHENE_POINT_INIT(rect.x + rect.width / 2., rect.y + rect.height / 2.), &zero));
        limit = 12;
        scale = (rect.height - rect.width) / (2 * limit);
    } else {
        zero = GRAPHENE_POINT_INIT(76, (height - 22) / 2.);
        limit = 24;
        scale = (zero.y - 9) / limit;
        height -= 31; /* Exclude the frequency labels. */
    }
    int solid = 0, dashed = 0;
    for (int x = (int)zero.x - 7; x < (int)zero.x + 7; x++) {
        int primary = 0, secondary = 0;
        for (int y = 0; y < height; y++) {
            unsigned char alpha = cairo_image_surface_get_data(surface)[y * cairo_image_surface_get_stride(surface) + x];
            if (alpha <= 50) /* Ignore the faint zero reference. */
                continue;
            double db = (zero.y - y - 0.5) / scale;
            double tolerance = MAX(0.45, 1.5 / scale);
            if (fabs(db - gain - preamp) < tolerance)
                primary = 1;
            else {
                g_assert_true(preamp < 0 && fabs(db - gain) < tolerance);
                secondary = 1;
            }
        }
        solid += primary;
        dashed += secondary;
    }
    g_assert_cmpint(solid, ==, gain + preamp >= -limit ? 14 : 0);
    g_assert_cmpint(dashed, <, 14);
    g_assert_cmpint(dashed > 0, ==, preamp < 0);
    cairo_surface_destroy(surface);
}

static void check_layers(struct view *v, gboolean fixed, gboolean custom)
{
    g_assert_cmpint(gtk_switch_get_active(GTK_SWITCH(widget(v, "graphic"))), ==, fixed);
    g_assert_cmpint(gtk_switch_get_active(GTK_SWITCH(widget(v, "eq"))), ==, custom);
    g_assert_cmpint(enabled(v->state, "graphic"), ==, fixed);
    g_assert_cmpint(enabled(v->state, "eq"), ==, custom);
    g_assert_cmpstr(field(v->state, "graphic_preset"), ==, "custom");
    g_assert_cmpstr(field(v->state, "graphic_bands"), ==, graphic);
    g_assert_cmpstr(field(v->state, "graphic_preamp_db"), ==, "-4.5");
    g_assert_cmpstr(field(v->state, "bands"), ==, parametric);
    g_assert_cmpstr(field(v->state, "preamp_db"), ==, "-3");
}

static void graphic_editor(struct view *v)
{
    GtkWidget *row = widget(v, "equalizer");
    GtkWidget *fixed = widget(v, "graphic"), *custom = widget(v, "eq");
    g_assert_true(gtk_widget_is_ancestor(fixed, row) && gtk_widget_is_ancestor(custom, row));
    g_assert_false(gtk_widget_is_sensitive(fixed) || gtk_widget_is_sensitive(custom));
    GtkLabel *fixed_label = GTK_LABEL(find_control(widget(v, "graphic-toggle"), GTK_TYPE_LABEL, "10-Band"));
    GtkLabel *custom_label = GTK_LABEL(find_control(widget(v, "eq-toggle"), GTK_TYPE_LABEL, "Parametric"));
    g_assert_true(gtk_label_get_mnemonic_widget(fixed_label) == fixed);
    g_assert_true(gtk_label_get_mnemonic_widget(custom_label) == custom);
    const char *labels[] = { "31.25", "62.5", "125", "250", "500", "1k", "2k", "4k", "8k", "16k" };
    GtkStack *pages = open_eq(v, "graphic");
    adw_dialog_set_content_width(dialog(v), 340);
    GtkGrid *grid = eq_grid(pages);
    gtk_test_widget_wait_for_draw(GTK_WIDGET(grid));
    check_bass(pages, 0, 0);
    AdwWindowTitle *title = ADW_WINDOW_TITLE(find_control(GTK_WIDGET(dialog(v)), ADW_TYPE_WINDOW_TITLE, NULL));
    g_assert_cmpstr(adw_window_title_get_subtitle(title), ==, "Preview assumes 48 kHz");
    g_assert_nonnull(find_control(GTK_WIDGET(dialog(v)), GTK_TYPE_LABEL, "Solid: with preamp  ·  Dashed: without preamp"));
    g_assert_true(gtk_grid_get_column_homogeneous(grid));
    g_assert_cmpint(gtk_widget_get_direction(GTK_WIDGET(grid)), ==, GTK_TEXT_DIR_LTR);
    GtkScrolledWindow *scroll = GTK_SCROLLED_WINDOW(gtk_widget_get_ancestor(GTK_WIDGET(grid), GTK_TYPE_SCROLLED_WINDOW));
    GtkDropDown *preset = check_curve(pages, 0, FALSE);
    g_assert_false(gtk_widget_is_ancestor(GTK_WIDGET(preset), GTK_WIDGET(scroll)));
    g_assert_true(gtk_widget_is_sensitive(GTK_WIDGET(preset)));
    g_assert_cmpstr(field(v->state, "graphic_preset"), ==, "");
    g_assert_null(v->pending);
    GtkAdjustment *x = gtk_scrolled_window_get_hadjustment(scroll);
    g_assert_cmpfloat(gtk_adjustment_get_upper(x), >, gtk_adjustment_get_page_size(x));
    g_assert_null(gtk_grid_get_child_at(grid, 10, 0));
    for (int i = 0; i < 10; i++) {
        GtkWidget *scale = gtk_grid_get_child_at(grid, i, 0);
        GtkLabel *label = GTK_LABEL(gtk_grid_get_child_at(grid, i, 1));
        g_assert_cmpstr(gtk_label_get_text(label), ==, labels[i]);
        g_assert_true(GTK_IS_SCALE(scale));
        g_assert_cmpint(gtk_orientable_get_orientation(GTK_ORIENTABLE(scale)), ==, GTK_ORIENTATION_VERTICAL);
        g_assert_true(gtk_range_get_inverted(GTK_RANGE(scale)));
        GtkAdjustment *a = gtk_range_get_adjustment(GTK_RANGE(scale));
        g_assert_cmpfloat(gtk_adjustment_get_lower(a), ==, -12);
        g_assert_cmpfloat(gtk_adjustment_get_upper(a), ==, 12);
        g_assert_cmpfloat(gtk_adjustment_get_step_increment(a), ==, 0.1);
        g_assert_cmpfloat(gtk_adjustment_get_value(a), ==, 0);
        g_autofree char *description = g_strdup_printf("%g Hz gain in decibels", 31.25 * (1 << i));
        gtk_test_accessible_assert_property(scale, GTK_ACCESSIBLE_PROPERTY_LABEL, description);
        gtk_test_accessible_assert_property(scale, GTK_ACCESSIBLE_PROPERTY_VALUE_TEXT, "0.0 dB");
        g_autoptr(GListModel) controllers = gtk_widget_observe_controllers(scale);
        for (guint j = 0; j < g_list_model_get_n_items(controllers); j++) {
            g_autoptr(GtkEventController) ctl = g_list_model_get_item(controllers, j);
            if (GTK_IS_EVENT_CONTROLLER_SCROLL(ctl))
                g_assert_cmpint(gtk_event_controller_get_propagation_phase(ctl), ==, GTK_PHASE_NONE);
        }
        g_assert_true(i ? gtk_widget_child_focus(GTK_WIDGET(grid), GTK_DIR_TAB_FORWARD) : gtk_widget_grab_focus(scale));
        g_assert_true(gtk_root_get_focus(GTK_ROOT(v->window)) == scale);
    }
    GtkWidget *bass = gtk_grid_get_child_at(grid, 0, 0);
    g_assert_null(adw_dialog_get_default_widget(dialog(v)));
    g_assert_false(gtk_widget_get_visible(find_control(GTK_WIDGET(dialog(v)), GTK_TYPE_BUTTON, "_Apply")));
    gtk_range_set_value(GTK_RANGE(bass), 3);
    gtk_range_set_value(GTK_RANGE(bass), 0);
    release_slider(bass, FALSE);
    g_assert_null(v->pending);
    g_assert_cmpstr(field(v->state, "graphic_bands"), ==, "");
    check_curve(pages, 0, FALSE);
    g_assert_false(gtk_widget_is_sensitive(GTK_WIDGET(combined_preview(v))));
    gtk_widget_set_state_flags(bass, GTK_STATE_FLAG_PRELIGHT, FALSE);
    gtk_range_set_value(GTK_RANGE(bass), -2.36);
    g_assert_cmpfloat(gtk_range_get_value(GTK_RANGE(bass)), ==, -2.4);
    gtk_test_accessible_assert_property(bass, GTK_ACCESSIBLE_PROPERTY_VALUE_TEXT, "−2.4 dB");
    GtkPopover *hint = GTK_POPOVER(find_control(bass, GTK_TYPE_POPOVER, NULL));
    g_assert_nonnull(hint);
    g_assert_false(gtk_widget_get_can_target(GTK_WIDGET(hint)));
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(gtk_popover_get_child(hint))), ==, "−2.4 dB");
    gtk_widget_unset_state_flags(bass, GTK_STATE_FLAG_PRELIGHT);
    check_bass(pages, -2.4, 0);
    release_slider(bass, TRUE);
    g_assert_null(v->pending);
    release_slider(bass, FALSE);
    g_assert_cmpstr(v->pending, ==, "graphic");
    check_curve(pages, 8, TRUE);
    settle(v);
    g_assert_cmpstr(field(v->state, "graphic_preset"), ==, "custom");
    g_assert_true(g_str_has_prefix(field(v->state, "graphic_bands"), "pk:31.25:-2.4:"));
    g_assert_null(find_control(widget(v, "overlay"), GTK_TYPE_LABEL, "tonewoodctl: note:"));
    g_assert_nonnull(find_control(GTK_WIDGET(dialog(v)), GTK_TYPE_LABEL, "Boosts can clip."));
    g_assert_true(enabled(v->state, "graphic"));
    g_assert_true(gtk_widget_is_sensitive(fixed));
    g_assert_false(gtk_widget_is_sensitive(custom));
    g_assert_cmpstr(field(v->state, "bands"), ==, "");
    g_assert_cmpstr(adw_preferences_group_get_description(ADW_PREFERENCES_GROUP(widget(v, "effects"))), ==,
                    "Lower Input Gain in Levels to leave room for boosts.");
    g_assert_true(eq_grid(pages) == grid);
    release_slider(bass, FALSE);
    g_assert_null(v->pending);
    gtk_editable_set_text(GTK_EDITABLE(preamp(v)), "-24");
    g_assert_null(v->pending);
    gtk_spin_button_update(preamp(v));
    settle(v);
    g_assert_cmpstr(field(v->state, "graphic_preamp_db"), ==, "-24");
    check_bass(pages, -2.4, -24);
    g_assert_false(enabled(v->state, "trim"));
    g_assert_null(find_control(widget(v, "overlay"), GTK_TYPE_LABEL, "tonewoodctl: note:"));
    g_signal_emit_by_name(find_control(GTK_WIDGET(dialog(v)), GTK_TYPE_BUTTON, "Reset"), "clicked");
    g_assert_cmpstr(v->pending, ==, "graphic");
    g_assert_true(g_str_has_prefix(v->edit_sent, "0@pk:31.25:0:"));
    g_assert_null(v->edit_next[EDIT_GRAPHIC]);
    settle(v);
    g_assert_cmpfloat(gtk_range_get_value(GTK_RANGE(bass)), ==, 0);
    g_assert_cmpfloat(gtk_spin_button_get_value(preamp(v)), ==, 0);
    GtkWidget *mid = gtk_grid_get_child_at(grid, 5, 0);
    g_signal_emit_by_name(mid, "move-slider", GTK_SCROLL_STEP_UP);
    g_assert_cmpfloat(gtk_range_get_value(GTK_RANGE(mid)), ==, 0.1);
    g_signal_emit_by_name(mid, "move-slider", GTK_SCROLL_STEP_UP);
    g_assert_null(v->pending);
    release_slider(mid, TRUE);
    g_assert_cmpstr(v->pending, ==, "graphic");
    g_assert_nonnull(strstr(v->edit_sent, "pk:1000:0.2:"));
    gtk_range_set_value(GTK_RANGE(mid), 2.96);
    gtk_test_accessible_assert_property(mid, GTK_ACCESSIBLE_PROPERTY_VALUE_TEXT, "+3.0 dB");
    g_assert_null(v->edit_next[EDIT_GRAPHIC]);
    gtk_spin_button_set_value(preamp(v), -4);
    g_assert_nonnull(strstr(v->edit_next[EDIT_GRAPHIC], "pk:1000:0.2:"));
    release_slider(mid, FALSE);
    g_assert_nonnull(strstr(v->edit_next[EDIT_GRAPHIC], "pk:1000:3:"));
    gtk_spin_button_set_value(preamp(v), -4.5);
    g_assert_true(g_str_has_prefix(v->edit_next[EDIT_GRAPHIC], "-4.5@"));
    g_assert_false(gtk_widget_is_sensitive(GTK_WIDGET(preset)));
    settle(v);
    g_assert_true(gtk_widget_is_sensitive(GTK_WIDGET(preset)));
    g_assert_nonnull(strstr(field(v->state, "graphic_bands"), "pk:1000:3:"));
    g_assert_cmpstr(field(v->state, "graphic_preamp_db"), ==, "-4.5");
    check_bass(pages, 0, -4.5);
    GtkSpinButton *fixed_db = preamp(v);
    gtk_stack_set_visible_child_name(pages, "parametric");
    GtkGrid *table = eq_grid(pages);
    g_assert_null(gtk_grid_get_child_at(table, 0, 2));
    g_assert_true(gtk_widget_is_sensitive(GTK_WIDGET(combined_preview(v))));
    GtkSpinButton *gain = GTK_SPIN_BUTTON(gtk_grid_get_child_at(table, 2, 1));
    g_assert_true(preamp(v) != fixed_db);
    g_assert_cmpfloat(gtk_spin_button_get_value(preamp(v)), ==, 0);
    gtk_test_widget_wait_for_draw(GTK_WIDGET(table));
    check_bass(pages, 0, 0);
    gtk_spin_button_set_value(preamp(v), -6);
    check_bass(pages, 0, -6);
    gtk_spin_button_set_value(gain, 4);
    g_assert_false(adw_dialog_get_can_close(dialog(v)));
    g_signal_emit_by_name(find_control(GTK_WIDGET(dialog(v)), GTK_TYPE_BUTTON, "Reset"), "clicked");
    g_assert_true(adw_dialog_get_can_close(dialog(v)));
    g_assert_cmpfloat(gtk_spin_button_get_value(gain), ==, 0);
    g_assert_cmpfloat(gtk_spin_button_get_value(preamp(v)), ==, 0);
    gtk_spin_button_set_value(gain, 2.75);
    gtk_spin_button_set_value(preamp(v), -3);
    gtk_stack_set_visible_child_name(pages, "graphic");
    g_assert_null(adw_dialog_get_default_widget(dialog(v)));
    g_assert_null(find_control(GTK_WIDGET(dialog(v)), GTK_TYPE_BUTTON, "Replace Filters"));
    g_assert_true(eq_grid(pages) == grid && preamp(v) == fixed_db);
    g_assert_cmpfloat(gtk_spin_button_get_value(fixed_db), ==, -4.5);
    g_assert_cmpfloat(gtk_range_get_value(GTK_RANGE(mid)), ==, 3);
    GtkWidget *treble = gtk_grid_get_child_at(grid, 6, 0);
    release_slider(treble, FALSE);
    g_assert_null(v->pending);

    /* Both completed gestures survive closing via Apply, even while the first
     * release is still in flight. Neither may consume the other tab's draft. */
    gtk_range_set_value(GTK_RANGE(treble), 1);
    release_slider(treble, FALSE);
    gtk_range_set_value(GTK_RANGE(treble), 3);
    release_slider(treble, FALSE);
    gtk_stack_set_visible_child_name(pages, "parametric");
    g_assert_true(eq_grid(pages) == table);
    g_assert_cmpfloat(gtk_spin_button_get_value(preamp(v)), ==, -3);
    g_assert_cmpfloat(gtk_spin_button_get_value(gain), ==, 2.75);
    g_signal_emit_by_name(adw_dialog_get_default_widget(dialog(v)), "clicked");
    g_assert_cmpstr(v->pending, ==, "graphic");
    g_assert_nonnull(strstr(v->edit_sent, "pk:2000:1:"));
    g_autofree char *queued = g_strconcat("-4.5@", graphic, NULL);
    g_assert_cmpstr(v->edit_next[EDIT_GRAPHIC], ==, queued);
    g_assert_cmpstr(v->edit_next[EDIT_EQ], ==, "-3@pk:1000:2.75:1");
    g_assert_null(v->edit_next[EDIT_STEREO]);
    settle(v);
    check_layers(v, TRUE, TRUE);
    g_assert_true(gtk_widget_is_sensitive(custom));
    g_assert_null(adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(v->window)));
}

static guint plot_hash(GtkStack *pages)
{
    cairo_surface_t *surface = preview(pages);
    GBytes *image = g_bytes_new_static(cairo_image_surface_get_data(surface),
        cairo_image_surface_get_stride(surface) * cairo_image_surface_get_height(surface));
    guint hash = g_bytes_hash(image);
    g_bytes_unref(image);
    cairo_surface_destroy(surface);
    return hash;
}

static void layer_controls(struct view *v)
{
    GtkSwitch *fixed = GTK_SWITCH(widget(v, "graphic")), *custom = GTK_SWITCH(widget(v, "eq"));
    gtk_switch_set_active(fixed, FALSE);
    g_assert_cmpstr(v->pending, ==, "graphic");
    settle(v);
    check_layers(v, FALSE, TRUE);
    GtkStack *pages = open_eq(v, "parametric");
    g_assert_false(gtk_widget_is_sensitive(GTK_WIDGET(combined_preview(v))));
    GtkWidget *add = find_control(GTK_WIDGET(dialog(v)), GTK_TYPE_BUTTON, "Add Band");
    g_signal_emit_by_name(add, "clicked");
    g_assert_false(adw_dialog_get_can_close(dialog(v)));
    g_signal_emit_by_name(gtk_grid_get_child_at(eq_grid(pages), 4, 2), "clicked");
    g_assert_true(adw_dialog_get_can_close(dialog(v)));
    GtkSpinButton *db = preamp(v);
    gtk_editable_set_text(GTK_EDITABLE(db), "-8");
    g_assert_false(adw_dialog_get_can_close(dialog(v)));
    g_assert_cmpfloat(gtk_spin_button_get_value(db), ==, -3);
    g_assert_false(adw_dialog_close(dialog(v)));
    g_assert_nonnull(find_control(GTK_WIDGET(dialog(v)), GTK_TYPE_LABEL, "Apply or discard"));
    gtk_editable_set_text(GTK_EDITABLE(db), "-3");
    g_assert_true(adw_dialog_get_can_close(dialog(v)));
    g_assert_true(adw_dialog_close(dialog(v)));
    g_assert_null(v->pending);
    gtk_switch_set_active(custom, FALSE);
    g_assert_cmpstr(v->pending, ==, "eq");
    settle(v);
    check_layers(v, FALSE, FALSE);
    gtk_switch_set_active(fixed, TRUE);
    settle(v);
    check_layers(v, TRUE, FALSE);
    gtk_switch_set_active(custom, TRUE);
    settle(v);
    check_layers(v, TRUE, TRUE);

    pages = open_eq(v, "graphic");
    gtk_test_widget_wait_for_draw(GTK_WIDGET(eq_grid(pages)));
    GtkCheckButton *combined = combined_preview(v);
    g_assert_false(gtk_check_button_get_active(combined));
    g_assert_true(gtk_widget_is_sensitive(GTK_WIDGET(combined)));
    check_bass(pages, 0, -4.5);
    gtk_check_button_set_active(combined, TRUE);
    check_bass(pages, 0, -7.5);
    gtk_stack_set_visible_child_name(pages, "parametric");
    GtkGrid *table = eq_grid(pages);
    gtk_drop_down_set_selected(GTK_DROP_DOWN(gtk_grid_get_child_at(table, 0, 1)), LOW_SHELF);
    g_assert_false(adw_dialog_get_can_close(dialog(v)));
    gtk_spin_button_set_value(preamp(v), -9);
    gtk_test_widget_wait_for_draw(GTK_WIDGET(table));
    guint before = plot_hash(pages);
    gtk_stack_set_visible_child_name(pages, "graphic");
    gtk_test_widget_wait_for_draw(GTK_WIDGET(eq_grid(pages)));
    check_bass(pages, 0, -7.5); /* Not the hidden low shelf or its -9 dB draft. */
    g_assert_null(v->pending);
    gtk_spin_button_set_value(preamp(v), -5);
    gtk_stack_set_visible_child_name(pages, "parametric");
    settle(v);
    g_assert_true(eq_grid(pages) == table);
    gtk_test_widget_wait_for_draw(GTK_WIDGET(table));
    g_assert_cmpuint(plot_hash(pages), !=, before); /* The hidden graphic release was confirmed. */
    g_assert_cmpfloat(gtk_spin_button_get_value(preamp(v)), ==, -9);
    g_assert_cmpstr(field(v->state, "graphic_preamp_db"), ==, "-5");
    g_assert_cmpstr(field(v->state, "preamp_db"), ==, "-3");
    gtk_stack_set_visible_child_name(pages, "graphic");
    gtk_spin_button_set_value(preamp(v), -4.5);
    AdwDialog *editor = dialog(v);
    GtkWidget *manual = gtk_stack_get_child_by_name(pages, "parametric");
    g_assert_cmpstr(gtk_stack_page_get_title(gtk_stack_get_page(pages, manual)), ==, "Parametric (Edited)");
    g_signal_emit_by_name(find_control(GTK_WIDGET(editor), GTK_TYPE_BUTTON, "_Close"), "clicked");
    g_assert_true(dialog(v) == editor);
    g_assert_true(gtk_stack_get_visible_child(pages) == manual);
    GtkWidget *review = find_control(GTK_WIDGET(editor), GTK_TYPE_LABEL, "Apply or discard");
    g_assert_nonnull(review);
    int minimum;
    gtk_widget_measure(review, GTK_ORIENTATION_HORIZONTAL, -1, &minimum, NULL, NULL, NULL);
    g_assert_cmpint(minimum, <=, 360);
    GtkWidget *tabs = find_control(GTK_WIDGET(editor), GTK_TYPE_STACK_SWITCHER, NULL);
    gtk_widget_measure(tabs, GTK_ORIENTATION_HORIZONTAL, -1, &minimum, NULL, NULL, NULL);
    g_assert_cmpint(minimum, <=, 360);
    settle(v);
    g_assert_cmpfloat(gtk_spin_button_get_value(preamp(v)), ==, -9);
    gtk_stack_set_visible_child_name(pages, "graphic");
    invoke(v, "quit", NULL);
    g_assert_true(dialog(v) == editor);
    g_assert_true(gtk_stack_get_visible_child(pages) == manual);
    g_signal_emit_by_name(find_control(GTK_WIDGET(editor), GTK_TYPE_BUTTON, "_Discard"), "clicked");
    g_assert_null(adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(v->window)));
    g_assert_null(v->pending);
    check_layers(v, TRUE, TRUE);
}

static void parametric_preview(struct view *v)
{
    GtkStack *pages = open_eq(v, "graphic");
    gtk_stack_set_visible_child_name(pages, "parametric");
    GtkGrid *grid = eq_grid(pages);
    gtk_test_widget_wait_for_draw(GTK_WIDGET(grid));
    guint original = plot_hash(pages);
    GtkSpinButton *hz = GTK_SPIN_BUTTON(gtk_grid_get_child_at(grid, 1, 1));
    gtk_editable_set_text(GTK_EDITABLE(hz), "12");
    gtk_spin_button_set_value(preamp(v), -5);
    guint shifted = plot_hash(pages);
    g_assert_cmpuint(shifted, !=, original);
    g_assert_cmpstr(gtk_editable_get_text(GTK_EDITABLE(hz)), ==, "12");
    g_assert_cmpfloat(gtk_spin_button_get_value(hz), ==, 120);
    gtk_spin_button_set_value(hz, 1200);
    guint moved = plot_hash(pages);
    g_assert_cmpuint(moved, !=, shifted);
    gtk_drop_down_set_selected(GTK_DROP_DOWN(gtk_grid_get_child_at(grid, 0, 1)), HIGH_SHELF);
    guint shelf = plot_hash(pages);
    g_assert_cmpuint(shelf, !=, moved);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(gtk_grid_get_child_at(grid, 3, 1)), 5);
    guint sharp = plot_hash(pages);
    g_assert_cmpuint(sharp, !=, shelf);
    g_signal_emit_by_name(gtk_grid_get_child_at(grid, 4, 1), "clicked");
    guint removed = plot_hash(pages);
    g_assert_cmpuint(removed, !=, sharp);
    GtkWidget *add = find_control(GTK_WIDGET(dialog(v)), GTK_TYPE_BUTTON, "Add Band");
    for (int i = 10; i <= 32; i++) {
        g_assert_true(gtk_widget_is_sensitive(add));
        g_signal_emit_by_name(add, "clicked");
        gtk_spin_button_set_value(GTK_SPIN_BUTTON(gtk_grid_get_child_at(grid, 2, i)), 0.1);
    }
    g_assert_false(gtk_widget_is_sensitive(add));
    guint full = plot_hash(pages);
    g_assert_cmpuint(full, !=, removed);
    gtk_check_button_set_active(combined_preview(v), TRUE);
    g_assert_cmpuint(plot_hash(pages), !=, full); /* 32 draft bands plus all ten imported peaks. */
    g_assert_null(v->pending);
    adw_dialog_force_close(dialog(v));
}

static void extended_filters(struct view *v)
{
    const int rates[] = { 44100, 48000 };
    for (guint i = 0; i < G_N_ELEMENTS(rates); i++) {
        struct response r = { .rate = rates[i] };
        response_add(&r, HIGH_PASS, 25, 0, sqrt(.5));
        g_assert_cmpfloat_with_epsilon(response_db(&r, 25), -3.0103, .0001);
        g_assert_cmpfloat(response_db(&r, 10), <, -15);
        response_add(&r, LOW_PASS, 16000, 0, sqrt(.5));
        g_assert_cmpfloat_with_epsilon(response_db(&r, 16000), -3.0103, .0001);
        g_assert_cmpfloat(response_db(&r, 20000), <, -13);
        response_add(&r, NOTCH, 50, 0, 10);
        g_assert_true(isfinite(response_db(&r, 50)) && response_db(&r, 50) < -24);
        g_assert_cmpfloat(response_db(&r, 60), >, -1);
    }
    GtkStack *pages = open_eq(v, "graphic");
    gtk_stack_set_visible_child_name(pages, "parametric");
    GtkGrid *grid = eq_grid(pages);
    const enum shape types[] = { HIGH_PASS, LOW_PASS, NOTCH };
    const double frequencies[] = { 25, 16000, 50 };
    for (int i = 0; i < 3; i++) {
        GtkDropDown *type = GTK_DROP_DOWN(gtk_grid_get_child_at(grid, 0, i + 1));
        GtkSpinButton *q = GTK_SPIN_BUTTON(gtk_grid_get_child_at(grid, 3, i + 1));
        gtk_drop_down_set_selected(type, NOTCH);
        gtk_drop_down_set_selected(type, types[i]);
        g_assert_false(gtk_widget_get_visible(gtk_grid_get_child_at(grid, 2, i + 1)));
        g_assert_cmpfloat_with_epsilon(gtk_spin_button_get_value(q), i == 2 ? 10 : sqrt(.5), 1e-8);
        gtk_spin_button_set_value(GTK_SPIN_BUTTON(gtk_grid_get_child_at(grid, 1, i + 1)), frequencies[i]);
    }
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(gtk_grid_get_child_at(grid, 3, 3)), 12.5);
    accept(v, NULL);
    g_assert_true(g_str_has_prefix(field(v->state, "bands"), "hp:25:0:0.70710678,lp:16000:0:0.70710678,no:50:0:12.5,"));
    pages = open_eq(v, "graphic");
    gtk_test_widget_wait_for_draw(GTK_WIDGET(eq_grid(pages)));
    guint flat = plot_hash(pages);
    gtk_check_button_set_active(combined_preview(v), TRUE);
    g_assert_cmpuint(plot_hash(pages), !=, flat);
    gtk_stack_set_visible_child_name(pages, "parametric");
    grid = eq_grid(pages);
    g_assert_cmpfloat(gtk_spin_button_get_value(GTK_SPIN_BUTTON(gtk_grid_get_child_at(grid, 3, 3))), ==, 12.5);
    g_signal_emit_by_name(find_control(GTK_WIDGET(dialog(v)), GTK_TYPE_BUTTON, "Reset"), "clicked");
    for (int i = 1; i <= 3; i++) {
        g_assert_cmpuint(gtk_drop_down_get_selected(GTK_DROP_DOWN(gtk_grid_get_child_at(grid, 0, i))), ==, PEAK);
        g_assert_true(gtk_widget_get_visible(gtk_grid_get_child_at(grid, 2, i)));
    }
    accept(v, NULL);
    g_assert_true(g_str_has_prefix(field(v->state, "bands"), "pk:25:0:0.70710678,pk:16000:0:0.70710678,pk:50:0:12.5,"));
    g_assert_cmpstr(field(v->state, "preamp_db"), ==, "0");
}

static void choose_file(struct view *v, GtkWidget *button, const char *path)
{
    g_assert_true(gtk_widget_is_sensitive(button));
    picked = path;
    if (GTK_IS_BUTTON(button)) g_signal_emit_by_name(button, "clicked");
    else g_assert_true(gtk_widget_activate(button));
    g_assert_true(v->picking);
    invoke(v, "refresh", NULL);
    g_assert_true(v->dirty);
    g_assert_null(v->pending);
    while (v->picking) g_main_context_iteration(NULL, TRUE);
    g_assert_cmpint(v->pending != NULL, ==, path != NULL);
    settle(v);
}

static void select_curve(struct view *v, GtkStack *pages, guint index, const char *id)
{
    GtkDropDown *preset = GTK_DROP_DOWN(find_control(gtk_stack_get_visible_child(pages), GTK_TYPE_DROP_DOWN, NULL));
    GtkGrid *grid = eq_grid(pages);
    GtkWidget *reset = find_control(GTK_WIDGET(dialog(v)), GTK_TYPE_BUTTON, "Reset");
    g_assert_true(gtk_widget_is_sensitive(GTK_WIDGET(preset)));
    gtk_drop_down_set_selected(preset, index);
    g_assert_cmpstr(v->pending, ==, "graphic");
    g_assert_false(gtk_widget_is_sensitive(GTK_WIDGET(preset)));
    g_assert_false(gtk_widget_is_sensitive(GTK_WIDGET(grid)));
    g_assert_false(gtk_widget_is_sensitive(GTK_WIDGET(preamp(v))));
    g_assert_false(gtk_widget_is_sensitive(reset));
    if (g_str_equal(id, "custom")) {
        gtk_stack_set_visible_child_name(pages, "parametric");
        g_assert_true(gtk_widget_is_sensitive(reset));
        g_assert_true(gtk_widget_is_sensitive(GTK_WIDGET(preamp(v))));
    }
    while (v->pending) {
        g_assert_cmpstr(v->edit_sent, ==, id);
        g_assert_null(v->edit_next[EDIT_GRAPHIC]);
        g_assert_null(v->edit_next[EDIT_EQ]);
        g_main_context_iteration(NULL, TRUE);
    }
    g_assert_true(dialog(v) == v->editor);
    g_assert_true(enabled(v->state, "graphic"));
    g_assert_cmpstr(field(v->state, "graphic_preset"), ==, id);
    gtk_stack_set_visible_child_name(pages, "graphic");
    g_assert_true(check_curve(pages, index, TRUE) == preset);
    g_assert_true(gtk_widget_is_sensitive(GTK_WIDGET(preset)));
    g_assert_true(gtk_widget_is_sensitive(GTK_WIDGET(grid)));
    g_assert_true(gtk_widget_is_sensitive(GTK_WIDGET(preamp(v))));
    g_assert_true(gtk_widget_is_sensitive(reset));
    g_assert_cmpfloat(gtk_spin_button_get_value(preamp(v)), ==, g_ascii_strtod(field(v->state, "graphic_preamp_db"), NULL));
    g_autoptr(GString) shown = g_string_new(NULL);
    graphic_append(grid, shown);
    g_assert_cmpstr(shown->str, ==, field(v->state, "graphic_bands"));
    release_slider(gtk_grid_get_child_at(grid, 0, 0), FALSE);
    g_assert_null(v->pending);
}

static void graphic_presets(struct view *v)
{
    const char *ids[] = { "flat", "warm", "deep-warm", "bright", "vocal-clarity", "bass", "soft-treble", "v-shaped" };
    GtkStack *pages = open_eq(v, "graphic");
    check_curve(pages, 8, TRUE);
    for (guint i = G_N_ELEMENTS(ids); i > 0; i--) {
        select_curve(v, pages, i - 1, ids[i - 1]);
        g_assert_cmpstr(field(v->state, "graphic_custom_bands"), ==, graphic);
        g_assert_cmpstr(field(v->state, "graphic_custom_preamp_db"), ==, "-4.5");
        g_assert_cmpfloat(gtk_spin_button_get_value(preamp(v)), ==, 0);
        g_assert_true(enabled(v->state, "bypass") && enabled(v->state, "trim") && enabled(v->state, "eq"));
    }
    select_curve(v, pages, 1, "warm");
    g_signal_emit_by_name(find_control(GTK_WIDGET(dialog(v)), GTK_TYPE_BUTTON, "Reset"), "clicked");
    g_assert_cmpstr(v->edit_sent, ==, "flat");
    settle(v);
    check_curve(pages, 0, TRUE);
    g_assert_cmpstr(field(v->state, "graphic_custom_bands"), ==, graphic);
    g_assert_cmpstr(field(v->state, "graphic_custom_preamp_db"), ==, "-4.5");
    /* The preamp uses the confirmed curve, not the grid from when the dialog opened.
     * Its confirmation must not reset a newer drag that hasn't been released yet. */
    g_autofree char *spec = g_strconcat("-5@", field(v->state, "graphic_bands"), NULL);
    gtk_spin_button_set_value(preamp(v), -5);
    g_assert_cmpstr(v->edit_sent, ==, spec);
    check_curve(pages, 8, TRUE);
    GtkWidget *bass = gtk_grid_get_child_at(eq_grid(pages), 0, 0);
    gtk_range_set_value(GTK_RANGE(bass), -11.9);
    settle(v);
    g_assert_cmpstr(field(v->state, "graphic_preset"), ==, "custom");
    g_assert_cmpstr(field(v->state, "graphic_bands"), ==, strchr(spec, '@') + 1);
    g_assert_cmpfloat(gtk_range_get_value(GTK_RANGE(bass)), ==, -11.9);
    release_slider(bass, FALSE);
    g_assert_true(g_str_has_prefix(v->edit_sent, "-5@pk:31.25:-11.9:"));
    adw_dialog_force_close(dialog(v));
    settle(v);
    g_assert_true(g_str_has_prefix(field(v->state, "graphic_bands"), "pk:31.25:-11.9:"));
}

static void imports(struct view *v)
{
    GtkWidget *import = widget(v, "import-eq");
    g_assert_true(gtk_widget_is_ancestor(import, widget(v, "equalizer")));
    choose_file(v, import, NULL);
    check_layers(v, TRUE, TRUE);
    g_assert_true(g_file_set_contents("/tmp/invalid.txt", "# profile\nPreamp: -3 dB\nFilter 1: ON NO Fc 50 Hz\n", -1, NULL));
    choose_file(v, import, "/tmp/invalid.txt");
    const char *error = adw_alert_dialog_get_body(ADW_ALERT_DIALOG(dialog(v)));
    g_assert_nonnull(strstr(error, "AutoEQ line 3: notch needs an explicit Q"));
    g_assert_null(strchr(error, '\n'));
    adw_dialog_force_close(dialog(v));
    check_layers(v, TRUE, TRUE);
    graphic_presets(v);
    choose_file(v, import, "/tmp/graphic.txt");
    g_assert_null(adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(v->window)));
    g_assert_cmpstr(field(v->state, "bands"), ==, parametric);
    g_assert_cmpstr(field(v->state, "preamp_db"), ==, "-3");
    g_assert_true(enabled(v->state, "eq") && enabled(v->state, "graphic"));
    g_autofree char *bands = g_strdup(field(v->state, "graphic_bands"));
    g_assert_true(g_str_has_prefix(bands, "pk:31:1.5:1.41,pk:62:2:1.41,"));
    g_autofree char *db = g_strdup(field(v->state, "graphic_preamp_db"));
    g_assert_cmpfloat_with_epsilon(g_ascii_strtod(db, NULL), -5.4, 1e-6);
    GtkStack *pages = open_eq(v, "graphic");
    g_assert_null(find_control(GTK_WIDGET(dialog(v)), GTK_TYPE_BUTTON, "Import…"));
    gtk_stack_set_visible_child_name(pages, "parametric");
    g_assert_cmpfloat(gtk_spin_button_get_value(preamp(v)), ==, -3);
    g_assert_cmpfloat(gtk_spin_button_get_value(GTK_SPIN_BUTTON(gtk_grid_get_child_at(eq_grid(pages), 2, 1))), ==, 2.75);
    gtk_stack_set_visible_child_name(pages, "graphic");
    check_curve(pages, 8, TRUE);
    select_curve(v, pages, 1, "warm");
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(gtk_grid_get_child_at(eq_grid(pages), 0, 1))), ==, "31.25");
    gtk_test_accessible_assert_property(gtk_grid_get_child_at(eq_grid(pages), 0, 0), GTK_ACCESSIBLE_PROPERTY_LABEL,
                                        "31.25 Hz gain in decibels");
    g_assert_cmpstr(field(v->state, "graphic_custom_bands"), ==, bands);
    g_assert_cmpstr(field(v->state, "graphic_custom_preamp_db"), ==, db);
    adw_dialog_force_close(dialog(v));
    gtk_switch_set_active(GTK_SWITCH(widget(v, "graphic")), FALSE);
    settle(v);
    pages = open_eq(v, "parametric");
    gtk_spin_button_set_value(preamp(v), -9);
    GtkSpinButton *draft = GTK_SPIN_BUTTON(gtk_grid_get_child_at(eq_grid(pages), 2, 1));
    gtk_spin_button_set_value(draft, 5);
    gtk_stack_set_visible_child_name(pages, "graphic");
    check_curve(pages, 1, TRUE);
    g_assert_false(enabled(v->state, "graphic"));
    g_assert_null(v->pending);
    select_curve(v, pages, 8, "custom");
    g_assert_cmpstr(field(v->state, "graphic_bands"), ==, bands);
    g_assert_cmpstr(field(v->state, "graphic_preamp_db"), ==, db);
    g_assert_cmpstr(field(v->state, "bands"), ==, parametric);
    g_assert_cmpstr(field(v->state, "preamp_db"), ==, "-3");
    gtk_stack_set_visible_child_name(pages, "parametric");
    g_assert_cmpfloat(gtk_spin_button_get_value(preamp(v)), ==, -9);
    g_assert_cmpfloat(gtk_spin_button_get_value(draft), ==, 5);
    gtk_stack_set_visible_child_name(pages, "graphic");
    GtkGrid *grid = eq_grid(pages);
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(gtk_grid_get_child_at(grid, 0, 1))), ==, "31");
    GtkWidget *bass = gtk_grid_get_child_at(grid, 0, 0);
    gtk_test_accessible_assert_property(bass, GTK_ACCESSIBLE_PROPERTY_LABEL, "31 Hz gain in decibels");
    struct response r = { .rate = 48000 };
    graphic_response(grid, &r);
    g_assert_cmpint(r.count, ==, 10);
    g_assert_cmpfloat(r.bands[0].q, ==, 1.41);
    g_assert_cmpfloat_with_epsilon(r.bands[1].centre, tan(G_PI * 62 / r.rate), 1e-12);
    gtk_range_set_value(GTK_RANGE(bass), 1.2);
    release_slider(bass, FALSE);
    settle(v);
    adw_dialog_force_close(dialog(v));
    g_autofree char *edited = g_strconcat("pk:31:1.2:1.41", strchr(bands, ','), NULL);
    g_assert_cmpstr(field(v->state, "graphic_bands"), ==, edited);
    g_assert_cmpstr(field(v->state, "graphic_preamp_db"), ==, db);
    g_assert_true(enabled(v->state, "bypass"));

    gtk_switch_set_active(GTK_SWITCH(widget(v, "graphic")), FALSE);
    settle(v);
    choose_file(v, import, "/tmp/parametric.txt");
    g_assert_true(enabled(v->state, "eq"));
    g_assert_false(enabled(v->state, "graphic"));
    g_assert_cmpstr(field(v->state, "graphic_bands"), ==, edited);
    g_assert_cmpstr(field(v->state, "graphic_preamp_db"), ==, db);
    g_autofree char *original = g_strdup(field(v->state, "bands"));
    g_assert_true(g_str_has_prefix(original, "ls:120:-3.5:0.70,"));
    pages = open_eq(v, "parametric");
    gtk_stack_set_visible_child_name(pages, "graphic");
    g_assert_null(adw_dialog_get_default_widget(dialog(v)));
    g_assert_null(find_control(GTK_WIDGET(dialog(v)), GTK_TYPE_BUTTON, "Replace Filters"));
    g_assert_cmpfloat_with_epsilon(gtk_spin_button_get_value(preamp(v)), -5.4, 1e-6);
    g_assert_cmpfloat(gtk_range_get_value(GTK_RANGE(gtk_grid_get_child_at(eq_grid(pages), 0, 0))), ==, 1.2);
    gtk_stack_set_visible_child_name(pages, "parametric");
    g_assert_cmpfloat(gtk_spin_button_get_value(preamp(v)), ==, -7);
    gtk_test_widget_wait_for_draw(GTK_WIDGET(eq_grid(pages)));
    g_assert_true(adw_dialog_get_can_close(dialog(v)));
    accept(v, NULL);
    g_assert_cmpstr(field(v->state, "bands"), ==, original);
    g_assert_cmpstr(field(v->state, "preamp_db"), ==, "-7");
    g_assert_false(enabled(v->state, "graphic"));
    gtk_switch_set_active(GTK_SWITCH(widget(v, "graphic")), TRUE);
    settle(v);
    parametric_preview(v);
    pages = open_eq(v, "graphic");
    gtk_stack_set_visible_child_name(pages, "parametric");
    g_signal_emit_by_name(find_control(GTK_WIDGET(dialog(v)), GTK_TYPE_BUTTON, "Reset"), "clicked");
    g_signal_emit_by_name(find_control(GTK_WIDGET(dialog(v)), GTK_TYPE_BUTTON, "_Discard"), "clicked");
    g_assert_null(v->pending);
    request(v, "snapshot", NULL);
    settle(v);
    g_assert_cmpstr(field(v->state, "bands"), ==, original);
    g_assert_cmpstr(field(v->state, "preamp_db"), ==, "-7");
    g_assert_cmpstr(field(v->state, "graphic_bands"), ==, edited);
    g_assert_cmpstr(field(v->state, "graphic_preamp_db"), ==, db);

    pages = open_eq(v, "graphic");
    gtk_stack_set_visible_child_name(pages, "parametric");
    gtk_spin_button_set_value(preamp(v), -8);
    gtk_stack_set_visible_child_name(pages, "graphic");
    g_signal_emit_by_name(find_control(GTK_WIDGET(dialog(v)), GTK_TYPE_BUTTON, "Reset"), "clicked");
    gtk_stack_set_visible_child_name(pages, "parametric");
    settle(v);
    g_assert_cmpfloat(gtk_spin_button_get_value(preamp(v)), ==, -8);
    g_assert_cmpstr(field(v->state, "bands"), ==, original);
    g_assert_cmpstr(field(v->state, "preamp_db"), ==, "-7");
    g_assert_cmpstr(field(v->state, "graphic_preamp_db"), ==, "0");
    g_assert_true(g_str_has_prefix(field(v->state, "graphic_bands"), "pk:31:0:1.41,pk:62:0:1.41,"));
    adw_dialog_force_close(dialog(v));
}

static void running_eq(struct view *v)
{
    field_event(v, "play-effects", "check", "cached");
    g_assert_false(gtk_widget_is_sensitive(widget(v, "load")) || available(v, "load"));
    g_assert_true(gtk_widget_get_visible(widget(v, "load-hint")));
    g_assert_nonnull(strstr(gtk_label_get_text(GTK_LABEL(widget(v, "load-hint"))), "Pause"));
    GtkWidget *bass = gtk_grid_get_child_at(eq_grid(open_eq(v, "graphic")), 0, 0);
    AdwWindowTitle *title = ADW_WINDOW_TITLE(find_control(GTK_WIDGET(dialog(v)), ADW_TYPE_WINDOW_TITLE, NULL));
    g_assert_cmpstr(adw_window_title_get_subtitle(title), ==, "Preview at 48 kHz");
    gtk_range_set_value(GTK_RANGE(bass), -1);
    release_slider(bass, FALSE);
    while (g_strcmp0(v->pending, "graphic") == 0)
        g_main_context_iteration(NULL, TRUE);
    g_assert_cmpstr(v->pending, ==, "snapshot");
    gtk_range_set_value(GTK_RANGE(bass), 0);
    release_slider(bass, FALSE);
    g_assert_nonnull(v->edit_next[EDIT_GRAPHIC]);
    adw_dialog_force_close(dialog(v));
    settle(v);
    check_layers(v, TRUE, TRUE);
    g_assert_false(enabled(v->state, "recovery"));
    field_event(v, "stop", "check", "pending");
    g_assert_false(gtk_widget_get_visible(widget(v, "load-hint")));
}

static void failed_eq(struct view *v)
{
    GtkWidget *bass = gtk_grid_get_child_at(eq_grid(open_eq(v, "graphic")), 0, 0);
    g_assert_null(find_control(GTK_WIDGET(dialog(v)), GTK_TYPE_LABEL, "Boosts can clip."));
    /* A stale token must fail, not replay the queued edit on rediscovery. */
    g_hash_table_replace(v->state->fields, "route", "0:0");
    gtk_range_set_value(GTK_RANGE(bass), 2);
    release_slider(bass, FALSE);
    gtk_range_set_value(GTK_RANGE(bass), 4);
    release_slider(bass, FALSE);
    g_assert_nonnull(v->edit_next[EDIT_GRAPHIC]);
    settle(v);
    g_assert_null(v->edit_next[EDIT_GRAPHIC]);
    g_assert_null(v->edit_sent);
    check_layers(v, TRUE, TRUE);
    g_assert_true(ADW_IS_ALERT_DIALOG(dialog(v)));
    adw_dialog_force_close(dialog(v));
    g_assert_null(adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(v->window)));
}

static void gain_controls(struct view *v)
{
    GtkScale *scale = GTK_SCALE(widget(v, "level"));
    GtkSpinButton *spin = GTK_SPIN_BUTTON(widget(v, "db"));
    GtkAdjustment *a = gtk_range_get_adjustment(GTK_RANGE(scale));
    g_assert_nonnull(find_control(widget(v, "gain"), GTK_TYPE_LABEL, "Input Gain (dB)"));
    gtk_test_widget_wait_for_draw(GTK_WIDGET(scale));
    graphene_rect_t title, slider;
    g_assert_true(gtk_widget_compute_bounds(widget(v, "gain-title"), widget(v, "gain"), &title));
    g_assert_true(gtk_widget_compute_bounds(GTK_WIDGET(scale), widget(v, "gain"), &slider));
    g_assert_cmpfloat(title.origin.y, <, slider.origin.y + slider.size.height);
    g_assert_cmpfloat(slider.origin.y, <, title.origin.y + title.size.height);
    const char *tip = "Reset Input Gain to 0 dB. Volume may rise.";
    GtkWidget *reset = find_control(widget(v, "gain"), GTK_TYPE_BUTTON, tip);
    gtk_test_accessible_assert_property(reset, GTK_ACCESSIBLE_PROPERTY_LABEL, tip);
    g_assert_false(gtk_widget_is_sensitive(reset));
    g_assert_true(a == gtk_spin_button_get_adjustment(spin));
    g_assert_cmpfloat(gtk_adjustment_get_lower(a), ==, -60);
    g_assert_cmpfloat(gtk_adjustment_get_upper(a), ==, 0);
    g_assert_cmpfloat(gtk_adjustment_get_step_increment(a), ==, 0.1);
    for (int i = 0; i < 2; i++) {
        GtkWidget *w = i ? GTK_WIDGET(scale) : GTK_WIDGET(spin);
        g_autoptr(GListModel) controls = gtk_widget_observe_controllers(w);
        for (guint j = 0; j < g_list_model_get_n_items(controls); j++) {
            g_autoptr(GtkEventController) ctl = g_list_model_get_item(controls, j);
            if (GTK_IS_EVENT_CONTROLLER_SCROLL(ctl))
                g_assert_cmpint(gtk_event_controller_get_propagation_phase(ctl), ==, GTK_PHASE_NONE);
        }
    }
    gain_display(scale, 0.0001);
    g_assert_cmpfloat(gtk_spin_button_get_value(spin), ==, -80);
    gain_display(scale, 0);
    g_assert_null(v->pending);
    input_event(scale, GDK_BUTTON_PRESS, 1);
    gtk_range_set_value(GTK_RANGE(scale), -12);
    g_assert_cmpfloat(gtk_spin_button_get_value(spin), ==, -12);
    g_assert_null(v->pending);
    g_assert_true(gain_editing(scale));
    guint limit = send_event("add");
    while (!v->dirty || v->refresh_id)
        g_main_context_iteration(NULL, TRUE);
    g_assert_cmpuint(g_hash_table_size(v->state->outputs), ==, 1);
    gtk_range_set_value(GTK_RANGE(scale), 0);
    input_event(scale, GDK_BUTTON_RELEASE, 1);
    g_assert_null(v->pending);
    while (v->pending || g_hash_table_size(v->state->outputs) != 2)
        g_main_context_iteration(NULL, TRUE);
    g_source_remove(limit);
    g_assert_false(enabled(v->state, "trim"));
    device_event(v, "remove", 1);
    input_event(scale, GDK_BUTTON_PRESS, 1);
    gtk_range_set_value(GTK_RANGE(scale), -10);
    gtk_range_set_value(GTK_RANGE(scale), -8);
    g_assert_null(v->pending);
    input_event(scale, GDK_BUTTON_RELEASE, 1);
    g_assert_cmpstr(v->pending, ==, "trim");
    settle(v);
    g_assert_true(enabled(v->state, "trim"));
    g_assert_cmpfloat_with_epsilon(g_ascii_strtod(field(v->state, "trim_scale"), NULL), pow(10, -0.4), 1e-7);
    input_event(scale, GDK_KEY_PRESS, 11);
    g_signal_emit_by_name(scale, "move-slider", GTK_SCROLL_STEP_UP);
    g_signal_emit_by_name(scale, "move-slider", GTK_SCROLL_STEP_UP);
    input_event(scale, GDK_KEY_RELEASE, 12);
    g_assert_null(v->pending);
    input_event(scale, GDK_KEY_RELEASE, 11);
    g_assert_cmpstr(v->pending, ==, "trim");
    settle(v);
    g_assert_cmpfloat_with_epsilon(gtk_spin_button_get_value(spin), -7.8, 1e-6);
    g_assert_true(gtk_widget_is_sensitive(reset));
    g_signal_emit_by_name(reset, "clicked");
    g_assert_cmpstr(v->pending, ==, "trim");
    settle(v);
    g_assert_cmpstr(field(v->state, "trim_scale"), ==, "1");
    g_assert_cmpfloat(gtk_spin_button_get_value(spin), ==, 0);
    g_assert_false(gtk_widget_is_sensitive(reset));
    g_assert_true(gtk_widget_grab_focus(GTK_WIDGET(spin)));
    GtkWidget *focus = gtk_window_get_focus(v->window);
    gtk_editable_set_text(GTK_EDITABLE(spin), "-6");
    g_assert_true(gain_editing(scale));
    invoke(v, "bypass", NULL);
    invoke(v, "save", NULL);
    g_assert_null(adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(v->window)));
    invoke(v, "refresh", NULL);
    g_assert_true(v->dirty);
    g_assert_null(v->pending);
    gtk_spin_button_update(spin);
    g_assert_cmpstr(v->pending, ==, "trim");
    settle(v);
    g_assert_cmpfloat(gtk_range_get_value(GTK_RANGE(scale)), ==, -6);
    g_assert_true(gtk_window_get_focus(v->window) == focus);
    g_assert_false(gain_editing(scale));
}

static void mix_controls(struct view *v)
{
    GtkWidget *row = widget(v, "mix-row");
    AdwActionRow *header = ADW_ACTION_ROW(widget(v, "convolution"));
    GtkWidget *reset = find_control(row, GTK_TYPE_BUTTON, "Reset Convolver Mix to 100%");
    g_assert_false(gtk_widget_get_visible(row));
    g_assert_true(gtk_widget_activate(GTK_WIDGET(header)));
    g_assert_true(gtk_widget_get_visible(row));
    gtk_test_accessible_assert_state(header, GTK_ACCESSIBLE_STATE_EXPANDED, TRUE);
    g_assert_nonnull(strstr(gtk_widget_get_tooltip_text(row), "100%"));
    g_assert_null(v->pending);
    g_assert_false(v->picking);
    g_assert_false(gtk_widget_is_sensitive(reset));
    g_assert_cmpfloat(slider_value(v->mix), ==, 100);
    g_assert_null(find_control(row, GTK_TYPE_LABEL, "Original"));
    g_assert_null(find_control(row, GTK_TYPE_LABEL, "Processed"));
    input_event(v->mix, GDK_TOUCH_BEGIN, 1);
    gtk_range_set_value(GTK_RANGE(v->mix), 70);
    g_assert_nonnull(find_control(row, GTK_TYPE_LABEL, "70%"));
    g_assert_true(gtk_widget_is_sensitive(reset));
    input_event(v->mix, GDK_TOUCH_CANCEL, 1);
    g_assert_false(gtk_widget_is_sensitive(reset));
    g_assert_cmpfloat(gtk_range_get_value(GTK_RANGE(v->mix)), ==, 100);
    g_assert_null(v->pending);
    gtk_switch_set_active(GTK_SWITCH(widget(v, "ir")), FALSE);
    settle(v);
    g_assert_false(enabled(v->state, "ir"));
    g_assert_true(gtk_widget_get_visible(row));
    input_event(v->mix, GDK_BUTTON_PRESS, 1);
    gtk_range_set_value(GTK_RANGE(v->mix), 50);
    guint limit = send_event("add");
    while (!v->dirty || v->refresh_id)
        g_main_context_iteration(NULL, TRUE);
    g_assert_null(v->pending);
    g_assert_cmpfloat(slider_value(v->mix), ==, 100);
    g_assert_cmpfloat(gtk_range_get_value(GTK_RANGE(v->mix)), ==, 50);
    g_source_remove(limit);
    gtk_range_set_value(GTK_RANGE(v->mix), 0);
    input_event(v->mix, GDK_BUTTON_RELEASE, 1);
    g_assert_cmpstr(v->pending, ==, "ir-mix");
    settle(v);
    g_assert_true(enabled(v->state, "ir") && enabled(v->state, "bypass"));
    g_assert_cmpstr(field(v->state, "ir_mix"), ==, "0");
    g_assert_true(gtk_widget_get_visible(row));
    g_assert_null(strstr(adw_action_row_get_subtitle(header), "% mix"));
    click(v, "convolution");
    g_assert_false(gtk_widget_get_visible(row));
    gtk_test_accessible_assert_state(header, GTK_ACCESSIBLE_STATE_EXPANDED, FALSE);
    g_assert_true(g_str_has_suffix(adw_action_row_get_subtitle(header), " · 0% mix"));
    g_assert_null(v->pending);
    click(v, "convolution");
    g_assert_true(gtk_widget_get_visible(row));
    g_assert_cmpuint(g_hash_table_size(v->state->outputs), ==, 2);
    device_event(v, "remove", 1);
    input_event(v->mix, GDK_KEY_PRESS, 11);
    g_signal_emit_by_name(v->mix, "move-slider", GTK_SCROLL_STEP_UP);
    g_assert_null(v->pending);
    input_event(v->mix, GDK_KEY_RELEASE, 11);
    settle(v);
    g_assert_cmpstr(field(v->state, "ir_mix"), ==, "1");
    g_signal_emit_by_name(reset, "clicked");
    g_assert_cmpstr(v->pending, ==, "ir-mix");
    settle(v);
    g_assert_cmpstr(field(v->state, "ir_mix"), ==, "100");
    g_assert_false(gtk_widget_is_sensitive(reset));
    click(v, "convolution");
    g_assert_false(gtk_widget_get_visible(row));
    g_assert_null(strstr(adw_action_row_get_subtitle(header), "% mix"));
}

static void optional_fields(struct view *v, const char *selection, const char *fields)
{
    g_autofree char *text = g_strconcat(selection, fields, NULL);
    v->pending = g_strdup("snapshot");
    busy(v, TRUE);
    finished(v, text, NULL);
    g_assert_null(v->pending);
    g_assert_true(gtk_widget_is_sensitive(widget(v, "equalizer")));
}

static void compression_snapshots(struct view *v, const char *selection)
{
    GtkSwitch *toggle = GTK_SWITCH(widget(v, "compression"));
    GtkScale *scale = GTK_SCALE(widget(v, "strength"));
    AdwPreferencesGroup *effects = ADW_PREFERENCES_GROUP(widget(v, "effects"));
    GtkWidget *route = widget(v, "route");
    optional_fields(v, selection, "compression\t1\ncompression_set\t1\ncompression_db\t-36\n");
    g_assert_true(gtk_widget_is_sensitive(widget(v, "compression-row")));
    g_assert_true(gtk_switch_get_active(toggle));
    g_assert_cmpfloat(slider_value(scale), ==, -36);
    g_assert_cmpstr(gtk_widget_get_tooltip_text(route), ==, "Switching off may raise the volume.");
    g_assert_cmpstr(adw_preferences_group_get_description(effects), !=, "Lower Input Gain in Levels to leave room for boosts.");
    optional_fields(v, selection, "compression\t1\ncompression_set\t1\ncompression_db\t-12\n"
                                  "bass\t1\nbass_set\t1\nbass_db\t5\n");
    g_assert_cmpfloat(slider_value(scale), ==, -12);
    check_badges(v, 1, 0, 1);
    g_assert_cmpstr(adw_preferences_group_get_description(effects), ==, "Lower Input Gain in Levels to leave room for boosts.");
    const char *invalid[] = {
        "", "compression_set\t1\ncompression_db\t-24\n", "compression\t0\ncompression_db\t-24\n",
        "compression\t1\ncompression_set\t1\n", "compression\t2\ncompression_set\t1\ncompression_db\t-24\n",
        "compression\t1\ncompression_set\t2\ncompression_db\t-24\n", "compression\t1\ncompression_set\t0\ncompression_db\t-24\n",
        "compression\t0\ncompression_set\t0\ncompression_db\t-23\n", "compression\t1\ncompression_set\t1\ncompression_db\t-37\n",
        "compression\t1\ncompression_set\t1\ncompression_db\t-11\n", "compression\t1\ncompression_set\t1\ncompression_db\t24\n",
        "compression\t1\ncompression_set\t1\ncompression_db\t-024\n", "compression\t1\ncompression_set\t1\ncompression_db\t-24.0\n",
        "compression\t1\ncompression_set\t1\ncompression_db\t -24\n", "compression\t1\ncompression_set\t1\ncompression_db\t-24dB\n"
    };
    for (unsigned i = 0; i < G_N_ELEMENTS(invalid); i++) {
        optional_fields(v, selection, invalid[i]);
        g_assert_false(gtk_widget_is_sensitive(GTK_WIDGET(toggle)));
        g_assert_false(gtk_widget_is_sensitive(GTK_WIDGET(scale)));
        g_assert_false(gtk_switch_get_active(toggle));
        g_assert_cmpfloat(slider_value(scale), ==, -24);
        g_assert_null(gtk_widget_get_tooltip_text(route));
    }
    optional_fields(v, selection, "route_error\t1\ncompression\t0\ncompression_set\t1\ncompression_db\t-31\n");
    g_assert_false(gtk_widget_is_sensitive(widget(v, "compression-row")));
    g_assert_cmpfloat(slider_value(scale), ==, -31);
}

static void eq_snapshots(struct view *v, const char *base)
{
    const char *invalid[] = { "", "graphic\t0\ngraphic_bands\t\n", "graphic\t0\ngraphic_preamp_db\t0\n",
        "graphic\t2\ngraphic_bands\t\ngraphic_preamp_db\t0\n", "graphic\t1\ngraphic_bands\t\ngraphic_preamp_db\t0\n",
        "graphic\t0\ngraphic_bands\t\ngraphic_preamp_db\tNaN\n", "graphic\t0\ngraphic_bands\t\ngraphic_preamp_db\t-25\n" };
    for (guint i = 0; i < G_N_ELEMENTS(invalid); i++) {
        g_autofree char *text = g_strconcat(base, "eq\t0\nbands\t\npreamp_db\t0\n", invalid[i], NULL);
        g_assert_null(parse_snapshot(text));
    }
    const char *malformed[] = { "", "pk:100:0", "bp:100:0:1", "pk:100:nan:1", "pk:22050:0:1", "pk:100:0:1x",
        "lp:100:0:3", "hp:10:0:1", "no:100:1:10", "no:100:0:30" };
    for (guint i = 0; i < G_N_ELEMENTS(malformed); i++) {
        g_autofree char *text = g_strconcat(base, "eq\t1\nbands\t", malformed[i], "\npreamp_db\t0\ngraphic\t0\n"
                                            "graphic_bands\t\ngraphic_preamp_db\t0\n", NULL);
        g_assert_null(parse_snapshot(text));
    }
    const char *other[] = { "ls:31.25:0:1.41421356", "pk:31:0:1.41421356", "pk:31.25:0:1.41",
        "pk:31.25:12.1:1.41421356", "pk:31.25:1.05:1.41421356", "pk:31.25:x:1.41421356",
        "pk:31.25:0:1.41421356,pk:62.5:0:1.41421356" };
    for (guint i = 0; i < G_N_ELEMENTS(other); i++) {
        g_autofree char *text = g_strconcat(base, "eq\t0\nbands\t\npreamp_db\t0\ngraphic\t1\ngraphic_preamp_db\t0\n"
                                            "graphic_bands\t", other[i], strchr(graphic, ','), "\n", NULL);
        g_assert_null(parse_snapshot(text));
    }
    /* Both narrow notches must reach the plot floor, even in reverse order
     * and between pixel samples. No empty Gain column on a gainless grid. */
    optional_fields(v, base, "eq\t1\nbands\tno:16000:0:20,no:50:0:20\npreamp_db\t0\ngraphic\t0\n"
                             "graphic_bands\t\ngraphic_preamp_db\t0\n");
    GtkStack *notches = open_eq(v, "parametric");
    g_assert_false(gtk_widget_get_visible(gtk_grid_get_child_at(eq_grid(notches), 2, 0)));
    gtk_test_widget_wait_for_draw(GTK_WIDGET(eq_grid(notches)));
    cairo_surface_t *plot = preview(notches);
    int width = cairo_image_surface_get_width(plot), height = cairo_image_surface_get_height(plot);
    unsigned char *line = cairo_image_surface_get_data(plot) + (height - 34) * cairo_image_surface_get_stride(plot);
    const double hz[] = { 50, 16000 };
    for (guint i = 0; i < G_N_ELEMENTS(hz); i++) {
        int x = 54 + (width - 78) * log(hz[i] / 20) / log(1000);
        g_assert_true(line[x - 1] || line[x] || line[x + 1]);
    }
    cairo_surface_destroy(plot);
    adw_dialog_force_close(dialog(v));
    /* Manual band values may have leading spaces accepted by spa_atod(). */
    optional_fields(v, base, "eq\t1\nbands\tpk: 125: -3: 1\npreamp_db\t0\ngraphic\t0\n"
                             "graphic_bands\t\ngraphic_preamp_db\t0\n");
    /* The engine's field, not the layout, determines which tab owns the filters. */
    g_autofree char *custom = g_strconcat("eq\t1\nbands\t", graphic, "\npreamp_db\t-1\ngraphic\t0\n"
                                         "graphic_bands\t\ngraphic_preamp_db\t0\n", NULL);
    optional_fields(v, base, custom);
    GtkStack *pages = open_eq(v, "parametric");
    g_assert_nonnull(gtk_grid_get_child_at(eq_grid(pages), 0, 10));
    gtk_stack_set_visible_child_name(pages, "graphic");
    g_assert_cmpfloat(gtk_range_get_value(GTK_RANGE(gtk_grid_get_child_at(eq_grid(pages), 5, 0))), ==, 0);
    adw_dialog_force_close(dialog(v));
    g_assert_null(v->pending);
}

static void warmth_snapshots(struct view *v, const char *selection)
{
    GtkSwitch *toggle = GTK_SWITCH(widget(v, "warmth"));
    GtkScale *scale = GTK_SCALE(widget(v, "drive"));
    AdwPreferencesGroup *effects = ADW_PREFERENCES_GROUP(widget(v, "effects"));
    const char *hint = "Lower Input Gain in Levels to leave room for boosts.";
    optional_fields(v, selection, "warmth\t1\nwarmth_set\t1\nwarmth_db\t0\n");
    g_assert_true(gtk_widget_is_sensitive(widget(v, "warmth-row")));
    g_assert_true(gtk_switch_get_active(toggle));
    g_assert_cmpfloat(slider_value(scale), ==, 0);
    g_assert_cmpstr(adw_preferences_group_get_description(effects), ==, hint);
    check_badges(v, 1, 0, 0);
    optional_fields(v, selection, "warmth\t1\nwarmth_set\t1\nwarmth_db\t18\nbass\t1\nbass_set\t1\nbass_db\t5\n");
    g_assert_cmpfloat(slider_value(scale), ==, 18);
    check_badges(v, 2, 0, 0);
    const char *invalid[] = {
        "", "warmth_set\t1\nwarmth_db\t0\n", "warmth\t0\nwarmth_db\t0\n", "warmth\t1\nwarmth_set\t1\n",
        "warmth\t2\nwarmth_set\t1\nwarmth_db\t0\n", "warmth\t1\nwarmth_set\t2\nwarmth_db\t0\n",
        "warmth\t1\nwarmth_set\t0\nwarmth_db\t0\n", "warmth\t0\nwarmth_set\t0\nwarmth_db\t1\n",
        "warmth\t1\nwarmth_set\t1\nwarmth_db\t-4\n", "warmth\t1\nwarmth_set\t1\nwarmth_db\t19\n",
        "warmth\t1\nwarmth_set\t1\nwarmth_db\t-0\n", "warmth\t1\nwarmth_set\t1\nwarmth_db\t+9\n",
        "warmth\t1\nwarmth_set\t1\nwarmth_db\t09\n", "warmth\t1\nwarmth_set\t1\nwarmth_db\t-03\n",
        "warmth\t1\nwarmth_set\t1\nwarmth_db\t 9\n", "warmth\t1\nwarmth_set\t1\nwarmth_db\t9.0\n",
        "warmth\t1\nwarmth_set\t1\nwarmth_db\t9dB\n", "route_error\t1\nwarmth\t0\nwarmth_set\t0\nwarmth_db\t6\n"
    };
    for (guint i = 0; i < G_N_ELEMENTS(invalid); i++) {
        optional_fields(v, selection, invalid[i]);
        g_assert_false(gtk_widget_is_sensitive(GTK_WIDGET(toggle)));
        g_assert_false(gtk_widget_is_sensitive(GTK_WIDGET(scale)));
        g_assert_false(gtk_switch_get_active(toggle));
        g_assert_cmpfloat(slider_value(scale), ==, 6);
        g_assert_cmpstr(adw_preferences_group_get_description(effects), !=, hint);
        check_badges(v, 0, 0, 0);
    }
}

static void optional_snapshots(struct view *v)
{
    const char *base = "version\t1\nroute\t1:2\ntarget\t1:3\nmode\texplicit\nrate\t0\ncheck\tpending\n"
        "recovery\t0\nbypass\t0\ntrim\t0\ntrim_scale\t0\n";
    g_autofree char *eq_base = g_strconcat(base, "ir\t0\nimpulse\t\n", NULL);
    eq_snapshots(v, eq_base);
    g_autofree char *selection = g_strconcat(base, "eq\t0\nbands\t\npreamp_db\t0\ngraphic\t0\ngraphic_bands\t\n"
                                            "graphic_preamp_db\t0\nir\t0\nimpulse\t\n", NULL);
    optional_fields(v, selection, "preset\tZulu\npreset\talpha\npreset\tB_2\npreset\tAlpha\n"
                    "current_preset\tB_2\npreset_modified\t1\n");
    const char *names[] = { "Alpha", "alpha", "B_2", "Zulu" };
    GMenuModel *items = menu(v, "load");
    g_assert_cmpint(g_menu_model_get_n_items(items), ==, G_N_ELEMENTS(names));
    for (guint i = 0; i < G_N_ELEMENTS(names); i++) {
        g_autofree char *target = NULL;
        g_assert_true(g_menu_model_get_item_attribute(items, i, "target", "s", &target));
        g_assert_cmpstr(target, ==, names[i]);
    }
    GActionGroup *app = G_ACTION_GROUP(gtk_window_get_application(v->window));
    g_autoptr(GVariant) selected = g_action_group_get_action_state(app, "load");
    g_assert_cmpstr(g_variant_get_string(selected, NULL), ==, "B_2");
    compression_snapshots(v, selection);
    g_autoptr(GVariant) cleared = g_action_group_get_action_state(app, "load");
    g_assert_cmpstr(g_variant_get_string(cleared, NULL), ==, "");
    warmth_snapshots(v, selection);
    const char *missing[] = { "", "stereo\t1\n", "stereo_settings\t100:0:0:0:0:0:0\n",
        "stereo\t2\nstereo_settings\t100:0:0:0:0:0:0\n", "stereo\t0\nstereo_settings\t100:0:0:0:0:0\n",
        "stereo\t1\nstereo_settings\t100:0:0:0:0:0:0:1\n", "stereo\t1\nstereo_settings\t100:0:0:0:20001:0:0\n",
        "stereo\t0\nstereo_settings\t100:-0:0:0:0:0:0\n", "stereo\t0\nstereo_settings\t100:0:0:0:0:2:0\n" };
    for (unsigned i = 0; i < G_N_ELEMENTS(missing); i++) {
        g_autofree char *text = g_strconcat(selection, missing[i], NULL);
        v->pending = g_strdup("snapshot");
        busy(v, TRUE);
        finished(v, text, NULL);
        g_assert_null(v->pending);
        g_assert_true(gtk_widget_is_sensitive(widget(v, "equalizer")));
        g_assert_false(gtk_widget_is_sensitive(widget(v, "stereo-tools")));
        g_assert_false(gtk_widget_is_sensitive(widget(v, "stereo")));
        g_assert_false(gtk_widget_is_sensitive(GTK_WIDGET(v->width)));
        g_assert_false(gtk_widget_is_sensitive(GTK_WIDGET(v->balance)));
        g_assert_false(gtk_widget_is_sensitive(widget(v, "crossfeed")));
    }
    const char *profiles[] = { "crossfeed\t1\n", "crossfeed_profile\tcmoy\n",
        "crossfeed\t2\ncrossfeed_profile\tdefault\n", "crossfeed\t1\ncrossfeed_profile\tcustom\n" };
    for (unsigned i = 0; i < G_N_ELEMENTS(profiles); i++) {
        g_autofree char *text = g_strconcat(selection, profiles[i], NULL);
        v->pending = g_strdup("snapshot");
        busy(v, TRUE);
        finished(v, text, NULL);
        g_assert_null(v->pending);
        g_assert_true(gtk_widget_is_sensitive(widget(v, "equalizer")));
        g_assert_false(gtk_widget_is_sensitive(widget(v, "crossfeed-profile")));
        g_assert_false(gtk_widget_is_sensitive(widget(v, "crossfeed")));
    }
    GtkSwitch *bass = GTK_SWITCH(widget(v, "bass"));
    GtkScale *boost = GTK_SCALE(widget(v, "boost"));
    AdwPreferencesGroup *effects = ADW_PREFERENCES_GROUP(widget(v, "effects"));
    optional_fields(v, selection, "bass\t1\nbass_set\t1\nbass_db\t1\n");
    g_assert_true(gtk_widget_is_sensitive(widget(v, "bass-row")));
    g_assert_true(gtk_switch_get_active(bass));
    g_assert_cmpfloat(slider_value(boost), ==, 1);
    g_assert_cmpstr(adw_preferences_group_get_description(effects), ==, "Lower Input Gain in Levels to leave room for boosts.");
    const char *boosts[] = { "", "bass_set\t1\nbass_db\t5\n", "bass\t0\nbass_db\t5\n", "bass\t1\nbass_set\t1\n",
        "bass\t2\nbass_set\t1\nbass_db\t5\n", "bass\t1\nbass_set\t2\nbass_db\t5\n",
        "bass\t1\nbass_set\t0\nbass_db\t5\n", "bass\t0\nbass_set\t0\nbass_db\t6\n",
        "bass\t1\nbass_set\t1\nbass_db\t0\n", "bass\t1\nbass_set\t1\nbass_db\t16\n",
        "bass\t1\nbass_set\t1\nbass_db\t+5\n", "bass\t1\nbass_set\t1\nbass_db\t05\n",
        "bass\t1\nbass_set\t1\nbass_db\t5.0\n", "bass\t1\nbass_set\t1\nbass_db\t5dB\n",
        "bass\t1\nbass_set\t1\nbass_db\t 5\n", "route_error\t1\nbass\t0\nbass_set\t0\nbass_db\t5\n" };
    for (unsigned i = 0; i < G_N_ELEMENTS(boosts); i++) {
        optional_fields(v, selection, boosts[i]);
        g_assert_false(gtk_widget_is_sensitive(GTK_WIDGET(bass)));
        g_assert_false(gtk_widget_is_sensitive(GTK_WIDGET(boost)));
        g_assert_false(gtk_switch_get_active(bass));
        g_assert_cmpfloat(slider_value(boost), ==, 5);
        g_assert_cmpstr(adw_preferences_group_get_description(effects), !=, "Lower Input Gain in Levels to leave room for boosts.");
    }
    const char *limits[] = { "", "limiter\t0\nlimiter_db\t-1.0\n", "limiter\t1\nlimiter_set\t1\n",
        "limiter\t2\nlimiter_set\t1\nlimiter_db\t-1.0\n", "limiter\t1\nlimiter_set\t2\nlimiter_db\t-1.0\n",
        "limiter\t1\nlimiter_set\t0\nlimiter_db\t-1.0\n", "limiter\t0\nlimiter_set\t0\nlimiter_db\t-2.0\n",
        "limiter\t1\nlimiter_set\t1\nlimiter_db\t-12.1\n", "limiter\t1\nlimiter_set\t1\nlimiter_db\t0.1\n",
        "limiter\t1\nlimiter_set\t1\nlimiter_db\t-1.05\n", "limiter\t1\nlimiter_set\t1\nlimiter_db\t-1dB\n" };
    for (unsigned i = 0; i < G_N_ELEMENTS(limits); i++) {
        optional_fields(v, selection, limits[i]);
        g_assert_false(gtk_widget_is_sensitive(widget(v, "limiter")));
        g_assert_false(gtk_widget_is_sensitive(widget(v, "ceiling")));
    }
    const char *mixes[] = { "", "ir_mix\t\n", "ir_mix\t-1\n", "ir_mix\t01\n", "ir_mix\t101\n", "ir_mix\t0.5\n" };
    for (unsigned i = 0; i < G_N_ELEMENTS(mixes); i++) {
        g_autofree char *text = g_strdup_printf("%.*sir-AAAAAA\n%s", (int)strlen(selection) - 1, selection, mixes[i]);
        v->pending = g_strdup("snapshot");
        busy(v, TRUE);
        finished(v, text, NULL);
        g_assert_null(v->pending);
        g_assert_true(gtk_widget_is_sensitive(widget(v, "ir")));
        g_assert_false(gtk_widget_get_visible(widget(v, "mix-row")));
    }
    const char *follow = "version\t1\nroute\t1:2\nmode\tfollow\nrate\t0\ncheck\tunavailable\n";
    const struct { const char *state, *target; gboolean restart; } states[] = {
        {"pending", "1:3", TRUE}, {"ready", "1:3", TRUE}, {"failed", "1:3", TRUE},
        {"pending", "", TRUE}, {"pending", "1:3", FALSE}, {"pending", "", FALSE},
    };
    for (unsigned i = 0; i < G_N_ELEMENTS(states); i++) {
        gboolean restart = states[i].restart;
        g_autofree char *text = g_strdup_printf("%sfollow\t%s\ntarget\t%s\nbinding\t1:2:4\nrecovery\t1\n%s",
            follow, states[i].state, states[i].target, restart ? "restart_required\t1\n" : "");
        v->pending = g_strdup("snapshot");
        busy(v, TRUE);
        finished(v, text, NULL);
        AdwBanner *banner = ADW_BANNER(widget(v, "recovery"));
        category(v, i == 0 ? "tone" : i == 1 ? "spatial" : "levels");
        check_badges(v, 0, 0, 0);
        check_switch(v, "System Output", TRUE);
        g_assert_cmpstr(field(v->state, "route"), ==, "1:2");
        g_assert_cmpint(adw_banner_get_revealed(banner), ==, restart);
        if (restart) g_assert_nonnull(strstr(adw_banner_get_title(banner), "restart"));
        g_assert_nonnull(strstr(output_text(v), restart ? "Engine restart required" : "Settings unavailable"));
        g_assert_false(gtk_widget_is_sensitive(widget(v, "bypass")) || gtk_widget_is_sensitive(widget(v, "effects")));
        g_assert_false(available(v, "restore") || available(v, "verify") || available(v, "save") || available(v, "bypass"));
    }
    const char *invalid[] = {
        "binding\t1:2:4\nrecovery\t1\nrestart_required\t1\n",
        "binding\t1:2:4\nrecovery\t1\ntarget\tbad\n",
        "binding\t1:9:4\nrecovery\t1\ntarget\t\n",
        "binding\t1:2:4\nrecovery\t0\ntarget\t1:3\n",
    };
    for (unsigned i = 0; i < G_N_ELEMENTS(invalid); i++) {
        g_autofree char *text = g_strconcat(follow, "follow\tpending\n", invalid[i], NULL);
        g_assert_null(parse_snapshot(text));
    }
    invoke(v, "refresh", NULL);
    settle(v);
}

static struct stereo_editor *open_stereo(struct view *v)
{
    category(v, "spatial");
    click(v, "advanced");
    AdwDialog *d = dialog(v);
    g_assert_cmpstr(adw_dialog_get_title(d), ==, "Advanced Stereo");
    g_assert_null(adw_dialog_get_default_widget(d));
    g_assert_null(v->pending);
    struct stereo_editor *e = g_object_get_data(G_OBJECT(d), "stereo-editor");
    g_assert_nonnull(e);
    return e;
}

static GdkRectangle stereo_trough(GtkScale *scale, GtkWidget *dialog)
{
    GdkRectangle rect;
    gtk_range_get_range_rect(GTK_RANGE(scale), &rect);
    graphene_point_t origin;
    g_assert_true(gtk_widget_compute_point(GTK_WIDGET(scale), dialog,
        &GRAPHENE_POINT_INIT(rect.x, rect.y), &origin));
    g_assert_cmpint(rect.width, >, 0);
    rect.x = lround(origin.x);
    rect.y = lround(origin.y);
    return rect;
}

static void stereo_controls(struct view *v)
{
    const char *neutral = "100:0:0:0:0:0:0";
    GtkSwitch *toggle = GTK_SWITCH(widget(v, "stereo"));
    g_assert_true(gtk_widget_is_sensitive(GTK_WIDGET(toggle)));
    g_assert_false(gtk_switch_get_active(toggle));
    g_assert_cmpstr(field(v->state, "stereo_settings"), ==, neutral);
    gtk_switch_set_active(toggle, TRUE);
    g_assert_cmpstr(v->pending, ==, "stereo");
    settle(v);
    g_assert_true(enabled(v->state, "stereo"));
    gtk_switch_set_active(toggle, FALSE);
    settle(v);
    GtkWidget *d = widget(v, "spatial");
    g_assert_true(gtk_widget_get_mapped(GTK_WIDGET(v->width)));
    g_assert_false(gtk_widget_is_sensitive(widget(v, "reset-stereo")));
    gtk_test_widget_wait_for_draw(d);
    GdkRectangle width = stereo_trough(v->width, d), balance = stereo_trough(v->balance, d);
    g_assert_cmpint(width.x, ==, balance.x);
    g_assert_cmpint(width.width, ==, balance.width);
    const char *hint = "Widening can raise peaks by up to 6.02 dB at 200% width.";
    GtkWidget *warning = find_control(d, GTK_TYPE_LABEL, hint);
    g_assert_nonnull(warning);
    g_assert_false(gtk_widget_get_visible(warning));
    const char *tips[] = { "Reset Width to 100%", "Reset Balance to Centre",
                           "Reset Left Delay to 0 ms", "Reset Right Delay to 0 ms" };
    for (unsigned i = 0; i < 2; i++) {
        GtkWidget *button = find_control(d, GTK_TYPE_BUTTON, tips[i]);
        g_assert_nonnull(button);
        g_assert_true(gtk_widget_get_visible(button));
        g_assert_false(gtk_widget_get_sensitive(button));
    }
    g_assert_nonnull(find_control(GTK_WIDGET(v->width), GTK_TYPE_LABEL, "Mono"));
    g_assert_nonnull(find_control(GTK_WIDGET(v->width), GTK_TYPE_LABEL, "Original"));
    for (int i = 0; i < 2; i++) {
        GtkRange *range = GTK_RANGE(i ? v->balance : v->width);
        GtkAdjustment *a = gtk_range_get_adjustment(range);
        g_assert_cmpfloat(gtk_adjustment_get_lower(a), ==, i ? -100 : 0);
        g_assert_cmpfloat(gtk_adjustment_get_upper(a), ==, i ? 100 : 200);
        g_assert_cmpfloat(gtk_adjustment_get_step_increment(a), ==, 1);
        g_assert_cmpfloat(gtk_range_get_value(range), ==, i ? 0 : 100);
    }
    input_event(v->width, GDK_TOUCH_BEGIN, 1);
    gtk_range_set_value(GTK_RANGE(v->width), 150);
    input_event(v->balance, GDK_TOUCH_BEGIN, 1);
    gtk_range_set_value(GTK_RANGE(v->balance), -100);
    gtk_test_widget_wait_for_draw(d);
    g_assert_true(gtk_widget_get_visible(warning));
    g_assert_nonnull(find_control(d, GTK_TYPE_LABEL, "150%"));
    g_assert_nonnull(find_control(d, GTK_TYPE_LABEL, "-100%"));
    GdkRectangle widened = stereo_trough(v->width, d), left = stereo_trough(v->balance, d);
    g_assert_true(gdk_rectangle_equal(&width, &widened));
    g_assert_true(gdk_rectangle_equal(&balance, &left));
    g_assert_true(gtk_widget_is_sensitive(find_control(d, GTK_TYPE_BUTTON, tips[0])));
    input_event(v->balance, GDK_TOUCH_CANCEL, 1);
    input_event(v->width, GDK_TOUCH_CANCEL, 1);
    g_assert_cmpfloat(gtk_range_get_value(GTK_RANGE(v->width)), ==, 100);
    g_assert_false(gtk_widget_get_visible(warning));
    g_assert_false(gtk_widget_is_sensitive(find_control(d, GTK_TYPE_BUTTON, tips[0])));
    g_assert_null(v->pending);
    /* Leaving a page cancels, not commits, an unreleased drag. */
    input_event(v->width, GDK_BUTTON_PRESS, 1);
    gtk_range_set_value(GTK_RANGE(v->width), 200);
    invoke(v, "refresh", NULL);
    g_assert_true(v->dirty);
    category(v, "tone");
    while (adw_view_stack_get_transition_running(ADW_VIEW_STACK(widget(v, "pages"))))
        g_main_context_iteration(NULL, TRUE);
    g_assert_false(gain_editing(v->width));
    input_event(v->width, GDK_BUTTON_RELEASE, 1);
    g_assert_null(v->pending);
    g_assert_cmpfloat(gtk_range_get_value(GTK_RANGE(v->width)), ==, 100);
    category(v, "spatial");
    invoke(v, "refresh", NULL);
    settle(v);
    g_assert_cmpstr(field(v->state, "stereo_settings"), ==, neutral);
    input_event(v->width, GDK_BUTTON_PRESS, 1);
    gtk_range_set_value(GTK_RANGE(v->width), 75);
    g_assert_false(gtk_widget_get_visible(warning));
    gtk_range_set_value(GTK_RANGE(v->width), 0);
    g_assert_null(v->pending);
    input_event(v->width, GDK_BUTTON_RELEASE, 1);
    g_assert_cmpstr(v->pending, ==, "stereo");
    settle(v);
    g_assert_cmpstr(field(v->state, "stereo_settings"), ==, "0:0:0:0:0:0:0");
    g_assert_true(gtk_switch_get_active(toggle));
    g_assert_true(g_str_has_prefix(adw_action_row_get_subtitle(ADW_ACTION_ROW(widget(v, "stereo-tools"))), "Mono"));
    g_assert_true(gtk_widget_grab_focus(GTK_WIDGET(v->balance)));
    input_event(v->balance, GDK_KEY_PRESS, 11);
    g_signal_emit_by_name(v->balance, "move-slider", GTK_SCROLL_STEP_DOWN);
    g_signal_emit_by_name(v->balance, "move-slider", GTK_SCROLL_STEP_DOWN);
    input_event(v->balance, GDK_KEY_RELEASE, 12);
    g_assert_null(v->pending);
    input_event(v->balance, GDK_KEY_RELEASE, 11);
    g_assert_cmpstr(v->pending, ==, "stereo");
    settle(v);
    g_assert_true(gtk_widget_is_focus(GTK_WIDGET(v->balance)));
    g_assert_cmpstr(field(v->state, "stereo_settings"), ==, "0:-2:0:0:0:0:0");
    struct stereo_editor *e = open_stereo(v);
    GtkWidget *advanced = GTK_WIDGET(e->dialog);
    g_assert_nonnull(find_control(advanced, GTK_TYPE_LABEL, "Delay the nearer speaker"));
    g_assert_nonnull(find_control(advanced, GTK_TYPE_LABEL, "Inverting polarity"));
    g_assert_false(gtk_widget_is_sensitive(find_control(advanced, GTK_TYPE_BUTTON, tips[2])));
    g_assert_false(gtk_widget_is_sensitive(find_control(advanced, GTK_TYPE_BUTTON, tips[3])));
    g_assert_cmpuint(adw_spin_row_get_digits(e->left), ==, 3);
    g_assert_cmpfloat(gtk_adjustment_get_upper(adw_spin_row_get_adjustment(e->right)), ==, 20);
    adw_switch_row_set_active(e->swap, TRUE);
    gtk_editable_set_text(GTK_EDITABLE(e->left), "1.001");
    g_assert_cmpstr(v->edit_sent, ==, "0:-2:1:0:0:0:0");
    g_assert_null(v->edit_next[EDIT_STEREO]);
    adw_spin_row_update(e->left);
    adw_spin_row_set_value(e->right, 20);
    adw_switch_row_set_active(e->invert_left, TRUE);
    g_assert_cmpstr(v->edit_next[EDIT_STEREO], ==, "0:-2:1:1001:20000:1:0");
    adw_switch_row_set_active(e->invert_right, TRUE);
    g_assert_cmpstr(v->edit_next[EDIT_STEREO], ==, "0:-2:1:1001:20000:1:1");
    g_assert_null(v->edit_next[EDIT_GRAPHIC]);
    g_assert_null(v->edit_next[EDIT_EQ]);
    settle(v);
    g_assert_cmpstr(field(v->state, "stereo_settings"), ==, "0:-2:1:1001:20000:1:1");
    adw_dialog_force_close(dialog(v));
    gtk_range_set_value(GTK_RANGE(v->width), 200);
    settle(v);
    const char *custom = "200:-2:1:1001:20000:1:1";
    g_assert_cmpstr(field(v->state, "stereo_settings"), ==, custom);
    gtk_switch_set_active(toggle, FALSE);
    settle(v);
    g_assert_false(enabled(v->state, "stereo"));
    g_assert_cmpstr(field(v->state, "stereo_settings"), ==, custom);
    gtk_switch_set_active(toggle, TRUE);
    settle(v);
    g_assert_true(enabled(v->state, "stereo"));
    g_assert_cmpstr(field(v->state, "stereo_settings"), ==, custom);
    g_assert_true(gtk_widget_get_visible(warning));
    int w, h;
    gtk_window_get_default_size(v->window, &w, &h);
    gtk_window_set_default_size(v->window, 360, h);
    gtk_test_widget_wait_for_draw(d);
    width = stereo_trough(v->width, d);
    balance = stereo_trough(v->balance, d);
    g_assert_cmpint(width.x, ==, balance.x);
    g_assert_cmpint(width.width, ==, balance.width);
    const char *after_reset[] = { "100:-2:1:1001:20000:1:1", "100:0:1:1001:20000:1:1",
                                  "100:0:1:0:20000:1:1", "100:0:1:0:0:1:1" };
    graphene_rect_t first = {0};
    for (unsigned i = 0; i < G_N_ELEMENTS(tips); i++) {
        if (i == 2) {
            e = open_stereo(v);
            g_assert_cmpfloat(adw_spin_row_get_value(e->left), ==, 1.001);
            g_assert_true(adw_switch_row_get_active(e->invert_right));
            advanced = GTK_WIDGET(e->dialog);
            gtk_test_widget_wait_for_draw(advanced);
        }
        GtkWidget *parent = i < 2 ? d : advanced;
        GtkWidget *button = find_control(parent, GTK_TYPE_BUTTON, tips[i]);
        g_assert_true(gtk_widget_is_sensitive(button));
        graphene_rect_t bounds;
        g_assert_true(gtk_widget_compute_bounds(button, parent, &bounds));
        if (i == 0 || i == 2)
            first = bounds;
        g_assert_cmpfloat(bounds.origin.x, ==, first.origin.x);
        g_assert_cmpfloat(bounds.size.width, ==, first.size.width);
        if (i >= 2) {
            GtkWidget *spin = find_control(GTK_WIDGET(i == 2 ? e->left : e->right), GTK_TYPE_SPIN_BUTTON, NULL);
            graphene_rect_t entry;
            g_assert_true(gtk_widget_compute_bounds(spin, parent, &entry));
            g_assert_cmpfloat(entry.origin.x + entry.size.width, <=, bounds.origin.x);
        }
        g_signal_emit_by_name(button, "clicked");
        g_assert_false(gtk_widget_get_sensitive(button));
        g_assert_false(gtk_widget_get_visible(warning));
        g_assert_cmpstr(v->pending, ==, "stereo");
        if (i >= 2) g_assert_cmpstr(v->edit_sent, ==, after_reset[i]);
        g_assert_null(v->edit_next[EDIT_STEREO]);
        settle(v);
        g_assert_cmpstr(field(v->state, "stereo_settings"), ==, after_reset[i]);
    }
    adw_spin_row_set_value(e->left, 1.001);
    adw_spin_row_set_value(e->right, 20);
    settle(v);
    adw_dialog_force_close(dialog(v));
    gtk_window_set_default_size(v->window, w, h);
    gtk_range_set_value(GTK_RANGE(v->width), 200);
    settle(v);
    gtk_range_set_value(GTK_RANGE(v->balance), -2);
    settle(v);
    g_assert_cmpstr(field(v->state, "stereo_settings"), ==, custom);
    check_badges(v, 2, 1, 1);
    click(v, "reset-stereo");
    g_assert_cmpstr(v->pending, ==, "stereo");
    g_assert_null(v->edit_next[EDIT_STEREO]);
    settle(v);
    g_assert_true(enabled(v->state, "stereo"));
    g_assert_cmpstr(field(v->state, "stereo_settings"), ==, neutral);
    g_assert_false(gtk_widget_get_visible(warning));
    g_assert_false(gtk_widget_is_sensitive(widget(v, "reset-stereo")));
    for (unsigned i = 0; i < 2; i++)
        g_assert_false(gtk_widget_get_sensitive(find_control(d, GTK_TYPE_BUTTON, tips[i])));
    gtk_switch_set_active(toggle, FALSE);
    settle(v);
    g_assert_false(enabled(v->state, "stereo"));
}

static const char *preset_label(struct view *v)
{
    return gtk_label_get_text(GTK_LABEL(widget(v, "preset-name")));
}

static void enter_name(struct view *v, const char *id, const char *name)
{
    GtkWidget *entry = adw_alert_dialog_get_extra_child(ADW_ALERT_DIALOG(dialog(v)));
    g_assert_cmpint(gtk_entry_get_max_length(GTK_ENTRY(entry)), ==, 64);
    gtk_editable_set_text(GTK_EDITABLE(entry), name);
    accept(v, id);
    g_assert_cmpstr(preset_label(v), ==, name);
}

static void save_as(struct view *v, const char *name)
{
    click(v, "save");
    enter_name(v, "save", name);
}

static void load_preset(struct view *v, const char *name)
{
    g_assert_true(gtk_widget_is_sensitive(widget(v, "load")));
    select_item(v, "load", "load", name);
    g_assert_cmpstr(v->pending, ==, "load");
    settle(v);
    g_assert_null(adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(v->window)));
    g_assert_cmpstr(preset_label(v), ==, name);
}

static void guarded_bypass(struct view *v)
{
    guard_command("enable", "enabled\n");
    for (int bypassed = 1; bypassed >= 0; bypassed--) {
        field_event(v, "play-effects", "check", "cached");
        click(v, "bypass");
        settle(v);
        AdwAlertDialog *alert = ADW_ALERT_DIALOG(dialog(v));
        g_assert_cmpstr(adw_alert_dialog_get_heading(alert), ==, "Pause Playback First");
        const char *body = adw_alert_dialog_get_body(alert);
        g_assert_nonnull(strstr(body, bypassed ? "Restoring" : "Bypassing"));
        g_assert_null(strstr(body, "tonewoodctl"));
        g_signal_emit_by_name(find_control(GTK_WIDGET(alert), GTK_TYPE_BUTTON, "_Preferences"), "clicked");
        AdwPreferencesDialog *prefs = ADW_PREFERENCES_DIALOG(dialog(v));
        g_assert_cmpstr(adw_preferences_dialog_get_visible_page_name(prefs), ==, "general");
        GtkWidget *label = find_control(GTK_WIDGET(prefs), GTK_TYPE_LABEL, "Pause for Complex Bypass Changes");
        wait_switch(ADW_SWITCH_ROW(gtk_widget_get_ancestor(label, ADW_TYPE_SWITCH_ROW)), TRUE);
        adw_dialog_force_close(ADW_DIALOG(prefs));
        check_bypass(v, bypassed);
        field_event(v, "stop", "check", "pending");
        bypass_click(v, !bypassed);
    }
    guard_command("disable", "disabled\n");
}

static void crossfeed_controls(struct view *v)
{
    GtkSwitch *toggle = GTK_SWITCH(widget(v, "crossfeed"));
    GtkDropDown *profile = GTK_DROP_DOWN(widget(v, "crossfeed-profile"));
    g_assert_true(gtk_widget_is_sensitive(GTK_WIDGET(toggle)));
    g_assert_true(gtk_widget_is_sensitive(GTK_WIDGET(profile)));
    g_assert_false(gtk_switch_get_active(toggle));
    g_assert_cmpuint(gtk_drop_down_get_selected(profile), ==, 0);
    GtkStringList *labels = GTK_STRING_LIST(gtk_drop_down_get_model(profile));
    g_assert_cmpuint(g_list_model_get_n_items(G_LIST_MODEL(labels)), ==, 3);
    g_assert_cmpstr(gtk_string_list_get_string(labels, 0), ==, "Strong");
    g_assert_cmpstr(gtk_string_list_get_string(labels, 1), ==, "Medium");
    g_assert_cmpstr(gtk_string_list_get_string(labels, 2), ==, "Subtle");
    const char *tip = gtk_widget_get_tooltip_text(GTK_WIDGET(profile));
    g_assert_nonnull(strstr(tip, "Strong: BS2B Default (700 Hz, 4.5 dB)"));
    g_assert_nonnull(strstr(tip, "Medium: Chu Moy (700 Hz, 6 dB)"));
    g_assert_nonnull(strstr(tip, "Subtle: Jan Meier (650 Hz, 9.5 dB)"));
    gtk_test_accessible_assert_property(toggle, GTK_ACCESSIBLE_PROPERTY_LABEL, "Enable Crossfeed");
    g_assert_true(gtk_widget_grab_focus(GTK_WIDGET(toggle)));
    gtk_switch_set_active(toggle, TRUE);
    g_assert_cmpstr(v->pending, ==, "crossfeed");
    settle(v);
    g_assert_true(gtk_widget_is_focus(GTK_WIDGET(toggle)));
    g_assert_true(enabled(v->state, "crossfeed"));
    g_assert_cmpstr(field(v->state, "crossfeed_profile"), ==, "default");
    guarded_bypass(v);
    g_assert_true(gtk_widget_grab_focus(GTK_WIDGET(profile)));
    GtkWidget *focus = gtk_window_get_focus(v->window);
    gtk_drop_down_set_selected(profile, 1);
    settle(v);
    g_assert_true(gtk_window_get_focus(v->window) == focus);
    g_assert_cmpstr(field(v->state, "crossfeed_profile"), ==, "cmoy");
    gtk_switch_set_active(toggle, FALSE);
    settle(v);
    g_assert_false(enabled(v->state, "crossfeed"));
    g_assert_cmpuint(gtk_drop_down_get_selected(profile), ==, 1);
    gtk_drop_down_set_selected(profile, 2);
    g_assert_cmpstr(v->pending, ==, "crossfeed");
    settle(v);
    g_assert_true(gtk_switch_get_active(toggle));
    g_assert_cmpstr(field(v->state, "crossfeed_profile"), ==, "jmeier");
    g_assert_true(enabled(v->state, "bypass"));
    g_assert_cmpstr(preset_label(v), ==, "Desk 1 (Modified)");
    load_preset(v, "Desk 1");
    g_assert_false(gtk_switch_get_active(toggle));
    g_assert_cmpuint(gtk_drop_down_get_selected(profile), ==, 0);
    g_assert_cmpstr(preset_label(v), ==, "Desk 1");
}

/* Exercise the scale's actual GTK key bindings, not a hand-picked scroll direction. */
static void arrow(GtkScale *scale, guint key)
{
    g_autoptr(GListModel) controllers = gtk_widget_observe_controllers(GTK_WIDGET(scale));
    for (guint i = 0; i < g_list_model_get_n_items(controllers); i++) {
        g_autoptr(GtkEventController) ctl = g_list_model_get_item(controllers, i);
        if (!GTK_IS_SHORTCUT_CONTROLLER(ctl)) continue;
        GListModel *bindings = G_LIST_MODEL(ctl);
        for (guint j = 0; j < g_list_model_get_n_items(bindings); j++) {
            g_autoptr(GtkShortcut) shortcut = g_list_model_get_item(bindings, j);
            GtkShortcutTrigger *trigger = gtk_shortcut_get_trigger(shortcut);
            if (GTK_IS_KEYVAL_TRIGGER(trigger) && gtk_keyval_trigger_get_keyval(GTK_KEYVAL_TRIGGER(trigger)) == key &&
                !gtk_keyval_trigger_get_modifiers(GTK_KEYVAL_TRIGGER(trigger))) {
                g_assert_true(gtk_shortcut_action_activate(gtk_shortcut_get_action(shortcut), 0,
                                                          GTK_WIDGET(scale), gtk_shortcut_get_arguments(shortcut)));
                return;
            }
        }
    }
    g_assert_not_reached();
}

static void compression_controls(struct view *v)
{
    GtkWidget *row = widget(v, "compression-row");
    GtkSwitch *toggle = GTK_SWITCH(widget(v, "compression"));
    GtkScale *scale = GTK_SCALE(widget(v, "strength"));
    GtkAdjustment *a = gtk_range_get_adjustment(GTK_RANGE(scale));
    const char *tip = "Reset Compression Threshold to −24 dBFS";
    GtkWidget *reset = find_control(row, GTK_TYPE_BUTTON, tip);
    g_assert_cmpint(gtk_list_box_row_get_index(GTK_LIST_BOX_ROW(row)) + 1, ==,
                    gtk_list_box_row_get_index(GTK_LIST_BOX_ROW(widget(v, "gain"))));
    g_assert_nonnull(find_control(row, GTK_TYPE_LABEL, "Dynamic Compression"));
    g_assert_nonnull(find_control(row, GTK_TYPE_LABEL, "Threshold"));
    g_assert_null(find_control(row, GTK_TYPE_SPIN_BUTTON, NULL));
    g_assert_nonnull(strstr(gtk_widget_get_tooltip_text(row), "No makeup gain or peak limit"));
    gtk_test_accessible_assert_property(toggle, GTK_ACCESSIBLE_PROPERTY_LABEL, "Enable Dynamic Compression");
    gtk_test_accessible_assert_property(scale, GTK_ACCESSIBLE_PROPERTY_LABEL, "Dynamic Compression threshold in dBFS");
    gtk_test_accessible_assert_property(reset, GTK_ACCESSIBLE_PROPERTY_LABEL, tip);
    g_assert_true(gtk_widget_is_sensitive(GTK_WIDGET(toggle)));
    g_assert_true(gtk_widget_is_sensitive(GTK_WIDGET(scale)));
    g_assert_false(gtk_switch_get_active(toggle));
    g_assert_cmpstr(field(v->state, "compression_set"), ==, "0");
    g_assert_cmpstr(field(v->state, "compression_db"), ==, "-24");
    g_assert_cmpfloat(gtk_adjustment_get_lower(a), ==, -36);
    g_assert_cmpfloat(gtk_adjustment_get_upper(a), ==, -12);
    g_assert_cmpfloat(gtk_adjustment_get_step_increment(a), ==, 1);
    g_assert_true(gtk_range_get_inverted(GTK_RANGE(scale)));
    g_assert_cmpint(gtk_widget_get_direction(GTK_WIDGET(scale)), ==, GTK_TEXT_DIR_LTR);
    g_assert_cmpstr(pango_layout_get_text(gtk_scale_get_layout(scale)), ==, "−24 dBFS");
    g_assert_false(gtk_widget_is_sensitive(reset));

    input_event(scale, GDK_BUTTON_PRESS, 1);
    gtk_range_set_value(GTK_RANGE(scale), -12);
    g_assert_cmpstr(pango_layout_get_text(gtk_scale_get_layout(scale)), ==, "−12 dBFS");
    invoke(v, "refresh", NULL);
    g_assert_true(v->dirty);
    gtk_range_set_value(GTK_RANGE(scale), -36);
    g_assert_cmpstr(pango_layout_get_text(gtk_scale_get_layout(scale)), ==, "−36 dBFS");
    g_assert_cmpfloat(slider_value(scale), ==, -24);
    g_assert_null(v->pending);
    input_event(scale, GDK_BUTTON_RELEASE, 1);
    g_assert_cmpstr(v->pending, ==, "compression");
    settle(v);
    g_assert_true(gtk_switch_get_active(toggle));
    g_assert_true(enabled(v->state, "compression_set"));
    g_assert_cmpstr(field(v->state, "compression_db"), ==, "-36");
    g_assert_true(gtk_widget_is_sensitive(reset));
    g_signal_emit_by_name(reset, "clicked");
    g_assert_cmpstr(v->pending, ==, "compression");
    settle(v);
    g_assert_cmpstr(field(v->state, "compression_db"), ==, "-24");
    g_assert_false(gtk_widget_is_sensitive(reset));

    g_assert_true(gtk_widget_grab_focus(GTK_WIDGET(scale)));
    input_event(scale, GDK_KEY_PRESS, 11);
    arrow(scale, GDK_KEY_Right);
    g_assert_cmpfloat(gtk_adjustment_get_value(a), ==, -25);
    g_assert_null(v->pending);
    input_event(scale, GDK_KEY_RELEASE, 11);
    settle(v);
    g_assert_true(gtk_widget_is_focus(GTK_WIDGET(scale)));
    g_assert_cmpstr(field(v->state, "compression_db"), ==, "-25");
    gtk_switch_set_active(toggle, FALSE);
    g_assert_cmpstr(v->pending, ==, "compression");
    settle(v);
    g_assert_false(enabled(v->state, "compression"));
    g_assert_cmpfloat(slider_value(scale), ==, -25);
    gtk_switch_set_active(toggle, TRUE);
    settle(v);
    g_assert_true(enabled(v->state, "compression"));
    g_assert_cmpstr(field(v->state, "compression_db"), ==, "-25");
    g_assert_true(enabled(v->state, "bypass"));
    g_assert_cmpstr(preset_label(v), ==, "Desk 1 (Modified)");
    load_preset(v, "Desk 1");
    g_assert_false(gtk_switch_get_active(toggle));
    g_assert_cmpfloat(gtk_adjustment_get_value(a), ==, -24);
    g_assert_false(gtk_widget_is_sensitive(reset));
}

static void warmth_controls(struct view *v)
{
    GtkWidget *row = widget(v, "warmth-row");
    GtkSwitch *toggle = GTK_SWITCH(widget(v, "warmth"));
    GtkScale *scale = GTK_SCALE(widget(v, "drive"));
    GtkAdjustment *a = gtk_range_get_adjustment(GTK_RANGE(scale));
    const char *tip = "Reset Intensity to +6 dB";
    GtkWidget *reset = find_control(row, GTK_TYPE_BUTTON, tip);
    g_assert_true(gtk_widget_get_prev_sibling(row) == widget(v, "mix-row"));
    g_assert_null(gtk_widget_get_next_sibling(row));
    g_assert_nonnull(find_control(row, GTK_TYPE_LABEL, "Harmonic Warmth"));
    g_assert_nonnull(find_control(row, GTK_TYPE_LABEL, "Intensity"));
    g_assert_nonnull(strstr(gtk_widget_get_tooltip_text(row), "headroom"));
    g_assert_null(find_control(row, GTK_TYPE_SPIN_BUTTON, NULL));
    gtk_test_accessible_assert_property(toggle, GTK_ACCESSIBLE_PROPERTY_LABEL, "Enable Harmonic Warmth");
    gtk_test_accessible_assert_property(scale, GTK_ACCESSIBLE_PROPERTY_LABEL, "Harmonic Warmth intensity in decibels");
    gtk_test_accessible_assert_property(reset, GTK_ACCESSIBLE_PROPERTY_LABEL, tip);
    g_assert_true(gtk_widget_is_sensitive(GTK_WIDGET(toggle)));
    g_assert_true(gtk_widget_is_sensitive(GTK_WIDGET(scale)));
    g_assert_false(gtk_switch_get_active(toggle));
    g_assert_cmpstr(field(v->state, "warmth_set"), ==, "0");
    g_assert_cmpfloat(gtk_adjustment_get_lower(a), ==, -3);
    g_assert_cmpfloat(gtk_adjustment_get_upper(a), ==, 18);
    g_assert_cmpfloat(gtk_adjustment_get_step_increment(a), ==, 1);
    g_assert_cmpint(gtk_range_get_round_digits(GTK_RANGE(scale)), ==, 0);
    g_assert_cmpstr(pango_layout_get_text(gtk_scale_get_layout(scale)), ==, "+6 dB");
    g_assert_false(gtk_widget_is_sensitive(reset));

    gtk_switch_set_active(toggle, TRUE);
    g_assert_cmpstr(v->pending, ==, "warmth");
    settle(v);
    g_assert_true(enabled(v->state, "warmth") && enabled(v->state, "warmth_set"));
    g_assert_cmpstr(field(v->state, "warmth_db"), ==, "6");
    input_event(scale, GDK_BUTTON_PRESS, 1);
    gtk_range_set_value(GTK_RANGE(scale), 12);
    invoke(v, "refresh", NULL);
    g_assert_true(v->dirty);
    gtk_range_set_value(GTK_RANGE(scale), -3);
    g_assert_cmpstr(pango_layout_get_text(gtk_scale_get_layout(scale)), ==, "−3 dB");
    g_assert_cmpfloat(slider_value(scale), ==, 6);
    g_assert_null(v->pending);
    input_event(scale, GDK_BUTTON_RELEASE, 1);
    g_assert_cmpstr(v->pending, ==, "warmth");
    settle(v);
    g_assert_cmpstr(field(v->state, "warmth_db"), ==, "-3");
    gtk_switch_set_active(toggle, FALSE);
    settle(v);
    g_assert_false(enabled(v->state, "warmth"));
    g_assert_cmpfloat(slider_value(scale), ==, -3);
    gtk_range_set_value(GTK_RANGE(scale), 18);
    g_assert_cmpstr(v->pending, ==, "warmth");
    settle(v);
    g_assert_true(gtk_switch_get_active(toggle));
    g_assert_cmpstr(field(v->state, "warmth_db"), ==, "18");
    g_assert_cmpstr(pango_layout_get_text(gtk_scale_get_layout(scale)), ==, "+18 dB");
    g_assert_true(gtk_widget_is_sensitive(reset));
    g_signal_emit_by_name(reset, "clicked");
    g_assert_cmpstr(v->pending, ==, "warmth");
    settle(v);
    g_assert_true(gtk_switch_get_active(toggle));
    g_assert_cmpstr(field(v->state, "warmth_db"), ==, "6");
    g_assert_false(gtk_widget_is_sensitive(reset));
    g_assert_false(enabled(v->state, "bass"));
    g_assert_true(enabled(v->state, "bypass"));
    check_badges(v, 0, 0, 0);
    g_assert_cmpstr(preset_label(v), ==, "Desk 1 (Modified)");
    load_preset(v, "Desk 1");
    g_assert_false(gtk_switch_get_active(toggle));
}

static void bass_controls(struct view *v)
{
    GtkWidget *row = widget(v, "bass-row");
    GtkSwitch *toggle = GTK_SWITCH(widget(v, "bass"));
    GtkScale *scale = GTK_SCALE(widget(v, "boost"));
    GtkAdjustment *a = gtk_range_get_adjustment(GTK_RANGE(scale));
    GtkWidget *reset = find_control(row, GTK_TYPE_BUTTON, "Reset Maximum Boost to +5 dB");
    g_assert_nonnull(find_control(row, GTK_TYPE_LABEL, "Dynamic Bass"));
    g_assert_nonnull(find_control(row, GTK_TYPE_LABEL, "Maximum Boost"));
    g_assert_nonnull(strstr(gtk_widget_get_tooltip_text(row), "headroom"));
    g_assert_null(find_control(row, GTK_TYPE_SPIN_BUTTON, NULL));
    g_assert_true(gtk_widget_is_sensitive(GTK_WIDGET(toggle)));
    g_assert_true(gtk_widget_is_sensitive(GTK_WIDGET(scale)));
    g_assert_false(gtk_switch_get_active(toggle));
    g_assert_cmpstr(field(v->state, "bass_set"), ==, "0");
    g_assert_cmpfloat(gtk_adjustment_get_lower(a), ==, 1);
    g_assert_cmpfloat(gtk_adjustment_get_upper(a), ==, 15);
    g_assert_cmpfloat(gtk_adjustment_get_step_increment(a), ==, 1);
    g_assert_cmpfloat(gtk_adjustment_get_value(a), ==, 5);
    g_assert_true(gtk_scale_get_draw_value(scale));
    g_assert_cmpint(gtk_scale_get_digits(scale), ==, 0);
    g_assert_cmpint(gtk_scale_get_value_pos(scale), ==, GTK_POS_RIGHT);
    g_assert_cmpstr(pango_layout_get_text(gtk_scale_get_layout(scale)), ==, "+5 dB");
    g_assert_false(gtk_widget_is_sensitive(reset));

    input_event(scale, GDK_BUTTON_PRESS, 1);
    gtk_range_set_value(GTK_RANGE(scale), 1);
    gtk_range_set_value(GTK_RANGE(scale), 15);
    g_assert_cmpstr(pango_layout_get_text(gtk_scale_get_layout(scale)), ==, "+15 dB");
    g_assert_cmpfloat(slider_value(scale), ==, 5);
    g_assert_null(v->pending);
    input_event(scale, GDK_BUTTON_RELEASE, 1);
    g_assert_cmpstr(v->pending, ==, "bass");
    settle(v);
    g_assert_true(gtk_switch_get_active(toggle));
    g_assert_true(enabled(v->state, "bass_set"));
    g_assert_cmpstr(field(v->state, "bass_db"), ==, "15");
    g_assert_true(gtk_widget_is_sensitive(reset));
    g_signal_emit_by_name(reset, "clicked");
    g_assert_cmpstr(v->pending, ==, "bass");
    settle(v);
    g_assert_cmpstr(field(v->state, "bass_db"), ==, "5");
    g_assert_false(gtk_widget_is_sensitive(reset));

    g_assert_true(gtk_widget_grab_focus(GTK_WIDGET(scale)));
    input_event(scale, GDK_KEY_PRESS, 11);
    arrow(scale, GDK_KEY_Left);
    arrow(scale, GDK_KEY_Left);
    g_assert_cmpfloat(gtk_adjustment_get_value(a), ==, 3);
    g_assert_null(v->pending);
    input_event(scale, GDK_KEY_RELEASE, 11);
    g_assert_cmpstr(v->pending, ==, "bass");
    settle(v);
    g_assert_cmpstr(field(v->state, "bass_db"), ==, "3");
    g_assert_true(gtk_widget_is_focus(GTK_WIDGET(scale)));
    input_event(scale, GDK_KEY_PRESS, 12);
    arrow(scale, GDK_KEY_Right);
    g_assert_null(v->pending);
    input_event(scale, GDK_KEY_RELEASE, 12);
    settle(v);
    g_assert_cmpstr(field(v->state, "bass_db"), ==, "4");
    g_assert_true(gtk_widget_is_focus(GTK_WIDGET(scale)));
    gtk_switch_set_active(toggle, FALSE);
    g_assert_cmpstr(v->pending, ==, "bass");
    settle(v);
    g_assert_false(enabled(v->state, "bass"));
    g_assert_cmpfloat(gtk_adjustment_get_value(a), ==, 4);
    gtk_switch_set_active(toggle, TRUE);
    settle(v);
    g_assert_true(enabled(v->state, "bass"));
    g_assert_cmpfloat(slider_value(scale), ==, 4);
    g_assert_true(enabled(v->state, "bypass"));
    g_assert_cmpstr(preset_label(v), ==, "Desk 1 (Modified)");
    load_preset(v, "Desk 1");
    g_assert_false(gtk_switch_get_active(toggle));
    g_assert_cmpfloat(gtk_adjustment_get_value(a), ==, 5);
    g_assert_false(gtk_widget_is_sensitive(reset));
}

static void limiter_controls(struct view *v)
{
    GtkSwitch *toggle = GTK_SWITCH(widget(v, "limiter"));
    GtkScale *scale = GTK_SCALE(widget(v, "ceiling"));
    GtkAdjustment *a = gtk_range_get_adjustment(GTK_RANGE(scale));
    g_assert_true(gtk_widget_is_sensitive(GTK_WIDGET(toggle)));
    g_assert_true(gtk_widget_is_sensitive(GTK_WIDGET(scale)));
    g_assert_false(gtk_switch_get_active(toggle));
    g_assert_null(find_control(widget(v, "limiter-row"), GTK_TYPE_SPIN_BUTTON, NULL));
    const char *tip = "Reset Output Limiter to −1 dBFS";
    GtkWidget *reset = find_control(widget(v, "limiter-row"), GTK_TYPE_BUTTON, tip);
    gtk_test_accessible_assert_property(reset, GTK_ACCESSIBLE_PROPERTY_LABEL, tip);
    g_assert_false(gtk_widget_is_sensitive(reset));
    g_assert_cmpfloat(gtk_adjustment_get_lower(a), ==, -12);
    g_assert_cmpfloat(gtk_adjustment_get_upper(a), ==, 0);
    g_assert_cmpfloat(gtk_adjustment_get_step_increment(a), ==, 0.1);
    g_assert_true(gtk_scale_get_draw_value(scale));
    g_assert_cmpint(gtk_scale_get_digits(scale), ==, 1);
    g_assert_cmpint(gtk_scale_get_value_pos(scale), ==, GTK_POS_RIGHT);
    g_assert_cmpfloat(gtk_adjustment_get_value(a), ==, -1);

    input_event(scale, GDK_BUTTON_PRESS, 1);
    gtk_range_set_value(GTK_RANGE(scale), -12);
    gtk_range_set_value(GTK_RANGE(scale), -1.2);
    g_assert_null(v->pending);
    input_event(scale, GDK_BUTTON_RELEASE, 1);
    g_assert_cmpstr(v->pending, ==, "limiter");
    settle(v);
    g_assert_true(gtk_switch_get_active(toggle));
    g_assert_true(enabled(v->state, "limiter_set"));
    g_assert_cmpfloat(g_ascii_strtod(field(v->state, "limiter_db"), NULL), ==, -1.2);
    g_assert_true(gtk_widget_grab_focus(GTK_WIDGET(scale)));
    g_assert_true(gtk_widget_is_focus(GTK_WIDGET(scale)));
    input_event(scale, GDK_KEY_PRESS, 11);
    arrow(scale, GDK_KEY_Left);
    g_assert_cmpfloat_with_epsilon(gtk_adjustment_get_value(a), -1.3, 1e-6);
    arrow(scale, GDK_KEY_Left);
    g_assert_null(v->pending);
    input_event(scale, GDK_KEY_RELEASE, 11);
    g_assert_cmpstr(v->pending, ==, "limiter");
    settle(v);
    g_assert_cmpstr(field(v->state, "limiter_db"), ==, "-1.4");
    g_assert_true(gtk_widget_is_focus(GTK_WIDGET(scale)));
    input_event(scale, GDK_KEY_PRESS, 12);
    arrow(scale, GDK_KEY_Right);
    g_assert_cmpfloat_with_epsilon(gtk_adjustment_get_value(a), -1.3, 1e-6);
    arrow(scale, GDK_KEY_Right);
    g_assert_null(v->pending);
    input_event(scale, GDK_KEY_RELEASE, 12);
    g_assert_cmpstr(v->pending, ==, "limiter");
    GtkWidget *menu = find_control(GTK_WIDGET(v->window), GTK_TYPE_MENU_BUTTON, "Main Menu");
    g_assert_true(gtk_widget_grab_focus(menu));
    GtkWidget *focus = gtk_window_get_focus(v->window);
    settle(v);
    g_assert_true(gtk_window_get_focus(v->window) == focus);
    g_assert_cmpstr(field(v->state, "limiter_db"), ==, "-1.2");
    gtk_switch_set_active(toggle, FALSE);
    g_assert_cmpstr(v->pending, ==, "limiter");
    settle(v);
    g_assert_false(enabled(v->state, "limiter"));
    g_assert_cmpfloat_with_epsilon(gtk_adjustment_get_value(a), -1.2, 1e-6);
    gtk_switch_set_active(toggle, TRUE);
    settle(v);
    g_assert_true(enabled(v->state, "limiter"));
    g_assert_cmpfloat(slider_value(scale), ==, -1.2);
    g_assert_true(gtk_widget_is_sensitive(reset));
    g_signal_emit_by_name(reset, "clicked");
    g_assert_cmpstr(v->pending, ==, "limiter");
    settle(v);
    g_assert_cmpfloat(slider_value(scale), ==, -1);
    g_assert_cmpstr(field(v->state, "limiter_db"), ==, "-1.0");
    g_assert_false(gtk_widget_is_sensitive(reset));
    g_assert_true(enabled(v->state, "bypass"));
    g_assert_cmpstr(preset_label(v), ==, "Desk 1 (Modified)");
    load_preset(v, "Desk 1");
    g_assert_false(gtk_switch_get_active(toggle));
    g_assert_cmpfloat(gtk_adjustment_get_value(a), ==, -1);
}

static void other_client_load(struct view *v, const char *name)
{
    g_autoptr(GSubprocess) process = start_controller(edit_route(v->state), "load", name, NULL, NULL);
    g_assert_nonnull(process);
    g_assert_true(g_subprocess_communicate_utf8(process, NULL, NULL, NULL, NULL, NULL));
    g_assert_true(g_subprocess_get_successful(process));
}

static void stale_preset(struct view *v)
{
    g_assert_nonnull(strstr(adw_alert_dialog_get_body(ADW_ALERT_DIALOG(dialog(v))), "current preset changed"));
    adw_dialog_force_close(dialog(v));
    g_assert_cmpstr(preset_label(v), ==, "Desk 1");
    g_assert_cmpint(g_menu_model_get_n_items(menu(v, "load")), ==, 2);
}

static void preset_edits(struct view *v)
{
    g_assert_cmpstr(preset_label(v), ==, "Desk 1");
    invoke(v, "save-as", NULL);
    AdwDialog *prompt = dialog(v);
    invoke(v, "bypass", NULL);
    invoke(v, "save", NULL);
    g_assert_null(v->pending);
    g_assert_true(dialog(v) == prompt);
    enter_name(v, "save", "Test_1");
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(widget(v, "db")), -12);
    settle(v);
    g_assert_cmpstr(preset_label(v), ==, "Test_1 (Modified)");
    invoke(v, "refresh", NULL);
    settle(v);
    g_assert_cmpstr(preset_label(v), ==, "Test_1 (Modified)");
    g_assert_true(gtk_widget_grab_focus(widget(v, "save")));
    GtkWidget *focus = gtk_window_get_focus(v->window);
    invoke(v, "save", NULL);
    g_assert_cmpstr(v->pending, ==, "current-replace");
    g_assert_false(available(v, "save") || available(v, "bypass"));
    settle(v);
    g_assert_true(gtk_window_get_focus(v->window) == focus);
    g_assert_cmpstr(preset_label(v), ==, "Test_1");

    /* Preset edits on the same route need not produce a watch notification. */
    other_client_load(v, "Desk 1");
    click(v, "save");
    settle(v);
    stale_preset(v);
    load_preset(v, "Test_1");
    g_assert_cmpfloat(gtk_spin_button_get_value(GTK_SPIN_BUTTON(widget(v, "db"))), ==, -12);

    /* A mandatory snapshot is allowed through. Its new selection must not
     * become the subject of an older prompt. */
    invoke(v, "rename", NULL);
    AdwAlertDialog *rename = ADW_ALERT_DIALOG(dialog(v));
    gtk_editable_set_text(GTK_EDITABLE(adw_alert_dialog_get_extra_child(rename)), "Wrong");
    other_client_load(v, "Desk 1");
    request(v, "snapshot", NULL);
    settle(v);
    g_signal_emit_by_name(rename, "response", "rename");
    adw_dialog_force_close(ADW_DIALOG(rename));
    g_assert_null(v->pending);
    g_assert_cmpstr(preset_label(v), ==, "Desk 1");
    load_preset(v, "Test_1");
    invoke(v, "rename", NULL);
    enter_name(v, "rename", "Test 2");
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(widget(v, "db")), -9);
    settle(v);
    load_preset(v, "Test 2");
    g_assert_cmpfloat(gtk_spin_button_get_value(GTK_SPIN_BUTTON(widget(v, "db"))), ==, -12);
    invoke(v, "delete", NULL);
    other_client_load(v, "Desk 1");
    invoke(v, "refresh", NULL);
    g_assert_null(v->pending);
    g_assert_true(v->dirty);
    g_assert_cmpstr(preset_label(v), ==, "Test 2");
    accept(v, "delete");
    stale_preset(v);
    load_preset(v, "Test 2");
    invoke(v, "delete", NULL);
    accept(v, "delete");
    g_assert_false(available(v, "rename") || available(v, "delete"));
    g_assert_cmpint(g_menu_model_get_n_items(menu(v, "load")), ==, 1);
    g_assert_cmpfloat(gtk_spin_button_get_value(GTK_SPIN_BUTTON(widget(v, "db"))), ==, -12);
    load_preset(v, "Desk 1");
}

static void deactivate(struct view *v)
{
    g_assert_true(adw_switch_row_get_active(ADW_SWITCH_ROW(widget(v, "route"))));
    route_click(v, "deactivate");
    g_assert_cmpstr(field(v->state, "route"), ==, "inactive");
    check_switch(v, "System Output", FALSE);
}

static void remember(struct view *v)
{
    check_switch(v, "Entire Output", TRUE);
    g_assert_cmpstr(field(v->state, "mode"), ==, "device");
    g_assert_cmpstr(field(v->state, "target"), !=, field(v->state, "default_output"));
    g_assert_nonnull(strstr(output_text(v), "test.spare"));
    g_assert_cmpstr(field(v->state, "trim_scale"), ==, "0");
    g_assert_cmpstr(field(v->state, "bands"), ==, "");
    g_assert_cmpstr(field(v->state, "graphic_bands"), ==, "");
    g_assert_false(enabled(v->state, "bypass") || enabled(v->state, "last_settings"));
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(widget(v, "db")), -9);
    settle(v);
    save_as(v, "Desk 2");
    bypass_click(v, TRUE);
    g_assert_cmpstr(preset_label(v), ==, "Desk 2");
    g_assert_cmpint(g_menu_model_get_n_items(menu(v, "load")), ==, 2);
    load_preset(v, "Desk 1");
    g_assert_true(enabled(v->state, "trim"));
    check_layers(v, TRUE, TRUE);
    gtk_switch_set_active(GTK_SWITCH(widget(v, "trim")), FALSE);
    settle(v);
    gtk_switch_set_active(GTK_SWITCH(widget(v, "eq")), FALSE);
    settle(v);
    choose_file(v, widget(v, "convolution"), "/tmp/Room <L & R>.irs");
    g_assert_false(gtk_widget_get_visible(widget(v, "mix-row")));
    click(v, "convolution");
    gtk_range_set_value(GTK_RANGE(v->mix), 37);
    settle(v);
    gtk_drop_down_set_selected(GTK_DROP_DOWN(widget(v, "crossfeed-profile")), 1);
    settle(v);
    g_assert_cmpstr(preset_label(v), ==, "Desk 1 (Modified)");
    deactivate(v);
    check_default(v, "test.destination");
    device_event(v, "remove", 1);
}

static void wait_follow(struct view *v, const char *state)
{
    guint timeout = g_timeout_add(5000, event_timeout, (gpointer)state);
    while (v->pending || v->dirty || !g_str_equal(field(v->state, "follow"), state))
        g_main_context_iteration(NULL, TRUE);
    g_source_remove(timeout);
    check_switch(v, "System Output", TRUE);
    g_assert_true(following(v->state));
}

static void follow_spare(struct view *v, const char *state)
{
    check_default(v, "test.destination");
    g_assert_cmpstr(field(v->state, "preferred_mode"), ==, "device");
    route_click(v, "follow");
    wait_follow(v, "pending");
    g_assert_true(enabled(v->state, "bypass") && enabled(v->state, "trim"));
    g_assert_false(enabled(v->state, "ir"));
    check_layers(v, FALSE, FALSE);
    device_event(v, "add", 2);
    g_autofree char *spare = spare_token(v);
    field_event(v, "default-spare", "target", spare);
    wait_follow(v, state);
    g_assert_nonnull(strstr(output_text(v), "test.spare"));
}

static void restore_settings(struct view *v)
{
    follow_spare(v, "pending");
    g_assert_true(enabled(v->state, "ir"));
    g_assert_false(adw_preferences_row_get_use_markup(ADW_PREFERENCES_ROW(widget(v, "convolution"))));
    g_assert_cmpstr(adw_action_row_get_subtitle(ADW_ACTION_ROW(widget(v, "convolution"))), ==,
                    "Room <L & R>.irs\nTrue stereo · 48 kHz · PCM32 · 341 ms · 37% mix");
    g_assert_false(gtk_widget_get_visible(widget(v, "mix-row")));
    click(v, "convolution");
    g_assert_true(gtk_widget_get_visible(widget(v, "mix-row")));
    g_assert_cmpfloat(gtk_range_get_value(GTK_RANGE(v->mix)), ==, 37);
    g_assert_cmpfloat(slider_value(v->mix), ==, 37);
    g_assert_true(gtk_switch_get_active(GTK_SWITCH(widget(v, "crossfeed"))));
    g_assert_cmpuint(gtk_drop_down_get_selected(GTK_DROP_DOWN(widget(v, "crossfeed-profile"))), ==, 1);

    /* Keep the same player and window open across real A/B/A changes. */
    g_autofree char *spare = spare_token(v);
    field_event(v, "play-effects", "follow", "ready");
    field_event(v, "default-original", "trim", "1");
    wait_follow(v, "ready");
    g_assert_nonnull(strstr(output_text(v), "test.destination"));
    g_assert_false(gtk_switch_get_active(GTK_SWITCH(widget(v, "crossfeed"))));
    g_assert_false(gtk_switch_get_active(GTK_SWITCH(widget(v, "ir"))));
    field_event(v, "default-spare", "ir_mix", "37");
    wait_follow(v, "ready");
    g_assert_cmpstr(field(v->state, "target"), ==, spare);
    g_assert_nonnull(strstr(output_text(v), "test.spare"));
    g_assert_true(gtk_switch_get_active(GTK_SWITCH(widget(v, "crossfeed"))));
    g_assert_true(gtk_switch_get_active(GTK_SWITCH(widget(v, "ir"))));
    field_event(v, "stop", "follow", "pending");
    g_assert_false(gtk_widget_get_visible(widget(v, "mix-row")));
    click(v, "convolution");
    g_assert_cmpfloat(slider_value(v->mix), ==, 37);
    g_printerr("GTK: open window followed two running output changes\n");
    g_hash_table_replace(v->state->fields, "binding", "0:0:0");
    gtk_range_set_value(GTK_RANGE(v->mix), 75);
    settle(v);
    g_assert_true(ADW_IS_ALERT_DIALOG(dialog(v)));
    adw_dialog_force_close(dialog(v));
    g_assert_cmpfloat(slider_value(v->mix), ==, 37);
    g_assert_cmpstr(field(v->state, "ir_mix"), ==, "37");
    g_assert_cmpstr(preset_label(v), ==, "Desk 1 (Modified)");
    g_assert_cmpfloat(gtk_spin_button_get_value(GTK_SPIN_BUTTON(widget(v, "db"))), ==, -6);
    g_assert_true(enabled(v->state, "bypass"));
    g_assert_false(enabled(v->state, "trim"));
    check_layers(v, TRUE, FALSE);
    g_assert_cmpfloat(g_ascii_strtod(field(v->state, "trim_scale"), NULL), >, 0);
    GtkStack *pages = open_eq(v, "graphic");
    g_assert_cmpfloat(gtk_range_get_value(GTK_RANGE(gtk_grid_get_child_at(eq_grid(pages), 5, 0))), ==, 3);
    adw_dialog_force_close(dialog(v));
    g_assert_null(v->pending);
    load_preset(v, "Desk 1");
    g_assert_true(enabled(v->state, "trim"));
    check_layers(v, TRUE, TRUE);
    deactivate(v);
    device_event(v, "remove", 1);
}

static void start_follow(struct view *v)
{
    g_assert_cmpstr(field(v->state, "route"), ==, "inactive");
    check_switch(v, "System Output", FALSE);
    route_click(v, "follow");
    wait_follow(v, "waiting");
    g_assert_cmpstr(field(v->state, "follow"), ==, "waiting");
    g_assert_cmpstr(field(v->state, "mode"), ==, "follow");
    g_assert_cmpstr(field(v->state, "target"), ==, "");
    g_assert_false(available(v, "restore") || available(v, "save-as"));
    g_assert_false(gtk_widget_is_sensitive(widget(v, "effects")) || gtk_widget_is_sensitive(widget(v, "bypass")));
    g_assert_false(adw_banner_get_revealed(ADW_BANNER(widget(v, "recovery"))));
    g_assert_nonnull(strstr(output_text(v), "Waiting"));
}

static gboolean unlock_runtime(gpointer data)
{
    g_assert_cmpint(flock(GPOINTER_TO_INT(data), LOCK_UN), ==, 0);
    return G_SOURCE_REMOVE;
}

static void follow_output(struct view *v)
{
    AdwActionRow *status = ADW_ACTION_ROW(widget(v, "route"));
    device_event(v, "disconnect", 0);
    start_follow(v);
    route_click(v, "deactivate");
    start_follow(v);
    g_autofree char *route = g_strdup(field(v->state, "route"));

    /* A snapshot can collide with a writer after the last watch event.
     * Releasing the private runtime lock does not emit another event. */
    g_autofree char *dir = g_build_filename(g_get_user_runtime_dir(), "tonewood", NULL);
    int fd = open(dir, O_RDONLY | O_CLOEXEC);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(flock(fd, LOCK_EX | LOCK_NB), ==, 0);
    request(v, "snapshot", NULL);
    g_assert_false(gtk_widget_is_sensitive(widget(v, "route")));
    g_timeout_add(50, unlock_runtime, GINT_TO_POINTER(fd));
    settle(v);
    g_assert_cmpstr(field(v->state, "route"), ==, route);
    g_assert_nonnull(strstr(adw_action_row_get_subtitle(status), "Waiting"));
    g_assert_true(gtk_widget_is_sensitive(widget(v, "route")));
    g_printerr("GTK: refreshed after lock contention without another graph event\n");

    /* A controller timeout must not leave stale controls or a retry timer. */
    g_assert_cmpint(flock(fd, LOCK_EX | LOCK_NB), ==, 0);
    request(v, "snapshot", NULL);
    while (v->pending) g_main_context_iteration(NULL, TRUE);
    close(fd);
    g_assert_null(v->state);
    g_assert_false(v->dirty);
    g_assert_cmpuint(v->refresh_id, ==, 0);
    g_assert_false(gtk_widget_get_visible(widget(v, "spinner")));
    g_assert_true(available(v, "refresh"));
    field_event(v, "reconnect", "follow", "pending");
    g_assert_cmpstr(field(v->state, "route"), ==, route);
    g_assert_cmpstr(field(v->state, "check"), ==, "pending");
    g_assert_nonnull(strstr(adw_action_row_get_subtitle(status), "Idle"));
    g_assert_false(available(v, "verify"));
    g_assert_true(gtk_widget_is_sensitive(widget(v, "effects")));
    check_bypass(v, FALSE);
    load_preset(v, "Desk 1");

    /* A stale slider release must not be replayed against the refreshed binding. */
    category(v, "levels");
    GtkScale *strength = GTK_SCALE(widget(v, "strength"));
    input_event(strength, GDK_BUTTON_PRESS, 1);
    gtk_range_set_value(GTK_RANGE(strength), -30);
    g_hash_table_replace(v->state->fields, "binding", "0:0:0");
    input_event(strength, GDK_BUTTON_RELEASE, 1);
    g_assert_cmpstr(v->pending, ==, "compression");
    settle(v);
    g_assert_true(ADW_IS_ALERT_DIALOG(dialog(v)));
    adw_dialog_force_close(dialog(v));
    g_assert_false(gtk_switch_get_active(GTK_SWITCH(widget(v, "compression"))));
    g_assert_cmpfloat(slider_value(strength), ==, -24);
    g_assert_cmpstr(field(v->state, "compression_set"), ==, "0");

    /* Keep the old controls alive for a late release while Stereo Tools has
     * a command in flight. It must not replace or append to that queue. */
    GtkWidget *old_slider = gtk_grid_get_child_at(eq_grid(open_eq(v, "graphic")), 0, 0);
    g_autoptr(AdwDialog) old = g_object_ref(dialog(v));
    gtk_range_set_value(GTK_RANGE(old_slider), 2);
    adw_dialog_force_close(old);
    struct stereo_editor *e = open_stereo(v);
    adw_switch_row_set_active(e->swap, TRUE);
    adw_switch_row_set_active(e->invert_left, TRUE);
    release_slider(old_slider, FALSE);
    g_assert_null(v->edit_next[EDIT_GRAPHIC]);
    g_assert_cmpstr(v->edit_next[EDIT_STEREO], ==, "100:0:1:0:0:1:0");
    /* Even a matching stereo reply for another generation must discard the queue. */
    g_hash_table_replace(v->state->fields, "binding", "0:0:0");
    settle(v);
    g_assert_null(v->edit_next[EDIT_STEREO]);
    g_assert_null(adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(v->window)));
    g_assert_cmpstr(field(v->state, "stereo_settings"), ==, "100:0:1:0:0:0:0");
    load_preset(v, "Desk 1");

    /* External Refresh must defer, but a mandatory read with a new binding
     * retires even an unsent draft. A delayed file cannot target it either. */
    GtkStack *draft = open_eq(v, "graphic");
    gtk_stack_set_visible_child_name(draft, "parametric");
    gtk_spin_button_set_value(preamp(v), -8);
    g_assert_false(adw_dialog_get_can_close(dialog(v)));
    invoke(v, "refresh", NULL);
    g_assert_true(v->dirty);
    g_assert_null(v->pending);
    g_hash_table_replace(v->state->fields, "binding", "0:0:0");
    request(v, "snapshot", NULL);
    settle(v);
    g_assert_null(v->editor);
    g_assert_null(adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(v->window)));
    g_assert_cmpstr(field(v->state, "preamp_db"), ==, "-3");
    picked = "/tmp/parametric.txt";
    invoke(v, "autoeq", NULL);
    g_assert_true(v->picking);
    g_hash_table_replace(v->state->fields, "binding", "0:0:0");
    while (v->picking) g_main_context_iteration(NULL, TRUE);
    g_assert_null(v->pending);
    invoke(v, "refresh", NULL);
    settle(v);
    check_layers(v, TRUE, TRUE);

    /* A matching first reply on a different generation confirms neither queued stage. */
    GtkStack *pages = open_eq(v, "graphic");
    gtk_spin_button_set_value(preamp(v), -5);
    gtk_spin_button_set_value(preamp(v), -6);
    g_assert_nonnull(v->edit_next[EDIT_GRAPHIC]);
    gtk_stack_set_visible_child_name(pages, "parametric");
    gtk_spin_button_set_value(preamp(v), -8);
    g_signal_emit_by_name(adw_dialog_get_default_widget(dialog(v)), "clicked");
    g_assert_nonnull(v->edit_next[EDIT_EQ]);
    g_autofree char *stale = g_strconcat(field(v->state, "binding"), "1", NULL);
    g_hash_table_replace(v->state->fields, "binding", stale);
    settle(v);
    g_assert_cmpstr(field(v->state, "graphic_preamp_db"), ==, "-5");
    g_assert_cmpstr(field(v->state, "preamp_db"), ==, "-3");
    g_assert_null(v->edit_next[EDIT_GRAPHIC]);
    g_assert_null(v->edit_next[EDIT_EQ]);
    field_event(v, "play-effects", "check", "cached");
    g_assert_cmpstr(field(v->state, "follow"), ==, "ready");
    g_assert_nonnull(strstr(adw_action_row_get_subtitle(status), "Running"));
    invoke(v, "verify", NULL);
    settle(v);
    g_assert_null(adw_application_window_get_visible_dialog(ADW_APPLICATION_WINDOW(v->window)));
    field_event(v, "stop", "check", "pending");

    /* Losing just the observer must not leave the next switch invisible. */
    g_autoptr(GDataInputStream) original = g_object_ref(v->watch);
    guint reconnect = send_event("lose-watch");
    while (v->pending || v->dirty || !v->watch || v->watch == original)
        g_main_context_iteration(NULL, TRUE);
    g_source_remove(reconnect);
    g_assert_cmpstr(field(v->state, "route"), ==, route);

    /* After a desktop pause, losing Bluetooth must prepare the speakers
     * without a manual refresh, restart or request to resume the player. */
    g_autofree char *speakers = g_strdup(field(v->state, "target"));
    category(v, "spatial");
    field_event(v, "bluetooth", "graphic_preamp_db", "0");
    g_assert_true(gtk_widget_get_mapped(GTK_WIDGET(v->width)));
    check_badges(v, 0, 0, 0);
    g_assert_cmpstr(field(v->state, "preamp_db"), ==, "0");
    g_assert_cmpstr(field(v->state, "target"), !=, speakers);
    g_assert_nonnull(strstr(output_text(v), "Bluetooth"));
    bypass_click(v, TRUE);
    category(v, "levels");
    check_bypass(v, TRUE);
    field_event(v, "remove", "graphic_preamp_db", "-5");
    check_bypass(v, FALSE);
    g_assert_true(gtk_widget_get_mapped(widget(v, "level")));
    g_assert_cmpfloat(slider_value(GTK_SCALE(widget(v, "level"))), ==, -6);
    check_badges(v, 2, 0, 1);
    g_assert_cmpstr(field(v->state, "preamp_db"), ==, "-3");
    g_assert_nonnull(strstr(output_text(v), "test.destination"));
    g_assert_cmpstr(field(v->state, "target"), ==, speakers);
    g_assert_cmpstr(field(v->state, "route"), ==, route);
    g_assert_cmpstr(field(v->state, "follow"), ==, "pending");
    field_event(v, "play-effects", "follow", "ready");
    field_event(v, "stop", "check", "pending");
    g_autofree char *binding = g_strdup(field(v->state, "binding"));
    field_event(v, "disconnect", "follow", "waiting");
    g_assert_false(gtk_widget_is_sensitive(widget(v, "effects")) || available(v, "load"));
    field_event(v, "reconnect", "follow", "pending");
    g_assert_cmpstr(field(v->state, "binding"), !=, binding);
    g_assert_cmpstr(field(v->state, "route"), ==, route);
    deactivate(v);
    check_default(v, "test.destination");
}

static void exercise(struct view *v, const char *step)
{
    settle(v);
    g_assert_nonnull(v->watch);
    if (g_str_equal(step, "follow")) {
        follow_output(v);
    } else if (g_str_equal(step, "defaults")) {
        defaults(v);
    } else if (g_str_equal(step, "hotplug")) {
        hotplug(v);
    } else if (g_str_equal(step, "active")) {
        g_autofree char *route = g_strdup(field(v->state, "route"));
        check_switch(v, "Selected Streams Only", TRUE);
        device_event(v, "add", 2);
        g_autofree char *spare = spare_token(v);
        field_event(v, "default-spare", "default_output", spare);
        g_assert_nonnull(strstr(output_text(v), "test.destination"));
        g_assert_null(strstr(output_text(v), "test.spare"));
        device_event(v, "remove", 1);
        playback(v);
        g_assert_cmpstr(field(v->state, "route"), ==, route);
    } else if (g_str_equal(step, "lost")) {
        g_autofree char *lost = g_strdup(field(v->state, "target"));
        device_event(v, "disconnect", 0);
        g_assert_cmpstr(field(v->state, "route"), ==, "inactive");
        check_switch(v, "System Output", FALSE);
        g_assert_nonnull(strstr(output_text(v), "No system output"));
        device_event(v, "reconnect", 1);
        check_default(v, "test.destination");
        g_assert_cmpstr(field(v->state, "default_output"), !=, lost);
        g_assert_null(v->pending);
    } else if (g_str_equal(step, "open")) {
        g_assert_null(parse_snapshot("version\t2\nroute\tinactive\n"));
        g_assert_null(parse_snapshot("version\t1\nroute\t1:2\n"));
        g_assert_null(parse_snapshot("version\t1\nroute\tinactive\noutput\t1:2"));
        optional_snapshots(v);
    } else if (g_str_equal(step, "configure")) {
        check_switch(v, "Selected Streams Only", TRUE);
        g_assert_cmpstr(field(v->state, "mode"), ==, "explicit");
        g_assert_false(enabled(v->state, "trim"));
        effect_pages(v);
        graphic_editor(v);
        layer_controls(v);
        category(v, "levels");
        gain_controls(v);
        category(v, "spatial");
        stereo_controls(v);
        g_assert_true(enabled(v->state, "trim"));
        failed_eq(v);
        save_as(v, "Desk 1");
        category(v, "levels");
        preset_edits(v);
        check_badges(v, 2, 0, 1);
        invoke(v, "bypass", NULL);
        g_assert_cmpstr(v->pending, ==, "bypass");
        settle(v);
        check_bypass(v, TRUE);
        check_badges(v, 0, 0, 0);
    } else if (g_str_equal(step, "edit")) {
        imports(v);
        extended_filters(v);
        g_assert_false(gtk_widget_get_visible(widget(v, "mix-row")));
        g_assert_true(gtk_widget_is_ancestor(widget(v, "import-ir"), widget(v, "convolution")));
        choose_file(v, widget(v, "import-ir"), "/tmp/stereo.wav");
        g_assert_true(enabled(v->state, "ir"));
        g_assert_cmpstr(adw_action_row_get_subtitle(ADW_ACTION_ROW(widget(v, "convolution"))), ==,
                        "stereo.wav\nStereo · 48 kHz · PCM16 · 100 ms");
        mix_controls(v);
        choose_file(v, widget(v, "import-ir"), NULL);
        g_assert_false(gtk_widget_get_visible(widget(v, "mix-row")));
        choose_file(v, widget(v, "import-ir"), "/tmp/parametric.txt");
        g_assert_true(ADW_IS_ALERT_DIALOG(dialog(v)));
        g_assert_nonnull(strstr(adw_alert_dialog_get_body(ADW_ALERT_DIALOG(dialog(v))), "RIFF/WAVE"));
        adw_dialog_force_close(dialog(v));
        g_assert_true(gtk_switch_get_active(GTK_SWITCH(widget(v, "ir"))));
        gtk_switch_set_active(GTK_SWITCH(widget(v, "trim")), FALSE);
        settle(v);
        g_assert_false(enabled(v->state, "trim"));
        g_assert_cmpstr(preset_label(v), ==, "Desk 1 (Modified)");
        load_preset(v, "Desk 1");
        g_assert_false(gtk_widget_get_visible(widget(v, "mix-row")));
        g_assert_true(enabled(v->state, "trim") && enabled(v->state, "bypass"));
        category(v, "spatial");
        crossfeed_controls(v);
        category(v, "levels");
        compression_controls(v);
        category(v, "tone");
        warmth_controls(v);
        bass_controls(v);
        category(v, "levels");
        limiter_controls(v);
        bypass_click(v, FALSE);
        check_badges(v, 2, 0, 1);
        running_eq(v);
    } else if (g_str_equal(step, "remember")) {
        remember(v);
    } else if (g_str_equal(step, "broken")) {
        follow_spare(v, "failed");
        g_assert_nonnull(strstr(output_text(v), "Could not prepare"));
        g_assert_false(gtk_widget_is_sensitive(widget(v, "effects")) || available(v, "restore"));
        deactivate(v);
        device_event(v, "remove", 1);
    } else if (g_str_equal(step, "resume")) {
        restore_settings(v);
    } else if (g_str_equal(step, "recover")) {
        g_assert_false(available(v, "save-as") || available(v, "load"));
        g_assert_false(gtk_widget_is_sensitive(widget(v, "effects")));
        g_assert_false(gtk_widget_is_sensitive(widget(v, "stereo-tools")));
        g_assert_false(gtk_widget_is_sensitive(widget(v, "compression")));
        g_assert_false(gtk_widget_is_sensitive(widget(v, "warmth")));
        g_assert_false(gtk_widget_is_sensitive(widget(v, "bass")));
        g_assert_false(gtk_widget_is_sensitive(widget(v, "limiter")));
        g_assert_true(adw_banner_get_revealed(ADW_BANNER(widget(v, "recovery"))));
        g_assert_false(g_action_group_get_action_enabled(G_ACTION_GROUP(gtk_window_get_application(v->window)), "verify"));
        g_assert_false(gtk_widget_is_sensitive(widget(v, "bypass")));
        g_assert_nonnull(strstr(output_text(v), "Effect change interrupted"));
        g_signal_emit_by_name(widget(v, "recovery"), "button-clicked");
        g_assert_nonnull(strstr(adw_alert_dialog_get_body(ADW_ALERT_DIALOG(dialog(v))), "gain and limiting"));
        accept(v, "bypass");
        check_bypass(v, TRUE);
    } else {
        g_assert_cmpstr(step, ==, "deactivate");
        g_assert_cmpstr(field(v->state, "check"), ==, "unavailable");
        g_assert_false(gtk_widget_is_sensitive(widget(v, "effects")));
        g_assert_false(gtk_widget_is_sensitive(widget(v, "strength")));
        g_assert_false(gtk_widget_is_sensitive(widget(v, "drive")));
        g_assert_false(gtk_widget_is_sensitive(widget(v, "boost")));
        g_assert_false(gtk_widget_is_sensitive(widget(v, "ceiling")));
        g_assert_false(available(v, "save-as") || available(v, "restore"));
        deactivate(v);
    }
}

static const char *scenario;

static gboolean drive(gpointer data)
{
    struct view *v = data;
    /* Without a browser, Broadway can take seconds to finish each GtkSwitch animation. */
    g_object_set(gtk_settings_get_default(), "gtk-enable-animations", FALSE, NULL);
    if (g_str_has_prefix(scenario, "appearance"))
        appearance(v, scenario);
    else if (g_str_equal(scenario, "preferences"))
        switch_preferences(v);
    else
        exercise(v, scenario);
    if (g_str_equal(scenario, "configure"))
        g_action_group_activate_action(G_ACTION_GROUP(gtk_window_get_application(v->window)), "quit", NULL);
    else
        gtk_window_close(v->window);
    return G_SOURCE_REMOVE;
}

int main(int argc, char **argv)
{
    g_assert_cmpstr(g_getenv("PIPEWIRE_RUNTIME_DIR"), ==, "/run/phase1");
    /* Evaluate the real preview math without opening a display during impulse measurements. */
    if (argc > 3 && g_str_equal(argv[1], "predict")) {
        struct response r = { .rate = g_ascii_strtod(argv[2], NULL) };
        int type;
        double hz, gain, q;
        while (scanf("%d %lf %lf %lf", &type, &hz, &gain, &q) == 4)
            response_add(&r, type, hz, gain, q);
        g_assert_true(feof(stdin));
        for (int i = 3; i < argc; i++)
            g_print("%.9f\n", response_db(&r, g_ascii_strtod(argv[i], NULL)));
        return 0;
    }
    g_assert_cmpint(argc, ==, 2);
    if (g_str_equal(argv[1], "--preferences"))
        return application_main(argc, argv);
    scenario = argv[1];
    struct view v = {0};
    g_autoptr(AdwApplication) app = create_application(&v);
    g_application_set_resource_base_path(G_APPLICATION(app), "/io/github/coxackie/Tonewood");
    gboolean preferences = g_str_equal(scenario, "preferences");
    if (preferences)
        argv[1] = "--preferences";
    else
        g_application_set_flags(G_APPLICATION(app), G_APPLICATION_HANDLES_COMMAND_LINE | G_APPLICATION_NON_UNIQUE);
    g_idle_add(drive, &v);
    int result = g_application_run(G_APPLICATION(app), preferences ? 2 : 1, argv);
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
