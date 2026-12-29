/* daemon.c — nataliedm: our own display manager, no LightDM/sddm/gdm.
 *
 * Why this exists: the login manager name was a greeter on top of LightDM.
 * The box still depended on someone else's login manager to own PAM, the X
 * server and session switching. This daemon owns all three:
 *
 *   VT (VT_OPENQRY) -> Xorg for the greeter -> greeter as acreetion-greeter
 *   -> PAM auth over the socket -> kill greeter -> Xorg for the user
 *   -> pam_open_session (pam_systemd registers logind session) -> session
 *   -> wait -> pam_close_session -> back to the greeter.
 *
 * Privilege boundary: only this process is root. The greeter UI runs as the
 * unprivileged acreetion-greeter user and talks to us over /run/nataliedm/socket.
 */
#define _GNU_SOURCE
#include "proto.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <glib.h>
#include <glib/gstdio.h>
#include <grp.h>
#include <linux/vt.h>
#include <pwd.h>
#include <security/pam_appl.h>

#define XORG_BIN "/usr/bin/Xorg"
#define XAUTH_BIN "/usr/bin/xauth"

typedef struct {
    char *key;
    char *name;
    char *comment;
    char *exec;
    char *desktop_names;
} DmSession;

typedef struct {
    char *username;
    uid_t uid;
    gid_t gid;
    char *home;
    char *shell;
    char *display_name;
} DmUser;

static volatile sig_atomic_t g_stop = 0;

static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

/* ── small process helpers ─────────────────────────────────────────── */

static void log_msg(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    char *msg = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    g_printerr("[nataliedm] %s\n", msg);
    g_free(msg);
}

static gboolean wait_pid_timeout(pid_t pid, int timeout_ms)
{
    int waited = 0;
    for (;;) {
        int status = 0;
        pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid || (r < 0 && errno == ECHILD))
            return TRUE;
        if (waited >= timeout_ms)
            return FALSE;
        g_usleep(50 * 1000);
        waited += 50;
    }
}

static void stop_process(pid_t pid)
{
    if (pid <= 0)
        return;
    kill(pid, SIGTERM);
    if (!wait_pid_timeout(pid, 5000)) {
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
    }
}

static gboolean run_simple(char *const argv[])
{
    pid_t pid = fork();
    if (pid < 0)
        return FALSE;
    if (pid == 0) {
        execvp(argv[0], argv);
        _exit(127);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR)
            return FALSE;
    }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

/* ── users ─────────────────────────────────────────────────────────── */

static void dm_user_free(gpointer p)
{
    DmUser *u = p;
    if (!u)
        return;
    g_free(u->username);
    g_free(u->home);
    g_free(u->shell);
    g_free(u->display_name);
    g_free(u);
}

static void dm_session_free(gpointer p)
{
    DmSession *s = p;
    if (!s)
        return;
    g_free(s->key);
    g_free(s->name);
    g_free(s->comment);
    g_free(s->exec);
    g_free(s->desktop_names);
    g_free(s);
}

/* why: system users and login-less accounts must never appear on the login
 * screen; same rule LightDM/GDM use (uid >= 1000, real login shell). */
static gboolean is_login_shell(const char *shell)
{
    if (!shell || !*shell)
        return FALSE;
    const char *base = strrchr(shell, '/');
    base = base ? base + 1 : shell;
    return !(g_strcmp0(base, "nologin") == 0 ||
             g_strcmp0(base, "false") == 0 ||
             g_strcmp0(base, "sync") == 0 ||
             g_strcmp0(base, "halt") == 0 ||
             g_strcmp0(base, "shutdown") == 0);
}

static GPtrArray *collect_users(void)
{
    GPtrArray *users = g_ptr_array_new_with_free_func(dm_user_free);
    struct passwd *pw;

    setpwent();
    while ((pw = getpwent()) != NULL) {
        if (pw->pw_uid < 1000 || pw->pw_uid >= 65534)
            continue;
        if (!is_login_shell(pw->pw_shell))
            continue;

        DmUser *u = g_new0(DmUser, 1);
        u->username = g_strdup(pw->pw_name);
        u->uid = pw->pw_uid;
        u->gid = pw->pw_gid;
        u->home = g_strdup(pw->pw_dir ? pw->pw_dir : "/");
        u->shell = g_strdup(pw->pw_shell ? pw->pw_shell : "/bin/sh");
        /* GECOS is "Full Name,Room,..." — only the name part is useful */
        char *gecos = g_strdup(pw->pw_gecos ? pw->pw_gecos : "");
        char *comma = strchr(gecos, ',');
        if (comma)
            *comma = '\0';
        u->display_name = (gecos && *gecos) ? g_strdup(gecos) : g_strdup(pw->pw_name);
        g_free(gecos);
        g_ptr_array_add(users, u);
    }
    endpwent();
    return users;
}

/* ── sessions ──────────────────────────────────────────────────────── */

