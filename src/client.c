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
 *
 * Skeleton status: arguments and connect are done; the four verbs are TODO. */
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

/* SUBMIT <timeout> <prio> <cmd>  ->  "<id>" or "ERR <text>".
 * TODO(protocol owner):
 *   send_line(fd, MSG_SUBMIT " %ld %ld %s", timeout, prio, cmd)
 *   recv_line: != 1 -> "client: connection lost" on stderr, EXIT_USAGE
 *   "ERR ..."       -> "client: ..." on stderr, EXIT_USAGE
 *   otherwise       -> print the id, EXIT_OK */
static int do_submit(int fd, const char *cmd, long timeout, long prio)
{
    (void)fd; (void)cmd; (void)timeout; (void)prio;
    fprintf(stderr, "client: submit is not implemented yet\n");
    return EXIT_USAGE;
}

/* STATUS <id>  ->  "<id> <STATE>" (exit 0) or "<id> UNKNOWN" (exit 2).
 * TODO(protocol owner): print the answer line as it is; the exit code
 * comes from its ending (ANS_UNKNOWN). */
static int do_status(int fd, const char *id)
{
    (void)fd; (void)id;
    fprintf(stderr, "client: status is not implemented yet\n");
    return EXIT_USAGE;
}

/* CANCEL <id>  ->  "<id> CANCELLED" (0), "<id> ALREADY FINISHED" (1),
 *                  "<id> UNKNOWN" (2). TODO(protocol owner). */
static int do_cancel(int fd, const char *id)
{
    (void)fd; (void)id;
    fprintf(stderr, "client: cancel is not implemented yet\n");
    return EXIT_USAGE;
}

/* FETCH <id>  ->  "OUT <n>" then exactly n bytes: write them to stdout as they
 *                 are, add nothing (no '\n'), exit 0.
 *                 "<id> NOT FINISHED": that line to STDERR, exit 1.
 *                 "<id> UNKNOWN": that line to stdout, exit 2.
 * TODO(protocol owner): read the n bytes in chunks with read_exact() and
 * write_all(STDOUT_FILENO, ...); n may be up to OUTPUT_MAX. */
static int do_fetch(int fd, const char *id)
{
    (void)fd; (void)id;
    fprintf(stderr, "client: fetch is not implemented yet\n");
    return EXIT_USAGE;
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
