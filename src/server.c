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
 * Workers: a worker connects and says HELLO <K>; its connection thread then
 * reads its REPORTs. Whenever something can change who runs what (a
 * submit, a report, a new worker, a lost worker), dispatch() fills every
 * free slot with the job next_job() (policy.c) picks: journal RUNNING
 * first, then send RUN.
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
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "common.h"
#include "proto.h"
#include "journal.h"
#include "policy.h"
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

/* The connected workers, also under `lock`. A slot is reused only after
 * worker_gone() has put every job it ran back in the queue. */
struct worker {
    int alive;
    int fd;
    int k;                  /* jobs it runs at once (HELLO <K>)             */
    int busy;               /* RUN sent, REPORT not yet received            */
    pthread_mutex_t send;   /* one writer at a time on its socket           */
};
static struct worker workers[MAX_WORKERS];

/* RUN and KILL are sent while holding `lock`: a worker that stops reading
 * its socket would otherwise stop the whole server. */
#define WORKER_SEND_SEC 2

/* fsync a directory, so a file just created or renamed in it survives a
 * power cut too (fsync of the file alone does not save its name). */
static void fsync_dir(const char *dir)
{
    int d = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);

    if (d >= 0) {
        fsync(d);
        close(d);
    }
}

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
    if (n > njobs || strcmp(jobs[n - 1].id, id) != 0)   /* "T12-07" is not T12-7 */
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
/* Dispatch: free slots get jobs                                             */
/* ------------------------------------------------------------------------ */

/* Send one line to worker w; -1 if it is gone. Call with `lock` held. The
 * lines are short, so holding the table while sending is fine; a dead
 * worker fails at once (EPIPE) and its reader thread cleans up. */
static int send_to_worker(int w, const char *line)
{
    int r;

    if (!workers[w].alive)
        return -1;
    pthread_mutex_lock(&workers[w].send);
    r = send_line(workers[w].fd, "%s", line);
    if (r != 0)
        /* the socket has a send timeout (WORKER_SEND_SEC): a worker that does
         * not read is cut off here; its reader thread then sees EOF and
         * worker_gone() requeues its jobs */
        shutdown(workers[w].fd, SHUT_RDWR);
    pthread_mutex_unlock(&workers[w].send);
    return r;
}

/* The alive worker with the most free slots, or -1 if all are full. */
static int free_worker(void)
{
    int w, best = -1;

    for (w = 0; w < MAX_WORKERS; w++)
        if (workers[w].alive && workers[w].busy < workers[w].k &&
            (best < 0 || workers[w].k - workers[w].busy > workers[best].k - workers[best].busy))
            best = w;
    return best;
}

/* Fill every free slot. Call with `lock` held, after any change that can
 * free a slot or add a job. The choice of job is the policy's (policy.c). */
