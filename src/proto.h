/* proto.h — line protocol shared by the nataliedm daemon and the greeter.
 *
 * why: the greeter runs as an unprivileged user and the daemon runs as root,
 * so the privilege boundary is a Unix socket. Every message is one UTF-8 line
 * with tab-separated fields; tabs/newlines/backslashes in free-form fields
 * (PAM prompts, responses, messages) are escaped so one message is always
 * exactly one line.
 */
#ifndef ACREETION_PROTO_H
#define ACREETION_PROTO_H

#include <glib.h>

/* Runtime directory + socket: /run/nataliedm is root-owned 0755; the socket
 * is root:acreetion-greeter 0660 so only the greeter can talk to us. */
#define NATALIEDM_RUN_DIR "/run/nataliedm"
#define NATALIEDM_SOCKET  NATALIEDM_RUN_DIR "/socket"
#define NATALIEDM_GREETER_USER "acreetion-greeter"

/* why: \t, \n and \\ are the only characters that could break framing; escape
 * them rather than base64 so the protocol stays readable in logs/wireshark. */
char *proto_escape(const char *s);
char *proto_unescape(const char *s);

typedef struct {
    int fd;
    GString *buf;
} ProtoReader;

void proto_reader_init(ProtoReader *r, int fd);
void proto_reader_clear(ProtoReader *r);
/* Blocking read of one complete line (newline stripped). NULL on EOF/error. */
char *proto_read_line(ProtoReader *r);

/* Write one line with trailing newline; loops on partial writes. */
gboolean proto_write_line(int fd, const char *line);

#endif /* ACREETION_PROTO_H */
