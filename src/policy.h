/* policy.h - scheduling policy: priority with aging.
 * Owner: Akbar (component 4, Scheduler and policy).
 *
 * Policy in one line: the highest effective priority runs first, where
 *   eff = min(9, prio + waited / AGING_SEC)
 * and a tie goes to the job that was submitted first (smaller seq = FIFO).
 *
 * next_job() is a PURE function: it only reads its arguments. It takes no
 * lock, writes nothing and prints nothing, so server.c can call it while
 * it holds the job-table mutex.
 */
#ifndef POLICY_H
#define POLICY_H

#include <stddef.h>
#include <time.h>
#include "common.h"            /* AGING_SEC lives here */

#ifndef AGING_SEC              /* safety net if common.h does not define it yet */
#define AGING_SEC 5
#endif
#if AGING_SEC < 1
#error "AGING_SEC must be at least 1"
#endif

#define PRIO_MIN 0
#define PRIO_MAX 9

struct queued {            /* what the server knows about a queued job */
    const char *id;
    int  prio;             /* 0..9 */
    long timeout;
    long seq;              /* submission number: 1, 2, 3, ... */
    time_t submitted;
};

/* Effective priority of one job at time `now`, always in 0..9. */
int effective_prio(const struct queued *j, time_t now);

/* Index of the job to run next in q[0..n-1], or -1 if n <= 0. */
int next_job(const struct queued *q, int n, time_t now);

/* Write the dispatch log line for job j into buf (no trailing newline):
 *   server: dispatch T12-7 prio=0 eff=3 waited=12s            */
void policy_format_dispatch(char *buf, size_t size,
                            const struct queued *j, time_t now);

/* Print that line to stdout and flush. Call it right after next_job(). */
void policy_log_dispatch(const struct queued *j, time_t now);

#endif
