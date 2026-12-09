/* proto.h - socket helpers every program uses. See docs/PROTOCOL.md.
 * Owner: Protocol and client.
 *
 * All of them retry on EINTR, so a signal (SIGCHLD, SIGALRM) never turns
 * into a false error. None of them exits the program: the caller decides. */
#ifndef PROTO_H
#define PROTO_H

#include <stddef.h>
#include "common.h"

/* Write all n bytes, however many write() calls it takes.
 * 0 on success, -1 on error (errno set; EPIPE when the peer is gone). */
int write_all(int fd, const void *buf, size_t n);

/* Read exactly n bytes. 0 on success, -1 on error or early EOF. */
int read_exact(int fd, void *buf, size_t n);

/* Read one line into buf (size bytes), without its '\n' (and without a '\r'
 * before it, so nc works). Reads one byte at a time: it never takes bytes
 * of the next message, so it is safe to call after poll().
 *   1  a line is in buf
 *   0  clean EOF: the peer closed before sending anything
 *  -1  error, EOF in the middle of a line, or a line longer than size-1
 *      (close the connection in all three cases) */
int recv_line(int fd, char *buf, size_t size);

/* printf-style: format one line, add '\n', send it with one write_all().
 * -1 if it does not fit in PROTO_LINE, contains '\n', or cannot be sent. */
int send_line(int fd, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

/* Connect to host:port over TCP. Returns a descriptor (FD_CLOEXEC set) or
 * -1, without printing anything: the caller prints its own message. */
int net_connect(const char *host, int port);

/* accept() that retries on EINTR and ECONNABORTED. Returns a descriptor
 * (FD_CLOEXEC set) or -1. Use it instead of net.h's server_accept(), which
 * exits the whole server when SIGCHLD interrupts it. */
int accept_retry(int listen_fd);

/* Mark fd close-on-exec, so a job started by exec never inherits it. */
int set_cloexec(int fd);

/* Strict integer parse: the whole string must be a number in [min, max].
 * 0 and *out set on success, -1 otherwise. */
int parse_long(const char *s, long min, long max, long *out);

#endif
