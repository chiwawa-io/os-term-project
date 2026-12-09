/* server.c - the job table, the journal, the client requests.
 * Owner: Durability and recovery (Behzod). The policy lives in policy.c.
 *
 *   ./server <port>
 *
 * Design in five sentences:
 *   - One table of jobs, jobs[n-1] is T<team>-n, under one mutex.
 *   - Every change goes through record(): the journal line is written to
 *     jobs.log (fsync) FIRST, then apply() changes the table, then the
 *     caller answers. set_state() and add_job() are the only callers.
 *   - apply() only changes the table and never writes the journal, so at
 *     start the server replays jobs.log by calling apply() line by line.
 *   - One thread per connection: a silent client blocks only its own thread.
 *   - Answers are built under the lock and sent after it is released, so a
 *     slow client never holds the table.
 *
 * Journal lines (one per change, never edited):
 *   SUBMIT <id> <timeout> <prio> <submitted-unix-time> <cmd>
 *   STATE <id> <QUEUED | RUNNING | DONE <code> | KILLED TIMEOUT |
 *              KILLED SIGNAL <n> | CANCELLED>
 *
 * TODO next steps: workers (HELLO/RUN/KILL/REPORT), dispatch with
 * next_job() from policy.c, output files written on REPORT.
 */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "common.h"
#include "proto.h"
#include "journal.h"
#include "net.h"        /* course file, no include guard: include it only here */

/* ------------------------------------------------------------------------ */
/* The job table                                                             */
/* ------------------------------------------------------------------------ */

enum state { QUEUED, RUNNING, DONE, KILLED_TIMEOUT, KILLED_SIGNAL, CANCELLED };

struct job {
    char id[ID_MAX];
    enum state state;
    int code;               /* DONE: exit code; KILLED_SIGNAL: signal number */
    long timeout;
    int prio;
    time_t submitted;
    int worker;             /* who runs it while RUNNING, -1 otherwise */
    char *cmd;
};

static struct job *jobs;    /* jobs[n-1] is T<team>-n; ids are never reused  */
static long njobs, cap;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static int jfd = -1;        /* jobs.log, open for appending                   */
static volatile sig_atomic_t stop;

static int is_final(enum state s)
{
    return s == DONE || s == KILLED_TIMEOUT || s == KILLED_SIGNAL || s == CANCELLED;
}

/* The state as the protocol and the journal write it: "DONE 0", "CANCELLED". */
static const char *state_words(const struct job *j, char *buf, size_t size)
{
    switch (j->state) {
    case QUEUED:         return ST_QUEUED;
    case RUNNING:        return ST_RUNNING;
    case KILLED_TIMEOUT: return ST_KILLED_TIMEOUT;
    case CANCELLED:      return ST_CANCELLED;
    case DONE:
        snprintf(buf, size, ST_DONE " %d", j->code);
        return buf;
    case KILLED_SIGNAL:
        snprintf(buf, size, ST_KILLED_SIGNAL " %d", j->code);
        return buf;
    }
    return "?";
}

/* The inverse of state_words(). 0 on success, -1 if the words are unknown. */
static int parse_state(const char *s, enum state *st, int *code)
{
    long v;

    *code = 0;
    if (strcmp(s, ST_QUEUED) == 0)          { *st = QUEUED;         return 0; }
    if (strcmp(s, ST_RUNNING) == 0)         { *st = RUNNING;        return 0; }
    if (strcmp(s, ST_KILLED_TIMEOUT) == 0)  { *st = KILLED_TIMEOUT; return 0; }
    if (strcmp(s, ST_CANCELLED) == 0)       { *st = CANCELLED;      return 0; }
    if (strncmp(s, ST_DONE " ", 5) == 0 && parse_long(s + 5, 0, 255, &v) == 0) {
        *st = DONE;
        *code = (int)v;
        return 0;
    }
    if (strncmp(s, ST_KILLED_SIGNAL " ", 14) == 0 &&
        parse_long(s + 14, 1, 64, &v) == 0) {
        *st = KILLED_SIGNAL;
        *code = (int)v;
        return 0;
    }
    return -1;
}

