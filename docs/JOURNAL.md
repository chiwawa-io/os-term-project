# The journal (Details 2): how the server survives `kill -9`

Owner: **Durability and recovery**. Code: `src/server.c` (`record`, `apply`,
`set_state`, `add_job`, `replay`, `save_output`). Material for section 4 of
the report.

## 1. Line format

`jobs.log` is a text file that only ever grows. Each line is one change:

```
SUBMIT <id> <timeout> <prio> <submitted> <cmd>
STATE  <id> <state>
```

- `<submitted>` is the Unix time of the submit, so aging (policy.c) still
  knows how long a job has waited after a restart.
- `<cmd>` is the rest of the line, spaces and quotes included.
- `<state>` is written with the protocol's own words: `QUEUED`, `RUNNING`,
  `DONE <code>`, `KILLED TIMEOUT`, `KILLED SIGNAL <n>`, `CANCELLED`.

Example, a job that ran, then lost its worker, then ran again:

```
SUBMIT T12-4 30 0 1796925494 sleep 3; echo slept
STATE T12-4 RUNNING
STATE T12-4 QUEUED
STATE T12-4 RUNNING
STATE T12-4 DONE 0
```

The output of a finished job is not in the journal. It is in `out/<id>`.

## 2. Write first, then answer

Every change goes through one function, `record(line)`, called with the
table's mutex held:

1. `journal_append(jfd, line)`: one `write` and an `fsync`. If it fails,
   nothing changes and the client gets `ERR`.
2. `apply(line)`: the table changes.
3. Only then does the caller answer: the client gets its id, or the worker
   gets its `RUN`.

Holding the mutex makes the order of the lines in the file the order of the
changes. A finished job's output is written to `out/.<id>.tmp`, `fsync`ed and
renamed to `out/<id>` **before** its final `STATE` line, so a job journalled as
finished always has its output.

## 3. What the server does at start, in order

1. Create `out/` if it is missing.
2. `journal_read_open("jobs.log")`. No file means a first start: empty table.
3. For each complete line, `apply(line)`. `apply` never writes the journal,
   so replaying does not add lines. A line it does not understand is skipped.
   A torn last line, left by a server that died while writing it, is never
   returned by `journal_next`.
4. Every job still `RUNNING` goes back to `QUEUED`: its worker was told to
   stop, or died with the server, so it runs again from the start. This is
   done in memory only; the next replay reaches the same result.
5. The next id is the number of jobs + 1, so no id is issued twice.
6. `journal_open("jobs.log")` for appending (it also cuts a torn last line),
   and an `fsync` of the directory, since the file may be new.
7. Only now: `listen`, `accept`, serve. A worker that connects gets the
   requeued jobs through `dispatch()`.

## 4. A command that must not run twice

A job that was `RUNNING` when the server died runs again from the start.
`echo hello` does not care. A command with a side effect outside its own
output does:

```
./client 127.0.0.1 5000 submit "echo paid >> payments.txt" 10
```

If the server is killed after the worker started it, the line can be
appended twice: once by the first run, once after the restart. The same
holds for a bank transfer (`curl -X POST .../transfer`), `rm`, or a counter
that is incremented. The server cannot know how far the first run got: the
worker's `REPORT` never reached it. Making that safe needs the command itself
to be idempotent (check before acting, use a unique transfer id).

## 5. `fsync` and power cuts

`write` hands the bytes to the operating system, which keeps them in memory
and writes them to the disk later. `kill -9` ends the server, not the
operating system, so bytes already written still reach the disk. A power cut
ends the operating system too: only bytes that `fsync` has pushed to the disk
survive it. `journal_append` calls `fsync` after every line, and the server
also `fsync`s the directory after creating `jobs.log` and after each `rename`
in `out/`, because `fsync` on a file does not save its directory entry.

## 6. Other failures the core handles

| Failure | What happens |
|---|---|
| A worker disconnects (EOF, crash) | Its `RUNNING` jobs are journalled back to `QUEUED` and dispatched to other workers. |
| A worker stops reading its socket | Sends have a 2 s timeout; the server cuts the connection and requeues its jobs instead of hanging. |
| A client connects and says nothing | Only its own thread waits; the others are served. |
| `cancel` of a `RUNNING` job | `CANCELLED` is journalled, the client is answered, then `KILL <id>` goes to the worker. Its later `REPORT` only frees the slot. |
| A journal write fails (disk full) | Nothing changes, the client gets `ERR`. |
