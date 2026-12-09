/* client.c - one request, one answer, exit. Owner: Protocol and client.
 *
 *   ./client <host> <port> submit "<command>" <timeout> [priority]
 *   ./client <host> <port> status <id>
 *   ./client <host> <port> cancel <id>
 *   ./client <host> <port> fetch  <id>
 *
 * What to print and which exit code: docs/PROTOCOL.md §4. The test script
 * compares the FIRST line of stdout and the exit code, so stdout gets the
 * contract line only; every diagnostic goes to stderr.
 */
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

/* Read the server's one answer line into line[PROTO_LINE].
 * recv_line() gives 0 when the server closed before answering and -1 when
 * it closed in the middle of the line (or the line is too long): for the
 * client both mean the answer is lost. Returns 0, or EXIT_USAGE after
 * printing the message. */
static int read_answer(int fd, char *line)
{
    if (recv_line(fd, line, PROTO_LINE) != 1) {
        fprintf(stderr, "client: connection lost\n");
        return EXIT_USAGE;
    }
    return 0;
}

/* "ERR <text>" is the server refusing the request: "client: <text>" goes to
 * stderr and the exit code is EXIT_USAGE. Returns 1 if line was an ERR. */
static int is_err(const char *line)
{
    size_t n = strlen(MSG_ERR);

    if (strncmp(line, MSG_ERR, n) != 0 || (line[n] != ' ' && line[n] != '\0'))
        return 0;
    fprintf(stderr, "client: %s\n", line[n] == ' ' ? line + n + 1 : "server error");
    return 1;
}

/* 1 if line is "<something> <word>": every answer ends in its state word. */
static int ends_with(const char *line, const char *word)
{
    size_t n = strlen(line), w = strlen(word);

    return n > w && line[n - w - 1] == ' ' && strcmp(line + n - w, word) == 0;
}

/* Send "<VERB> <id>" and read the one answer line into line[PROTO_LINE].
 * A server that died after accept() shows up in send_line() as EPIPE
 * (SIGPIPE is ignored): the same "connection lost". */
static int ask(int fd, const char *verb, const char *id, char *line)
{
    if (send_line(fd, "%s %s", verb, id) != 0) {
        fprintf(stderr, "client: connection lost\n");
        return EXIT_USAGE;
    }
    if (read_answer(fd, line) != 0)
        return EXIT_USAGE;
    if (is_err(line))
        return EXIT_USAGE;
    return 0;
}

/* The contract line on stdout. stdout may be a closed pipe: check it. */
static int print_line(const char *line)
{
    if (printf("%s\n", line) < 0 || fflush(stdout) == EOF) {
        perror("client: stdout");
        return EXIT_USAGE;
    }
    return EXIT_OK;
}

/* SUBMIT <timeout> <prio> <cmd>  ->  "<id>" (exit 0) or "ERR <text>" (exit 4).
 * The server journals the job BEFORE it answers, so once we print the id the
 * job is never lost (Details 2 §2). */
static int do_submit(int fd, const char *cmd, long timeout, long prio)
{
    char line[PROTO_LINE];

    if (send_line(fd, MSG_SUBMIT " %ld %ld %s", timeout, prio, cmd) != 0) {
        fprintf(stderr, "client: connection lost\n");
        return EXIT_USAGE;
    }
    if (read_answer(fd, line) != 0)
        return EXIT_USAGE;
    if (is_err(line))
        return EXIT_USAGE;
    return print_line(line);
}

/* STATUS <id>  ->  "<id> <STATE>" (exit 0) or "<id> UNKNOWN" (exit 2).
 * The server sends exactly the line we print; only the exit code is ours. */
static int do_status(int fd, const char *id)
{
    char line[PROTO_LINE];
    int rc;

    if ((rc = ask(fd, MSG_STATUS, id, line)) != 0)
        return rc;
    rc = print_line(line);
    if (rc == EXIT_OK && ends_with(line, ANS_UNKNOWN))
        rc = EXIT_UNKNOWN;
    return rc;
}

/* CANCEL <id>  ->  "<id> CANCELLED" (0), "<id> ALREADY FINISHED" (1),
 *                  "<id> UNKNOWN" (2). All three lines go to stdout. */
static int do_cancel(int fd, const char *id)
{
    char line[PROTO_LINE];
    int rc;

    if ((rc = ask(fd, MSG_CANCEL, id, line)) != 0)
        return rc;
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
    return print_line(line) == EXIT_OK ? rc : EXIT_USAGE;
}

/* FETCH <id>  ->  "OUT <n>" then exactly n bytes: written to stdout as they
 *                 are, nothing added (no '\n'), exit 0.
 *                 "<id> NOT FINISHED": that line to STDERR, exit 1.
 *                 "<id> UNKNOWN": that line to stdout, exit 2.
 * The output may contain any byte, '\n' and '\0' included, so its end cannot
 * be a delimiter: the length in the OUT line is the only way to know where
 * the answer stops. It is read in chunks, so n up to OUTPUT_MAX needs no
 * big buffer, and written with write_all(), never printf ('\0' would stop it). */
static int do_fetch(int fd, const char *id)
{
    char line[PROTO_LINE];
    char buf[64 * 1024];
    size_t out_len = strlen(MSG_OUT);
    long n;
    int rc;

    if ((rc = ask(fd, MSG_FETCH, id, line)) != 0)
        return rc;

    if (ends_with(line, ANS_NOT_FINISHED)) {
        fprintf(stderr, "%s\n", line);
        return EXIT_FINISHED;
    }
    if (ends_with(line, ANS_UNKNOWN))
        return print_line(line) == EXIT_OK ? EXIT_UNKNOWN : EXIT_USAGE;
    if (strncmp(line, MSG_OUT " ", out_len + 1) != 0 ||
        parse_long(line + out_len + 1, 0, OUTPUT_MAX, &n) != 0) {
        fprintf(stderr, "client: unexpected answer: %s\n", line);
        return EXIT_USAGE;
    }

    while (n > 0) {
        size_t chunk = n < (long)sizeof buf ? (size_t)n : sizeof buf;

        if (read_exact(fd, buf, chunk) != 0) {
            fprintf(stderr, "client: connection lost\n");
            return EXIT_USAGE;
        }
        if (write_all(STDOUT_FILENO, buf, chunk) != 0) {
            perror("client: stdout");
            return EXIT_USAGE;
        }
        n -= (long)chunk;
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