/* "T12-7" -> index 6, or -1 if this server never issued that id. */
static long find_job(const char *id)
{
    char prefix[16];
    size_t len;
    long n;

    snprintf(prefix, sizeof prefix, "T%d-", TEAM_NUMBER);
    len = strlen(prefix);
    if (strncmp(id, prefix, len) != 0 || parse_long(id + len, 1, LONG_MAX, &n) != 0)
        return -1;
    if (n > njobs)
        return -1;
    return n - 1;
}

/* ------------------------------------------------------------------------ */
/* apply / record / set_state: the only code that changes the table          */
/* ------------------------------------------------------------------------ */

/* Change the table as one journal line says. Never writes the journal.
 * Used live (from record) and at start (replay). A line it does not
 * understand is skipped: returns -1. */
static int apply(const char *line)
{
    char id[ID_MAX];
    long timeout, submitted, prio;
    int off = 0, code;
    enum state st;
    long i;

    if (sscanf(line, "SUBMIT %31s %ld %ld %ld %n", id, &timeout, &prio,
               &submitted, &off) == 4 && off > 0 && line[off] != '\0') {
        if (find_job(id) != -1)
            return -1;                          /* already there */
        if (njobs == cap) {
            long ncap = cap ? cap * 2 : 64;
            struct job *p = realloc(jobs, (size_t)ncap * sizeof *jobs);
            if (p == NULL)
                return -1;
            jobs = p;
            cap = ncap;
        }
        struct job *j = &jobs[njobs];
        memset(j, 0, sizeof *j);
        snprintf(j->id, sizeof j->id, "%s", id);
        j->state = QUEUED;
        j->timeout = timeout;
        j->prio = (int)prio;
        j->submitted = (time_t)submitted;
        j->worker = -1;
        j->cmd = strdup(line + off);
        if (j->cmd == NULL)
            return -1;
        njobs++;
        /* ids come in order: the SUBMIT of T<team>-n is the n-th job */
        if (find_job(id) != njobs - 1) {
            free(j->cmd);
            njobs--;
            return -1;
        }
        return 0;
    }

    if (sscanf(line, "STATE %31s %n", id, &off) == 1 && off > 0 &&
        (i = find_job(id)) >= 0 && parse_state(line + off, &st, &code) == 0) {
        jobs[i].state = st;
        jobs[i].code = code;
        if (st != RUNNING)
            jobs[i].worker = -1;
        return 0;
    }
    return -1;
}

/* Details 2, "write first, then answer": the line is on the disk BEFORE
 * the table changes and before anyone is answered. Call with `lock` held,
 * so the order of the lines in the file is the order of the changes. */
static int record(const char *line)
{
    if (journal_append(jfd, line) != 0) {
        perror("server: journal");
        return -1;                              /* nothing changed */
    }
    if (apply(line) != 0) {
        fprintf(stderr, "server: could not apply \"%s\"\n", line);
        return -1;
    }
    return 0;
}

/* The only way a job changes state. Call with `lock` held. */
static int set_state(long i, enum state st, int code)
{
    char line[PROTO_LINE], words[32];
    struct job tmp = jobs[i];

    tmp.state = st;
    tmp.code = code;
    snprintf(line, sizeof line, "STATE %s %s", jobs[i].id,
             state_words(&tmp, words, sizeof words));
    if (record(line) != 0)
        return -1;
    printf("server: %s %s\n", jobs[i].id, state_words(&jobs[i], words, sizeof words));
    return 0;
}

/* A new job, QUEUED. Call with `lock` held. Returns its index or -1. */
static long add_job(long timeout, long prio, const char *cmd)
{
    char line[JOURNAL_LINE], id[ID_MAX];

    snprintf(id, sizeof id, "T%d-%ld", TEAM_NUMBER, njobs + 1);
    if (snprintf(line, sizeof line, "SUBMIT %s %ld %ld %ld %s", id, timeout, prio,
                 (long)time(NULL), cmd) >= (int)sizeof line)
        return -1;
    if (record(line) != 0)
        return -1;
    printf("server: %s QUEUED (timeout %ld, prio %ld) %s\n", id, timeout, prio, cmd);
    return njobs - 1;
}

/* ------------------------------------------------------------------------ */
/* Start-up: replay the journal                                              */
/* ------------------------------------------------------------------------ */

