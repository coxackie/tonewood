#include "preferences.h"
#include "applications.h"
#include "client.h"
#include <adwaita.h>

static const char *const styles[] = { "system", "light", "dark", NULL };
static const AdwColorScheme schemes[] = {
    ADW_COLOR_SCHEME_DEFAULT, ADW_COLOR_SCHEME_FORCE_LIGHT, ADW_COLOR_SCHEME_FORCE_DARK
};
static const char *const accents[] = {
    "system", "blue", "teal", "green", "yellow", "orange", "red", "pink", "purple", "slate", NULL
};

struct switch_setting {
    GtkWindow *window;
    AdwSwitchRow *row;
    const char *name, *subtitle, *unavailable, *failure;
    const char *pending;
    gboolean reload;
};

struct preferences {
    AdwStyleManager *manager;
    GtkCssProvider *css;
    guint style, accent;
    AdwPreferencesDialog *dialog;
    AdwComboRow *style_row, *accent_row;
    struct switch_setting login, guard;
};

static guint choice(GKeyFile *file, const char *key, const char *const *names)
{
    g_autofree char *name = g_key_file_get_string(file, "appearance", key, NULL);
    for (guint i = 1; names[i]; i++)
        if (!g_strcmp0(name, names[i]))
            return i;
    return 0;
}

static char *appearance_path(void)
{
    const char *base = g_getenv("XDG_CONFIG_HOME");
    if (base && g_path_is_absolute(base))
        return g_build_filename(base, "tonewood", "gtk.conf", NULL);
    const char *home = g_getenv("HOME");
    if (!home || !g_path_is_absolute(home)) return NULL;
    return g_build_filename(home, ".config", "tonewood", "gtk.conf", NULL);
}

static gboolean save_appearance(guint style, guint accent)
{
    g_autofree char *path = appearance_path();
    if (!path) return FALSE;
    g_autofree char *dir = g_path_get_dirname(path);
    g_autoptr(GKeyFile) file = g_key_file_new();
    g_key_file_set_string(file, "appearance", "color-style", styles[style]);
    g_key_file_set_string(file, "appearance", "accent-color", accents[accent]);
    g_autofree char *data = g_key_file_to_data(file, NULL, NULL);
    return g_mkdir_with_parents(dir, 0700) == 0 &&
           g_file_set_contents_full(path, data, -1, G_FILE_SET_CONTENTS_CONSISTENT, 0600, NULL);
}

static void update_accent(struct preferences *p)
{
    g_autofree char *css = NULL;
    if (p->accent && !adw_style_manager_get_high_contrast(p->manager)) {
        /* The System swatch must not inherit our application override. */
        g_autoptr(GdkRGBA) color = adw_style_manager_get_accent_color_rgba(p->manager);
        g_autofree char *system = gdk_rgba_to_string(color);
        css = g_strdup_printf(":root { --accent-bg-color: var(--accent-%s); }"
                              ".accent-swatch.system { background-color: %s; }", accents[p->accent], system);
    }
    gtk_css_provider_load_from_string(p->css, css ? css : "");
}

static void changed(AdwComboRow *row, GParamSpec *property, struct preferences *p)
{
    (void)property;
    guint style = adw_combo_row_get_selected(p->style_row);
    guint accent = adw_combo_row_get_selected(p->accent_row);
    if (style == p->style && accent == p->accent)
        return;
    if (!save_appearance(style, accent)) {
        adw_combo_row_set_selected(row, row == p->style_row ? p->style : p->accent);
        adw_preferences_dialog_add_toast(p->dialog, adw_toast_new("Could not save appearance settings"));
        return;
    }
    p->style = style;
    p->accent = accent;
    adw_style_manager_set_color_scheme(adw_style_manager_get_default(), schemes[style]);
    update_accent(p);
}

/* Swatch and selection indicator adapted from Geezer's preferences.c (MIT, see Geezer-LICENSE). */
static gboolean check_selected(GBinding *binding, const GValue *selected, GValue *opacity, gpointer option)
{
    (void)binding;
    g_value_set_double(opacity, g_value_get_object(selected) == option ? 1 : 0);
    return TRUE;
}