static DmSession *parse_session_file(const char *dir, const char *filename)
{
    char *path = g_build_filename(dir, filename, NULL);
    GKeyFile *kf = g_key_file_new();
    DmSession *s = NULL;

    if (g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, NULL)) {
        gboolean hidden = g_key_file_get_boolean(kf, "Desktop Entry", "Hidden", NULL);
        gboolean nodisplay = g_key_file_get_boolean(kf, "Desktop Entry", "NoDisplay", NULL);
        char *exec = g_key_file_get_string(kf, "Desktop Entry", "Exec", NULL);
        char *try_exec = g_key_file_get_string(kf, "Desktop Entry", "TryExec", NULL);
        gboolean runnable = TRUE;

        if (try_exec && *try_exec) {
            if (try_exec[0] == '/')
                runnable = g_file_test(try_exec, G_FILE_TEST_IS_EXECUTABLE);
            else
                runnable = g_find_program_in_path(try_exec) != NULL;
        }

        if (!hidden && !nodisplay && runnable && exec && *exec) {
            s = g_new0(DmSession, 1);
            if (g_str_has_suffix(filename, ".desktop"))
                s->key = g_strndup(filename, strlen(filename) - strlen(".desktop"));
            else
                s->key = g_strdup(filename);
            char *name = g_key_file_get_string(kf, "Desktop Entry", "Name", NULL);
            if (name && *name) {
                s->name = name; /* ownership moves to s */
            } else {
                g_free(name);
                s->name = g_strdup(s->key);
            }
            s->comment = g_key_file_get_string(kf, "Desktop Entry", "Comment", NULL);
            s->exec = exec;
            s->desktop_names = g_key_file_get_string(kf, "Desktop Entry", "DesktopNames", NULL);
        } else {
            g_free(exec);
        }
        g_free(try_exec);
    }
    g_key_file_free(kf);
    g_free(path);
    return s;
}

/* why: we start Xorg ourselves, so only X11 sessions are launchable right now.
 * Wayland compositors need to own the display server, not run under X. */
static GPtrArray *collect_sessions(void)
{
    GPtrArray *sessions = g_ptr_array_new_with_free_func(dm_session_free);
    GDir *dir = g_dir_open("/usr/share/xsessions", 0, NULL);
    const char *filename;

    while (dir && (filename = g_dir_read_name(dir)) != NULL) {
        if (!g_str_has_suffix(filename, ".desktop"))
            continue;
        DmSession *s = parse_session_file("/usr/share/xsessions", filename);
        if (s)
            g_ptr_array_add(sessions, s);
    }
    if (dir)
        g_dir_close(dir);

    return sessions;
}

static int session_key_cmp(gconstpointer a, gconstpointer b)
{
    const DmSession *sa = *(DmSession * const *)a;
    const DmSession *sb = *(DmSession * const *)b;
    return g_strcmp0(sa->key, sb->key);
}

static DmSession *pick_default_session(GPtrArray *sessions)
{
    if (!sessions || sessions->len == 0)
        return NULL;
    const char *want[] = { "dwm-acreetion", "dwm", NULL };
    for (int w = 0; want[w]; w++) {
        for (guint i = 0; i < sessions->len; i++) {
            DmSession *s = g_ptr_array_index(sessions, i);
            if (g_strcmp0(s->key, want[w]) == 0 ||
                g_strcmp0(s->name, want[w]) == 0 ||
                (s->desktop_names && g_strcmp0(s->desktop_names, want[w]) == 0))
                return s;
        }
    }
    return g_ptr_array_index(sessions, 0);
}

static DmSession *find_session(GPtrArray *sessions, const char *key)
{
    if (!key)
        return NULL;
    for (guint i = 0; i < sessions->len; i++) {
        DmSession *s = g_ptr_array_index(sessions, i);
        if (g_strcmp0(s->key, key) == 0)
            return s;
    }
    return NULL;
}

/* ── VT / display / Xorg helpers ───────────────────────────────────── */

static int alloc_vt(void)
{
    int fd = open("/dev/tty0", O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        log_msg("cannot open /dev/tty0: %s", g_strerror(errno));
        return -1;
    }
    int vt = 0;
    if (ioctl(fd, VT_OPENQRY, &vt) < 0) {
        log_msg("VT_OPENQRY failed: %s", g_strerror(errno));
        close(fd);
        return -1;
    }
    close(fd);
    if (vt <= 0) {
        log_msg("no free VT available");
        return -1;
    }
    return vt;
}

static void activate_vt(int vt)
{
    int fd = open("/dev/tty0", O_RDWR | O_CLOEXEC);
    if (fd < 0)
        return;
    ioctl(fd, VT_ACTIVATE, vt);
    ioctl(fd, VT_WAITACTIVE, vt);
    close(fd);
}

static int alloc_display(void)
{
    for (int n = 0; n < 64; n++) {
        char *sock = g_strdup_printf("/tmp/.X11-unix/X%d", n);
        char *lock = g_strdup_printf("/tmp/.X%d-lock", n);
        gboolean used = g_file_test(sock, G_FILE_TEST_EXISTS) ||
                        g_file_test(lock, G_FILE_TEST_EXISTS);
        g_free(sock);
        g_free(lock);
        if (!used)
            return n;
    }
    return -1;
}

