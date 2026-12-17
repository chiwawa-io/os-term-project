# docker/Dockerfile - one "machine": Ubuntu 24.04 with our three programs.
# Owner: Operations and report. How to use it: docs/TWO_MACHINES.md.
#
#   docker build -t team12 -f docker/Dockerfile .      (from the repository root)
FROM ubuntu:24.04

# build-essential is all the build needs. The rest is for people and tests:
# ip, ping, ps/pgrep and nc.
RUN apt-get update \
 && apt-get install -y --no-install-recommends build-essential \
        iproute2 iputils-ping procps netcat-openbsd \
 && rm -rf /var/lib/apt/lists/*

WORKDIR /root/os-term-project
COPY Makefile ./
COPY src ./src
COPY tests ./tests
COPY docs/policy_trace.sh ./docs/

# clean first: binaries built on another system must not be reused
RUN make clean && make

# The container is a machine, not a program: it stays up and we start
# ./server and ./worker in it by hand, as in a VM.
CMD ["sleep", "infinity"]
