# Makefile - builds ./server ./worker ./client in the root.
# Owner: Operations and report. Lines under a target start with a TAB.
# No -std=c99: journal.h needs gcc's GNU defaults (Details 2 §3).

CC      = gcc
CFLAGS  = -Wall -Wextra -g -O2 -pthread
LDLIBS  = -pthread

COMMON  = src/proto.c
HEADERS = src/common.h src/proto.h

all: server worker client

server: src/server.c src/policy.c $(COMMON) $(HEADERS) src/journal.h src/net.h src/policy.h
	$(CC) $(CFLAGS) -o $@ src/server.c src/policy.c $(COMMON) $(LDLIBS)

worker: src/worker.c $(COMMON) $(HEADERS)
	$(CC) $(CFLAGS) -o $@ src/worker.c $(COMMON) $(LDLIBS)

client: src/client.c $(COMMON) $(HEADERS)
	$(CC) $(CFLAGS) -o $@ src/client.c $(COMMON) $(LDLIBS)

clean:
	rm -f server worker client

# the server's saved state (Details 2): only when you want a fresh start
reset:
	rm -rf jobs.log out

test: all
	./tests/check.sh

.PHONY: all clean reset test
