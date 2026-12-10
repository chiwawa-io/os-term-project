/* policy_test.c - unit test for src/policy.c (no server, no network).
 *
 *   build:  gcc -Wall -Isrc -o tests/policy_test tests/policy_test.c src/policy.c
 *   run:    ./tests/policy_test          -> tests, exit 0 if all pass
 *           ./tests/policy_test trace    -> also prints the starvation trace
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "policy.h"

static int failed = 0;
#define CHECK(cond, msg) do { \
    if (cond) printf("ok   %s\n", msg); \
    else { printf("FAIL %s  (%s:%d)\n", msg, __FILE__, __LINE__); failed++; } \
} while (0)

static void test_basics(void)
{
    time_t t0 = 1000;
    struct queued q[3] = {
        { "T1-1", 0, 10, 1, t0 },
        { "T1-2", 5, 10, 2, t0 },
        { "T1-3", 5, 10, 3, t0 },
    };
    CHECK(next_job(q, 0, t0) == -1, "empty queue -> -1");
    CHECK(next_job(q, 1, t0) == 0, "single job -> index 0");
    CHECK(next_job(q, 3, t0) == 1, "higher prio first, FIFO among equals");

    struct queued f[3] = {
        { "T1-1", 0, 10, 7, t0 }, { "T1-2", 0, 10, 8, t0 }, { "T1-3", 0, 10, 9, t0 },
    };
    CHECK(next_job(f, 3, t0) == 0, "all equal -> smallest seq (FIFO)");

    struct queued r[2] = {                  /* array order must not matter */
        { "T1-9", 3, 10, 9, t0 }, { "T1-2", 3, 10, 2, t0 },
    };
    CHECK(next_job(r, 2, t0) == 1, "tie decided by seq, not by array position");
}

static void test_aging_formula(void)
{
    time_t t0 = 1000;
    struct queued j = { "T1-1", 2, 10, 1, t0 };
    CHECK(effective_prio(&j, t0) == 2, "no wait -> eff == prio");
    CHECK(effective_prio(&j, t0 + AGING_SEC - 1) == 2, "just under AGING_SEC -> no bonus");
    CHECK(effective_prio(&j, t0 + AGING_SEC) == 3, "AGING_SEC waited -> +1");
    CHECK(effective_prio(&j, t0 + 3L * AGING_SEC) == 5, "3*AGING_SEC waited -> +3");
    CHECK(effective_prio(&j, t0 + 1000000L) == 9, "cap at 9");
    CHECK(effective_prio(&j, t0 - 50) == 2, "clock went backwards -> no bonus");
    struct queued bad = { "T1-2", 42, 10, 2, t0 };
    CHECK(effective_prio(&bad, t0) == 9, "prio > 9 clamped to 9");
}

static void test_aging_overtakes(void)
{
    time_t t0 = 1000;
    /* old prio-0 job vs fresh prio-9 job: right after submit the 9 wins */
    struct queued q[2] = { { "T1-1", 0, 10, 1, t0 }, { "T1-2", 9, 10, 2, t0 } };
    CHECK(next_job(q, 2, t0) == 1, "fresh prio 9 beats fresh prio 0");
    /* after 9*AGING_SEC the old job reaches 9 and wins the tie by seq */
    q[1].submitted = t0 + 9L * AGING_SEC;
    CHECK(next_job(q, 2, t0 + 9L * AGING_SEC) == 0, "old prio 0 reaches eff 9 and wins by seq");
    /* a younger prio 0 job must not overtake an older one on its own */
    struct queued y[2] = { { "T1-3", 0, 10, 3, t0 + 4 * AGING_SEC }, { "T1-4", 1, 10, 4, t0 + 4 * AGING_SEC } };
    CHECK(next_job(y, 2, t0 + 4 * AGING_SEC) == 1, "aging does not reorder jobs of the same age wrongly");
}

/* One prio-0 job, then a NEW prio-9 job every second, one dispatch per second.
 * With pure priority the prio-0 job would wait forever. With aging it must run. */
static void test_no_starvation(int verbose)
{
    enum { MAXQ = 8 };
    struct queued q[MAXQ];
    char ids[MAXQ][16];
    int n = 0;
    long seq = 0;
    time_t t0 = 1000;
    long old_ran_at = -1;
    char line[160];

    /* the old job */
    snprintf(ids[0], sizeof ids[0], "T1-%ld", ++seq);
    q[0] = (struct queued){ ids[0], 0, 10, seq, t0 };
    n = 1;

    long limit = 9L * AGING_SEC + 5;
    for (long t = 0; t <= limit && old_ran_at < 0; t++) {
        time_t now = t0 + t;
        /* a fresh high-priority job arrives */
        snprintf(ids[n], sizeof ids[n], "T1-%ld", seq + 1);
        q[n] = (struct queued){ ids[n], 9, 10, ++seq, now };
        n++;

        int k = next_job(q, n, now);
        if (verbose) {
            policy_format_dispatch(line, sizeof line, &q[k], now);
            printf("t=%2lds  %s\n", t, line);
        }
        if (q[k].seq == 1) old_ran_at = t;
        /* remove the dispatched job; keep ids pointing at stable storage */
        for (int i = k; i < n - 1; i++) {
            q[i] = q[i + 1];
            strcpy(ids[i], ids[i + 1]);
            q[i].id = ids[i];
        }
        n--;
    }
    CHECK(old_ran_at >= 0, "prio 0 job is eventually dispatched under a prio 9 stream");
    CHECK(old_ran_at == 9L * AGING_SEC, "...exactly when its eff reaches 9 (9*AGING_SEC)");
}

int main(int argc, char **argv)
{
    int trace = (argc > 1 && strcmp(argv[1], "trace") == 0);

    printf("AGING_SEC = %d\n", AGING_SEC);
    test_basics();
    test_aging_formula();
    test_aging_overtakes();
    test_no_starvation(trace);

    printf(failed ? "\n%d test(s) FAILED\n" : "\nall tests passed\n", failed);
    return failed ? 1 : 0;
}
