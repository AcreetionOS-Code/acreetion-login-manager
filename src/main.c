/* main.c — entry point for the Acreetion Login Manager. */
#include "acreetion.h"

#include <locale.h>
#include <string.h>

#ifndef ACREETION_PKGDATADIR
#define ACREETION_PKGDATADIR "/usr/share/acreetion-login-manager"
#endif
#ifndef ACREETION_GREETER_CONFIG
#define ACREETION_GREETER_CONFIG "/etc/lightdm/acreetion-login-manager.conf"
#endif
#define ACREETION_VERSION "0.2.0"

/* G_APPLICATION_DEFAULT_FLAGS replaced G_APPLICATION_FLAGS_NONE in glib 2.74 */
#if GLIB_CHECK_VERSION(2, 74, 0)
#define ACREETION_APP_FLAGS (G_APPLICATION_NON_UNIQUE | G_APPLICATION_DEFAULT_FLAGS)
#else
#define ACREETION_APP_FLAGS (G_APPLICATION_NON_UNIQUE | G_APPLICATION_FLAGS_NONE)
#endif

static void user_free(gpointer data)
{
    AcreetionUser *u = data;
    if (!u)
        return;
    g_free(u->username);
    g_free(u->display_name);
    g_free(u->image);
    g_free(u->session);
    g_free(u);
}

static void session_free(gpointer data)
{
    AcreetionSession *s = data;
    if (!s)
        return;
    g_free(s->key);
    g_free(s->name);
    g_free(s->comment);
    g_free(s);
}

/* Find the CSS: env override (dev) -> installed pkgdatadir -> ./data (dev). */
static char *resolve_data_file(const char *name)
{
    const char *env_dir = g_getenv("ACREETION_GREETER_DATADIR");
    if (env_dir && *env_dir) {
        char *path = g_build_filename(env_dir, name, NULL);
        if (g_file_test(path, G_FILE_TEST_IS_REGULAR))
            return path;
        g_free(path);
    }

    char *installed = g_build_filename(ACREETION_PKGDATADIR, name, NULL);
    if (g_file_test(installed, G_FILE_TEST_IS_REGULAR))
        return installed;
    g_free(installed);

    char *local = g_build_filename("data", name, NULL);
    if (g_file_test(local, G_FILE_TEST_IS_REGULAR))
        return local;
    g_free(local);

    char *parent = g_build_filename("..", "data", name, NULL);
    if (g_file_test(parent, G_FILE_TEST_IS_REGULAR))
        return parent;
    g_free(parent);

    return NULL;
}

