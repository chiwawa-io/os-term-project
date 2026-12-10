/* worker.c - runs jobs for the server. Owner: Worker and limits.
 *
 *   ./worker <server-host> <server-port> [K]
 *
 * Connects, says HELLO <K>, then runs up to K jobs at once: RUN starts one,
 * KILL cancels one, and every job ends with exactly one REPORT
 * (docs/PROTOCOL.md §5).
 *
 * RUN requests are executed serially and reported with captured output.
 * The slot and poll design for concurrent jobs, deadlines and cancellation:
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
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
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

/* Start the job in its own process group so its descendants can be signalled. */
static pid_t run_job(const char *command, int *out_fd)
{
    int output[2];
    if (pipe(output) < 0) {
        perror("worker: pipe");
        return -1;
    }
    if (set_cloexec(output[0]) < 0) {
        perror("worker: set_cloexec");
        close(output[0]);
        close(output[1]);
        return -1;
    }

    pid_t pid = fork();
    if (pid < 0) {
        perror("worker: fork");
        close(output[0]);
        close(output[1]);
        return -1;
    }
    if (pid == 0) {
        close(output[0]);
        if (setpgid(0, 0) < 0 || signal(SIGPIPE, SIG_DFL) == SIG_ERR ||
            dup2(output[1], STDOUT_FILENO) < 0 ||
            dup2(output[1], STDERR_FILENO) < 0)
            _exit(127);
        if (output[1] != STDOUT_FILENO && output[1] != STDERR_FILENO)
            close(output[1]);
        execl("/bin/sh", "sh", "-c", command, (char *)NULL);
        _exit(127);
    }

    /* If exec won the race, the child already set its process group. */
    if (setpgid(pid, pid) < 0 && errno != EACCES && errno != ESRCH)
        perror("worker: setpgid");
    close(output[1]);
    *out_fd = output[0];
    return pid;
}

static int report_job(int fd, const char *id, const char *output,
                      size_t length, int status)
{
    int result;
    if (WIFEXITED(status))
        result = send_line(fd, MSG_REPORT " %s %zu " ST_DONE " %d",
                           id, length, WEXITSTATUS(status));
    else if (WIFSIGNALED(status))
        result = send_line(fd, MSG_REPORT " %s %zu " ST_KILLED_SIGNAL " %d",
                           id, length, WTERMSIG(status));
    else
        return -1;

    if (result < 0 || write_all(fd, output, length) < 0) {
        perror("worker: report");
        return -1;
    }
    return 0;
}

/* This synchronous path will move into the slot-based poll loop. */
static int run_and_report(int fd, const struct run_request *request)
{
    static char output[OUTPUT_MAX];
    char discard[4096];
    size_t length = 0;
    int out_fd;
    pid_t pid = run_job(request->command, &out_fd);
    if (pid < 0)
        return -1;

    ssize_t n;
    for (;;) {
        if (length < sizeof output) {
            n = read(out_fd, output + length, sizeof output - length);
            if (n > 0)
                length += (size_t)n;
        } else {
            /* A full output buffer must not block the writer. */
            n = read(out_fd, discard, sizeof discard);
        }
        if (n <= 0 && !(n < 0 && errno == EINTR))
            break;
    }
    if (n < 0) {
        perror("worker: read job output");
        if (kill(-pid, SIGKILL) < 0 && errno != ESRCH)
            perror("worker: kill job group");
    }
    if (close(out_fd) < 0)
        perror("worker: close job pipe");

    pid_t waited;
    int status;
    do {
        waited = waitpid(pid, &status, 0);
    } while (waited < 0 && errno == EINTR);
    if (waited < 0) {
        perror("worker: waitpid");
        return -1;
    }
    if (n < 0)
        return -1;
    return report_job(fd, request->id, output, length, status);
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
    int received;
    while ((received = recv_line(fd, line, sizeof line)) == 1) {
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
        if (run_and_report(fd, &request) < 0) {
            close(fd);
            return 1;
        }
    }

    if (received < 0) {
        perror("worker: receive");
        close(fd);
        return 1;
    }
    printf("worker: server closed the connection\n");
    close(fd);
    return 0;
}
