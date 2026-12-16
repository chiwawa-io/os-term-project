# Wire protocol

Owner: **Protocol and client** (see README.md). Every program follows this page.
A change to it is agreed by the whole team first, then made here and in
`src/common.h` in the same commit.

## 1. Framing

- Every message is **one line** of ASCII text that ends in `\n`, at most
  `PROTO_LINE` (4096) bytes including the `\n`.
- Fields are separated by **one space**. The last field of `SUBMIT` and `RUN`,
  `<cmd>`, is *the rest of the line*: it may contain spaces and quotes, never `\n`.
- Lines are sent with `send_line()` and read with `recv_line()` from
  `src/proto.h`. Nobody calls `read()`/`write()` on a socket by hand: one `write`
  is not one `read`.
- Two messages carry raw bytes after their line: the answer to `FETCH` and
  `REPORT`. Their line holds the length `<n>`, and **exactly `<n>` bytes follow**,
  with nothing added (no trailing `\n`). Read them with `read_exact()`.
- A line that is too long, malformed, or cut by EOF ends that connection.
- TCP is a byte stream: one `write` on one side is not one `read` on the other.
  A line may arrive in pieces, or two messages in one `read`. So a message
  ends **only** where its framing says: a line at its `\n`, raw bytes after
  exactly `<n>` of them. EOF is never an end marker; EOF before the end is a
  broken message.

## 2. Who connects

| Connection | Who connects | Lives |
|---|---|---|
| client → server | client | one request, one answer, then the client closes |
| worker → server | worker | for the worker's whole life |

The server tells them apart by the first line: `HELLO` means a worker,
anything else is a client request.

## 3. States

A job's state is always written with exactly these words:

```
QUEUED
RUNNING
DONE <exit code>          DONE 0, DONE 3
KILLED TIMEOUT
KILLED SIGNAL <number>    KILLED SIGNAL 9
CANCELLED
```

Job ids are `T<team>-<n>`: `T12-1`, `T12-2`, ... `<n>` starts at 1 and is never
reused, not even after a restart (Details 2).

## 4. Client ↔ server

The server answers with **exactly the line the client prints**, so the client
does not rebuild text; it only picks the exit code.

| Request | Answers | Client prints (stdout) | Exit |
|---|---|---|---|
| `SUBMIT <timeout> <prio> <cmd>` | `T12-7` | `T12-7` | 0 |
| `STATUS <id>` | `T12-7 <STATE>` | the line | 0 |
| | `T12-7 UNKNOWN` | the line | 2 |
| `CANCEL <id>` | `T12-7 CANCELLED` | the line | 0 |
| | `T12-7 ALREADY FINISHED` | the line | 1 |
| | `T12-7 UNKNOWN` | the line | 2 |
| `FETCH <id>` | `OUT <n>` + n bytes | the n bytes, byte for byte | 0 |
| | `T12-7 NOT FINISHED` | nothing; the line goes to **stderr** | 1 |
| | `T12-7 UNKNOWN` | the line | 2 |
| any malformed request | `ERR <text>` | nothing; `client: <text>` to stderr | 4 |

- `<timeout>`: whole seconds, `1`..`TIMEOUT_MAX`. `<prio>`: `0`..`9`, the client
  sends `0` when the user gives none. Spaces between `<prio>` and `<cmd>` are
  skipped, so `<cmd>` never starts with a space (`sh -c` does not care).
- `<id>` in a request: no spaces, shorter than `ID_MAX`.
- The server sends the id of a `SUBMIT` only after the job's journal line is on
  the disk. The other way round is possible: if the client dies after sending
  `SUBMIT`, the job is saved and runs, but nobody saw its id. Nothing is lost
  on the server, the user just has to submit again.
- `OUT 0` (no bytes follow) is a normal answer: a finished job that printed
  nothing, or a job cancelled while `QUEUED`, which never ran.
- `ERR` texts the server uses: `bad submit` (a field is out of range or the
  command is empty or too long), `unknown request` (anything else it cannot
  parse, an empty line included), `the job could not be saved` /
  `the cancel could not be saved` (the journal write failed: nothing changed,
  the request may be sent again).
