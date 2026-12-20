/* Run only through sh tests/run-isolated applications --gui. */
#include <adwaita.h>
#include "../gui/preferences.h"

static GtkWidget *find(GtkWidget *root, const char *label)
{
    if (GTK_IS_LABEL(root) && !g_strcmp0(gtk_label_get_text(GTK_LABEL(root)), label)) return root;
    if ((ADW_IS_SWITCH_ROW(root) || GTK_IS_BUTTON(root)) && !g_strcmp0(gtk_widget_get_tooltip_text(root), label)) return root;
    for (GtkWidget *child = gtk_widget_get_first_child(root); child; child = gtk_widget_get_next_sibling(child)) {
        GtkWidget *match = find(child, label);
        if (match) return match;
    }
    return NULL;
}

static GtkWidget *wait_for(GtkWidget *root, const char *label)
{
    for (;;) {
        GtkWidget *match = find(root, label);
        if (match && gtk_widget_is_sensitive(match)) return match;
        g_main_context_iteration(NULL, TRUE);
    }
}

static AdwSwitchRow *row(GtkWidget *page, gboolean excluded)
{
    AdwSwitchRow *r = ADW_SWITCH_ROW(wait_for(page, "id:local.Test.Player"));
    const char *subtitle = adw_action_row_get_subtitle(ADW_ACTION_ROW(r));
    g_assert_true(!subtitle || !*subtitle);
    g_assert_nonnull(find(GTK_WIDGET(r), "Test <Player>"));
    g_assert_cmpint(adw_switch_row_get_active(r), ==, excluded);
    return r;
}

int main(int argc, char **argv)
{
    g_assert_cmpstr(g_getenv("PIPEWIRE_RUNTIME_DIR"), ==, "/run/phase1");
    g_assert_cmpint(argc, ==, 2);
    adw_init();
    g_object_set(gtk_settings_get_default(), "gtk-enable-animations", FALSE, NULL);
    GtkWindow *window = GTK_WINDOW(adw_window_new());
    preferences_init(window);
    gtk_window_present(window);
    preferences_show(window);
    AdwPreferencesDialog *dialog = ADW_PREFERENCES_DIALOG(adw_window_get_visible_dialog(ADW_WINDOW(window)));
    adw_preferences_dialog_set_visible_page_name(dialog, "applications");
    GtkWidget *page = GTK_WIDGET(adw_preferences_dialog_get_visible_page(dialog));
    g_assert_nonnull(find(page, "Exclusions"));
    if (g_str_equal(argv[1], "empty"))
        wait_for(page, "No active apps or saved exclusions");
    else if (g_str_equal(argv[1], "missing"))
        wait_for(page, "Could not confirm exclusions");
    else {
        adw_switch_row_set_active(row(page, FALSE), TRUE);
        adw_dialog_force_close(ADW_DIALOG(dialog));
        preferences_show(window);
        row(page, TRUE);
        GtkWidget *button = wait_for(page, "Refresh application list");
        g_assert_cmpstr(gtk_button_get_icon_name(GTK_BUTTON(button)), ==, "view-refresh-symbolic");
        g_autoptr(GtkCssProvider) css = gtk_css_provider_new();
        gtk_css_provider_load_from_resource(css, "/io/github/coxackie/Tonewood/style.css");
        gtk_style_context_add_provider_for_display(gtk_widget_get_display(button), GTK_STYLE_PROVIDER(css),
                                                   GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
        g_signal_emit_by_name(button, "clicked");
        g_assert_false(gtk_widget_has_css_class(button, "refreshing"));
        row(page, TRUE);

        g_object_set(gtk_settings_get_default(), "gtk-enable-animations", TRUE, NULL);
        g_signal_emit_by_name(button, "clicked");
        g_assert_false(gtk_widget_is_sensitive(button));
        row(page, TRUE);
        /* Broadway without a browser has no frame ticks. Check the animation lifetime. */
        g_assert_true(gtk_widget_is_sensitive(button));
        g_assert_true(gtk_widget_has_css_class(button, "refreshing"));
        while (gtk_widget_has_css_class(button, "refreshing"))
            g_main_context_iteration(NULL, TRUE);
        adw_switch_row_set_active(row(page, TRUE), FALSE);
        row(page, FALSE);
    }
    gtk_window_destroy(window);
    g_print("Applications page: %s passed\n", argv[1]);
    return 0;
}
