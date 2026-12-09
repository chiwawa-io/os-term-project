# Team standards

Read this once before your first commit. It is short on purpose: every rule
here exists because the assignment checks it or the fair asks about it.

## 1. Who owns which file

| File | Owner (component) | Others may |
|---|---|---|
| `src/server.c` | Scheduler and policy + Durability and recovery | read, open a PR |
| `src/worker.c` | Worker and limits | read, open a PR |
| `src/client.c` | Protocol and client | read, open a PR |
| `src/proto.c`, `src/proto.h`, `src/common.h` | Protocol and client | change **only** with the team's yes |
| `docs/PROTOCOL.md` | Protocol and client | change **only** with the team's yes |
| `Makefile`, `README.md`, `.gitignore`, `tests/`, `report.pdf` | Operations and report | open a PR |
| `src/journal.h`, `src/net.h` | given by the course | **never change** |

The owner is the person questioned at the fair and asked to change the code
live. If you cannot explain a line in your file, you lose the points for it,
whoever wrote it. So: anyone may help, but the owner reads and understands
every line before it is merged.

## 2. Design rules (from Details 1 §7 and Details 2 §3)

1. **One job table, in the server.** Every change of a job's state goes through
   `set_state()`. Nobody writes `job->state = ...` anywhere else.
2. `set_state()` **writes the journal line first** (`journal_append`), then
   changes the table, then the server answers. `apply()` changes the table only
   and never writes the journal; at start-up it is called alone to replay.
3. A job record can be written as **one line of text** and read back.
4. The worker starts a job through **one function, `run_job()`**. Nothing else
   calls `fork`.
5. A job always runs as `execl("/bin/sh", "sh", "-c", cmd, (char *)NULL)`.
   Never split the command into words.
6. The child calls `setpgid(0, 0)`; every kill is `kill(-pgid, SIGKILL)`, so the
   whole group dies (`sh` and `sleep`).
7. The worker remembers **why** it killed a job before it kills it. `waitpid`
   cannot tell a timeout from a cancel.

## 3. Hygiene (checked by rows 10–12 of the test script)

- `signal(SIGPIPE, SIG_IGN)` at the start of every program. A dead peer is an
  error return (`EPIPE`), not a crash.
- Every socket and every pipe end the parent keeps gets `FD_CLOEXEC`
  (`set_cloexec()`), so a job never inherits the server connection.
- Close both ends of every pipe where they are not needed, and every connection
  you finish with. Rule: whoever opens it, closes it, in the same function.
- Every child is reaped: `waitpid` on each pid, or the `SIGCHLD` reaper with a
  `waitpid(-1, &st, WNOHANG)` loop. Zero zombies.
- `SIGTERM` is handled, never fatal: the handler only sets a flag or writes to a
  self-pipe; the main loop does the work and exits within 2 seconds.
- Signal handlers call only async-signal-safe functions (`write`, `_exit`, set a
  `volatile sig_atomic_t`). No `printf`, no `malloc` inside them.
- A system call interrupted by a signal (`EINTR`) is retried, not treated as an
  error. The helpers in `proto.c` already do this.

## 4. Shared code

- `src/common.h`: every limit, message word, state word and exit code. No magic
  numbers in the programs: if you need a constant twice, it goes here.
- `src/proto.h`: `write_all`, `read_exact`, `recv_line`, `send_line`,
  `net_connect`, `accept_retry`, `set_cloexec`, `parse_long`. Use them; do not
  write your own read loop.
- `src/net.h` (course file): only `server_listen()` is used, by the server.
  `client_connect()` exits with code 1 when the server is down (the contract
  wants 3 and our message), and `server_accept()` exits on `EINTR`, which
  `SIGCHLD` causes, so we use `net_connect()` and `accept_retry()` instead.
  `net.h` has no include guard: include it in one `.c` file only.

## 5. C style

- C as compiled by plain `gcc` on Ubuntu 22.04/24.04. **No `-std=c99`**
  (`journal.h` needs the GNU defaults).
- `make` must give **no warnings** with `-Wall -Wextra`. Warnings are allowed by
  the course, but they hide real bugs; fix them.
- 4 spaces, no tabs in `.c`/`.h` (the Makefile uses tabs, it must).
- `snake_case` names. Functions used in one file only are `static`.
- Check the return value of **every** system call. On failure:
  `perror("worker: fork")` and handle it; never ignore it silently.
- Fixed-size buffers with `snprintf`, never `sprintf`/`strcpy`/`gets`.
- Comments say *why*, not what. One comment at the top of each file: what it
  is, who owns it.

## 6. Git

- `main` always builds and passes the rows that worked before. Nobody pushes
  to `main` directly except the leader merging.
- One branch per piece of work: `<area>/<what>`, e.g. `worker/timeout`,
  `client/fetch`, `server/journal`, `tests/row7`.
- **Every member commits their own code from their own GitHub account.** The
  history shows who did what; the examiner reads it.
- Commit small and often. Message: `<area>: <what changed>` in the imperative,
  e.g. `worker: kill the whole process group on timeout`.
- Before asking for a merge: `make clean && make` without warnings, and
  `tests/check.sh` for the rows your change touches.
- Never commit `server`, `worker`, `client`, `*.o`, `jobs.log`, `out/`
  (`.gitignore` already covers them).
- Pull before you start work each day: `git pull --rebase origin main`.

## 7. Definition of done

| Component | Done when |
|---|---|
| Protocol and client | the four verbs print exactly the lines of PROTOCOL.md §4 with the right exit codes; exit 3 when the server is down; fetch is byte-exact |
| Worker and limits | rows 2–6, 10 and 12 pass; `pgrep` finds nothing after a timeout or cancel; fd count steady over 100 jobs |
| Scheduler and policy | rows 6–8 pass; the report has a trace from a real run that shows the policy |
| Durability and recovery | row 13 passes; `kill -9` at any moment loses no printed id |
| Operations and report | fresh clone + `make` works on Ubuntu; `tests/check.sh` runs rows 1–13 unattended; `report.pdf` ≤ 4 pages, six headings |

## 8. Dates

| Date (Dec 2026) | Milestone |
|---|---|
| 9 | protocol agreed, skeleton in `main` |
| 11 | `echo hello` goes submit → status → fetch through all three programs |
| 14 | rows 1–12 pass |
| 16 | row 13 passes; run once on two machines |
| 17 | report done, final commit checked on a fresh Ubuntu |
| **18, 23:59** | upload on eClass: repo URL + ZIP of the same commit + report.pdf |
| 14–18 | book the fair slot |
| 21–25 | fair, online, cameras on, two machines (laptops or VMs) |
