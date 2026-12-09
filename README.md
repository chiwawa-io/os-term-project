# Job runner — SOC 3010 Operating Systems term project

Inha University in Tashkent, Fall 2026.

**Team number:** TODO
**Team leader:** TODO

| Component | Owner |
|---|---|
| Protocol and client | Ilya |
| Scheduler and policy | TODO |
| Worker and limits | Sunnat |
| Durability and recovery | TODO |
| Operations and report (includes testing and load) | Ilya |

Who does what, step by step: [docs/TASKS.md](docs/TASKS.md).

Job ids are `T<team>-<n>`; the team number is `TEAM_NUMBER` in `src/common.h`.

## Build

On Ubuntu 22.04 / 24.04 with `build-essential` only:

```
make            # builds ./server ./worker ./client
make clean      # removes them
make reset      # removes jobs.log and out/ (the server's saved state)
make test       # builds, then runs tests/check.sh
```

## Run

```
./server 5000                                  # machine A
./worker <address of machine A> 5000 [K]       # machine B, K jobs at once (default 1)
./client <address of machine A> 5000 submit "echo hello" 10 [priority]
./client <address of machine A> 5000 status T<team>-1
./client <address of machine A> 5000 cancel T<team>-1
./client <address of machine A> 5000 fetch  T<team>-1
```

`ip a` prints a machine's address (ignore `lo`).

## Layout

```
src/server.c     server: job table, queue, policy, journal
src/worker.c     worker: fork/exec, output, timeout, kill
src/client.c     client: the four verbs
src/proto.[ch]   shared socket helpers (line in, line out, exact bytes)
src/common.h     shared constants: limits, message words, states, exit codes
src/journal.h    given by the course, unchanged
src/net.h        given by the course (Homework 2), unchanged
tests/check.sh   rows 1–13 of the assignment, unattended
docs/PROTOCOL.md the wire format
docs/STANDARDS.md how we work: ownership, rules, style, git
docs/TASKS.md    tasks and checklists per member
```

The server keeps `jobs.log` and `out/` in the directory it is started from;
neither is in the repository.
