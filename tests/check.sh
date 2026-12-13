#!/usr/bin/env bash
# tests/check.sh - rows 1-13 of the assignment (Details 1 §5.4, Details 2 §4),
# unattended, on one machine over 127.0.0.1, with the commands as written.
# Owner: Testing and load.
#
#   ./tests/check.sh          all rows
#   ./tests/check.sh 2 9      only rows 2 and 9 (row 1 always runs: it starts
#                             the server and the worker)
#
# Each row prints PASS / FAIL / TODO. Logs: tests/logs/.
#
# Status: the shared helpers and all rows 1-13 are written.

set -u
# jobs inherit this: on a Russian Ubuntu row 3 would not see 'No such file'
export LC_ALL=C
cd "$(dirname "$0")/.." || exit 1

PORT=5000
C="./client 127.0.0.1 $PORT"
LOGS=tests/logs
CLIENT_LIMIT=5
START_LIMIT=5
mkdir -p "$LOGS"

PASS=0 FAIL=0 TODO=0
SERVER_PID="" WORKER_PID=""

pass() { echo "  PASS  row $1: $2"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL  row $1: $2"; FAIL=$((FAIL + 1)); }
todo() { echo "  TODO  row $1: $2"; TODO=$((TODO + 1)); }

# run a client command; sets OUT (first line of stdout), ERR (stderr), RC.
# The time limit is there because a server that never answers must fail its row,
# not hang the whole unattended run (timeout then exits with 124).
run() {
    local o
    o=$(timeout "$CLIENT_LIMIT" "$@" 2>"$LOGS/stderr")
    RC=$?
    OUT=$(printf '%s\n' "$o" | head -n 1)
    ERR=$(cat "$LOGS/stderr")
}

# expect <row> <what> <expected first line> <expected exit code>  (after run)
expect() {
    if [[ "$OUT" == "$3" && "$RC" == "$4" ]]; then
        pass "$1" "$2"
    else
        fail "$1" "$2: got '$OUT' exit $RC, want '$3' exit $4"
    fi
}

# not date +%s%3N: on Ubuntu 26.04 it is wrong when the milliseconds are under 100
now_ms() { echo $((${EPOCHREALTIME/[.,]/} / 1000)); }

submit_job() {
    local row=$1 cmd=$2 limit=$3
    run $C submit "$cmd" "$limit"
    ID=$OUT
    [[ $RC -eq 0 && "$ID" =~ ^T[0-9]+-[0-9]+$ ]] && return 0
    fail "$row" "submit '$cmd' gave no id: got '$OUT' exit $RC"
    return 1
}

wait_status() {
    local id=$1 state=$2 seconds=$3
    local end=$(($(now_ms) + seconds * 1000))
    while true; do
        run $C status "$id"
        [[ "$OUT" == "$id $state" ]] && return 0
        [[ $(now_ms) -ge $end ]] && return 1
        sleep 0.2
    done
}

all_done() {
    local id
    for id in "$@"; do
        run $C status "$id"
        [[ "$OUT" == "$id DONE 0" ]] || return 1
    done
}

# wait until every job is DONE 0; sets MAX, the most copies of the command that
# were seen running at the same moment
wait_all_done() {
    local seconds=$1 cmdline=$2 n
    local end=$(($(now_ms) + seconds * 1000))
    shift 2
    MAX=0
    until all_done "$@"; do
        [[ $(now_ms) -ge $end ]] && return 1
        n=$(pgrep -xfc -- "$cmdline")
        [[ $n -gt $MAX ]] && MAX=$n
        sleep 0.5
    done
}

# -x -f: the whole command line must match, so that this script and the job's
# own "sh -c ..." are not counted.
# It retries for 2 s because the server answers CANCELLED before the worker has
# killed the job (docs/PROTOCOL.md §4).
expect_processes() {
    local row=$1 cmdline=$2 want=$3 n _
    for _ in {1..10}; do
        n=$(pgrep -xfc -- "$cmdline")
        if [[ "$n" == "$want" ]]; then
            pass "$row" "'$cmdline' running: $n"
            return
        fi
        sleep 0.2
    done
    fail "$row" "'$cmdline' running: $n, want $want"
    # a survivor would hold the worker's only slot and fail the next rows too
    [[ "$want" == 0 ]] && pkill -KILL -xf -- "$cmdline"
}

count_fds() { ls "/proc/$1/fd" | wc -l; }

wait_gone() {
    local pid=$1 seconds=$2
    local end=$(($(now_ms) + seconds * 1000))
    while ps -o stat= -p "$pid" | grep -qv '^Z'; do
        [[ $(now_ms) -ge $end ]] && return 1
        sleep 0.1
    done
}

# a dead process has no zombies and no open files: that must not count as a pass
expect_alive() {
    local row=$1 name=$2 pid=$3
    kill -0 "$pid" 2>/dev/null && return 0
    fail "$row" "$name (pid $pid) is not running, so nothing was checked"
    return 1
}

# not a fixed sleep: a server that replays a long journal from a Windows disk
# (/mnt/c in WSL) needs more than a second before it listens (tests/BUGS.md, 3)
wait_new_line() {
    local file=$1 pattern=$2 before=$3
    local end=$(($(now_ms) + START_LIMIT * 1000))
    until [[ $(grep -c -- "$pattern" "$file") -gt $before ]]; do
        [[ $(now_ms) -ge $end ]] && return 1
        sleep 0.1
    done
}

start_server() {
    local line="^server: listening on port $PORT" before
    before=$(grep -c -- "$line" "$LOGS/server.log")
    ./server $PORT >>"$LOGS/server.log" 2>&1 &
    SERVER_PID=$!
    wait_new_line "$LOGS/server.log" "$line" "$before"
}
start_worker() {   # start_worker <K>
    local line="^worker: connected to 127.0.0.1:$PORT, K=$1" before
    before=$(grep -c -- "$line" "$LOGS/worker.log")
    ./worker 127.0.0.1 $PORT "$1" >>"$LOGS/worker.log" 2>&1 &
    WORKER_PID=$!
    wait_new_line "$LOGS/worker.log" "$line" "$before"
}

cleanup() {
    [[ -n "$WORKER_PID" ]] && kill -TERM "$WORKER_PID" 2>/dev/null
    [[ -n "$SERVER_PID" ]] && kill -TERM "$SERVER_PID" 2>/dev/null
    sleep 0.5
    pkill -x server 2>/dev/null; pkill -x worker 2>/dev/null
    true
}
trap cleanup EXIT

want_row() {        # want_row <n>: true if row n was asked for
    [[ $# -eq 0 ]] && return 0
    local r
    for r in "${ROWS[@]}"; do [[ "$r" == "$1" ]] && return 0; done
    return 1
}
ROWS=("$@")
selected() { [[ ${#ROWS[@]} -eq 0 ]] || want_row "$1"; }

# ---- row 1: build, start ------------------------------------------------
row1() {
    pkill -x server 2>/dev/null; pkill -x worker 2>/dev/null; sleep 0.3
    rm -f jobs.log; rm -rf out
    : >"$LOGS/server.log"; : >"$LOGS/worker.log"
    if ! make >"$LOGS/make.log" 2>&1 || [[ ! -x server || ! -x worker || ! -x client ]]; then
        fail 1 "make did not produce server, worker, client (see $LOGS/make.log)"
        exit 1
    fi
    start_server
    start_worker 1
    if grep -q "^server: listening on port $PORT" "$LOGS/server.log" &&
       grep -q "^worker: connected to 127.0.0.1:$PORT, K=1" "$LOGS/worker.log"; then
        pass 1 "three executables, both start lines printed"
    else
        fail 1 "start lines missing (see $LOGS/server.log, $LOGS/worker.log)"
    fi
}

# ---- row 2: echo hello -> DONE 0 -> hello -------------------------------
row2() {
    submit_job 2 "echo hello" 10 || return
    wait_status "$ID" "DONE 0" 2; expect 2 "status" "$ID DONE 0" 0
    run $C fetch "$ID";           expect 2 "fetch" "hello" 0
}

# ---- row 3: exit codes and stderr ---------------------------------------
row3() {
    submit_job 3 "exit 3" 10 || return
    wait_status "$ID" "DONE 3" 2; expect 3 "exit 3" "$ID DONE 3" 0

    submit_job 3 "ls /nonexistent" 10 || return
    wait_status "$ID" "DONE 2" 2; expect 3 "ls /nonexistent" "$ID DONE 2" 0
    run $C fetch "$ID"
    if [[ $RC -eq 0 && "$OUT" == *"No such file"* ]]; then
        pass 3 "fetch has the error text"
    else
        fail 3 "fetch: got '$OUT' exit $RC, want 'No such file' exit 0"
    fi
}

# ---- row 4: timeout -> KILLED TIMEOUT, nothing left running -------------
row4() {
    submit_job 4 "sleep 100" 2 || return
    sleep 1
    run $C status "$ID"; expect 4 "status before the timeout" "$ID RUNNING" 0
    expect_processes 4 "sleep 100" 1
    wait_status "$ID" "KILLED TIMEOUT" 3
    expect 4 "status after the timeout" "$ID KILLED TIMEOUT" 0
    expect_processes 4 "sleep 100" 0
}

# ---- row 5: cancel a running job ----------------------------------------
row5() {
    submit_job 5 "sleep 30" 60 || return
    sleep 1
    run $C status "$ID"; expect 5 "status before the cancel" "$ID RUNNING" 0
    expect_processes 5 "sleep 30" 1
    run $C cancel "$ID"; expect 5 "cancel" "$ID CANCELLED" 0
    expect_processes 5 "sleep 30" 0
    # the worker's late REPORT must not change the state back
    sleep 0.5
    run $C status "$ID"; expect 5 "status after the cancel" "$ID CANCELLED" 0
}

# ---- row 6: K=1 runs one job at a time ----------------------------------
row6() {
    local ids=() _
    for _ in 1 2 3; do
        submit_job 6 "sleep 3" 10 || return
        ids+=("$ID")
    done
    if wait_all_done 12 "sleep 3" "${ids[@]}"; then
        pass 6 "three jobs DONE 0 within 12 s"
    else
        fail 6 "not all DONE 0 after 12 s: $OUT"
    fi
    if [[ $MAX -eq 1 ]]; then
        pass 6 "never more than one 'sleep 3' at once"
    else
        fail 6 "'sleep 3' running at once: $MAX, want 1"
    fi
}

# ---- row 7: eight clients at once ---------------------------------------
row7() {
    local pids=() ids=() i
    for i in {1..8}; do
        timeout 2 $C submit "sleep 2" 10 >"$LOGS/row7.$i" 2>&1 &
        pids+=($!)
    done
    # by pid: a bare wait would also wait for the server and the worker
    wait "${pids[@]}"
    mapfile -t ids < <(cat "$LOGS"/row7.{1..8} | grep -xE 'T[0-9]+-[0-9]+' | sort -u)
    if [[ ${#ids[@]} -ne 8 ]]; then
        fail 7 "different ids within 2 s: ${#ids[@]}, want 8 (see $LOGS/row7.*)"
        return
    fi
    pass 7 "8 clients at once got 8 different ids within 2 s"
    if wait_all_done 25 "sleep 2" "${ids[@]}"; then
        pass 7 "8 jobs DONE 0 within 25 s"
    else
        fail 7 "not all DONE 0 after 25 s: $OUT"
    fi
}

# ---- row 8: a silent client does not block the others -------------------
row8() {
    local nc_pid
    nc 127.0.0.1 $PORT </dev/null >/dev/null 2>&1 &
    nc_pid=$!
    sleep 0.5
    if CLIENT_LIMIT=2 submit_job 8 "echo x" 10; then
        if kill -0 "$nc_pid" 2>/dev/null; then
            pass 8 "id within 2 s while nc is silent"
        else
            fail 8 "nc did not stay connected, so nothing was tested"
        fi
    fi
    kill "$nc_pid" 2>/dev/null
    wait "$nc_pid" 2>/dev/null
}

# ---- row 9: unknown id ----------------------------------------------------
row9() {
    run $C status T12-99999
    expect 9 "unknown id" "T12-99999 UNKNOWN" 2
}

# ---- row 10: no zombies under the worker --------------------------------
row10() {
    local ids=() _ zombies
    expect_alive 10 worker "$WORKER_PID" || return
    for _ in 1 2 3; do
        submit_job 10 "echo z" 10 || return
        ids+=("$ID")
    done
    if ! wait_all_done 5 "echo z" "${ids[@]}"; then
        fail 10 "jobs not DONE 0 after 5 s: $OUT"
        return
    fi
    zombies=$(ps -o pid,ppid,stat,comm --ppid "$WORKER_PID" | awk 'NR > 1 && $3 ~ /^Z/')
    if [[ -z "$zombies" ]]; then
        pass 10 "no zombie children of the worker"
    else
        fail 10 "zombie children of the worker: $zombies"
    fi
}

# ---- row 11: no file descriptor leaks over 100 jobs ---------------------
row11() {
    local ids=() _ s0 w0 s1 w1
    expect_alive 11 server "$SERVER_PID" && expect_alive 11 worker "$WORKER_PID" || return
    s0=$(count_fds "$SERVER_PID"); w0=$(count_fds "$WORKER_PID")
    for _ in {1..100}; do
        submit_job 11 "echo hi" 10 || return
        ids+=("$ID")
    done
    if ! wait_all_done 60 "echo hi" "${ids[@]}"; then
        fail 11 "100 jobs not DONE 0 after 60 s: $OUT"
        return
    fi
    # the server closes a client's socket only after the answer has been sent
    sleep 0.5
    s1=$(count_fds "$SERVER_PID"); w1=$(count_fds "$WORKER_PID")
    if [[ $s0 -eq $s1 ]]; then
        pass 11 "server fds: $s0 before, $s1 after 100 jobs"
    else
        fail 11 "server fds: $s0 before, $s1 after 100 jobs"
    fi
    if [[ $w0 -eq $w1 ]]; then
        pass 11 "worker fds: $w0 before, $w1 after 100 jobs"
    else
        fail 11 "worker fds: $w0 before, $w1 after 100 jobs"
    fi
}

# ---- row 12: SIGTERM stops the worker and the server cleanly -------------
row12() {
    expect_alive 12 worker "$WORKER_PID" || return
    submit_job 12 "sleep 30" 60 || return
    sleep 1
    run $C status "$ID"; expect 12 "status before the TERM" "$ID RUNNING" 0
    expect_processes 12 "sleep 30" 1

    kill -TERM "$WORKER_PID"
    if wait_gone "$WORKER_PID" 2; then
        pass 12 "worker exited within 2 s of TERM"
    else
        fail 12 "worker still running 2 s after TERM"
        kill -KILL "$WORKER_PID"
    fi
    wait_status "$ID" "KILLED SIGNAL 9" 2
    expect 12 "status after the worker's TERM" "$ID KILLED SIGNAL 9" 0
    # back in the queue, it would hold the next worker's only slot for 30 s
    [[ "$OUT" == "$ID KILLED SIGNAL 9" ]] || run $C cancel "$ID"
    expect_processes 12 "sleep 30" 0

    kill -TERM "$SERVER_PID"
    if wait_gone "$SERVER_PID" 2; then
        pass 12 "server exited within 2 s of TERM"
    else
        fail 12 "server still running 2 s after TERM"
        kill -KILL "$SERVER_PID"
    fi
    if start_server && kill -0 "$SERVER_PID" 2>/dev/null; then
        pass 12 "./server $PORT started again at once"
    else
        fail 12 "./server $PORT did not start again (see $LOGS/server.log)"
    fi
    start_worker 1
}

# ---- row 13: kill -9 the server, restart, nothing is lost ---------------
# The task list gives B as 'sleep 20' with timeout 20 and wants A, B, C DONE 0
# 12 s after the restart. That cannot pass: B starts again from zero after the
# restart, and a 20 s job with a 20 s timeout races its own kill. So B gets
# timeout 30 and the jobs get 30 s; fix both when the assignment text is known.
row13() {
    local a b c d
    kill -TERM "$WORKER_PID" "$SERVER_PID" 2>/dev/null
    wait_gone "$WORKER_PID" 2; wait_gone "$SERVER_PID" 2
    rm -rf jobs.log out
    if ! { start_server && start_worker 1; }; then
        fail 13 "server or worker did not start on an empty journal"
        return
    fi

    submit_job 13 "echo a" 10 || return; a=$ID
    sleep 2
    submit_job 13 "sleep 20" 30 || return; b=$ID
    submit_job 13 "echo c" 10 || return; c=$ID
    sleep 1
    run $C status "$a"; expect 13 "A before the crash" "$a DONE 0" 0
    run $C status "$b"; expect 13 "B before the crash" "$b RUNNING" 0
    run $C status "$c"; expect 13 "C before the crash" "$c QUEUED" 0

    kill -KILL "$SERVER_PID"
    wait "$SERVER_PID" 2>/dev/null     # reaps it quietly: no "Killed" line from bash
    kill -TERM "$WORKER_PID"
    wait_gone "$WORKER_PID" 2
    if ! { start_server && start_worker 1; }; then
        fail 13 "server or worker did not start again after kill -9"
        return
    fi

    run $C status "$a"; expect 13 "A after the restart" "$a DONE 0" 0
    run $C fetch "$a";  expect 13 "fetch A" "a" 0
    if wait_all_done 30 "sleep 20" "$b" "$c"; then
        pass 13 "B ran again and C ran: both DONE 0"
    else
        fail 13 "B and C not DONE 0 after 30 s: $OUT"
    fi
    run $C fetch "$c";  expect 13 "fetch C" "c" 0
    submit_job 13 "echo d" 10 || return; d=$ID
    if [[ "$d" != "$a" && "$d" != "$b" && "$d" != "$c" ]]; then
        pass 13 "new id $d is not $a, $b or $c"
    else
        fail 13 "new id $d was already used"
    fi
}

echo "check.sh: rows ${ROWS[*]:-1-13}"
row1
for n in 2 3 4 5 6 7 8 9 10 11 12 13; do
    selected "$n" && "row$n"
done
echo "check.sh: $PASS passed, $FAIL failed, $TODO todo"
[[ $FAIL -eq 0 ]]
