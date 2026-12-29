/* preview.c — mock backend used only with --preview.
 *
 * why: the greeter normally only runs inside a LightDM session, which makes it
 * impossible to iterate on the UI or screenshot it from a normal desktop. This
 * backend feeds the exact same widgets fake users/sessions so `--preview`
 * under Xvfb exercises the real UI code. Any password logs in; the password
 * "fail" drives the error path. No power action is ever taken here. */
#include "acreetion.h"

typedef struct {
    guint reset_timer;
} PreviewData;

static gboolean preview_reset_cb(gpointer user_data)
{
    AcreetionApp *app = user_data;
    PreviewData *p = app->backend_data;
    if (p)
        p->reset_timer = 0;
    acreetion_ui_reset(app);
    return G_SOURCE_REMOVE;
}

static AcreetionUser *make_user(const char *username, const char *display,
                                const char *session)
{
    AcreetionUser *u = g_new0(AcreetionUser, 1);
    u->username = g_strdup(username);
    u->display_name = g_strdup(display);
    u->image = NULL;
    u->session = g_strdup(session);
    u->logged_in = FALSE;
    return u;
}

static AcreetionSession *make_session(const char *key, const char *name,
                                      const char *comment)
{
    AcreetionSession *s = g_new0(AcreetionSession, 1);
    s->key = g_strdup(key);
    s->name = g_strdup(name);
    s->comment = g_strdup(comment);
    return s;
}

static void preview_load(AcreetionApp *app)
{
    PreviewData *p = g_new0(PreviewData, 1);
    app->backend_data = p;

    g_ptr_array_add(app->users,
        make_user("natalie", "Natalie Cole-Clift", "dwm-acreetion"));
    g_ptr_array_add(app->users, make_user("guest", "Guest", "cinnamon"));

    g_ptr_array_add(app->sessions,
        make_session("dwm-acreetion", "dwm-acreetion", "AcreetionOS DWM (tiling)"));
    g_ptr_array_add(app->sessions,
        make_session("cinnamon", "Cinnamon", "AcreetionOS desktop"));
    g_ptr_array_add(app->sessions,
        make_session("gnome", "GNOME", "GNOME desktop"));

    app->current_user = g_strdup("natalie");
    app->current_session = g_strdup("dwm-acreetion");
}

static void preview_authenticate(AcreetionApp *app, const char *username)
{
    (void)username;
    acreetion_ui_show_prompt(app, "Password", TRUE);
}

static void preview_respond(AcreetionApp *app, const char *response)
{
    if (response && g_strcmp0(response, "fail") == 0) {
        acreetion_ui_show_message(app, "Invalid password, please try again.", TRUE);
        acreetion_ui_auth_complete(app, FALSE);
        return;
    }
    acreetion_ui_auth_complete(app, TRUE);
}

static void preview_cancel(AcreetionApp *app)
{
    (void)app;
}

static gboolean preview_start_session(AcreetionApp *app, const char *username,
                                      const char *session, GError **error)
{
    (void)error;
    PreviewData *p = app->backend_data;

    char *msg = g_strdup_printf("Preview: starting %s for %s",
                                session ? session : "session",
                                username ? username : "user");
    acreetion_ui_show_message(app, msg, FALSE);
    g_free(msg);

    if (p) {
        if (p->reset_timer)
            g_source_remove(p->reset_timer);
        /* why: hold the success state briefly so it can be seen/screenshotted,
         * then return to the prompt like LightDM would on logout. */
        p->reset_timer = g_timeout_add(1800, preview_reset_cb, app);
    }
    return TRUE;
}

static gboolean preview_can_power(AcreetionApp *app, AcreetionPowerAction action)
{
    (void)app;
    (void)action;
    return TRUE;
}

static gboolean preview_power(AcreetionApp *app, AcreetionPowerAction action,
                              GError **error)
{
    (void)error;
    const char *what = "power off";
    if (action == ACREETION_POWER_SUSPEND)
        what = "suspend";
    else if (action == ACREETION_POWER_RESTART)
        what = "restart";

    char *msg = g_strdup_printf("Preview: would %s (no action taken)", what);
    acreetion_ui_show_message(app, msg, FALSE);
    g_free(msg);
    return TRUE;
}

static void preview_free(AcreetionApp *app)
{
    PreviewData *p = app->backend_data;
    if (!p)
        return;
    if (p->reset_timer)
        g_source_remove(p->reset_timer);
    g_free(p);
    app->backend_data = NULL;
}

const AcreetionBackend *acreetion_preview_backend(void)
{
    static const AcreetionBackend backend = {
        .name = "preview",
        .load = preview_load,
        .authenticate = preview_authenticate,
        .respond = preview_respond,
        .cancel = preview_cancel,
        .start_session = preview_start_session,
        .can_power = preview_can_power,
        .power = preview_power,
        .free = preview_free,
    };
    return &backend;
}