static char *random_cookie_hex(void)
{
    unsigned char buf[16];
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return NULL;
    gsize got = 0;
    while (got < sizeof buf) {
        ssize_t n = read(fd, buf + got, sizeof buf - got);
        if (n <= 0) {
            if (n < 0 && errno == EINTR)
                continue;
            close(fd);
            return NULL;
        }
        got += (gsize)n;
    }
    close(fd);
    GString *s = g_string_sized_new(32);
    for (size_t i = 0; i < sizeof buf; i++)
        g_string_append_printf(s, "%02x", buf[i]);
    return g_string_free(s, FALSE);
}

/* Create an Xauthority file with a fresh MIT-MAGIC-COOKIE-1 for :display. */
static gboolean write_xauth(const char *path, int display, uid_t owner, gid_t group)
{
    char *cookie = random_cookie_hex();
    if (!cookie)
        return FALSE;
    char *disp = g_strdup_printf(":%d", display);

    g_unlink(path);
    /* why: xauth warns loudly when -f points at a missing file; touch it first */
    int tfd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (tfd >= 0)
        close(tfd);
    char *argv[] = { (char *)XAUTH_BIN, (char *)"-f", (char *)path,
                     (char *)"add", disp, (char *)".", cookie, NULL };
    gboolean ok = run_simple(argv);
    g_free(disp);
    g_free(cookie);
    if (!ok) {
        log_msg("xauth failed for %s", path);
        return FALSE;
    }
    if (chown(path, owner, group) < 0)
        log_msg("chown %s failed: %s", path, g_strerror(errno));
    chmod(path, 0600);
    return TRUE;
}

static pid_t spawn_xorg(int display, int vt, const char *authfile)
{
    char *disp = g_strdup_printf(":%d", display);
    char *vtarg = g_strdup_printf("vt%d", vt);
    char *argv[] = {
        (char *)XORG_BIN,
        disp,
        vtarg,
        (char *)"-seat", (char *)"seat0",
        (char *)"-auth", (char *)authfile,
        (char *)"-nolisten", (char *)"tcp",
        (char *)"-background", (char *)"none",
        NULL,
    };

    pid_t pid = fork();
    if (pid < 0) {
        g_free(disp);
        g_free(vtarg);
        return -1;
    }
    if (pid == 0) {
        execv(XORG_BIN, argv);
        g_printerr("[nataliedm] exec %s failed: %s\n", XORG_BIN, g_strerror(errno));
        _exit(127);
    }
    g_free(disp);
    g_free(vtarg);
    return pid;
}

static gboolean wait_for_x_socket(int display, pid_t xpid, int timeout_ms)
{
    char *sock = g_strdup_printf("/tmp/.X11-unix/X%d", display);
    gboolean ok = FALSE;

    for (int waited = 0; waited < timeout_ms; waited += 100) {
        if (g_file_test(sock, G_FILE_TEST_EXISTS)) {
            ok = TRUE;
            break;
        }
        int status = 0;
        pid_t r = waitpid(xpid, &status, WNOHANG);
        if (r == xpid) {
            log_msg("Xorg exited before display :%d came up (status %d)", display, status);
            break;
        }
        g_usleep(100 * 1000);
    }
    g_free(sock);
    return ok;
}

/* ── PAM conversation over the client socket ───────────────────────── */

typedef struct {
    int fd;
    ProtoReader *reader;
    gboolean cancelled;
} PamConv;

static int silent_conv(int num_msg, const struct pam_message **msg,
                       struct pam_response **resp, void *data)
{
    (void)msg;
    (void)data;
    if (num_msg > 0 && resp)
        *resp = NULL;
    return PAM_CONV_ERR;
}

static int socket_conv(int num_msg, const struct pam_message **msg,
                       struct pam_response **resp, void *data)
{
    PamConv *c = data;
    if (num_msg <= 0 || !c || !resp)
        return PAM_CONV_ERR;
    if (num_msg > PAM_MAX_NUM_MSG)
        return PAM_CONV_ERR;

    struct pam_response *answers = calloc((size_t)num_msg, sizeof *answers);
    if (!answers)
        return PAM_BUF_ERR;

    for (int i = 0; i < num_msg; i++) {
        const struct pam_message *m = msg[i];
        switch (m->msg_style) {
        case PAM_PROMPT_ECHO_OFF:
        case PAM_PROMPT_ECHO_ON: {
            char *text = proto_escape(m->msg ? m->msg : "");
            char *line = g_strdup_printf("PROMPT\t%d\t%s",
                                         m->msg_style == PAM_PROMPT_ECHO_OFF ? 1 : 0,
                                         text);
            g_free(text);
            gboolean wrote = proto_write_line(c->fd, line);
            g_free(line);
            if (!wrote)
                goto fail;

            char *answer = proto_read_line(c->reader);
            if (!answer)
                goto fail;
            if (g_str_has_prefix(answer, "RESP\t")) {
                answers[i].resp = proto_unescape(answer + 5);
                g_free(answer);
            } else if (g_strcmp0(answer, "AUTH_CANCEL") == 0) {
                g_free(answer);
                c->cancelled = TRUE;
                goto fail;
            } else {
                g_free(answer);
                goto fail;
            }
            break;
        }
        case PAM_ERROR_MSG:
        case PAM_TEXT_INFO: {
            char *text = proto_escape(m->msg ? m->msg : "");
            char *line = g_strdup_printf("MESSAGE\t%d\t%s",
                                         m->msg_style == PAM_ERROR_MSG ? 1 : 0, text);
            g_free(text);
            proto_write_line(c->fd, line);
            g_free(line);
            break;
        }
        default:
            goto fail;
        }
    }