static void load_css(void)
{
    const char *env_path = g_getenv("ACREETION_GREETER_CSS");
    char *path = (env_path && *env_path)
        ? g_strdup(env_path)
        : resolve_data_file(ACREETION_GREETER_CSS_FILE);

    GtkCssProvider *provider = gtk_css_provider_new();
    if (path) {
        GError *error = NULL;
        if (!gtk_css_provider_load_from_path(provider, path, &error)) {
            g_warning("acreetion-login-manager: could not load CSS %s: %s",
                      path, error ? error->message : "unknown");
            g_clear_error(&error);
        }
    } else {
        g_warning("acreetion-login-manager: %s not found; using GTK defaults",
                  ACREETION_GREETER_CSS_FILE);
    }

    gtk_style_context_add_provider_for_screen(
        gdk_screen_get_default(),
        GTK_STYLE_PROVIDER(provider),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(provider);
    g_free(path);
}

/* why: a configured wallpaper is still part of the display, and the display
 * has to stay grayscale — flatten every loaded image to luminance so a color
 * image can never paint color back onto the login screen. */
GdkPixbuf *acreetion_gray_pixbuf(GdkPixbuf *src)
{
    if (!src)
        return NULL;
    if (gdk_pixbuf_get_colorspace(src) != GDK_COLORSPACE_RGB)
        return g_object_ref(src);

    GdkPixbuf *dst = gdk_pixbuf_copy(src);
    if (!dst)
        return g_object_ref(src);
    gdk_pixbuf_saturate_and_pixelate(src, dst, 0.0, FALSE);
    return dst;
}

static void load_config(AcreetionApp *app)
{
    GKeyFile *kf = g_key_file_new();
    if (g_key_file_load_from_file(kf, ACREETION_GREETER_CONFIG,
                                  G_KEY_FILE_NONE, NULL)) {
        char *bg = g_key_file_get_string(kf, "greeter", "background", NULL);
        if (bg && *bg) {
            g_free(app->background_path);
            app->background_path = bg;
        } else {
            g_free(bg);
        }
        char *logo = g_key_file_get_string(kf, "greeter", "logo", NULL);
        if (logo && *logo) {
            g_free(app->logo_path);
            app->logo_path = logo;
        } else {
            g_free(logo);
        }
    }
    g_key_file_free(kf);

    /* env overrides for testing without touching /etc */
    const char *env_bg = g_getenv("ACREETION_GREETER_BACKGROUND");
    if (env_bg && *env_bg) {
        g_free(app->background_path);
        app->background_path = g_strdup(env_bg);
    }
    const char *env_logo = g_getenv("ACREETION_GREETER_LOGO");
    if (env_logo && *env_logo) {
        g_free(app->logo_path);
        app->logo_path = g_strdup(env_logo);
    }

    if (app->background_path) {
        GError *error = NULL;
        GdkPixbuf *loaded = gdk_pixbuf_new_from_file(app->background_path, &error);
        if (loaded) {
            app->background_pixbuf = acreetion_gray_pixbuf(loaded);
            g_object_unref(loaded);
        } else {
            g_warning("acreetion-login-manager: could not load background %s: %s",
                      app->background_path, error ? error->message : "unknown");
            g_clear_error(&error);
        }
    }
}

static void on_activate(GtkApplication *gtk_app, gpointer user_data)
{
    (void)gtk_app;
    AcreetionApp *app = user_data;
    if (app->window) {
        gtk_window_present(GTK_WINDOW(app->window));
        return;
    }

    /* why: subpixel text antialiasing fringes glyphs with red/blue — on a
     * monochrome display that is still color, so force grayscale AA. */
    GtkSettings *settings = gtk_settings_get_default();
    if (settings)
        g_object_set(settings,
                     "gtk-xft-antialias", 1,
                     "gtk-xft-rgba", "none",
                     NULL);

    /* why: CSS needs a GDK screen; load it here, not before gtk_init */
    load_css();
    load_config(app);
    acreetion_ui_build(app);

    app->backend->load(app);
    acreetion_ui_sync_users(app);
    acreetion_ui_sync_sessions(app);
    acreetion_ui_update_power(app);

    if (app->current_user && app->backend->authenticate)
        app->backend->authenticate(app, app->current_user);

    gtk_widget_show_all(app->window);
    gtk_window_fullscreen(GTK_WINDOW(app->window));
    acreetion_ui_focus_password(app);
}

static void print_usage(const char *argv0)
{
    g_print("Usage: %s [--preview] [--version] [--help]\n"
            "\n"
            "AcreetionOS login manager (LightDM greeter), dwm-acreetion theme.\n"
            "\n"
            "  --preview   run the UI against mock users/sessions\n"
            "  --daemon    run as the root display-manager daemon\n"
            "  --version   print version\n"
            "  --help      show this help\n", argv0);
}

static void app_cleanup(AcreetionApp *app)
{
    if (app->clock_timer)
        g_source_remove(app->clock_timer);
    if (app->backend && app->backend->free)
        app->backend->free(app);
    if (app->users)
        g_ptr_array_unref(app->users);
    if (app->sessions)
        g_ptr_array_unref(app->sessions);
    g_clear_object(&app->background_pixbuf);
    g_free(app->current_user);
    g_free(app->current_session);
    g_free(app->background_path);
    g_free(app->logo_path);
    if (app->gtk_app)
        g_object_unref(app->gtk_app);
}

int main(int argc, char **argv)
{
    setlocale(LC_ALL, "");

    gboolean preview = FALSE;
    gboolean daemon_mode = FALSE;
    for (int i = 1; i < argc; i++) {
        if (g_strcmp0(argv[i], "--preview") == 0) {
            preview = TRUE;
        } else if (g_strcmp0(argv[i], "--daemon") == 0) {
            daemon_mode = TRUE;
        } else if (g_strcmp0(argv[i], "--version") == 0) {
            g_print("acreetion-login-manager %s\n", ACREETION_VERSION);
            return 0;
        } else if (g_strcmp0(argv[i], "--help") == 0) {
            print_usage(argv[0]);
            return 0;
        } else {
            g_printerr("acreetion-login-manager: unknown option %s\n", argv[i]);
            print_usage(argv[0]);
            return 2;
        }
    }

    if (daemon_mode)
        return acreetion_dm_main();

    AcreetionApp app = {0};
    app.users = g_ptr_array_new_with_free_func(user_free);
    app.sessions = g_ptr_array_new_with_free_func(session_free);
    app.backend = preview ? acreetion_preview_backend() : acreetion_native_backend();

    /* why: NON_UNIQUE — a greeter must not care whether a session bus is
     * around, and LightDM never runs two greeters in the same bus anyway. */
    app.gtk_app = gtk_application_new("org.acreetionos.LoginManager",
                                      ACREETION_APP_FLAGS);
    g_signal_connect(app.gtk_app, "activate", G_CALLBACK(on_activate), &app);

    /* GTK must not see --preview/--version as its own options */
    char *run_argv[] = { argv[0], NULL };
    int status = g_application_run(G_APPLICATION(app.gtk_app), 1, run_argv);

    app_cleanup(&app);
    return status;
}
