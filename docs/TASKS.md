# Задачи

Ядро (`src/server.c`: таблица задач, очередь, политика, журнал) делаем мы.
Здесь задачи Ильи и Сунната. Перед началом прочитайте
[PROTOCOL.md](PROTOCOL.md) и [STANDARDS.md](STANDARDS.md): там формат
сообщений и правила, по которым все части стыкуются.

| Кто | Компоненты | Файлы | Ветка |
|---|---|---|---|
| **Илья** | Protocol and client + Operations and report (вместе с тестами) | `src/client.c`, `src/proto.*`, `src/common.h`, `docs/PROTOCOL.md`, `Makefile`, `tests/`, `README.md`, `report.pdf` | `Ilya` |
| **Суннат** | Worker and limits | `src/worker.c` | `Sunnat` |

## Как работать

```
git clone https://github.com/chiwawa-io/os-term-project.git
cd os-term-project
git checkout Ilya            # или Sunnat
git pull --rebase origin main   # каждый день перед работой
make && ./tests/check.sh
```

- Коммитьте **со своего аккаунта GitHub**, маленькими коммитами:
  `client: print fetch output byte for byte`, `worker: kill the process group on timeout`.
- Готовый кусок: пуш в свою ветку и Pull Request в `main`. Мерджит лидер.
- Перед PR: `make clean && make` без предупреждений и `./tests/check.sh`
  для своих строк.
- `src/journal.h` и `src/net.h` не трогать никогда. `common.h`, `proto.*`
  и `PROTOCOL.md` меняются только с согласия всех.

---

## Илья: протокол, клиент, сборка, тесты, отчёт

### 1. Клиент: `src/client.c` (до 11 декабря)
Разбор аргументов и подключение уже готовы. Реализовать четыре функции
`do_submit`, `do_status`, `do_cancel`, `do_fetch` по PROTOCOL.md §4:

- [ ] `submit`: `send_line(fd, MSG_SUBMIT " %ld %ld %s", ...)`, прочитать ответ,
      напечатать id, код 0. `ERR ...` идёт в stderr, код 4.
- [ ] `status`: напечатать строку сервера как есть. Код 2, если она кончается на
      `UNKNOWN`, иначе 0.
- [ ] `cancel`: `CANCELLED` → 0, `ALREADY FINISHED` → 1, `UNKNOWN` → 2.
- [ ] `fetch`: ответ `OUT <n>` → прочитать **ровно n байт** через `read_exact`
      кусками и записать в stdout через `write_all`. Ничего не добавлять, даже `\n`.
      `NOT FINISHED` идёт в **stderr**, код 1. `UNKNOWN` в stdout, код 2.
- [ ] Сервер закрыл соединение посреди ответа (`recv_line` вернул 0 или -1,
      `read_exact` вернул -1): `client: connection lost` в stderr, код 4.
- [ ] До готовности сервера проверять с фейковым сервером на `nc`:
      ```
      printf 'T12-1\n' | nc -l 5000      # в одном терминале
      ./client 127.0.0.1 5000 submit "echo hi" 10   # в другом
      printf 'OUT 6\nhello\n' | nc -l 5000
      ./client 127.0.0.1 5000 fetch T12-1 | xxd     # ровно 6 байт
      ```

**На защите спросят:** «Клиент умирает посреди submit. Где ваш цикл чтения это
обрабатывает?» (ответ: `recv_line` в `proto.c` возвращает 0/-1 на EOF; сервер
закрывает соединение). Почему одна `write` не равна одной `read`. Как
заканчивается ответ на `fetch` и почему нельзя просто читать до `\n`.

### 2. Тесты: `tests/check.sh` (до 14 декабря)
Основа и строки 1, 2, 9 уже есть. Дописать остальные **командами дословно из
задания**:

- [ ] 3: `exit 3` → `DONE 3`; `ls /nonexistent` → `DONE 2`, в fetch есть `No such file`
- [ ] 4: `sleep 100` с таймаутом 2, через 4 с `KILLED TIMEOUT`, `pgrep -xf "sleep 100"` пусто
- [ ] 5: `sleep 30` 60 → через 1 с `RUNNING` → cancel `CANCELLED` → status `CANCELLED`, `pgrep` пусто
- [ ] 6: worker с K=1, три `sleep 3` подряд, `pgrep -xfc "sleep 3"` каждые 0,5 с, максимум 1, все `DONE 0` за 12 с
- [ ] 7: 8 клиентов `&` в одну секунду, `submit "sleep 2" 10`, 8 разных id за 2 с, все `DONE 0` за 25 с
- [ ] 8: `nc 127.0.0.1 5000` висит молча в фоне, `submit "echo x" 10` получает id за 2 с
- [ ] 10: `ps -o pid,ppid,stat,comm --ppid <worker pid>`, нет `Z`
- [ ] 11: `ls /proc/<pid>/fd | wc -l` для server и worker до и после 100 `echo hi`, числа равны
- [ ] 12: `sleep 30` 60, через 1 с `kill -TERM <worker>`, через 2 с `KILLED SIGNAL 9`, `pgrep` пусто, worker вышел без зомби; `kill -TERM <server>` и `./server 5000` сразу стартует без `Address already in use`
- [ ] 13: Details 2 §4: удалить `jobs.log`, A=`submit "echo a" 10`, через 2 с B=`submit "sleep 20" 20` и C=`submit "echo c" 10`, через 1 с `kill -9` сервера и `kill -TERM` worker; после выхода обоих перезапустить server и worker; через 12 с status A, B, C = `DONE 0`, fetch A=`a`, C=`c`; новый submit даёт id D, отличный от A, B, C

Каждая строка печатает PASS/FAIL. Логи в `tests/logs/`.