    *resp = answers;
    return PAM_SUCCESS;

fail:
    for (int i = 0; i < num_msg; i++)
        g_free(answers[i].resp);
    free(answers);
    return PAM_CONV_ERR;
}

/* ── session launch (runs after successful auth) ───────────────────── */

static char **build_argv_from_exec(const char *exec_line, const char *username,
                                   const char *home)
{
    char **argv = NULL;
    int argc = 0;
    GError *error = NULL;

    if (!g_shell_parse_argv(exec_line, &argc, &argv, &error) || argc <= 0) {
        log_msg("could not parse session Exec '%s': %s", exec_line,
                error ? error->message : "empty");
        g_clear_error(&error);
        return NULL;
    }

    /* why: .desktop Exec field codes (%u, %F, ...) are not arguments; expand
     * user/home ones and drop the rest so dwm/cinnamon get clean args. */
    GPtrArray *clean = g_ptr_array_new();
    for (int i = 0; i < argc; i++) {
        const char *a = argv[i];
        if (a[0] == '%' && a[1] && !a[2]) {
            char c = a[1];
            if (c == 'u' || c == 'U')
                g_ptr_array_add(clean, g_strdup(username));
            else if (c == 'd' || c == 'D' || c == 'n' || c == 'N')
                g_ptr_array_add(clean, g_strdup(home));
            else if (c == 'i' || strchr("fFckvm", c))
                ; /* field codes we don't have, skip */
            else
                g_ptr_array_add(clean, g_strdup(a));
        } else if (strstr(a, "%u") || strstr(a, "%U")) {
            /* e.g. --user=%u — replace in place */
            GString *s = g_string_new(NULL);
            for (const char *p = a; *p; p++) {
                if (p[0] == '%' && (p[1] == 'u' || p[1] == 'U')) {
                    g_string_append(s, username);
                    p++;
                } else if (p[0] == '%' && (p[1] == 'd' || p[1] == 'D')) {
                    g_string_append(s, home);
                    p++;
                } else if (p[0] == '%' && p[1] == '%') {
                    g_string_append_c(s, '%');
                    p++;
                } else {
                    g_string_append_c(s, *p);
                }
            }
            g_ptr_array_add(clean, g_string_free(s, FALSE));
        } else {
            g_ptr_array_add(clean, g_strdup(a));
        }
    }
    g_ptr_array_add(clean, NULL);
    g_strfreev(argv);

    return (char **)g_ptr_array_free(clean, FALSE);
}

static void apply_pam_env(pam_handle_t *pamh)
{
    char **env = pam_getenvlist(pamh);
    if (!env)
        return;
    for (char **e = env; *e; e++) {
        char *eq = strchr(*e, '=');
        if (!eq)
            continue;
        *eq = '\0';
        setenv(*e, eq + 1, 1);
        *eq = '=';
        free(*e);
    }
    free(env);
}

static void set_common_env(const DmUser *u, const char *display_num,
                           const char *xauth, int vt, const char *session_key,
                           const char *desktop_names)
{
    char disp[16];
    g_snprintf(disp, sizeof disp, ":%s", display_num);
    char vtbuf[16];
    g_snprintf(vtbuf, sizeof vtbuf, "%d", vt);

    setenv("HOME", u->home, 1);
    setenv("USER", u->username, 1);
    setenv("LOGNAME", u->username, 1);
    setenv("SHELL", u->shell, 1);
    setenv("DISPLAY", disp, 1);
    setenv("XAUTHORITY", xauth, 1);
    setenv("XDG_SEAT", "seat0", 1);
    setenv("XDG_VTNR", vtbuf, 1);
    setenv("XDG_SESSION_TYPE", "x11", 1);
    setenv("XDG_SESSION_DESKTOP", session_key ? session_key : "", 1);
    if (desktop_names && *desktop_names)
        setenv("XDG_CURRENT_DESKTOP", desktop_names, 1);
    else if (session_key)
        setenv("XDG_CURRENT_DESKTOP", session_key, 1);
    setenv("DESKTOP_SESSION", session_key ? session_key : "", 1);

    char *runtime = g_strdup_printf("/run/user/%u", (unsigned)u->uid);
    setenv("XDG_RUNTIME_DIR", runtime, 1);
    g_free(runtime);

    char *mail = g_strdup_printf("/var/spool/mail/%s", u->username);
    setenv("MAIL", mail, 1);
    g_free(mail);

    /* why: the daemon's PATH may be minimal; give the user session the normal
     * Arch login PATH so dwm scripts and friends resolve their tools. */
    const char *path = getenv("PATH");
    if (!path || !*path)
        setenv("PATH", "/usr/local/sbin:/usr/local/bin:/usr/bin", 1);
}