static void bind_accent(GtkListItemFactory *factory, GtkListItem *item, AdwComboRow *row)
{
    (void)factory;
    GtkStringObject *option = gtk_list_item_get_item(item);
    const char *name = gtk_string_object_get_string(option);
    g_autofree char *key = g_ascii_strdown(name, -1);
    GtkBox *box = GTK_BOX(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8));
    GtkWidget *swatch = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_add_css_class(swatch, "accent-swatch");
    gtk_widget_add_css_class(swatch, key);
    gtk_widget_set_valign(swatch, GTK_ALIGN_CENTER);
    gtk_box_append(box, swatch);
    GtkWidget *label = gtk_label_new(name);
    gtk_label_set_xalign(GTK_LABEL(label), 0);
    gtk_widget_set_hexpand(label, TRUE);
    gtk_box_append(box, label);
    gtk_list_item_set_child(item, GTK_WIDGET(box));
    if (gtk_widget_get_ancestor(GTK_WIDGET(box), GTK_TYPE_POPOVER)) {
        GtkWidget *check = g_object_new(GTK_TYPE_IMAGE, "icon-name", "object-select-symbolic",
                                        "accessible-role", GTK_ACCESSIBLE_ROLE_PRESENTATION, NULL);
        gtk_box_append(box, check);
        g_object_bind_property_full(row, "selected-item", check, "opacity", G_BINDING_SYNC_CREATE,
                                    check_selected, NULL, g_object_ref(option), g_object_unref);
    }
}

static void setup_row(AdwComboRow *row, const char *const *names, guint selected, struct preferences *p)
{
    g_autoptr(GtkStringList) model = gtk_string_list_new(NULL);
    for (guint i = 0; names[i]; i++) {
        g_autofree char *label = g_strdup(names[i]);
        label[0] = g_ascii_toupper(label[0]);
        gtk_string_list_append(model, label);
    }
    adw_combo_row_set_model(row, G_LIST_MODEL(model));
    adw_combo_row_set_selected(row, selected);
    g_signal_connect(row, "notify::selected", G_CALLBACK(changed), p);
}

static void request_setting(struct switch_setting *s, const char *command);

static void show_setting(struct switch_setting *s, const char *state)
{
    gboolean enabled = !g_strcmp0(state, "enabled\n");
    gboolean available = enabled || !g_strcmp0(state, "disabled\n");
    gboolean failed = !g_str_equal(s->pending, "status") &&
                      (!available || enabled != g_str_equal(s->pending, "enable"));
    s->pending = NULL;
    if (failed) {
        struct preferences *p = g_object_get_data(G_OBJECT(s->window), "preferences");
        adw_preferences_dialog_add_toast(p->dialog, adw_toast_new(s->failure));
    }
    /* Reopen and unconfirmed writes both need a fresh read, never a replay. */
    if (failed || s->reload) {
        s->reload = FALSE;
        request_setting(s, "status");
        return;
    }
    adw_switch_row_set_active(s->row, enabled);
    adw_action_row_set_subtitle(ADW_ACTION_ROW(s->row), available ? s->subtitle : s->unavailable);
    gtk_widget_set_sensitive(GTK_WIDGET(s->row), available);
}

static void setting_done(GObject *source, GAsyncResult *result, gpointer data)
{
    struct switch_setting *s = data;
    g_autoptr(GtkWindow) window = s->window;
    GSubprocess *process = G_SUBPROCESS(source);
    g_autofree char *out = NULL;
    gboolean ok = g_subprocess_communicate_utf8_finish(process, result, &out, NULL, NULL) &&
                  g_subprocess_get_successful(process);
    if (gtk_window_get_application(window))
        show_setting(s, ok ? out : NULL);
}

static void request_setting(struct switch_setting *s, const char *command)
{
    if (s->pending) {
        s->reload = TRUE;
        return;
    }
    s->pending = command;
    gtk_widget_set_sensitive(GTK_WIDGET(s->row), FALSE);
    g_autoptr(GSubprocess) process = start_controller(s->name, command, NULL, NULL, NULL);
    if (process) {
        g_object_ref(s->window); /* Owns the setting until setting_done. */
        g_subprocess_communicate_utf8_async(process, NULL, NULL, setting_done, s);
    } else
        show_setting(s, NULL);
}

