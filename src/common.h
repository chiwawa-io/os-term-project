/* common.h - constants shared by server, worker and client.
 * Owner: Protocol and client. Change only with the team's agreement,
 * together with docs/PROTOCOL.md. */
#ifndef COMMON_H
#define COMMON_H

/* TODO: our team number. Job ids are "T<TEAM_NUMBER>-<n>". */
#define TEAM_NUMBER 0

/* ---- limits ---------------------------------------------------------- */
#define PROTO_LINE   4096            /* one protocol line, with its '\n'     */
#define CMD_MAX      3800            /* longest command: a SUBMIT journal
                                        line must still fit in JOURNAL_LINE */
#define ID_MAX       32              /* "T12-123456" and its '\0'             */
#define OUTPUT_MAX   (1024 * 1024)   /* fetch keeps the first 1 MiB of output
                                        (assignment minimum: 64 KiB)          */
#define TIMEOUT_MAX  86400           /* seconds                               */
#define PRIO_MIN     0
#define PRIO_MAX     9
#define K_MAX        64              /* most jobs one worker runs at once     */
#define MAX_WORKERS  16

/* ---- message words (docs/PROTOCOL.md) -------------------------------- */
/* client -> server */
#define MSG_SUBMIT   "SUBMIT"        /* SUBMIT <timeout> <prio> <cmd>          */
#define MSG_STATUS   "STATUS"        /* STATUS <id>                            */
#define MSG_CANCEL   "CANCEL"        /* CANCEL <id>                            */
#define MSG_FETCH    "FETCH"         /* FETCH <id>                             */
/* server -> client */
#define MSG_OUT      "OUT"           /* OUT <n>, then n bytes                  */
#define MSG_ERR      "ERR"           /* ERR <text>                             */
#define ANS_UNKNOWN          "UNKNOWN"
#define ANS_ALREADY_FINISHED "ALREADY FINISHED"
#define ANS_NOT_FINISHED     "NOT FINISHED"
/* worker <-> server */
#define MSG_HELLO    "HELLO"         /* HELLO <K>                 worker->server */
#define MSG_RUN      "RUN"           /* RUN <id> <timeout> <cmd>  server->worker */
#define MSG_KILL     "KILL"          /* KILL <id>                 server->worker */
#define MSG_REPORT   "REPORT"        /* REPORT <id> <n> <STATE>, then n bytes    */

/* ---- state words, exactly as printed --------------------------------- */
#define ST_QUEUED         "QUEUED"
#define ST_RUNNING        "RUNNING"
#define ST_DONE           "DONE"            /* DONE <exit code>        */
#define ST_KILLED_TIMEOUT "KILLED TIMEOUT"
#define ST_KILLED_SIGNAL  "KILLED SIGNAL"   /* KILLED SIGNAL <number>  */
#define ST_CANCELLED      "CANCELLED"

/* ---- client exit codes ------------------------------------------------ */
#define EXIT_OK          0
#define EXIT_FINISHED    1   /* ALREADY FINISHED / NOT FINISHED */
#define EXIT_UNKNOWN     2
#define EXIT_NOCONNECT   3
#define EXIT_USAGE       4   /* bad arguments, ERR, lost connection */

/* ---- server state on disk (Details 2) -------------------------------- */
#define JOURNAL_PATH "jobs.log"
#define OUTPUT_DIR   "out"

#endif