static gboolean launch_session(const DmUser *u, const DmSession *session,
                               int vt, int display, const char *xauth)
{
    /* why: never carry a PAM handle across fork — sd-bus connections opened
     * during pam_start/pam_authenticate become unusable in the child (pam_systemd
     * silently fails, no logind session). The session wrapper opens its own
     * fresh PAM handle after the fork and does setcred/open_session there. */
    char disp[16];
    g_snprintf(disp, sizeof disp, ":%d", display);

    pid_t wrapper = fork();
    if (wrapper < 0) {
        log_msg("fork session wrapper failed: %s", g_strerror(errno));
        return FALSE;
    }

    if (wrapper == 0) {
        setsid();

        struct pam_conv silent = { silent_conv, NULL };
        pam_handle_t *pamh = NULL;
        int rc = pam_start("acreetion-login-manager", u->username, &silent, &pamh);
        if (rc != PAM_SUCCESS) {
            g_printerr("[nataliedm] pam_start(session): %s\n", pam_strerror(pamh, rc));
            _exit(1);
        }

        char tty[32];
        g_snprintf(tty, sizeof tty, "/dev/tty%d", vt);
        pam_set_item(pamh, PAM_TTY, tty);
        pam_set_item(pamh, PAM_XDISPLAY, disp);

        rc = pam_setcred(pamh, PAM_ESTABLISH_CRED);
        if (rc != PAM_SUCCESS)
            log_msg("pam_setcred: %s", pam_strerror(pamh, rc));
        rc = pam_open_session(pamh, 0);
        if (rc != PAM_SUCCESS) {
            g_printerr("[nataliedm] pam_open_session failed: %s\n",
                       pam_strerror(pamh, rc));
            pam_end(pamh, rc);
            _exit(1);
        }

        apply_pam_env(pamh);
        set_common_env(u, disp + 1, xauth, vt, session->key, session->desktop_names);

        char **argv = build_argv_from_exec(session->exec, u->username, u->home);
        if (!argv) {
            pam_close_session(pamh, 0);
            pam_end(pamh, PAM_SUCCESS);
            _exit(1);
        }

        pid_t child = fork();
        if (child < 0) {
            g_printerr("[nataliedm] fork session command failed: %s\n",
                       g_strerror(errno));
            g_strfreev(argv);
            pam_close_session(pamh, 0);
            pam_end(pamh, PAM_SUCCESS);
            _exit(1);
        }
        if (child == 0) {
            if (initgroups(u->username, u->gid) < 0)
                g_printerr("[nataliedm] initgroups(%s): %s\n", u->username,
                           g_strerror(errno));
            if (setgid(u->gid) < 0 || setuid(u->uid) < 0) {
                g_printerr("[nataliedm] drop privileges to %s failed: %s\n",
                           u->username, g_strerror(errno));
                _exit(126);
            }
            if (chdir(u->home) < 0)
                if (chdir("/") < 0)
                    _exit(126);
            execvp(argv[0], argv);
            g_printerr("[nataliedm] exec session '%s' failed: %s\n", argv[0],
                       g_strerror(errno));
            _exit(127);
        }

        g_strfreev(argv);
        int status = 0;
        while (waitpid(child, &status, 0) < 0) {
            if (errno != EINTR)
                break;
        }
        pam_close_session(pamh, 0);
        pam_end(pamh, PAM_SUCCESS);
        _exit(WIFEXITED(status) ? WEXITSTATUS(status) : 0);
    }

    int status = 0;
    while (waitpid(wrapper, &status, 0) < 0) {
        if (errno == EINTR && !g_stop)
            continue;
        break;
    }
    return TRUE;
}

/* ── greeter process + client protocol ─────────────────────────────── */

static pid_t spawn_greeter(uid_t uid, gid_t gid, const char *home,
                           int display, const char *xauth, const char *exe_path)
{
    char disp[16];
    g_snprintf(disp, sizeof disp, ":%d", display);
    pid_t pid = fork();
    if (pid < 0)
        return -1;
    if (pid == 0) {
        setsid();
        if (initgroups(NATALIEDM_GREETER_USER, gid) < 0)
            g_printerr("[nataliedm] initgroups greeter: %s\n", g_strerror(errno));
        if (setgid(gid) < 0 || setuid(uid) < 0) {
            g_printerr("[nataliedm] drop privileges to greeter failed: %s\n",
                       g_strerror(errno));
            _exit(126);
        }
        if (chdir(home) < 0)
            if (chdir("/") < 0)
                _exit(126);

        setenv("HOME", home, 1);
        setenv("USER", NATALIEDM_GREETER_USER, 1);
        setenv("LOGNAME", NATALIEDM_GREETER_USER, 1);
        setenv("XDG_RUNTIME_DIR", home, 1);
        setenv("DISPLAY", disp, 1);
        setenv("XAUTHORITY", xauth, 1);
        setenv("ACREETION_DM_SOCKET", NATALIEDM_SOCKET, 1);
        setenv("NO_AT_BRIDGE", "1", 1);

        int devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            close(devnull);
        }

        char *argv[] = { (char *)"acreetion-login-manager", NULL };
        execv(exe_path, argv);
        g_printerr("[nataliedm] exec greeter %s failed: %s\n", exe_path,
                   g_strerror(errno));
        _exit(127);
    }
    return pid;
}

