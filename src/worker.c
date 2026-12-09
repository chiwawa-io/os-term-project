/* worker.c - runs jobs for the server. Owner: Worker and limits.
 *
 *   ./worker <server-host> <server-port> [K]
 *
 * Connects, says HELLO <K>, then runs up to K jobs at once: RUN starts one,
 * KILL cancels one, and every job ends with exactly one REPORT
 * (docs/PROTOCOL.md §5).
 *
 * Skeleton status: arguments, connect, HELLO and the start line are done.
 * The loop validates RUN requests. Job execution and reporting are still TODO:
 *
 *   1. run_job(): the ONLY place that calls fork (docs/STANDARDS.md §2).
 *        pipe(p); pid = fork();
 *        child:  setpgid(0, 0); dup2(p[1], 1); dup2(p[1], 2);
 *                close(p[0]); close(p[1]);
 *                execl("/bin/sh", "sh", "-c", cmd, (char *)NULL); _exit(127);
 *        parent: setpgid(pid, pid);   (the same call: no race with kill)
 *                close(p[1]); set_cloexec(p[0]); fill the slot.
 *   2. One poll() over: the server socket, the pipe of every running job,
 *      and a self-pipe that the SIGCHLD / SIGTERM handlers write one byte to.
 *      poll's timeout = time to the nearest job deadline (CLOCK_MONOTONIC),
 *      so timeouts work for K > 1 without alarm().
 *   3. Output: read the job's pipe until EOF. Keep the first OUTPUT_MAX bytes,
 *      keep reading and drop the rest, so the job never blocks on a full pipe.
 *   4. Deadline passed: slot->why = WHY_TIMEOUT, THEN kill(-pid, SIGKILL).
 *      KILL <id>:        slot->why = WHY_CANCEL,  THEN kill(-pid, SIGKILL).
 *   5. The job ends when BOTH its pipe gave EOF and waitpid(pid) returned.
 *      State: why == WHY_TIMEOUT -> KILLED TIMEOUT; WHY_CANCEL -> CANCELLED;
 *      WHY_TERM -> KILLED SIGNAL 9; else WIFEXITED -> DONE <code>;
 *      else WIFSIGNALED -> KILLED SIGNAL <n>.
 *      send_line("REPORT <id> <n> <STATE>"), write_all(n bytes), free the slot.
 *   6. SIGTERM: every running job why = WHY_TERM, kill its group, reap it,
 *      report it (ignore send errors), exit within 2 s.
 *   7. EOF from the server: kill and reap every job, exit.
 */
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

#include "common.h"
#include "proto.h"

/* Why the worker itself killed a job: waitpid cannot tell (Details 1 §4.2). */
enum kill_reason { WHY_NONE, WHY_TIMEOUT, WHY_CANCEL, WHY_TERM };

/* One running job. The worker has K of these. */
struct slot {
    int used;
    char id[ID_MAX];
    pid_t pid;                  /* also its process group id              */
    int out_fd;                 /* read end of its pipe, -1 after EOF      */
    long long deadline_ms;      /* CLOCK_MONOTONIC                         */
    enum kill_reason why;
    int reaped;                 /* waitpid done                            */
    int wstatus;
    char *out;                  /* first OUTPUT_MAX bytes of its output    */
    size_t out_len;
};

static struct slot slots[K_MAX];

struct run_request {
    const char *id;
    long timeout;
    const char *command;
};

/* Split the two fields in place so the shell command keeps its spacing. */
static int parse_run(char *fields, struct run_request *request)
{
    char *timeout = strchr(fields, ' ');
    if (timeout == NULL || timeout == fields || timeout - fields >= ID_MAX)
        return -1;
    *timeout++ = '\0';
    if (strpbrk(fields, "\t\r\v\f") != NULL)
        return -1;

    char *command = strchr(timeout, ' ');
    if (command == NULL || command == timeout || command[1] == '\0')
        return -1;
    *command++ = '\0';
    if (strspn(timeout, "0123456789") != strlen(timeout) ||
        parse_long(timeout, 1, TIMEOUT_MAX, &request->timeout) != 0)
        return -1;

    request->id = fields;
    request->command = command;
    return 0;
}

int main(int argc, char *argv[])
{
    long port, k = 1;
    int fd;
    char line[PROTO_LINE];

    signal(SIGPIPE, SIG_IGN);
    setvbuf(stdout, NULL, _IOLBF, 0);   /* one event, one line, in order */

    if (argc != 3 && argc != 4) {
        fprintf(stderr, "usage: worker <server-host> <server-port> [K]\n");
        return 1;
    }
    if (parse_long(argv[2], 1, 65535, &port) != 0 ||
        (argc == 4 && parse_long(argv[3], 1, K_MAX, &k) != 0)) {
        fprintf(stderr, "worker: bad port or K (K is 1..%d)\n", K_MAX);
        return 1;
    }

    fd = net_connect(argv[1], (int)port);
    if (fd < 0) {
        fprintf(stderr, "worker: cannot connect to %s:%s\n", argv[1], argv[2]);
        return 1;
    }
    if (send_line(fd, MSG_HELLO " %ld", k) != 0) {
        perror("worker: hello");
        close(fd);
        return 1;
    }
    printf("worker: connected to %s:%s, K=%ld\n", argv[1], argv[2], k);

    memset(slots, 0, sizeof slots);

    /* TODO(worker owner): replace with the poll() loop described above. */
    while (recv_line(fd, line, sizeof line) == 1) {
        static const char run_prefix[] = MSG_RUN " ";
        struct run_request request;

        if (strncmp(line, run_prefix, sizeof run_prefix - 1) != 0) {
            printf("worker: got \"%s\" (not handled yet)\n", line);
            continue;
        }
        if (parse_run(line + sizeof run_prefix - 1, &request) != 0) {
            fprintf(stderr, "worker: malformed RUN\n");
            close(fd);
            return 1;
        }
        /* The next step hands this request to run_job(). */
        printf("worker: received RUN %s (timeout %ld s)\n",
               request.id, request.timeout);
    }

    printf("worker: server closed the connection\n");
    close(fd);
    return 0;
}
