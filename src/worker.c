/* worker.c - runs jobs for the server. Owner: Worker and limits.
 *
 *   ./worker <server-host> <server-port> [K]
 *
 * Connects, says HELLO <K>, then runs up to K jobs at once: RUN starts one,
 * KILL cancels one, and every job ends with exactly one REPORT
 * (docs/PROTOCOL.md §5).
 *
 * The poll loop watches the server, child output and SIGCHLD wakeups.
 * Each slot owns its output buffer and a monotonic deadline.
 */
/* Request waitpid without BSD wait3/wait4 and their PRIO_MIN/MAX macros. */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <time.h>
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
    int reaped;
    int status;                 /* valid after waitpid, even before EOF    */
    enum kill_reason why;
    char *out;                  /* first OUTPUT_MAX bytes of its output    */
    size_t out_len;
    size_t capacity;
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
    if (strlen(command) > CMD_MAX)
        return -1;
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
        /* RUN only carries a command. Jobs must not read the worker's terminal. */
        int input = open("/dev/null", O_RDONLY);
        if (input < 0 || dup2(input, STDIN_FILENO) < 0)
            _exit(127);
        if (input != STDIN_FILENO)
            close(input);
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

static int child_events[2];
static volatile sig_atomic_t terminating;
/* Leave time for final cleanup inside the two-second SIGTERM limit. */
enum { SHUTDOWN_MS = 1500 };
static long long shutdown_deadline;

static void child_changed(int signo)
{
    int saved = errno;
    char byte = 0;
    if (signo == SIGTERM)
        terminating = 1;
    /* A full pipe already contains a wakeup. */
    while (write(child_events[1], &byte, 1) < 0 && errno == EINTR)
        continue;
    errno = saved;
}

static int drain_events(void)
{
    char pending[128];
    for (;;) {
        ssize_t n = read(child_events[0], pending, sizeof pending);
        if (n > 0 || (n < 0 && errno == EINTR))
            continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            return 0;
        return -1;
    }
}

