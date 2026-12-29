#include "applications.h"
#include "client.h"
#include <gio/gdesktopappinfo.h>

static void request(GtkListBox *list, const char *action, const char *key);

static void changed(AdwSwitchRow *row, GParamSpec *property, GtkListBox *list)
{
    (void)property;
    if (gtk_widget_get_parent(GTK_WIDGET(row)) == GTK_WIDGET(list) && gtk_widget_is_sensitive(GTK_WIDGET(row)))
        request(list, adw_switch_row_get_active(row) ? "exclude" : "restore",
                g_object_get_data(G_OBJECT(row), "application-key"));
}

/* Some players advertise a desktop ID as their name. Only change the label,
 * never the exclusion key or the number of streams shown. */
static char *application_title(const char *label)
{
    if (!g_application_id_is_valid(label)) return g_strdup(label);
    g_autofree char *file = g_strconcat(label, g_str_has_suffix(label, ".desktop") ? "" : ".desktop", NULL);
    g_autoptr(GDesktopAppInfo) app = g_desktop_app_info_new(file);
    if (app) return g_strdup(g_app_info_get_name(G_APP_INFO(app)));

    /* Without a launcher, shorten org.example.Player but leave ordinary dotted names alone. */
    const char *last = strrchr(label, '.');
    return g_strdup(last != strchr(label, '.') && g_ascii_isupper(last[1]) ? last + 1 : label);
}

static gboolean populate(GtkListBox *list, char *out)
{
    g_autoptr(GHashTable) keys = g_hash_table_new(g_str_hash, g_str_equal);
    while (*out) {
        char *end = strchr(out, '\n');
        if (!end || (*out != '0' && *out != '1') || out[1] != '\t')
            return FALSE;
        *end = 0;
        char *key = out + 2, *label = strchr(key, '\t');
        if (!label || label == key || !label[1] || strchr(label + 1, '\t'))
            return FALSE;
        *label++ = 0;
        if (!g_hash_table_add(keys, key))
            return FALSE;
        /* Set external text only after the row has applied use-markup to its labels. */
        GtkWidget *row = g_object_new(ADW_TYPE_SWITCH_ROW, "use-markup", FALSE,
            "title-lines", 1, "active", *out == '1', NULL);
        g_autofree char *title = application_title(label);
        adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
        gtk_widget_set_tooltip_text(row, key);
        g_object_set_data_full(G_OBJECT(row), "application-key", g_strdup(key), g_free);
        gtk_list_box_append(list, row);
        g_signal_connect_object(row, "notify::active", G_CALLBACK(changed), list, 0);
        out = end + 1;
    }
    return TRUE;
}

static GtkWidget *append_row(GtkListBox *list, const char *title, const char *detail)
{
    GtkWidget *row = g_object_new(ADW_TYPE_ACTION_ROW, "use-markup", FALSE, "title-lines", 1, "subtitle-lines", 3, NULL);
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
    adw_action_row_set_subtitle(ADW_ACTION_ROW(row), detail);
    gtk_list_box_append(list, row);
    return row;
}

static void message(GtkListBox *list, const char *title, const char *detail)
{
    gtk_list_box_remove_all(list);
    append_row(list, title, detail);
}

static gboolean populate_routes(GtkListBox *list, char *out)
{
    while (*out) {
        char *end = strchr(out, '\n');
        if (!end) return FALSE;
        *end = 0;
        g_auto(GStrv) fields = g_strsplit(out, "\t", -1);
        if (g_strv_length(fields) != 3 || !*fields[2]) return FALSE;
        const char *kind = fields[0], *output = fields[1];
        g_autofree char *detail = NULL;
        if (g_str_equal(kind, "direct") && *output)
            detail = g_strdup_printf("Direct → %s", output);
        else if (*output && (g_str_equal(kind, "through") || g_str_equal(kind, "bypassed")))
            detail = g_strdup_printf("Through %s%s → %s", g_get_application_name(),
                                     g_str_equal(kind, "bypassed") ? " (bypassed)" : "", output);
        g_autofree char *title = application_title(fields[2]);
        GtkWidget *row = append_row(list, title, detail ? detail :
                                    g_str_equal(kind, "mixed") && !*output ? "Mixed routes" : "Route unavailable");
        if (!g_str_equal(title, fields[2])) gtk_widget_set_tooltip_text(row, fields[2]);
        out = end + 1;
    }
    return TRUE;
}

