# Job runner — SOC 3010 Operating Systems term project

Inha University in Tashkent, Fall 2026.

**Team number:** 12
**Team leader:** Behzod

| Component | Owner | Files |
|---|---|---|
| Durability and recovery | Behzod | `src/server.c`, `docs/JOURNAL.md` |
| Worker and limits | Sunnat | `src/worker.c` |
| Protocol and client | Ilya | `src/client.c`, `src/proto.[ch]`, `src/common.h`, `docs/PROTOCOL.md` |
| Scheduler and policy | Akbar | `src/policy.[ch]`, `tests/policy_test.c` |
| Testing and load | Kamoliddin | `tests/check.sh`, `tests/BUGS.md` |
| Operations and report | Bahodur | `Makefile`, `README.md`, `.gitignore`, `docker/`, `docs/TWO_MACHINES.md`, `docs/report.html`, `report.pdf` |

Job ids are `T<team>-<n>`; the team number is `TEAM_NUMBER` in `src/common.h`.

## Build

On Ubuntu 22.04 / 24.04 with `build-essential` only:

```
make            # builds ./server ./worker ./client
make clean      # removes them
make reset      # removes jobs.log and out/ (the server's saved state)
make test       # builds, then runs tests/check.sh
```

The programs need Linux (`src/worker.c` does not compile on macOS). The tests
also use `nc`, `ps` and `pgrep` (packages `netcat-openbsd` and `procps`).
Without an Ubuntu machine at hand, use Docker: `docs/TWO_MACHINES.md`.

## Run

```
./server 5000                                  # machine A
./worker <address of machine A> 5000 [K]       # machine B, K jobs at once (default 1)
./client <address of machine A> 5000 submit "echo hello" 10 [priority]
./client <address of machine A> 5000 status T<team>-1
./client <address of machine A> 5000 cancel T<team>-1
./client <address of machine A> 5000 fetch  T<team>-1
```

`ip a` prints a machine's address (ignore `lo`). Step by step, with two Ubuntu
24.04 machines in Docker or two real ones: `docs/TWO_MACHINES.md`.

## Layout

```
src/server.c     server: job table, connections, dispatch, journal
src/policy.[ch]  which queued job runs next: priority with aging
src/worker.c     worker: fork/exec, output, timeout, kill
src/client.c     client: the four verbs
src/proto.[ch]   shared socket helpers (line in, line out, exact bytes)
src/common.h     shared constants: limits, message words, states, exit codes
src/journal.h    given by the course, unchanged
src/net.h        given by the course (Homework 2), unchanged
tests/check.sh   rows 1–13 of the assignment, unattended
tests/policy_test.c  unit test of the policy
tests/BUGS.md    bugs found while testing
docker/Dockerfile    one Ubuntu 24.04 "machine" with the three programs
docs/PROTOCOL.md the wire format
docs/JOURNAL.md  how the server survives kill -9
docs/TWO_MACHINES.md how to run the server and the worker on two machines
docs/STANDARDS.md how we work: ownership, rules, style, git
docs/policy_trace.sh, .log  the run behind the trace in the report
docs/report.html source of report.pdf
report.pdf       the report
```

The server keeps `jobs.log` and `out/` in the directory it is started from;
neither is in the repository.
