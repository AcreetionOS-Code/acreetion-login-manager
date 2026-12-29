/* lightdm.c — the real LightDM backend.
 *
 * why: LightDM keeps owning PAM, the X server and session switching. We are
 * only replacing lightdm-gtk-greeter with our own UI, talking through
 * liblightdm-gobject the same way upstream greeters do. */
#include "acreetion.h"

#include <lightdm.h>

typedef struct {
    LightDMGreeter *greeter;
    gboolean connected;
} LightdmData;

static void on_show_prompt(LightDMGreeter *greeter, const gchar *text,
                           LightDMPromptType type, gpointer user_data)
{
    (void)greeter;
    AcreetionApp *app = user_data;
    acreetion_ui_show_prompt(app, text, type == LIGHTDM_PROMPT_TYPE_SECRET);
}

static void on_show_message(LightDMGreeter *greeter, const gchar *text,
                            LightDMMessageType type, gpointer user_data)
{
    (void)greeter;
    AcreetionApp *app = user_data;
    acreetion_ui_show_message(app, text, type == LIGHTDM_MESSAGE_TYPE_ERROR);
}

static void on_authentication_complete(LightDMGreeter *greeter, gpointer user_data)
{
    AcreetionApp *app = user_data;
    gboolean ok = lightdm_greeter_get_is_authenticated(greeter);
    acreetion_ui_auth_complete(app, ok);
}

static void on_reset(LightDMGreeter *greeter, gpointer user_data)
{
    (void)greeter;
    AcreetionApp *app = user_data;
    acreetion_ui_reset(app);
}

static void lightdm_load(AcreetionApp *app)
{
    LightdmData *d = g_new0(LightdmData, 1);
    app->backend_data = d;
    d->greeter = lightdm_greeter_new();

    g_signal_connect(d->greeter, LIGHTDM_GREETER_SIGNAL_SHOW_PROMPT,
                     G_CALLBACK(on_show_prompt), app);
    g_signal_connect(d->greeter, LIGHTDM_GREETER_SIGNAL_SHOW_MESSAGE,
                     G_CALLBACK(on_show_message), app);
    g_signal_connect(d->greeter, LIGHTDM_GREETER_SIGNAL_AUTHENTICATION_COMPLETE,
                     G_CALLBACK(on_authentication_complete), app);
    g_signal_connect(d->greeter, LIGHTDM_GREETER_SIGNAL_RESET,
                     G_CALLBACK(on_reset), app);

    GError *error = NULL;
    if (!lightdm_greeter_connect_to_daemon_sync(d->greeter, &error)) {
        acreetion_ui_show_message(app,
            error ? error->message : "Could not connect to LightDM.", TRUE);
        g_clear_error(&error);
        return;
    }
    d->connected = TRUE;

    /* users: copy the strings out of LightDM's objects — it owns them */
    LightDMUserList *user_list = lightdm_user_list_get_instance();
    GList *users = lightdm_user_list_get_users(user_list);
    for (GList *l = users; l; l = l->next) {
        LightDMUser *lu = LIGHTDM_USER(l->data);
        AcreetionUser *u = g_new0(AcreetionUser, 1);
        const char *username = lightdm_user_get_name(lu);
        const char *real_name = lightdm_user_get_real_name(lu);
        const char *display_name = lightdm_user_get_display_name(lu);
        const char *image = lightdm_user_get_image(lu);
        const char *session = lightdm_user_get_session(lu);

        u->username = g_strdup(username ? username : "");
        if (display_name && *display_name)
            u->display_name = g_strdup(display_name);
        else if (real_name && *real_name)
            u->display_name = g_strdup(real_name);
        else
            u->display_name = g_strdup(u->username);
        u->image = (image && *image) ? g_strdup(image) : NULL;
        u->session = (session && *session) ? g_strdup(session) : NULL;
        u->logged_in = lightdm_user_get_logged_in(lu);
        g_ptr_array_add(app->users, u);
    }
    /* why: only free the list node — the LightDMUser objects belong to LightDM */
    g_list_free(users);

    const char *select_user = lightdm_greeter_get_select_user_hint(d->greeter);
    gboolean select_matches = FALSE;
    if (select_user && *select_user) {
        for (guint i = 0; i < app->users->len; i++) {
            AcreetionUser *u = g_ptr_array_index(app->users, i);
            if (g_strcmp0(u->username, select_user) == 0) {
                select_matches = TRUE;
                break;
            }
        }
    }
    if (select_matches)
        app->current_user = g_strdup(select_user);
    else if (app->users->len > 0) {
        AcreetionUser *first = g_ptr_array_index(app->users, 0);
        app->current_user = g_strdup(first->username);
    }

    /* sessions */
    GList *sessions = lightdm_get_sessions();
    for (GList *l = sessions; l; l = l->next) {
        LightDMSession *ls = l->data;
        AcreetionSession *s = g_new0(AcreetionSession, 1);
        const char *key = lightdm_session_get_key(ls);
        const char *name = lightdm_session_get_name(ls);
        const char *comment = lightdm_session_get_comment(ls);

        s->key = g_strdup(key ? key : "");
        s->name = g_strdup((name && *name) ? name : s->key);
        s->comment = comment ? g_strdup(comment) : NULL;
        g_ptr_array_add(app->sessions, s);
    }
    g_list_free(sessions);

    /* session preference: LightDM's default hint, else the selected user's
     * last session. ui.c falls back to dwm-acreetion when neither matches. */
    const char *default_session = lightdm_greeter_get_default_session_hint(d->greeter);
    if (default_session && *default_session) {
        app->current_session = g_strdup(default_session);
    } else if (app->current_user) {
        for (guint i = 0; i < app->users->len; i++) {
            AcreetionUser *u = g_ptr_array_index(app->users, i);
            if (g_strcmp0(u->username, app->current_user) == 0 && u->session) {
                app->current_session = g_strdup(u->session);
                break;
            }
        }
    }

    if (app->users->len == 0)
        acreetion_ui_show_message(app, "No users available from LightDM.", TRUE);
}