- `CANCEL` of a `QUEUED` job removes it from the queue. `CANCEL` of a `RUNNING`
  job: the server journals `CANCELLED`, answers at once, then sends `KILL` to the
  worker. Its later `REPORT` only frees the slot; the state stays `CANCELLED`.
- `CANCEL` of `DONE`/`KILLED`/`CANCELLED` answers `ALREADY FINISHED`.

### When the answer is broken

The client checks its arguments before it connects (bad ones: exit 4, nothing
is sent). After that, everything that is not a whole answer from the table
above is exit 4 with one line on stderr; stdout gets nothing (but see the
last row):

| What happened | stderr | Exit |
|---|---|---|
| the request could not be sent (server gone) | `client: connection lost` | 4 |
| EOF before the answer line, or in the middle of it | `client: connection lost` | 4 |
| `ERR <text>` | `client: <text>` | 4 |
| `cancel`/`fetch` got a line they do not expect, e.g. `OUT abc`, `OUT <n>` with `<n>` > `OUTPUT_MAX`, `<id> RUNNING` to a cancel | `client: unexpected answer: <line>` | 4 |
| EOF before all `<n>` bytes of a fetch | `client: connection lost` | 4 |

In the last case the bytes read before the break may already be on stdout
(the client copies the output in 64 KiB pieces, it does not hold 1 MiB in
memory). Exit code 4 is what says the output is incomplete.

`submit` and `status` do not check the words of the line: by the rule above
they print what the server sent. Only `ERR` and a broken line are errors there.

Client exit codes (also in `src/common.h`):

| Code | Meaning |
|---|---|
| 0 | success |
| 1 | `ALREADY FINISHED` (cancel), `NOT FINISHED` (fetch) |
| 2 | `UNKNOWN` id |
| 3 | `client: cannot connect to <host>:<port>` on stderr |
| 4 | bad arguments, `ERR` from the server, connection lost mid-answer |

## 5. Worker ↔ server

| Direction | Message | When |
|---|---|---|
| worker → server | `HELLO <K>` | first line, once |
| server → worker | `RUN <id> <timeout> <cmd>` | only when the worker has a free slot |
| server → worker | `KILL <id>` | the job was cancelled |
| worker → server | `REPORT <id> <n> <STATE>` + n bytes of output | the job ended, for any reason |

- Nothing is answered on this connection; every message is one-way.
- **Exactly one `REPORT` per `RUN`.** Each `REPORT` frees one slot on that worker.
- `<STATE>` in `REPORT` is one of `DONE <code>`, `KILLED TIMEOUT`,
  `KILLED SIGNAL <n>`, `CANCELLED`. `<n>` comes before the state because the
  state has one to three words.
- Output is stdout and stderr of the job in one pipe, at most `OUTPUT_MAX` bytes.
  The worker keeps reading past the limit and throws the rest away, so the
  job never blocks on a full pipe.
- On `SIGTERM` the worker kills its jobs, sends `REPORT ... KILLED SIGNAL 9` for
  each (best effort) and closes the connection.
- EOF on the worker connection = the worker is gone. Its jobs that never got a
  `REPORT` go back to `QUEUED` (server side; the core owner documents it).

## 6. Example

```
client                        server                         worker
                                                         <-  HELLO 1
SUBMIT 10 0 echo hello   ->
                         <-  T12-1
                             RUN T12-1 10 echo hello     ->
                                                         <-  REPORT T12-1 6 DONE 0
                                                             hello\n            (6 bytes)
STATUS T12-1             ->
                         <-  T12-1 DONE 0
FETCH T12-1              ->
                         <-  OUT 6
                             hello\n                         (6 bytes)
```

## 7. Logs

- `server` and `worker` print **one line per event** to stdout, prefixed with
  `server: ` / `worker: `. stdout is line-buffered (`setvbuf`), so the lines
  reach a log file in order even when it is redirected.
- Required start lines (the test script reads them):
  `server: listening on port <port>` and
  `worker: connected to <host>:<port>, K=<K>`.
- The client prints only the contract line(s) on stdout. Every diagnostic goes
  to stderr.
