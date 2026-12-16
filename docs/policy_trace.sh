#!/usr/bin/env bash
# docs/policy_trace.sh - the run behind the trace in report.pdf, section 3.
#
#   ./docs/policy_trace.sh <server-host> <port>
#
# Needs a fresh server and ONE worker with K=1. One slot means that the jobs
# must queue, so the policy has something to decide. Takes about 70 seconds.
# The trace itself is the "server: dispatch" lines of the server's output.
set -eu
HOST=$1 PORT=$2
submit() { ./client "$HOST" "$PORT" submit "$1" 30 "$2"; }

submit "sleep 4" 0              # takes the only slot
submit "echo old-prio-0" 0      # the job that could starve
submit "echo old-prio-5" 5
submit "sleep 4" 9
# a new priority 9 job every 4 s: there is always a fresh one in the queue
for _ in {1..14}; do
    submit "sleep 4" 9
    sleep 4
done
