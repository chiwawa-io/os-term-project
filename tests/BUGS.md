# Bugs found while testing

## 1. check.sh does not start from a Windows checkout (9 Dec)

- **Seen:** `check.sh: line 31: syntax error near unexpected token '{\r'`
- **Cause:** git on Windows (`core.autocrlf=true`) checks the script out with
  CRLF line ends, and bash reads the `\r` as part of the word.
- **Fix:** `tests/.gitattributes` forces LF for every `.sh` file.

## 2. wait_status gives up too early or too late (10 Dec)

- **Seen:** a pause of 1.5 s was measured as 771 ms, 2214 ms and 2402 ms.
- **Cause:** `date +%s%3N` on Ubuntu 26.04 (uutils coreutils 0.10.0) is wrong
  in the first 100 ms of every second: at .007 it prints 700, not 007.
- **Fix:** `now_ms()` takes the time from bash (`EPOCHREALTIME`).

## 3. Row 12 fails in the full run but passes alone (12 Dec)

- **Seen:** `FAIL row 12: ./server 5000 did not start again`, and the new
  server had not printed anything yet.
- **Cause:** `start_server` waited a fixed 0.5 s. After rows 1-11 `jobs.log`
  has 363 lines, and the course's `journal_next()` reads it one byte per
  `read()`. From a Windows disk (`/mnt/c` in WSL) the replay took 1.4 s;
  from the Linux disk, 13 ms.
- **Fix:** `start_server` and `start_worker` wait up to 5 s for their start line.