static long long monotonic_ms(void)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) < 0)
        return -1;
    return (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static int nonblocking(int fd)
{
    int flags = fcntl(fd, F_GETFL);
    return flags < 0 ? -1 : fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

/* A background process can keep stdout open after its shell exits. */
static int reap_job(struct slot *slot)
{
    if (!slot->reaped) {
        pid_t done;
        do {
            done = waitpid(slot->pid, &slot->status, WNOHANG);
        } while (done < 0 && errno == EINTR);
        if (done < 0) {
            perror("worker: waitpid");
            return -1;
        }
        slot->reaped = done > 0;
    }
    return 0;
}

static int finished(const struct slot *slot)
{
    return slot->reaped && slot->out_fd < 0;
}

static void stop_job(struct slot *slot, enum kill_reason why)
{
    /* A later KILL or SIGTERM must not change an earlier result. */
    if (slot->why != WHY_NONE || finished(slot))
        return;
    slot->why = why;
    if (kill(-slot->pid, SIGKILL) < 0 && errno != ESRCH)
        perror("worker: kill job group");
}

/* Only one REPORT can be in flight on the TCP stream. */
struct report {
    char header[PROTO_LINE];
    size_t header_len;
    size_t sent;                /* across the header and the raw output */
};

static int format_report(const struct slot *slot, char *header, size_t size)
{
    const char *id = slot->id;
    size_t n = slot->out_len;
    int status = slot->status;
    int length;
    if (slot->why == WHY_TIMEOUT)
        length = snprintf(header, size, MSG_REPORT " %s %zu " ST_KILLED_TIMEOUT "\n", id, n);
    else if (slot->why == WHY_CANCEL)
        length = snprintf(header, size, MSG_REPORT " %s %zu " ST_CANCELLED "\n", id, n);
    else if (slot->why == WHY_TERM || WIFSIGNALED(status))
        length = snprintf(header, size, MSG_REPORT " %s %zu " ST_KILLED_SIGNAL " %d\n",
                          id, n, slot->why == WHY_TERM ? SIGKILL : WTERMSIG(status));
    else if (WIFEXITED(status))
        length = snprintf(header, size, MSG_REPORT " %s %zu " ST_DONE " %d\n",
                          id, n, WEXITSTATUS(status));
    else
        return -1;
    return length < 0 || (size_t)length >= size ? -1 : length;
}

/* One nonblocking write per poll cycle leaves other jobs responsive.
 * Return 1 for a complete frame, 0 for a pending write, -1 on failure. */
static int flush_report(int fd, const struct slot *slot, struct report *report)
{
    size_t offset = report->sent;
    struct iovec parts[2];
    struct msghdr message = { .msg_iov = parts };
    if (offset < report->header_len) {
        parts[message.msg_iovlen++] = (struct iovec){
            .iov_base = report->header + offset, .iov_len = report->header_len - offset
        };
        offset = 0;
    } else {
        offset -= report->header_len;
    }
    if (offset < slot->out_len) {
        parts[message.msg_iovlen++] = (struct iovec){
            .iov_base = slot->out + offset, .iov_len = slot->out_len - offset
        };
    }
    ssize_t n = sendmsg(fd, &message, MSG_DONTWAIT);
    if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
        return 0;
    if (n <= 0)
        return -1;
    report->sent += (size_t)n;
    return report->sent == report->header_len + slot->out_len;
}

static int drain_job(struct slot *slot)
{
    char chunk[4096];
    ssize_t n = read(slot->out_fd, chunk, sizeof chunk);
    if (n < 0)
        return errno == EINTR ? 0 : -1;
    if (n == 0) {
        close(slot->out_fd);
        slot->out_fd = -1;
        return 0;
    }
    size_t remaining = OUTPUT_MAX - slot->out_len;
    size_t keep = (size_t)n < remaining ? (size_t)n : remaining;
    if (!keep)
        return 0;  /* keep draining the pipe after the output limit */
    if (slot->out_len + keep > slot->capacity) {
        size_t capacity = slot->capacity ? slot->capacity * 2 : sizeof chunk;
        if (capacity > OUTPUT_MAX)
            capacity = OUTPUT_MAX;
        char *output = realloc(slot->out, capacity);
        if (!output) {
            perror("worker: output buffer");
            return -1;
        }
        slot->out = output;
        slot->capacity = capacity;
    }
    memcpy(slot->out + slot->out_len, chunk, keep);
    slot->out_len += keep;
    return 0;
}

static int handle_command(char *line, int limit)
{
    static const char run_prefix[] = MSG_RUN " ";
    static const char kill_prefix[] = MSG_KILL " ";
    if (strncmp(line, kill_prefix, sizeof kill_prefix - 1) == 0) {
        const char *id = line + sizeof kill_prefix - 1;
        if (!*id || strlen(id) >= ID_MAX || strpbrk(id, " \t\r\v\f"))
            return -1;
        for (int i = 0; i < limit; ++i) {
            if (slots[i].used && strcmp(slots[i].id, id) == 0) {
                stop_job(&slots[i], WHY_CANCEL);
                break;
            }
        }
        return 0;
    }

    struct run_request request;
    if (strncmp(line, run_prefix, sizeof run_prefix - 1) != 0 ||
        parse_run(line + sizeof run_prefix - 1, &request) < 0)
        return -1;
    struct slot *slot = NULL;
    for (int i = 0; i < limit; ++i) {
        if (slots[i].used && strcmp(slots[i].id, request.id) == 0)
            return -1;
        if (!slots[i].used && slot == NULL)
            slot = &slots[i];
    }
    if (slot == NULL)
        return -1;

    long long started = monotonic_ms();
    if (started < 0)
        return -1;
    int out_fd;
    pid_t pid = run_job(request.command, &out_fd);
    if (pid < 0)
        return -1;
    *slot = (struct slot){ .used = 1, .pid = pid, .out_fd = out_fd,
                          .deadline_ms = started + request.timeout * 1000LL };
    memcpy(slot->id, request.id, strlen(request.id) + 1);
    return 0;
}

static int worker_loop(int fd, int limit)
{
    char line[PROTO_LINE];
    size_t length = 0;
    struct report report = {0};
    int writing = -1;
    int next = 0;
    for (;;) {
        long long now = monotonic_ms();
        if (now < 0)
            return -1;
        if (terminating && !shutdown_deadline)
            shutdown_deadline = now + SHUTDOWN_MS;
        if (shutdown_deadline && now >= shutdown_deadline)
            return 1;
        int timeout = shutdown_deadline ? (int)(shutdown_deadline - now) : -1;
        int active = 0;
        struct pollfd watched[K_MAX + 2] = {
            { .fd = fd, .events = POLLIN },
            { .fd = child_events[0], .events = POLLIN }
        };
        /* Rotate the first candidate so a busy slot cannot starve another. */
        for (int j = 0; j < limit; ++j) {
            int i = (next + j) % limit;
            struct slot *slot = &slots[i];
            watched[i + 2] = (struct pollfd){ .fd = -1, .events = POLLIN };
            if (!slot->used)
                continue;
            ++active;
            if (reap_job(slot) < 0)
                return -1;
            if (finished(slot)) {
                if (writing < 0) {
                    int n = format_report(slot, report.header, sizeof report.header);
                    if (n < 0)
                        return -1;
                    report.header_len = (size_t)n;
                    report.sent = 0;
                    writing = i;
                }
                continue;
            }
            watched[i + 2].fd = slot->out_fd;
            if (shutdown_deadline)
                stop_job(slot, WHY_TERM);
            else if (slot->why == WHY_NONE) {
                long long remaining = slot->deadline_ms - now;
                if (remaining <= 0)
                    stop_job(slot, WHY_TIMEOUT);
                else if (timeout < 0 || remaining < timeout)
                    timeout = (int)remaining;
            }
        }

        if (shutdown_deadline && !active)
            return 1;
        if (writing >= 0)
            watched[0].events |= POLLOUT;
        if (poll(watched, limit + 2, timeout) < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (terminating && !shutdown_deadline)
            continue;
        if (watched[1].revents && drain_events() < 0)
            return -1;
        for (int i = 0; i < limit; ++i) {
            if (watched[i + 2].revents && drain_job(&slots[i]) < 0)
                return -1;
        }
        if (watched[0].revents & POLLOUT) {
            int sent = flush_report(fd, &slots[writing], &report);
            if (sent < 0)
                return -1;
            if (sent) {
                free(slots[writing].out);
                slots[writing].used = 0;
                next = (writing + 1) % limit;
                writing = -1;
            }
        }
        if (watched[0].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) {
            /* Keep partial protocol lines from blocking job deadlines. */
            char input[PROTO_LINE];
            ssize_t n = recv(fd, input, sizeof input, MSG_DONTWAIT);
            if (n == 0)
                return length == 0 ? 0 : -1;
            if (n < 0) {
                if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
                    continue;
                return -1;
            }
            for (ssize_t i = 0; i < n && !terminating; ++i) {
                if (input[i] == '\n') {
                    if (length > 0 && line[length - 1] == '\r')
                        --length;
                    line[length] = '\0';
                    if (handle_command(line, limit) < 0) {
                        fprintf(stderr, "worker: cannot handle server command\n");
                        return -1;
                    }
                    length = 0;
                } else {
                    if (length == sizeof line - 1 || input[i] == '\0')
                        return -1;
                    line[length++] = input[i];
                }
            }
        }
    }
}

/* On EOF or failure no more reports are possible. Kill all groups first. */
static void cleanup_jobs(int limit)
{
    for (int i = 0; i < limit; ++i) {
        if (slots[i].used)
            stop_job(&slots[i], WHY_TERM);
    }
    if (!shutdown_deadline)
        shutdown_deadline = monotonic_ms() + SHUTDOWN_MS;
    for (int i = 0; i < limit; ++i) {
        struct slot *slot = &slots[i];
        if (!slot->used)
            continue;
        if (slot->out_fd >= 0)
            close(slot->out_fd);
        while (reap_job(slot) == 0 && !slot->reaped) {
            long long now = monotonic_ms();
            if (now < 0 || now >= shutdown_deadline) {
                fprintf(stderr, "worker: job %s still exiting at shutdown\n", slot->id);
                break;
            }
            struct pollfd events = { .fd = child_events[0], .events = POLLIN };
            int ready = poll(&events, 1, (int)(shutdown_deadline - now));
            if (ready < 0 && errno != EINTR) {
                perror("worker: poll on shutdown");
                break;
            }
            if (ready > 0 && drain_events() < 0)
                break;
        }
        free(slot->out);
    }
}

static int open_child_events(void)
{
    struct sigaction action = { .sa_handler = child_changed, .sa_flags = SA_NOCLDSTOP };
    sigemptyset(&action.sa_mask);
    sigaddset(&action.sa_mask, SIGCHLD);
    sigaddset(&action.sa_mask, SIGTERM);
    if (pipe(child_events) < 0)
        return -1;
    if (set_cloexec(child_events[0]) == 0 && set_cloexec(child_events[1]) == 0 &&
        nonblocking(child_events[0]) == 0 && nonblocking(child_events[1]) == 0 &&
        sigaction(SIGTERM, &action, NULL) == 0 &&
        sigaction(SIGCHLD, &action, NULL) == 0)
        return 0;

    int saved = errno;
    close(child_events[0]);
    close(child_events[1]);
    errno = saved;
    return -1;
}

static void close_child_events(void)
{
    /* The handler must stop writing before the pipe is closed. */
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, SIGCHLD);
    sigaddset(&signals, SIGTERM);
    if (sigprocmask(SIG_BLOCK, &signals, NULL) < 0) {
        perror("worker: block shutdown signals");
        return;
    }
    close(child_events[0]);
    close(child_events[1]);
}

int main(int argc, char *argv[])
{
    long port, k = 1;
    int fd;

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
    if (set_cloexec(fd) < 0) {
        perror("worker: close-on-exec socket");
        close(fd);
        return 1;
    }
    if (open_child_events() < 0) {
        perror("worker: child notifications");
        close(fd);
        return 1;
    }

    if (send_line(fd, MSG_HELLO " %ld", k) != 0) {
        perror("worker: hello");
        close_child_events();
        close(fd);
        return 1;
    }
    printf("worker: connected to %s:%s, K=%ld\n", argv[1], argv[2], k);

    int result = worker_loop(fd, (int)k);
    if (result == 0)
        printf("worker: server closed the connection\n");
    if (result > 0)
        printf("worker: shutting down on SIGTERM\n");
    cleanup_jobs((int)k);
    close_child_events();
    close(fd);
    return result < 0 && !terminating ? 1 : 0;
}