**На защите спросят:** «Запустите тест, который доказывает, что дескрипторы не
текут. Какая проверка поймала бы баг прошлой недели?»

### 3. Сборка и репозиторий (постоянно)
- [ ] `Makefile`: если кто-то добавит `.c` файл, вписать его в сборку.
- [ ] 17 декабря: свежий `git clone` на чистой Ubuntu 22.04/24.04 (VM), `make`
      без ошибок, `./tests/check.sh` все 13 PASS.
- [ ] `README.md`: номер команды, лидер, владелец каждого компонента. Должно
      совпадать с таблицей в отчёте.

**На защите спросят:** «Покажите, как собирается свежий клон, и откуда трейс в
вашем отчёте».

### 4. Отчёт: `report.pdf` в корне (собирать с 15-го, сдать 17-го)
Не больше 4 страниц, шесть заголовков по порядку:

| Заголовок | Кто даёт материал |
|---|---|
| 1. Design in one diagram: три программы, две машины, соединения, где таблица и журнал | Илья |
| 2. The protocol: каждое сообщение одной строкой, как кончается fetch | Илья (из PROTOCOL.md) |
| 3. The policy and a trace that proves it | ядро |
| 4. Part 2: the journal (формат строк, шаги при старте, команда, которую нельзя запускать дважды) | ядро |
| 5. One real failure: свои логи, как нашли причину, что изменили | любой из нас, **записывайте баги по ходу** |
| 6. Who owns what: таблица, как в README | Илья |

---

## Суннат: worker

Подключение, `HELLO` и стартовая строка уже готовы. В шапке `src/worker.c`
пошаговый план; ниже он же как чеклист. Протокол: PROTOCOL.md §5.

### 1. Запуск одной задачи (до 11 декабря)
- [ ] `run_job()`: **единственное место, где есть `fork`**.
      `pipe` → `fork` → в ребёнке `setpgid(0,0)`, `dup2` пайпа на stdout **и**
      stderr, закрыть оба конца, `execl("/bin/sh", "sh", "-c", cmd, NULL)`,
      `_exit(127)`; в родителе `setpgid(pid,pid)`, закрыть конец записи,
      `set_cloexec` на конец чтения.
- [ ] Разбор `RUN <id> <timeout> <cmd>`: `<cmd>` это остаток строки после второго пробела.
- [ ] Прочитать вывод до EOF, `waitpid`, отправить
      `REPORT <id> <n> DONE <code>` и n байт вывода.
- [ ] Проверить без сервера: фейковый сервер на `nc -l 5000`, вписать в него
      `RUN T12-1 10 echo hello` и увидеть `REPORT T12-1 6 DONE 0` + `hello`.

### 2. K задач сразу и таймаут (до 13 декабря)
- [ ] Один `poll()` по сокету сервера, пайпам всех задач и self-pipe для сигналов.
- [ ] Таймаут `poll` = время до ближайшего дедлайна (`clock_gettime(CLOCK_MONOTONIC)`).
- [ ] Дедлайн прошёл: **сначала** `why = WHY_TIMEOUT`, **потом**
      `kill(-pid, SIGKILL)`. Убивается вся группа: `sh` и `sleep`.
- [ ] Вывод больше `OUTPUT_MAX`: продолжать читать и выбрасывать, иначе задача
      зависнет на полном пайпе.
- [ ] Задача закончилась, когда пайп дал EOF **и** `waitpid` вернул статус.
- [ ] Честный статус: `WHY_TIMEOUT` → `KILLED TIMEOUT`, `WHY_CANCEL` → `CANCELLED`,
      `WHY_TERM` → `KILLED SIGNAL 9`, иначе `WIFEXITED` → `DONE <code>`, иначе
      `WIFSIGNALED` → `KILLED SIGNAL <n>`. Код 137 никогда не `DONE`.

### 3. Отмена, сигналы, гигиена (до 14 декабря)
- [ ] `KILL <id>`: `why = WHY_CANCEL`, `kill(-pid, SIGKILL)`, потом `REPORT ... CANCELLED`.
- [ ] Обработчики `SIGCHLD` и `SIGTERM` только пишут байт в self-pipe
      (никаких `printf` в обработчике).
- [ ] `SIGTERM`: всем задачам `why = WHY_TERM`, убить группы, дождаться, отправить
      `REPORT ... KILLED SIGNAL 9` (ошибки отправки игнорировать), выйти **за 2 с**.
- [ ] EOF от сервера: убить и дождаться все задачи, выйти.
- [ ] Ноль зомби: `ps -o pid,ppid,stat,comm --ppid <worker pid>` без `Z`.
- [ ] Ноль утечек: `ls /proc/<worker pid>/fd | wc -l` одинаково до и после 100 `echo hi`.
- [ ] Печатать по строке на событие: `worker: T12-7 started`, `worker: T12-7 DONE 0`.

Твои строки тестов: 2–6, 10, 12 (и половина 11 и 13).

**На защите спросят:** «Какая строка превращает убийство по таймауту в KILLED, а
не DONE 0?» «Я отменяю запущенную задачу. Какие процессы это замечают и как?»
«Зачем `setpgid` и минус в `kill(-pid, …)`?» «Почему `sleep` выжил бы, если
убить только `sh`?»

---

## Общие сроки

| Дата | Что должно работать |
|---|---|
| 11 дек | `echo hello`: submit → status → fetch через все три программы |
| 14 дек | строки 1–12 PASS |
| 16 дек | строка 13 PASS, запуск на двух машинах (или двух VM) |
| 17 дек | отчёт готов, проверка на чистой Ubuntu |
| **18 дек, 23:59** | загрузка на eClass: ссылка на репо + ZIP того же коммита + report.pdf |
| 21–25 дек | защита онлайн, **камеры включены у всех**, server и worker на разных машинах |