static gboolean send_session_list(int fd, GPtrArray *sessions)
{
    for (guint i = 0; i < sessions->len; i++) {
        DmSession *s = g_ptr_array_index(sessions, i);
        char *k = proto_escape(s->key);
        char *n = proto_escape(s->name);
        char *c = proto_escape(s->comment ? s->comment : "");
        char *line = g_strdup_printf("SESSION\t%s\t%s\t%s", k, n, c);
        g_free(k); g_free(n); g_free(c);
        gboolean ok = proto_write_line(fd, line);
        g_free(line);
        if (!ok)
            return FALSE;
    }
    DmSession *def = pick_default_session(sessions);
    if (def) {
        char *k = proto_escape(def->key);
        char *line = g_strdup_printf("DEFAULT\t%s", k);
        g_free(k);
        proto_write_line(fd, line);
        g_free(line);
    }
    return proto_write_line(fd, "END");
}

static gboolean send_user_list(int fd, GPtrArray *users)
{
    for (guint i = 0; i < users->len; i++) {
        DmUser *u = g_ptr_array_index(users, i);
        char *un = proto_escape(u->username);
        char *dn = proto_escape(u->display_name ? u->display_name : u->username);
        char *line = g_strdup_printf("USER\t%s\t%s\t\t\t0", un, dn);
        g_free(un); g_free(dn);
        gboolean ok = proto_write_line(fd, line);
        g_free(line);
        if (!ok)
            return FALSE;
    }
    return proto_write_line(fd, "END");
}

typedef struct {
    char *username;
    pam_handle_t *pamh;
} ClientAuth;

/* Returns TRUE and fills out_session/out_user/out_pamh when a session launch
 * was requested; caller owns/free them. All other messages are served inline. */
static gboolean serve_client(int fd, GPtrArray *users, GPtrArray *sessions,
                             char **out_username, char **out_session_key,
                             pam_handle_t **out_pamh)
{
    ProtoReader reader;
    proto_reader_init(&reader, fd);
    ClientAuth auth = {0};
    gboolean launch = FALSE;

    for (;;) {
        char *line = proto_read_line(&reader);
        if (!line)
            break;

        char **parts = g_strsplit(line, "\t", 3);
        guint n = g_strv_length(parts);
        const char *cmd = parts[0];

        if (g_strcmp0(cmd, "LIST_USERS") == 0) {
            send_user_list(fd, users);
        } else if (g_strcmp0(cmd, "LIST_SESSIONS") == 0) {
            send_session_list(fd, sessions);
        } else if (g_strcmp0(cmd, "AUTH_START") == 0 && n >= 2) {
            char *username = proto_unescape(parts[1]);
            if (auth.pamh) {
                pam_end(auth.pamh, PAM_SUCCESS);
                auth.pamh = NULL;
                g_free(auth.username);
                auth.username = NULL;
            }
            /* only users present in our login list may authenticate */
            gboolean found = FALSE;
            for (guint i = 0; i < users->len; i++) {
                DmUser *u = g_ptr_array_index(users, i);
                if (g_strcmp0(u->username, username) == 0) {
                    found = TRUE;
                    break;
                }
            }
            if (!found) {
                char *esc = proto_escape("Unknown user.");
                char *msg = g_strdup_printf("MESSAGE\t1\t%s", esc);
                proto_write_line(fd, msg);
                g_free(msg); g_free(esc);
                proto_write_line(fd, "AUTH_FAIL");
                g_free(username);
            } else {
                PamConv conv = { .fd = fd, .reader = &reader, .cancelled = FALSE };
                struct pam_conv pc = { socket_conv, &conv };
                pam_handle_t *pamh = NULL;
                int rc = pam_start("acreetion-login-manager", username, &pc, &pamh);
                if (rc != PAM_SUCCESS) {
                    log_msg("pam_start(%s) failed: %s", username,
                            pam_strerror(pamh, rc));
                    proto_write_line(fd, "AUTH_FAIL");
                    if (pamh)
                        pam_end(pamh, rc);
                    g_free(username);
                } else {
                    rc = pam_authenticate(pamh, 0);
                    if (rc == PAM_SUCCESS)
                        rc = pam_acct_mgmt(pamh, 0);
                    if (conv.cancelled) {
                        pam_end(pamh, PAM_ABORT);
                        g_free(username);
                    } else if (rc == PAM_SUCCESS) {
                        auth.pamh = pamh;
                        auth.username = username; /* takes ownership */
                        proto_write_line(fd, "AUTH_OK");
                    } else {
                        char *esc = proto_escape(pam_strerror(pamh, rc));
                        char *msg = g_strdup_printf("MESSAGE\t1\t%s", esc);
                        proto_write_line(fd, msg);
                        g_free(msg); g_free(esc);
                        proto_write_line(fd, "AUTH_FAIL");
                        pam_end(pamh, rc);
                        g_free(username);
                    }
                }
            }
        } else if (g_strcmp0(cmd, "AUTH_CANCEL") == 0) {
            if (auth.pamh) {
                pam_end(auth.pamh, PAM_ABORT);
                auth.pamh = NULL;
                g_free(auth.username);
                auth.username = NULL;
            }
        } else if (g_strcmp0(cmd, "START_SESSION") == 0 && n >= 3) {
            char *username = proto_unescape(parts[1]);
            char *session_key = proto_unescape(parts[2]);
            DmSession *s = find_session(sessions, session_key);
            if (!auth.pamh || g_strcmp0(auth.username, username) != 0 || !s) {
                char *esc = proto_escape(s ? "Not authenticated for this user."
                                           : "Unknown session.");
                char *msg = g_strdup_printf("SESSION_FAIL\t%s", esc);
                proto_write_line(fd, msg);
                g_free(msg); g_free(esc);
            } else {
                *out_username = g_strdup(username);
                *out_session_key = g_strdup(session_key);
                *out_pamh = auth.pamh;
                auth.pamh = NULL;
                g_free(auth.username);
                auth.username = NULL;
                launch = TRUE;
            }
            g_free(username);
            g_free(session_key);
        } else if (g_strcmp0(cmd, "POWER") == 0 && n >= 2) {
            const char *act = parts[1];
            const char *verb = NULL;
            if (g_strcmp0(act, "suspend") == 0)
                verb = "suspend";
            else if (g_strcmp0(act, "restart") == 0)
                verb = "reboot";
            else if (g_strcmp0(act, "shutdown") == 0)
                verb = "poweroff";
            gboolean ok = FALSE;
            if (verb) {
                char *argv[] = { (char *)"systemctl", (char *)verb, NULL };
                pid_t p = fork();
                if (p == 0) {
                    execvp(argv[0], argv);
                    _exit(127);
                }
                ok = p > 0;
                if (p > 0)
                    waitpid(p, NULL, 0);
            }
            proto_write_line(fd, ok ? "POWER_OK" : "POWER_FAIL");
        } else if (g_strcmp0(cmd, "PING") == 0) {
            proto_write_line(fd, "PONG");
        }

        g_strfreev(parts);
        g_free(line);
        if (launch)
            break;
    }

    if (!launch && auth.pamh) {
        pam_end(auth.pamh, PAM_ABORT);
        g_free(auth.username);
    }
    proto_reader_clear(&reader);
    return launch;
}