static void lightdm_authenticate(AcreetionApp *app, const char *username)
{
    LightdmData *d = app->backend_data;
    if (!d || !d->connected || !username)
        return;

    if (lightdm_greeter_get_in_authentication(d->greeter))
        lightdm_greeter_cancel_authentication(d->greeter, NULL);

    GError *error = NULL;
    if (!lightdm_greeter_authenticate(d->greeter, username, &error)) {
        acreetion_ui_show_message(app,
            error ? error->message : "Authentication failed to start.", TRUE);
        g_clear_error(&error);
        return;
    }
    app->in_auth = TRUE;
}

static void lightdm_cancel(AcreetionApp *app)
{
    LightdmData *d = app->backend_data;
    if (!d || !d->connected)
        return;
    if (lightdm_greeter_get_in_authentication(d->greeter))
        lightdm_greeter_cancel_authentication(d->greeter, NULL);
}

static void lightdm_respond(AcreetionApp *app, const char *response)
{
    LightdmData *d = app->backend_data;
    if (!d || !d->connected)
        return;

    GError *error = NULL;
    if (!lightdm_greeter_respond(d->greeter, response ? response : "", &error)) {
        acreetion_ui_show_message(app,
            error ? error->message : "Could not respond to LightDM.", TRUE);
        g_clear_error(&error);
    }
}

static gboolean lightdm_start_session(AcreetionApp *app, const char *username,
                                      const char *session, GError **error)
{
    (void)username; /* already authenticated via the greeter connection */
    LightdmData *d = app->backend_data;
    if (!d || !d->connected) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED,
                            "Not connected to LightDM.");
        return FALSE;
    }
    return lightdm_greeter_start_session_sync(d->greeter, session, error);
}

static gboolean lightdm_can_power(AcreetionApp *app, AcreetionPowerAction action)
{
    LightdmData *d = app->backend_data;
    if (!d || !d->connected)
        return FALSE;
    switch (action) {
    case ACREETION_POWER_SUSPEND:
        return lightdm_get_can_suspend();
    case ACREETION_POWER_RESTART:
        return lightdm_get_can_restart();
    case ACREETION_POWER_SHUTDOWN:
        return lightdm_get_can_shutdown();
    }
    return FALSE;
}

static gboolean lightdm_power(AcreetionApp *app, AcreetionPowerAction action, GError **error)
{
    LightdmData *d = app->backend_data;
    if (!d || !d->connected) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED,
                            "Not connected to LightDM.");
        return FALSE;
    }
    switch (action) {
    case ACREETION_POWER_SUSPEND:
        return lightdm_suspend(error);
    case ACREETION_POWER_RESTART:
        return lightdm_restart(error);
    case ACREETION_POWER_SHUTDOWN:
        return lightdm_shutdown(error);
    }
    return FALSE;
}

static void lightdm_free(AcreetionApp *app)
{
    LightdmData *d = app->backend_data;
    if (!d)
        return;
    g_clear_object(&d->greeter);
    g_free(d);
    app->backend_data = NULL;
}

const AcreetionBackend *acreetion_lightdm_backend(void)
{
    static const AcreetionBackend backend = {
        .name = "lightdm",
        .load = lightdm_load,
        .authenticate = lightdm_authenticate,
        .respond = lightdm_respond,
        .cancel = lightdm_cancel,
        .start_session = lightdm_start_session,
        .can_power = lightdm_can_power,
        .power = lightdm_power,
        .free = lightdm_free,
    };
    return &backend;
}
