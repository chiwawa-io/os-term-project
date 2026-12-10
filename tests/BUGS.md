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