static void dispatch(void)
{
    char line[PROTO_LINE];
    struct queued *q;
    long *index, i;
    int n, k, w;
    time_t now;

    q = malloc((size_t)(njobs ? njobs : 1) * sizeof *q);
    index = malloc((size_t)(njobs ? njobs : 1) * sizeof *index);
    if (q == NULL || index == NULL) {
        free(q);
        free(index);
        return;
    }
    while ((w = free_worker()) >= 0) {
        now = time(NULL);
        n = 0;
        for (i = 0; i < njobs; i++)
            if (jobs[i].state == QUEUED) {
                q[n] = (struct queued){ jobs[i].id, jobs[i].prio, jobs[i].timeout,
                                        i + 1, jobs[i].submitted };
                index[n++] = i;
            }
        k = next_job(q, n, now);
        if (k < 0)
            break;                              /* nothing queued */
        i = index[k];
        policy_log_dispatch(&q[k], now);
        if (set_state(i, RUNNING, 0) != 0)      /* journal first ...          */
            break;
        jobs[i].worker = w;
        workers[w].busy++;
        snprintf(line, sizeof line, MSG_RUN " %s %ld %s", jobs[i].id,
                 jobs[i].timeout, jobs[i].cmd);
        if (send_to_worker(w, line) != 0)       /* ... then tell the worker   */
            printf("server: RUN %s to worker %d failed; it will be requeued\n",
                   jobs[i].id, w);
        else
            printf("server: %s sent to worker %d (%d/%d busy)\n", jobs[i].id, w,
                   workers[w].busy, workers[w].k);
    }
    free(q);
    free(index);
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
        if (i >= 0) {
            snprintf(answer, sizeof answer, "%s", jobs[i].id);
            dispatch();                         /* a free slot may take it now */
        }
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
            /* QUEUED: it simply leaves the queue. RUNNING: journal CANCELLED
             * first, then tell its worker to kill the process group. The
             * worker's later REPORT only frees the slot. */
            int w = jobs[i].state == RUNNING ? jobs[i].worker : -1;
            if (set_state(i, CANCELLED, 0) == 0) {
                snprintf(answer, sizeof answer, "%s " ST_CANCELLED, id);
                char kill_line[64];
                snprintf(kill_line, sizeof kill_line, MSG_KILL " %s", id);
                if (w >= 0 && send_to_worker(w, kill_line) == 0)
                    printf("server: KILL %s sent to worker %d\n", id, w);
            } else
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

/* Save a finished job's output to out/<id>: a temporary file, fsync, then
 * rename, so out/<id> is either absent or complete. Called without the
 * lock, BEFORE the final state is journalled (Details 2 §2). */
static int save_output(const char *id, const char *buf, size_t n)
{
    char tmp[64], path[64];
    int f;

    snprintf(path, sizeof path, "%s/%s", OUTPUT_DIR, id);
    snprintf(tmp, sizeof tmp, "%s/.%s.tmp", OUTPUT_DIR, id);
    f = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (f < 0)
        return -1;
    if (write_all(f, buf, n) != 0 || fsync(f) != 0) {
        close(f);
        unlink(tmp);
        return -1;
    }
    close(f);
    if (rename(tmp, path) != 0)
        return -1;
    fsync_dir(OUTPUT_DIR);
    return 0;
}

/* REPORT <id> <n> <STATE> has arrived with its n bytes of output. */
static void handle_report(int w, const char *id, enum state st, int code,
                          const char *out, size_t n)
{
    long i;
    int mine;

    pthread_mutex_lock(&lock);
    if (workers[w].busy > 0)
        workers[w].busy--;                      /* one REPORT per RUN */
    i = find_job(id);
    mine = i >= 0 && jobs[i].state == RUNNING && jobs[i].worker == w;
    pthread_mutex_unlock(&lock);

    /* A job cancelled meanwhile keeps CANCELLED: its report only freed the
     * slot. Otherwise: output on the disk first, then the final state. */
    if (mine && save_output(id, out, n) != 0)
        perror("server: save output");

    pthread_mutex_lock(&lock);
    if (mine && jobs[i].state == RUNNING && jobs[i].worker == w)
        set_state(i, st, code);
    else
        printf("server: report for %s ignored (not running on worker %d)\n", id, w);
    dispatch();                                 /* the freed slot takes the next job */
    pthread_mutex_unlock(&lock);
}

/* The worker's connection is gone (EOF, error, nonsense). Every job it was
 * running goes back to the queue, journalled, and runs again elsewhere. */
static void worker_gone(int w)
{
    long i;

    pthread_mutex_lock(&lock);
    workers[w].alive = 0;
    workers[w].fd = -1;
    for (i = 0; i < njobs; i++)
        if (jobs[i].state == RUNNING && jobs[i].worker == w)
            set_state(i, QUEUED, 0);
    printf("server: worker %d gone\n", w);
    dispatch();
    pthread_mutex_unlock(&lock);
}

/* A worker connection: HELLO <K>, then REPORTs until it closes. */
static void serve_worker(int fd, const char *hello)
{
    char line[PROTO_LINE], id[ID_MAX];
    long k;
    size_t n;
    int w, off, code;
    enum state st;

    if (parse_long(hello + strlen(MSG_HELLO) + 1, 1, K_MAX, &k) != 0) {
        printf("server: bad hello \"%s\"\n", hello);
        return;
    }
    pthread_mutex_lock(&lock);
    for (w = 0; w < MAX_WORKERS && workers[w].alive; w++)
        ;
    if (w == MAX_WORKERS) {
        pthread_mutex_unlock(&lock);
        printf("server: too many workers, refusing one\n");
        return;
    }
    workers[w].alive = 1;
    workers[w].fd = fd;
    {
        struct timeval limit = { .tv_sec = WORKER_SEND_SEC, .tv_usec = 0 };
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof limit);
    }
    workers[w].k = (int)k;
    workers[w].busy = 0;
    printf("server: worker %d connected, K=%ld\n", w, k);
    dispatch();
    pthread_mutex_unlock(&lock);

    while (recv_line(fd, line, sizeof line) == 1) {
        char *out;

        off = 0;
        if (sscanf(line, MSG_REPORT " %31s %zu %n", id, &n, &off) != 2 || off == 0 ||
            n > OUTPUT_MAX || parse_state(line + off, &st, &code) != 0 ||
            st == QUEUED || st == RUNNING) {
            printf("server: worker %d sent \"%s\": closing it\n", w, line);
            break;
        }
        out = malloc(n ? n : 1);
        if (out == NULL || read_exact(fd, out, n) != 0) {
            free(out);
            break;
        }
        handle_report(w, id, st, code, out, n);
        free(out);
    }
    worker_gone(w);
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

    for (int w = 0; w < MAX_WORKERS; w++) {
        workers[w].fd = -1;
        pthread_mutex_init(&workers[w].send, NULL);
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
    fsync_dir(".");                             /* jobs.log may be new */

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