static void replay(void)
{
    char line[JOURNAL_LINE];
    long lines = 0, skipped = 0, requeued = 0, i;
    int r = journal_read_open(JOURNAL_PATH);     /* -1: no journal yet, fine */

    while (journal_next(r, line, sizeof line) == 1) {
        lines++;
        if (apply(line) != 0)
            skipped++;
    }
    journal_read_close(r);

    /* A job that was RUNNING when the server died runs again from the
     * start. Only in memory: the next replay finds it RUNNING again and
     * requeues it again, which gives the same result. */
    for (i = 0; i < njobs; i++)
        if (jobs[i].state == RUNNING) {
            jobs[i].state = QUEUED;
            jobs[i].worker = -1;
            requeued++;
        }
    printf("server: replayed %ld lines (%ld skipped): %ld jobs, %ld requeued\n",
           lines, skipped, njobs, requeued);
}

/* ------------------------------------------------------------------------ */
/* Clients                                                                   */
/* ------------------------------------------------------------------------ */

/* Send out/<id>: "OUT <n>" and exactly n bytes. Called without the lock:
 * the file is complete before the job's final state is journalled. */
static void send_output(int fd, const char *id)
{
    char path[64], buf[65536];
    struct stat sb;
    size_t left;
    int f;

    snprintf(path, sizeof path, "%s/%s", OUTPUT_DIR, id);
    f = open(path, O_RDONLY | O_CLOEXEC);
    if (f < 0 || fstat(f, &sb) != 0) {          /* e.g. cancelled while QUEUED */
        if (f >= 0)
            close(f);
        send_line(fd, MSG_OUT " 0");
        return;
    }
    left = (size_t)sb.st_size;
    if (left > OUTPUT_MAX)
        left = OUTPUT_MAX;
    if (send_line(fd, MSG_OUT " %zu", left) == 0) {
        while (left > 0) {
            ssize_t r = read(f, buf, left < sizeof buf ? left : sizeof buf);
            if (r <= 0 || write_all(fd, buf, (size_t)r) != 0)
                break;                          /* the client sees a short answer */
            left -= (size_t)r;
        }
    }
    close(f);
}

static void serve_client(int fd, const char *line)
{
    char answer[PROTO_LINE], words[32], id[ID_MAX];
    long timeout, prio, i;
    int off = 0, fetch_ok = 0;

    answer[0] = '\0';

    if (sscanf(line, MSG_SUBMIT " %ld %ld %n", &timeout, &prio, &off) == 2 && off > 0) {
        const char *cmd = line + off;
        if (timeout < 1 || timeout > TIMEOUT_MAX || prio < PRIO_MIN || prio > PRIO_MAX ||
            *cmd == '\0' || strlen(cmd) > CMD_MAX) {
            send_line(fd, MSG_ERR " bad submit");
            return;
        }
        pthread_mutex_lock(&lock);
        i = add_job(timeout, prio, cmd);
        if (i >= 0)
            snprintf(answer, sizeof answer, "%s", jobs[i].id);
        pthread_mutex_unlock(&lock);
        /* the SUBMIT line is on the disk: only now the client gets the id */
        if (i < 0)
            send_line(fd, MSG_ERR " the job could not be saved");
        else
            send_line(fd, "%s", answer);
        return;
    }

    if (sscanf(line, MSG_STATUS " %31s", id) == 1) {
        pthread_mutex_lock(&lock);
        i = find_job(id);
        if (i < 0)
            snprintf(answer, sizeof answer, "%s " ANS_UNKNOWN, id);
        else
            snprintf(answer, sizeof answer, "%s %s", id,
                     state_words(&jobs[i], words, sizeof words));
        pthread_mutex_unlock(&lock);
        send_line(fd, "%s", answer);
        return;
    }

    if (sscanf(line, MSG_CANCEL " %31s", id) == 1) {
        pthread_mutex_lock(&lock);
        i = find_job(id);
        if (i < 0) {
            snprintf(answer, sizeof answer, "%s " ANS_UNKNOWN, id);
        } else if (is_final(jobs[i].state)) {
            snprintf(answer, sizeof answer, "%s " ANS_ALREADY_FINISHED, id);
        } else {
            /* QUEUED: it simply leaves the queue. RUNNING: the worker must
             * also kill it: TODO send KILL <id> to jobs[i].worker. */
            if (set_state(i, CANCELLED, 0) == 0)
                snprintf(answer, sizeof answer, "%s " ST_CANCELLED, id);
            else
                snprintf(answer, sizeof answer, MSG_ERR " the cancel could not be saved");
        }
        pthread_mutex_unlock(&lock);
        send_line(fd, "%s", answer);
        return;
    }

    if (sscanf(line, MSG_FETCH " %31s", id) == 1) {
        pthread_mutex_lock(&lock);
        i = find_job(id);
        if (i < 0)
            snprintf(answer, sizeof answer, "%s " ANS_UNKNOWN, id);
        else if (!is_final(jobs[i].state))
            snprintf(answer, sizeof answer, "%s " ANS_NOT_FINISHED, id);
        else
            fetch_ok = 1;
        pthread_mutex_unlock(&lock);
        if (fetch_ok)
            send_output(fd, id);
        else
            send_line(fd, "%s", answer);
        return;
    }

    send_line(fd, MSG_ERR " unknown request");
}

