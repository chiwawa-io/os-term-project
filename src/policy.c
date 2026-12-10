/* policy.c - priority with aging. See policy.h. */
#include <stdio.h>
#include "policy.h"

static long waited_sec(const struct queued *j, time_t now)
{
    long w = (long)(now - j->submitted);
    return w < 0 ? 0 : w;              /* clock stepped back: no bonus, no crash */
}

int effective_prio(const struct queued *j, time_t now)
{
    long p = j->prio;
    long eff;

    if (p < PRIO_MIN) p = PRIO_MIN;
    if (p > PRIO_MAX) p = PRIO_MAX;
    eff = p + waited_sec(j, now) / AGING_SEC;     /* +1 per AGING_SEC waited */
    if (eff > PRIO_MAX) eff = PRIO_MAX;           /* the min(9, ...) cap */
    return (int)eff;
}

int next_job(const struct queued *q, int n, time_t now)
{
    int best = -1, best_eff = -1;

    for (int i = 0; i < n; i++) {
        int e = effective_prio(&q[i], now);
        if (best < 0 ||
            e > best_eff ||                                /* higher wins */
            (e == best_eff && q[i].seq < q[best].seq)) {   /* tie: FIFO   */
            best = i;
            best_eff = e;
        }
    }
    return best;
}

void policy_format_dispatch(char *buf, size_t size,
                            const struct queued *j, time_t now)
{
    snprintf(buf, size, "server: dispatch %s prio=%d eff=%d waited=%lds",
             j->id, j->prio, effective_prio(j, now), waited_sec(j, now));
}

void policy_log_dispatch(const struct queued *j, time_t now)
{
    char line[160];

    policy_format_dispatch(line, sizeof line, j, now);
    printf("%s\n", line);
    fflush(stdout);
}
