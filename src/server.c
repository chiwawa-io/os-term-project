/* server.c - the job table, the queue, the policy, the journal.
 * Owner: Scheduler and policy + Durability and recovery.
 *
 *   ./server <port>
 *
 * Skeleton status: listens, prints the start line, answers every request
 * with "ERR not implemented". TODO, in this order:
 *
 *   1. Serve many clients at once (row 8: a silent nc must not block a
 *      submit). The table must be shared by everyone who serves a client:
 *      fork per client needs it in shared memory; threads + one mutex around
 *      the table, or one poll() loop, keep it in one process.
 *   2. The job table and set_state() - the only function that changes a state.
 *   3. SUBMIT / STATUS / CANCEL / FETCH, answers exactly as docs/PROTOCOL.md §4.
 *   4. Workers: HELLO <K>, free slots per worker, RUN, KILL, REPORT,
 *      EOF = worker gone (its unreported jobs go back to QUEUED).
 *   5. The policy: next_job() picks which QUEUED job a free slot gets.
 *   6. SIGTERM: print a line, close the listening socket, exit within 2 s.
 *   7. Durability (Details 2), see the outline at the bottom of this file.
 */
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "common.h"
#include "proto.h"
#include "journal.h"
#include "net.h"        /* course file, no include guard: include it only here */

/* Durability outline (Details 2 §2-3):
 *
 *   at start, before listening:
 *       r = journal_read_open(JOURNAL_PATH);
 *       while (journal_next(r, line, sizeof line) == 1)
 *           apply(line);              table only, never writes the journal
 *       journal_read_close(r);
 *       every RUNNING job -> QUEUED;  next id = highest id seen + 1
 *       jfd = journal_open(JOURNAL_PATH);
 *
 *   set_state(job, new):
 *       format the line ("STATE T12-7 DONE 0")
 *       if (journal_append(jfd, line) != 0) return -1;   FIRST
 *       apply(line);                                      THEN
 *       return 0;                                         answer the client LAST
 *
 *   Output of a finished job: write out/<id> BEFORE journalling its final state.
 */

int main(int argc, char *argv[])
{
    long port;
    int listen_fd;

    signal(SIGPIPE, SIG_IGN);
    setvbuf(stdout, NULL, _IOLBF, 0);

    if (argc != 2 || parse_long(argv[1], 1, 65535, &port) != 0) {
        fprintf(stderr, "usage: server <port>\n");
        return 1;
    }

    listen_fd = server_listen((int)port);   /* net.h: exits if the port is busy */
    set_cloexec(listen_fd);
    printf("server: listening on port %ld\n", port);

    for (;;) {
        char line[PROTO_LINE];
        int c = accept_retry(listen_fd);
        if (c < 0) {
            perror("server: accept");
            continue;
        }
        if (recv_line(c, line, sizeof line) == 1) {
            printf("server: got \"%s\"\n", line);
            send_line(c, MSG_ERR " not implemented");
        }
        close(c);
    }
}