/* ------------------------------------------------------------------------ */
/* Workers (next step)                                                       */
/* ------------------------------------------------------------------------ */

static void serve_worker(int fd, const char *hello)
{
    (void)fd;
    printf("server: worker said \"%s\": workers are not handled yet\n", hello);
}

/* ------------------------------------------------------------------------ */
/* Connections and main                                                      */
/* ------------------------------------------------------------------------ */

/* One thread per connection. The first line says who it is. */
static void *connection(void *arg)
{
    int fd = (int)(intptr_t)arg;
    char line[PROTO_LINE];

    if (recv_line(fd, line, sizeof line) == 1) {
        if (strncmp(line, MSG_HELLO " ", strlen(MSG_HELLO) + 1) == 0)
            serve_worker(fd, line);
        else
            serve_client(fd, line);
    }
    close(fd);
    return NULL;
}

static void on_term(int sig)
{
    (void)sig;
    stop = 1;                   /* only a flag: the main loop does the work */
}

int main(int argc, char *argv[])
{
    struct sigaction sa;
    sigset_t term, old;
    long port;
    int listen_fd;

    signal(SIGPIPE, SIG_IGN);
    setvbuf(stdout, NULL, _IOLBF, 0);

    if (argc != 2 || parse_long(argv[1], 1, 65535, &port) != 0) {
        fprintf(stderr, "usage: server <port>\n");
        return 1;
    }

    /* 1. the table comes back from the journal, before anyone can connect */
    if (mkdir(OUTPUT_DIR, 0755) != 0 && errno != EEXIST) {
        perror("server: mkdir " OUTPUT_DIR);
        return 1;
    }
    replay();
    jfd = journal_open(JOURNAL_PATH);
    if (jfd < 0) {
        perror("server: " JOURNAL_PATH);
        return 1;
    }
    set_cloexec(jfd);

    /* 2. SIGTERM sets a flag; the loop below checks it twice a second */
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_term;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);
    sigemptyset(&term);
    sigaddset(&term, SIGTERM);

    /* 3. only now: listen, accept, serve */
    listen_fd = server_listen((int)port);       /* net.h: exits if the port is busy */
    set_cloexec(listen_fd);
    printf("server: listening on port %ld\n", port);

    while (!stop) {
        struct pollfd p = { .fd = listen_fd, .events = POLLIN };
        pthread_t t;
        int c;

        if (poll(&p, 1, 500) <= 0)              /* timeout or EINTR: check stop */
            continue;
        c = accept(listen_fd, NULL, NULL);
        if (c < 0)
            continue;
        set_cloexec(c);
        printf("server: connection\n");

        /* the new thread starts with SIGTERM blocked: only main handles it */
        pthread_sigmask(SIG_BLOCK, &term, &old);
        if (pthread_create(&t, NULL, connection, (void *)(intptr_t)c) != 0) {
            perror("server: pthread_create");
            close(c);
        } else {
            pthread_detach(t);
        }
        pthread_sigmask(SIG_SETMASK, &old, NULL);
    }

    printf("server: SIGTERM, closing the listening socket and exiting\n");
    close(listen_fd);
    close(jfd);
    return 0;                   /* ends every thread; the journal is on disk */
}
