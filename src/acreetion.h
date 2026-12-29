/* acreetion.h — shared state for the Acreetion Login Manager.
 *
 * why: the real LightDM backend and the --preview mock backend both feed the
 * same GTK widgets. One App struct and one callback table means the preview
 * path exercises the exact same UI code as a real login, so what I test under
 * Xvfb is what runs in LightDM. */
#ifndef ACREETION_H
#define ACREETION_H

#include <gtk/gtk.h>

typedef enum {
    ACREETION_POWER_SUSPEND,
    ACREETION_POWER_RESTART,
    ACREETION_POWER_SHUTDOWN,
} AcreetionPowerAction;

typedef struct {
    char *key;
    char *name;
    char *comment;
} AcreetionSession;

typedef struct {
    char *username;
    char *display_name;
    char *image;
    char *session;
    gboolean logged_in;
} AcreetionUser;

typedef struct _AcreetionApp AcreetionApp;

typedef struct {
    const char *name;
    void (*load)(AcreetionApp *app);
    void (*authenticate)(AcreetionApp *app, const char *username);
    void (*respond)(AcreetionApp *app, const char *response);
    void (*cancel)(AcreetionApp *app);
    gboolean (*start_session)(AcreetionApp *app, const char *username,
                              const char *session, GError **error);
    gboolean (*can_power)(AcreetionApp *app, AcreetionPowerAction action);
    gboolean (*power)(AcreetionApp *app, AcreetionPowerAction action, GError **error);
    void (*free)(AcreetionApp *app);
} AcreetionBackend;

#define ACREETION_GREETER_CSS_FILE "acreetion-login-manager.css"
/* why: dwm-acreetion is the session this theme comes from; when LightDM does
 * not hand us a last-used session, that is the one to land on. */
#define ACREETION_DEFAULT_SESSION "dwm-acreetion"

struct _AcreetionApp {
    GtkApplication *gtk_app;
    GtkWidget *window;
    GtkWidget *bg_area;        /* GtkDrawingArea that paints wallpaper or glow */
    GtkWidget *logo_image;     /* set when [greeter] logo= loads */
    GtkWidget *logo_label;     /* wordmark fallback */
    GtkWidget *user_list;
    GtkWidget *password_entry;
    GtkWidget *message_label;
    GtkWidget *caps_label;
    GtkWidget *session_combo;
    GtkWidget *login_button;
    GtkWidget *clock_label;
    GtkWidget *power_button[3]; /* indexed by AcreetionPowerAction */

    GPtrArray *users;          /* AcreetionUser* */
    GPtrArray *sessions;       /* AcreetionSession* */

    char *current_user;
    char *current_session;
    gboolean in_auth;
    gboolean authenticated;
    gboolean prompt_secret;
    gboolean syncing_users;    /* guard while rebuilding list / selecting row */
    gboolean syncing_sessions; /* guard while repopulating the combo */
    gboolean busy;             /* session start in flight */

    guint clock_timer;

    const AcreetionBackend *backend;
    gpointer backend_data;

    char *background_path;
    char *logo_path;
    GdkPixbuf *background_pixbuf;
};

/* main.c — image helper shared with ui.c so logos and wallpapers stay mono */
GdkPixbuf *acreetion_gray_pixbuf(GdkPixbuf *src);

/* ui.c — widgets and the entry points a backend calls into */
void acreetion_ui_build(AcreetionApp *app);
void acreetion_ui_sync_users(AcreetionApp *app);
void acreetion_ui_sync_sessions(AcreetionApp *app);
void acreetion_ui_update_power(AcreetionApp *app);
void acreetion_ui_show_prompt(AcreetionApp *app, const char *text, gboolean secret);
void acreetion_ui_show_message(AcreetionApp *app, const char *text, gboolean error);
void acreetion_ui_auth_complete(AcreetionApp *app, gboolean ok);
void acreetion_ui_reset(AcreetionApp *app);
void acreetion_ui_select_user(AcreetionApp *app, const char *username);
void acreetion_ui_clear_message(AcreetionApp *app);
void acreetion_ui_focus_password(AcreetionApp *app);
void acreetion_ui_set_busy(AcreetionApp *app, gboolean busy);
const char *acreetion_ui_selected_session(AcreetionApp *app);

/* daemon entry point (src/daemon.c) — runs without GTK as root */
int acreetion_dm_main(void);

/* backends */
const AcreetionBackend *acreetion_native_backend(void);
const AcreetionBackend *acreetion_preview_backend(void);

#endif /* ACREETION_H */
