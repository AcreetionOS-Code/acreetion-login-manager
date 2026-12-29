/* proto.c — escaping and line I/O for the nataliedm protocol. */
#include "proto.h"

#include <errno.h>
#include <string.h>
#include <unistd.h>

char *proto_escape(const char *s)
{
    if (!s)
        return g_strdup("");

    GString *out = g_string_sized_new(strlen(s) + 8);
    for (const char *p = s; *p; p++) {
        switch (*p) {
        case '\\':
            g_string_append(out, "\\\\");
            break;
        case '\t':
            g_string_append(out, "\\t");
            break;
        case '\n':
            g_string_append(out, "\\n");
            break;
        case '\r':
            g_string_append(out, "\\r");
            break;
        default:
            g_string_append_c(out, *p);
            break;
        }
    }
    return g_string_free(out, FALSE);
}

char *proto_unescape(const char *s)
{
    if (!s)
        return g_strdup("");

    GString *out = g_string_sized_new(strlen(s));
    for (const char *p = s; *p; p++) {
        if (*p == '\\' && p[1]) {
            p++;
            switch (*p) {
            case 't':
                g_string_append_c(out, '\t');
                break;
            case 'n':
                g_string_append_c(out, '\n');
                break;
            case 'r':
                g_string_append_c(out, '\r');
                break;
            case '\\':
                g_string_append_c(out, '\\');
                break;
            default:
                g_string_append_c(out, '\\');
                g_string_append_c(out, *p);
                break;
            }
        } else {
            g_string_append_c(out, *p);
        }
    }
    return g_string_free(out, FALSE);
}

void proto_reader_init(ProtoReader *r, int fd)
{
    r->fd = fd;
    r->buf = g_string_new(NULL);
}

void proto_reader_clear(ProtoReader *r)
{
    if (r->buf)
        g_string_free(r->buf, TRUE);
    r->buf = NULL;
    r->fd = -1;
}

char *proto_read_line(ProtoReader *r)
{
    char chunk[1024];

    for (;;) {
        char *nl = memchr(r->buf->str, '\n', r->buf->len);
        if (nl) {
            size_t len = (size_t)(nl - r->buf->str);
            char *line = g_strndup(r->buf->str, len);
            if (len > 0 && line[len - 1] == '\r')
                line[len - 1] = '\0';
            g_string_erase(r->buf, 0, (gssize)len + 1);
            return line;
        }

        ssize_t n = read(r->fd, chunk, sizeof chunk);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return NULL;
        }
        if (n == 0)
            return NULL;
        g_string_append_len(r->buf, chunk, n);
    }
}

gboolean proto_write_line(int fd, const char *line)
{
    if (!line)
        line = "";
    gsize len = strlen(line);
    gsize off = 0;
    while (off < len) {
        ssize_t n = write(fd, line + off, len - off);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return FALSE;
        }
        off += (gsize)n;
    }
    while (write(fd, "\n", 1) < 0) {
        if (errno != EINTR)
            return FALSE;
    }
    return TRUE;
}
