/* client.c - one request, one answer, exit. Owner: Protocol and client.
 *
 *   ./client <host> <port> submit "<command>" <timeout> [priority]
 *   ./client <host> <port> status <id>
 *   ./client <host> <port> cancel <id>
 *   ./client <host> <port> fetch  <id>
 *
 * What to print and which exit code: docs/PROTOCOL.md §4. The test script
 * compares the FIRST line of stdout and the exit code, so stdout gets the
 * contract line only; every diagnostic goes to stderr. */
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "common.h"
#include "proto.h"

static void usage(void)
{
    fprintf(stderr,
            "usage: client <host> <port> submit \"<command>\" <timeout> [priority]\n"
            "       client <host> <port> status|cancel|fetch <id>\n");
}

static int lost(void)
{
    fprintf(stderr, "client: connection lost\n");
    return EXIT_USAGE;
}

/* Read the server's one answer line into line[].
 * 0: line holds a real answer. -1: the connection broke before a whole
 * line came, or the server said ERR; the message is already on stderr and
 * the caller exits with EXIT_USAGE. A clean EOF counts as lost too: the
 * server owes us an answer, so closing without one is a failure. */
static int recv_answer(int fd, char *line, size_t size)
{
    size_t n = strlen(MSG_ERR);

    if (recv_line(fd, line, size) != 1) {
        lost();
        return -1;
    }
    if (strncmp(line, MSG_ERR, n) == 0 && (line[n] == ' ' || line[n] == '\0')) {
        fprintf(stderr, "client: %s\n", line[n] == ' ' ? line + n + 1 : "error");
        return -1;
    }
    return 0;
}

/* 1 if line is "<id> <word>", i.e. ends in " <word>". */
static int ends_with(const char *line, const char *word)
{
    size_t n = strlen(line), w = strlen(word);

    return n > w && line[n - w - 1] == ' ' && strcmp(line + n - w, word) == 0;
}

/* SUBMIT <timeout> <prio> <cmd>  ->  "<id>" or "ERR <text>".
 * The id is printed only after it came back whole: a client killed mid-way
 * prints nothing, so it never shows an id the server did not give. */
static int do_submit(int fd, const char *cmd, long timeout, long prio)
{
    char line[PROTO_LINE];

    if (send_line(fd, MSG_SUBMIT " %ld %ld %s", timeout, prio, cmd) != 0)
        return lost();
    if (recv_answer(fd, line, sizeof line) != 0)
        return EXIT_USAGE;
    printf("%s\n", line);
    return EXIT_OK;
}

/* STATUS <id>  ->  "<id> <STATE>" (exit 0) or "<id> UNKNOWN" (exit 2).
 * The server sends the exact line to print (PROTOCOL.md §4), so it is
 * printed as it is and only its ending picks the exit code. */
static int do_status(int fd, const char *id)
{
    char line[PROTO_LINE];

    if (send_line(fd, MSG_STATUS " %s", id) != 0)
        return lost();
    if (recv_answer(fd, line, sizeof line) != 0)
        return EXIT_USAGE;
    printf("%s\n", line);
    return ends_with(line, ANS_UNKNOWN) ? EXIT_UNKNOWN : EXIT_OK;
}

/* CANCEL <id>  ->  "<id> CANCELLED" (0), "<id> ALREADY FINISHED" (1),
 *                  "<id> UNKNOWN" (2). Any other line is not in the
 * protocol: it goes to stderr, not stdout, so a test never mistakes it
 * for an answer. */
static int do_cancel(int fd, const char *id)
{
    char line[PROTO_LINE];
    int rc;

    if (send_line(fd, MSG_CANCEL " %s", id) != 0)
        return lost();
    if (recv_answer(fd, line, sizeof line) != 0)
        return EXIT_USAGE;
    if (ends_with(line, ST_CANCELLED))
        rc = EXIT_OK;
    else if (ends_with(line, ANS_ALREADY_FINISHED))
        rc = EXIT_FINISHED;
    else if (ends_with(line, ANS_UNKNOWN))
        rc = EXIT_UNKNOWN;
    else {
        fprintf(stderr, "client: unexpected answer: %s\n", line);
        return EXIT_USAGE;
    }
    printf("%s\n", line);
    return rc;
}

