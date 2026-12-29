/* native.c — greeter-side backend for nataliedm's Unix socket protocol.
 *
 * why: this replaces the LightDM backend. The greeter is now unprivileged and
 * the root daemon (daemon.c) owns PAM and Xorg; the greeter only renders the UI
 * and forwards prompts/answers over /run/nataliedm/socket. That keeps the
 * privilege boundary real instead of running a GTK app as root.
 */
#include "acreetion.h"
#include "proto.h"

#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

typedef struct {
    int fd;
    gboolean connected;
    ProtoReader reader;
    GIOChannel *channel;
    guint watch_id;
} NativeData;

static gboolean send_cmd(NativeData *d, const char *fmt, ...) G_GNUC_PRINTF(2, 3);

static int connect_socket(const char *path)
{
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return -1;
    struct sockaddr_un addr = {0};
    addr.sun_family = AF_UNIX;
    g_strlcpy(addr.sun_path, path, sizeof addr.sun_path);
    if (connect(fd, (struct sockaddr *)&addr, sizeof addr) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static gboolean send_cmd(NativeData *d, const char *fmt, ...)
{
    if (!d || d->fd < 0)
        return FALSE;
    va_list ap;
    va_start(ap, fmt);
    char *body = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    gboolean ok = proto_write_line(d->fd, body);
    g_free(body);
    return ok;
}

static AcreetionUser *parse_user(char **parts, guint n)
{
    if (n < 3)
        return NULL;
    AcreetionUser *u = g_new0(AcreetionUser, 1);
    u->username = proto_unescape(parts[1]);
    u->display_name = proto_unescape(parts[2]);
    if (!u->display_name || !*u->display_name) {
        g_free(u->display_name);
        u->display_name = g_strdup(u->username);
    }
    u->image = (n > 3 && parts[3][0]) ? proto_unescape(parts[3]) : NULL;
    u->session = (n > 4 && parts[4][0]) ? proto_unescape(parts[4]) : NULL;
    u->logged_in = (n > 5 && atoi(parts[5]) != 0);
    return u;
}

static AcreetionSession *parse_session(char **parts, guint n)
{
    if (n < 4)
        return NULL;
    AcreetionSession *s = g_new0(AcreetionSession, 1);
    s->key = proto_unescape(parts[1]);
    char *name = proto_unescape(parts[2]);
    s->name = (name && *name) ? name : g_strdup(s->key);
    if (name && !*name)
        g_free(name);
    char *comment = proto_unescape(parts[3]);
    if (*comment)
        s->comment = comment;
    else
        g_free(comment);
    return s;
}

static void process_line(AcreetionApp *app, const char *line)
{
    char **parts = g_strsplit(line, "\t", 4);
    guint n = g_strv_length(parts);
    const char *cmd = parts[0];

    if (g_strcmp0(cmd, "PROMPT") == 0 && n >= 3) {
        char *text = proto_unescape(parts[2]);
        acreetion_ui_show_prompt(app, text, atoi(parts[1]) != 0);
        g_free(text);
    } else if (g_strcmp0(cmd, "MESSAGE") == 0 && n >= 3) {
        char *text = proto_unescape(parts[2]);
        acreetion_ui_show_message(app, text, atoi(parts[1]) != 0);
        g_free(text);
    } else if (g_strcmp0(cmd, "AUTH_OK") == 0) {
        acreetion_ui_auth_complete(app, TRUE);
    } else if (g_strcmp0(cmd, "AUTH_FAIL") == 0) {
        acreetion_ui_auth_complete(app, FALSE);
    } else if (g_strcmp0(cmd, "SESSION_FAIL") == 0 && n >= 2) {
        char *text = proto_unescape(parts[1]);
        app->authenticated = FALSE;
        acreetion_ui_set_busy(app, FALSE);
        acreetion_ui_show_message(app, text, TRUE);
        g_free(text);
        if (app->backend && app->backend->authenticate && app->current_user)
            app->backend->authenticate(app, app->current_user);
    } else if (g_strcmp0(cmd, "POWER_FAIL") == 0) {
        acreetion_ui_show_message(app, "Power action failed.", TRUE);
    }
    g_strfreev(parts);
}

static gboolean on_socket_io(GIOChannel *source, GIOCondition cond, gpointer user_data)
{
    (void)source;
    AcreetionApp *app = user_data;
    NativeData *d = app->backend_data;
    if (!d || d->fd < 0)
        return G_SOURCE_REMOVE;

    char chunk[1024];
    for (;;) {
        ssize_t n = recv(d->fd, chunk, sizeof chunk, MSG_DONTWAIT);
        if (n > 0) {
            g_string_append_len(d->reader.buf, chunk, n);
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            break;
        /* n == 0 or hard error: daemon went away */
        acreetion_ui_show_message(app, "Lost connection to the display manager.", TRUE);
        d->watch_id = 0;
        return G_SOURCE_REMOVE;
    }

    /* drain complete lines already in our buffer */
    while (memchr(d->reader.buf->str, '\n', d->reader.buf->len)) {
        char *line = proto_read_line(&d->reader);
        if (!line)
            break;
        process_line(app, line);
        g_free(line);
    }

    if (cond & (G_IO_HUP | G_IO_ERR)) {
        acreetion_ui_show_message(app, "Lost connection to the display manager.", TRUE);
        d->watch_id = 0;
        return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}

static void native_load(AcreetionApp *app)
{
    NativeData *d = g_new0(NativeData, 1);
    d->fd = -1;
    app->backend_data = d;

    const char *path = g_getenv("ACREETION_DM_SOCKET");
    if (!path || !*path)
        path = NATALIEDM_SOCKET;

    d->fd = connect_socket(path);
    if (d->fd < 0) {
        acreetion_ui_show_message(app,
            "Could not connect to the nataliedm daemon.", TRUE);
        return;
    }
    d->connected = TRUE;
    proto_reader_init(&d->reader, d->fd);

    /* users */
    if (!send_cmd(d, "LIST_USERS"))
        goto fail;
    for (;;) {
        char *line = proto_read_line(&d->reader);
        if (!line)
            goto fail;
        if (g_strcmp0(line, "END") == 0) {
            g_free(line);
            break;
        }
        char **parts = g_strsplit(line, "\t", 6);
        guint n = g_strv_length(parts);
        if (g_strcmp0(parts[0], "USER") == 0) {
            AcreetionUser *u = parse_user(parts, n);
            if (u)
                g_ptr_array_add(app->users, u);
        }
        g_strfreev(parts);
        g_free(line);
    }

    /* sessions */
    char *default_session = NULL;
    if (!send_cmd(d, "LIST_SESSIONS"))
        goto fail;
    for (;;) {
        char *line = proto_read_line(&d->reader);
        if (!line)
            goto fail;
        if (g_strcmp0(line, "END") == 0) {
            g_free(line);
            break;
        }
        char **parts = g_strsplit(line, "\t", 4);
        guint n = g_strv_length(parts);
        if (g_strcmp0(parts[0], "SESSION") == 0) {
            AcreetionSession *s = parse_session(parts, n);
            if (s)
                g_ptr_array_add(app->sessions, s);
        } else if (g_strcmp0(parts[0], "DEFAULT") == 0 && n >= 2) {
            g_free(default_session);
            default_session = proto_unescape(parts[1]);
        }
        g_strfreev(parts);
        g_free(line);
    }

    if (app->users->len > 0) {
        AcreetionUser *first = g_ptr_array_index(app->users, 0);
        app->current_user = g_strdup(first->username);
    } else {
        acreetion_ui_show_message(app, "No users available.", TRUE);
    }

    if (default_session && *default_session) {
        app->current_session = g_strdup(default_session);
    } else if (app->sessions->len > 0) {
        AcreetionSession *s = g_ptr_array_index(app->sessions, 0);
        app->current_session = g_strdup(s->key);
    }
    g_free(default_session);

    d->channel = g_io_channel_unix_new(d->fd);
    g_io_channel_set_close_on_unref(d->channel, TRUE);
    g_io_channel_set_encoding(d->channel, NULL, NULL);
    g_io_channel_set_buffered(d->channel, FALSE);
    d->watch_id = g_io_add_watch(d->channel,
                                 G_IO_IN | G_IO_HUP | G_IO_ERR,
                                 on_socket_io, app);
    return;

fail:
    acreetion_ui_show_message(app, "Lost connection to the display manager.", TRUE);
    d->connected = FALSE;
}

static void native_authenticate(AcreetionApp *app, const char *username)
{
    NativeData *d = app->backend_data;
    if (!d || !d->connected || !username)
        return;
    char *esc = proto_escape(username);
    gboolean ok = send_cmd(d, "AUTH_START\t%s", esc);
    g_free(esc);
    if (!ok)
        acreetion_ui_show_message(app, "Could not reach the display manager.", TRUE);
}

static void native_respond(AcreetionApp *app, const char *response)
{
    NativeData *d = app->backend_data;
    if (!d || !d->connected)
        return;
    char *esc = proto_escape(response ? response : "");
    gboolean ok = send_cmd(d, "RESP\t%s", esc);
    g_free(esc);
    if (!ok)
        acreetion_ui_show_message(app, "Could not reach the display manager.", TRUE);
}

static void native_cancel(AcreetionApp *app)
{
    NativeData *d = app->backend_data;
    if (!d || !d->connected)
        return;
    send_cmd(d, "AUTH_CANCEL");
}

static gboolean native_start_session(AcreetionApp *app, const char *username,
                                     const char *session, GError **error)
{
    NativeData *d = app->backend_data;
    if (!d || !d->connected || !username || !session) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED,
                            "Not connected to the display manager.");
        return FALSE;
    }
    char *eu = proto_escape(username);
    char *es = proto_escape(session);
    gboolean ok = send_cmd(d, "START_SESSION\t%s\t%s", eu, es);
    g_free(eu);
    g_free(es);
    if (!ok) {
        g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED,
                            "Could not start the session.");
        return FALSE;
    }
    return TRUE;
}

static gboolean native_can_power(AcreetionApp *app, AcreetionPowerAction action)
{
    (void)action;
    NativeData *d = app->backend_data;
    return d && d->connected;
}

static gboolean native_power(AcreetionApp *app, AcreetionPowerAction action,
                             GError **error)
{
    (void)error;
    NativeData *d = app->backend_data;
    if (!d || !d->connected)
        return FALSE;
    const char *name = "shutdown";
    if (action == ACREETION_POWER_SUSPEND)
        name = "suspend";
    else if (action == ACREETION_POWER_RESTART)
        name = "restart";
    return send_cmd(d, "POWER\t%s", name);
}

static void native_free(AcreetionApp *app)
{
    NativeData *d = app->backend_data;
    if (!d)
        return;
    if (d->watch_id) {
        g_source_remove(d->watch_id);
        d->watch_id = 0;
    }
    if (d->channel) {
        g_io_channel_unref(d->channel);
        d->channel = NULL;
    } else if (d->fd >= 0) {
        close(d->fd);
    }
    d->fd = -1;
    proto_reader_clear(&d->reader);
    g_free(d);
    app->backend_data = NULL;
}

const AcreetionBackend *acreetion_native_backend(void)
{
    static const AcreetionBackend backend = {
        .name = "native",
        .load = native_load,
        .authenticate = native_authenticate,
        .respond = native_respond,
        .cancel = native_cancel,
        .start_session = native_start_session,
        .can_power = native_can_power,
        .power = native_power,
        .free = native_free,
    };
    return &backend;
}