static void routes_done(GObject *source, GAsyncResult *result, gpointer data)
{
    g_autoptr(GtkListBox) list = data;
    GtkListBox *routes = g_object_get_data(G_OBJECT(list), "routes");
    g_autofree char *out = NULL;
    gboolean ok = g_subprocess_communicate_utf8_finish(G_SUBPROCESS(source), result, &out, NULL, NULL) &&
                  g_subprocess_get_successful(G_SUBPROCESS(source));
    gboolean reload = g_object_steal_data(G_OBJECT(list), "reload") != NULL;
    if (gtk_widget_get_mapped(GTK_WIDGET(list))) {
        if (reload) {
            request(list, NULL, NULL);
            return;
        }
        gtk_list_box_remove_all(routes);
        if (!ok || !populate_routes(routes, out))
            message(routes, "Could not check playback routes", "Refresh to try again.");
        else if (!*out)
            message(routes, "No playback streams", "Start playback in an app, then refresh.");
    }
    gtk_widget_set_sensitive(GTK_WIDGET(list), TRUE);
}

static void completed(GObject *source, GAsyncResult *result, gpointer data)
{
    g_autoptr(GtkListBox) list = data;
    GSubprocess *process = G_SUBPROCESS(source);
    g_autofree char *out = NULL, *err = NULL;
    gboolean ok = g_subprocess_communicate_utf8_finish(process, result, &out, &err, NULL) &&
                  g_subprocess_get_successful(process);
    gboolean reload = g_object_steal_data(G_OBJECT(list), "reload") != NULL;
    if (gtk_widget_get_mapped(GTK_WIDGET(list))) {
        if (ok && reload) {
            request(list, NULL, NULL);
            return;
        }
        gtk_list_box_remove_all(list);
        if (!ok || !populate(list, out))
            message(list, "Could not confirm exclusions", err && *g_strstrip(err) ? err : "Refresh to try again.");
        else if (!*out)
            message(list, "No active apps or saved exclusions", "Start playback in an app, then refresh.");
        /* Both commands take the same lock. Routes work even without the exclusion policy. */
        g_autoptr(GSubprocess) streams = start_controller("streams", NULL, NULL, NULL, NULL);
        if (streams) {
            g_subprocess_communicate_utf8_async(streams, NULL, NULL, routes_done, g_object_ref(list));
            return;
        }
        message(g_object_get_data(G_OBJECT(list), "routes"), "Could not check playback routes", "Refresh to try again.");
    }
    gtk_widget_set_sensitive(GTK_WIDGET(list), TRUE);
}

static void request(GtkListBox *list, const char *action, const char *key)
{
    GtkListBox *routes = g_object_get_data(G_OBJECT(list), "routes");
    g_autoptr(GSubprocess) process = start_controller("applications", action, key, NULL, NULL);
    if (!process) {
        message(list, "Could not start tonewoodctl", "Refresh to try again.");
        gtk_list_box_remove_all(routes);
        gtk_widget_set_sensitive(GTK_WIDGET(list), TRUE);
        return;
    }
    /* Retain the two lists, never the window or preferences dialog. */
    message(routes, "Checking playback routes…", "");
    gtk_widget_set_sensitive(GTK_WIDGET(list), FALSE);
    g_subprocess_communicate_utf8_async(process, NULL, NULL, completed, g_object_ref(list));
}

static gboolean finish_turn(gpointer data)
{
    GtkWidget *button = data;
    if (gtk_widget_get_mapped(button) && !gtk_widget_get_sensitive(button))
        return G_SOURCE_CONTINUE;
    gtk_widget_remove_css_class(button, "refreshing");
    return G_SOURCE_REMOVE;
}

static void refresh(GtkWidget *source, GtkListBox *list)
{
    /* Reopening during a write must not race it with a read. */
    if (!gtk_widget_get_sensitive(GTK_WIDGET(list))) {
        g_object_set_data(G_OBJECT(list), "reload", GINT_TO_POINTER(TRUE));
        return;
    }
    if (GTK_IS_BUTTON(source) && adw_get_enable_animations(source) && !gtk_widget_has_css_class(source, "refreshing")) {
        gtk_widget_add_css_class(source, "refreshing");
        /* Finish a whole CSS turn even when the results arrive immediately. */
        g_timeout_add_full(G_PRIORITY_DEFAULT, 500, finish_turn, g_object_ref(source), g_object_unref);
    }
    message(list, "Loading applications…", "");
    request(list, NULL, NULL);
}

void applications_setup(GtkBuilder *ui)
{
    GObject *list = gtk_builder_get_object(ui, "application-list");
    g_object_set_data_full(list, "routes", g_object_ref(gtk_builder_get_object(ui, "stream-list")), g_object_unref);
    g_signal_connect_object(gtk_builder_get_object(ui, "refresh-applications"), "clicked", G_CALLBACK(refresh), list, 0);
    g_signal_connect_object(gtk_builder_get_object(ui, "applications"), "map", G_CALLBACK(refresh), list, 0);
}
