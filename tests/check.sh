#!/usr/bin/env bash
# tests/check.sh - rows 1-13 of the assignment (Details 1 §5.4, Details 2 §4),
# unattended, on one machine over 127.0.0.1, with the commands as written.
# Owner: Operations and report.
#
#   ./tests/check.sh          all rows
#   ./tests/check.sh 2 9      only rows 2 and 9 (row 1 always runs: it starts
#                             the server and the worker)
#
# Each row prints PASS / FAIL / TODO. Logs: tests/logs/.
#
# Skeleton status: the framework and rows 1, 2 and 9 are written as examples.
# TODO(operations owner): rows 3-8 and 10-13, following the same pattern.

set -u
cd "$(dirname "$0")/.." || exit 1

PORT=5000
C="./client 127.0.0.1 $PORT"
LOGS=tests/logs
mkdir -p "$LOGS"

PASS=0 FAIL=0 TODO=0
SERVER_PID="" WORKER_PID=""

pass() { echo "  PASS  row $1: $2"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL  row $1: $2"; FAIL=$((FAIL + 1)); }
todo() { echo "  TODO  row $1: $2"; TODO=$((TODO + 1)); }

# run a client command; sets OUT (first line of stdout), ERR (stderr), RC
run() {
    local o
    o=$("$@" 2>"$LOGS/stderr")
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

start_server() {
    ./server $PORT >>"$LOGS/server.log" 2>&1 &
    SERVER_PID=$!
    sleep 0.5
}
start_worker() {   # start_worker <K>
    ./worker 127.0.0.1 $PORT "$1" >>"$LOGS/worker.log" 2>&1 &
    WORKER_PID=$!
    sleep 0.5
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
    run $C submit "echo hello" 10; local id=$OUT
    if [[ $RC -ne 0 || -z "$id" ]]; then fail 2 "submit gave no id (exit $RC)"; return; fi
    sleep 2
    run $C status "$id"; expect 2 "status" "$id DONE 0" 0
    run $C fetch "$id";  expect 2 "fetch" "hello" 0
}

row3()  { todo 3  "exit 3 -> DONE 3; ls /nonexistent -> DONE 2, output has 'No such file'"; }
row4()  { todo 4  "sleep 100, timeout 2 -> KILLED TIMEOUT; pgrep -xf 'sleep 100' finds nothing"; }
row5()  { todo 5  "sleep 30: RUNNING; cancel -> CANCELLED; status CANCELLED; nothing running"; }
row6()  { todo 6  "K=1, three 'sleep 3': pgrep -xfc 'sleep 3' never > 1; all DONE 0 within 12 s"; }
row7()  { todo 7  "8 clients at once submit 'sleep 2' 10: 8 ids within 2 s, all DONE 0 within 25 s"; }
row8()  { todo 8  "nc 127.0.0.1 5000 stays silent; submit 'echo x' 10 still gets an id within 2 s"; }

# ---- row 9: unknown id ----------------------------------------------------
row9() {
    run $C status T12-99999
    expect 9 "unknown id" "T12-99999 UNKNOWN" 2
}

row10() { todo 10 "ps -o pid,ppid,stat,comm --ppid <worker pid>: no Z"; }
row11() { todo 11 "ls /proc/<pid>/fd | wc -l same before/after 100 'echo hi' (server and worker)"; }
row12() { todo 12 "kill -TERM worker mid 'sleep 30' -> KILLED SIGNAL 9; server TERM; restart at once"; }
row13() { todo 13 "kill -9 server with A done, B running, C queued; restart; nothing lost, ids continue"; }

echo "check.sh: rows ${ROWS[*]:-1-13}"
row1
for n in 2 3 4 5 6 7 8 9 10 11 12 13; do
    selected "$n" && "row$n"
done
echo "check.sh: $PASS passed, $FAIL failed, $TODO todo"
[[ $FAIL -eq 0 ]]