static void setting_changed(AdwSwitchRow *row, GParamSpec *property, struct switch_setting *s)
{
    (void)property;
    if (gtk_widget_get_sensitive(GTK_WIDGET(row)))
        request_setting(s, adw_switch_row_get_active(row) ? "enable" : "disable");
}

static void setup_switch(GtkBuilder *ui, GtkWindow *window, struct switch_setting *s, const char *name,
                         const char *subtitle, const char *unavailable, const char *failure)
{
    *s = (struct switch_setting){ .window = window, .row = ADW_SWITCH_ROW(gtk_builder_get_object(ui, name)),
        .name = name, .subtitle = subtitle, .unavailable = unavailable, .failure = failure };
    g_signal_connect(s->row, "notify::active", G_CALLBACK(setting_changed), s);
}

void preferences_show(GtkWindow *window, const char *page)
{
    struct preferences *p = g_object_get_data(G_OBJECT(window), "preferences");
    if (!p->dialog) {
        g_autoptr(GtkBuilder) ui = gtk_builder_new_from_resource("/io/github/coxackie/Tonewood/preferences.ui");
        p->dialog = g_object_ref(ADW_PREFERENCES_DIALOG(gtk_builder_get_object(ui, "preferences")));
        p->style_row = ADW_COMBO_ROW(gtk_builder_get_object(ui, "color-style"));
        p->accent_row = ADW_COMBO_ROW(gtk_builder_get_object(ui, "accent-color"));
        g_autoptr(GtkListItemFactory) factory = gtk_signal_list_item_factory_new();
        g_signal_connect_object(factory, "bind", G_CALLBACK(bind_accent), p->accent_row, 0);
        adw_combo_row_set_factory(p->accent_row, factory);
        setup_row(p->style_row, styles, p->style, p);
        setup_row(p->accent_row, accents, p->accent, p);
        setup_switch(ui, window, &p->login, "autostart",
            "Automatically process audio through the system output when you sign in.",
            "Requires the installed service and a systemd user session.", "Could not confirm the login setting");
        setup_switch(ui, window, &p->guard, "bypass-guard",
            "Pause all audio before you bypass or restore multiple effects to reduce volume spikes.",
            "Could not read the bypass guard setting. Reopen Preferences to try again.",
            "Could not confirm the bypass guard setting");
        applications_setup(ui);
    }
    if (page)
        adw_preferences_dialog_set_visible_page_name(p->dialog, page);
    request_setting(&p->login, "status");
    request_setting(&p->guard, "status");
    adw_dialog_present(ADW_DIALOG(p->dialog), GTK_WIDGET(window));
}

static void free_preferences(gpointer data)
{
    struct preferences *p = data;
    g_signal_handlers_disconnect_by_data(p->manager, p);
    gtk_style_context_remove_provider_for_display(adw_style_manager_get_display(p->manager), GTK_STYLE_PROVIDER(p->css));
    g_object_unref(p->css);
    g_clear_object(&p->dialog);
    g_free(p);
}

void preferences_init(GtkWindow *window)
{
    struct preferences *p = g_new0(struct preferences, 1);
    g_object_set_data_full(G_OBJECT(window), "preferences", p, free_preferences);
    g_autofree char *path = appearance_path();
    g_autoptr(GKeyFile) file = g_key_file_new();
    if (path && g_key_file_load_from_file(file, path, G_KEY_FILE_NONE, NULL)) {
        p->style = choice(file, "color-style", styles);
        p->accent = choice(file, "accent-color", accents);
    }
    adw_style_manager_set_color_scheme(adw_style_manager_get_default(), schemes[p->style]);
    GdkDisplay *display = gtk_widget_get_display(GTK_WIDGET(window));
    p->manager = adw_style_manager_get_for_display(display);
    p->css = gtk_css_provider_new();
    gtk_style_context_add_provider_for_display(display, GTK_STYLE_PROVIDER(p->css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 1);
    g_signal_connect_swapped(p->manager, "notify::high-contrast", G_CALLBACK(update_accent), p);
    g_signal_connect_swapped(p->manager, "notify::accent-color-rgba", G_CALLBACK(update_accent), p);
    update_accent(p);
}