/* ── greeter cycle ─────────────────────────────────────────────────── */

/* Returns TRUE and fills the session request if a session was asked for. */
static gboolean run_greeter_cycle(char **out_username, char **out_session_key,
                                  pam_handle_t **out_pamh)
{
    gboolean got_session = FALSE;
    struct passwd *gpw = getpwnam(NATALIEDM_GREETER_USER);
    if (!gpw) {
        log_msg("system user %s does not exist (run systemd-sysusers)",
                NATALIEDM_GREETER_USER);
        return FALSE;
    }
    DmUser *greeter = g_new0(DmUser, 1);
    greeter->uid = gpw->pw_uid;
    greeter->gid = gpw->pw_gid;

    char *exe_path = g_file_read_link("/proc/self/exe", NULL);
    if (!exe_path)
        exe_path = g_strdup("/usr/bin/acreetion-login-manager");

    g_mkdir_with_parents(NATALIEDM_RUN_DIR, 0755);
    char *ghome = g_build_filename(NATALIEDM_RUN_DIR, "greeter", NULL);
    g_mkdir_with_parents(ghome, 0700);
    if (chown(ghome, greeter->uid, greeter->gid) < 0)
        log_msg("chown greeter dir failed: %s", g_strerror(errno));
    chmod(ghome, 0700);

    char *gxauth = g_build_filename(NATALIEDM_RUN_DIR, "greeter.xauth", NULL);
    int vt = alloc_vt();
    int display = alloc_display();
    pid_t xpid = -1;
    pid_t gpid = -1;
    int listen_fd = -1;
    int client_fd = -1;

    if (vt <= 0 || display < 0) {
        log_msg("could not allocate VT/display (vt=%d display=%d)", vt, display);
        goto cleanup;
    }
    if (!write_xauth(gxauth, display, greeter->uid, greeter->gid))
        goto cleanup;

    xpid = spawn_xorg(display, vt, gxauth);
    if (xpid <= 0 || !wait_for_x_socket(display, xpid, 15000)) {
        log_msg("greeter Xorg failed on :%d vt%d", display, vt);
        goto cleanup;
    }
    activate_vt(vt);

    g_unlink(NATALIEDM_SOCKET);
    listen_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (listen_fd < 0) {
        log_msg("socket: %s", g_strerror(errno));
        goto cleanup;
    }
    struct sockaddr_un addr = {0};
    addr.sun_family = AF_UNIX;
    g_strlcpy(addr.sun_path, NATALIEDM_SOCKET, sizeof addr.sun_path);
    if (bind(listen_fd, (struct sockaddr *)&addr, sizeof addr) < 0) {
        log_msg("bind %s: %s", NATALIEDM_SOCKET, g_strerror(errno));
        goto cleanup;
    }
    chmod(NATALIEDM_SOCKET, 0660);
    if (chown(NATALIEDM_SOCKET, 0, greeter->gid) < 0)
        log_msg("chown socket: %s", g_strerror(errno));
    if (listen(listen_fd, 4) < 0) {
        log_msg("listen: %s", g_strerror(errno));
        goto cleanup;
    }

    gpid = spawn_greeter(greeter->uid, greeter->gid, ghome, display, gxauth, exe_path);
    if (gpid <= 0) {
        log_msg("could not start greeter");
        goto cleanup;
    }

    /* wait for the greeter to connect, or for it to die */
    while (!g_stop && client_fd < 0) {
        struct pollfd pfd = { .fd = listen_fd, .events = POLLIN };
        int pr = poll(&pfd, 1, 500);
        if (pr > 0 && (pfd.revents & POLLIN)) {
            client_fd = accept4(listen_fd, NULL, NULL, SOCK_CLOEXEC);
            break;
        }
        int status = 0;
        if (waitpid(gpid, &status, WNOHANG) == gpid) {
            log_msg("greeter exited before connecting (status %d)", status);
            gpid = -1;
            break;
        }
    }
    if (client_fd < 0 || g_stop)
        goto cleanup;

    close(listen_fd);
    listen_fd = -1;

    GPtrArray *users = collect_users();
    GPtrArray *sessions = collect_sessions();
    g_ptr_array_sort(sessions, session_key_cmp);

    if (serve_client(client_fd, users, sessions, out_username, out_session_key, out_pamh))
        got_session = TRUE;

    g_ptr_array_unref(users);
    g_ptr_array_unref(sessions);
    close(client_fd);
    client_fd = -1;

cleanup:
    if (client_fd >= 0)
        close(client_fd);
    if (listen_fd >= 0)
        close(listen_fd);
    g_unlink(NATALIEDM_SOCKET);
    stop_process(gpid);
    stop_process(xpid);
    g_unlink(gxauth);
    g_free(gxauth);
    g_free(ghome);
    g_free(exe_path);
    g_free(greeter);

    if (!got_session && !g_stop)
        g_usleep(500 * 1000);
    return got_session;
}