/* FETCH <id>  ->  "OUT <n>" then exactly n bytes: write them to stdout as they
 *                 are, add nothing (no '\n'), exit 0.
 *                 "<id> NOT FINISHED": that line to STDERR, exit 1.
 *                 "<id> UNKNOWN": that line to stdout, exit 2.
 * The answer ends after exactly n bytes, not at EOF and not at a '\n':
 * the output itself may hold any bytes, '\n' included. They go out with
 * write_all() only; printf is never used on this path, so stdio buffering
 * cannot reorder or add anything. If the connection breaks mid-way, the
 * chunks read before it are already on stdout; exit code 4 says the
 * output is incomplete. */
static int do_fetch(int fd, const char *id)
{
    char line[PROTO_LINE], buf[65536];
    size_t n = strlen(MSG_OUT);
    long left;

    if (send_line(fd, MSG_FETCH " %s", id) != 0)
        return lost();
    if (recv_answer(fd, line, sizeof line) != 0)
        return EXIT_USAGE;

    if (ends_with(line, ANS_NOT_FINISHED)) {
        fprintf(stderr, "%s\n", line);
        return EXIT_FINISHED;
    }
    if (ends_with(line, ANS_UNKNOWN)) {
        printf("%s\n", line);
        return EXIT_UNKNOWN;
    }
    if (strncmp(line, MSG_OUT, n) != 0 || line[n] != ' ' ||
        parse_long(line + n + 1, 0, OUTPUT_MAX, &left) != 0) {
        fprintf(stderr, "client: unexpected answer: %s\n", line);
        return EXIT_USAGE;
    }

    while (left > 0) {
        size_t chunk = (size_t)left < sizeof buf ? (size_t)left : sizeof buf;

        if (read_exact(fd, buf, chunk) != 0)
            return lost();
        if (write_all(STDOUT_FILENO, buf, chunk) != 0) {
            perror("client: write");
            return EXIT_USAGE;
        }
        left -= (long)chunk;
    }
    return EXIT_OK;
}

int main(int argc, char *argv[])
{
    const char *host, *verb;
    long port, timeout, prio = 0;
    int fd, rc;

    signal(SIGPIPE, SIG_IGN);           /* a dead server is an error, not a crash */

    if (argc < 5) {
        usage();
        return EXIT_USAGE;
    }
    host = argv[1];
    verb = argv[3];
    if (parse_long(argv[2], 1, 65535, &port) != 0) {
        fprintf(stderr, "client: bad port %s\n", argv[2]);
        return EXIT_USAGE;
    }

    /* Check the arguments BEFORE connecting: a bad request costs nothing. */
    if (strcmp(verb, "submit") == 0) {
        if (argc != 6 && argc != 7) {
            usage();
            return EXIT_USAGE;
        }
        if (argv[4][0] == '\0' || strchr(argv[4], '\n') != NULL ||
            strlen(argv[4]) > CMD_MAX) {
            fprintf(stderr, "client: the command must be one line of 1..%d bytes\n",
                    CMD_MAX);
            return EXIT_USAGE;
        }
        if (parse_long(argv[5], 1, TIMEOUT_MAX, &timeout) != 0) {
            fprintf(stderr, "client: timeout must be 1..%d seconds\n", TIMEOUT_MAX);
            return EXIT_USAGE;
        }
        if (argc == 7 && parse_long(argv[6], PRIO_MIN, PRIO_MAX, &prio) != 0) {
            fprintf(stderr, "client: priority must be %d..%d\n", PRIO_MIN, PRIO_MAX);
            return EXIT_USAGE;
        }
    } else if (strcmp(verb, "status") == 0 || strcmp(verb, "cancel") == 0 ||
               strcmp(verb, "fetch") == 0) {
        if (argc != 5 || strlen(argv[4]) >= ID_MAX || strchr(argv[4], ' ') != NULL) {
            usage();
            return EXIT_USAGE;
        }
    } else {
        usage();
        return EXIT_USAGE;
    }

    fd = net_connect(host, (int)port);
    if (fd < 0) {
        fprintf(stderr, "client: cannot connect to %s:%s\n", host, argv[2]);
        return EXIT_NOCONNECT;
    }

    if (strcmp(verb, "submit") == 0)
        rc = do_submit(fd, argv[4], timeout, prio);
    else if (strcmp(verb, "status") == 0)
        rc = do_status(fd, argv[4]);
    else if (strcmp(verb, "cancel") == 0)
        rc = do_cancel(fd, argv[4]);
    else
        rc = do_fetch(fd, argv[4]);

    close(fd);
    return rc;
}