/* ── entry point ───────────────────────────────────────────────────── */

int acreetion_dm_main(void)
{
    struct sigaction sa = {0};
    sa.sa_handler = on_signal;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGCHLD, SIG_DFL);

    log_msg("starting native display manager");

    while (!g_stop) {
        char *username = NULL;
        char *session_key = NULL;
        pam_handle_t *pamh = NULL;

        if (!run_greeter_cycle(&username, &session_key, &pamh)) {
            g_free(username);
            g_free(session_key);
            continue;
        }

        /* why: close the authentication handle here in the parent; the session
         * wrapper opens its own PAM handle after fork (see launch_session). */
        if (pamh) {
            pam_end(pamh, PAM_SUCCESS);
            pamh = NULL;
        }

        /* a session was requested: greeter/Xorg already torn down */
        struct passwd *pw = getpwnam(username);
        GPtrArray *sessions = collect_sessions();
        g_ptr_array_sort(sessions, session_key_cmp);
        DmSession *session = find_session(sessions, session_key);
        if (!pw || !session) {
            log_msg("session request invalid: user=%s session=%s",
                    username, session_key);
            g_ptr_array_unref(sessions);
            g_free(username);
            g_free(session_key);
            continue;
        }

        DmUser u = {
            .username = pw->pw_name,
            .uid = pw->pw_uid,
            .gid = pw->pw_gid,
            .home = pw->pw_dir ? pw->pw_dir : "/",
            .shell = pw->pw_shell ? pw->pw_shell : "/bin/sh",
            .display_name = pw->pw_gecos ? pw->pw_gecos : pw->pw_name,
        };

        int vt = alloc_vt();
        int display = alloc_display();
        char *sxauth = g_build_filename(NATALIEDM_RUN_DIR, "session.xauth", NULL);
        pid_t xpid = -1;

        if (vt <= 0 || display < 0) {
            log_msg("no VT/display for user session (vt=%d display=%d)", vt, display);
            goto cleanup;
        }
        if (!write_xauth(sxauth, display, u.uid, u.gid))
            goto cleanup;

        xpid = spawn_xorg(display, vt, sxauth);
        if (xpid <= 0 || !wait_for_x_socket(display, xpid, 15000)) {
            log_msg("session Xorg failed on :%d vt%d", display, vt);
            goto cleanup;
        }
        activate_vt(vt);

        log_msg("starting session '%s' for %s on :%d vt%d",
                session->key, username, display, vt);
        launch_session(&u, session, vt, display, sxauth);

        stop_process(xpid);
        g_unlink(sxauth);

cleanup:
        g_unlink(sxauth);
        g_free(sxauth);
        g_ptr_array_unref(sessions);
        g_free(username);
        g_free(session_key);
    }

    log_msg("stopping");
    return 0;
}
