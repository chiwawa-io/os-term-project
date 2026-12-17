# Running on two machines

Owner: **Operations and report**.

The server runs on machine 1, the worker on machine 2, and they talk over TCP.
There are two ways to get two machines. We tested the first one.

| | Machine 1 | Machine 2 |
|---|---|---|
| A. Docker, one computer | container `server`, Ubuntu 24.04 | container `worker`, Ubuntu 24.04 |
| B. Two laptops or two VMs | Ubuntu, its address from `ip a` | Ubuntu, same network |

Each container has its own network interface, IP address, files and processes,
so the two programs can reach each other only through the network. They share
the kernel of the host: that is the difference from two VMs.

## A. Two Ubuntu containers

All commands are run on the host, in the root of the repository.

### 1. Build the image and start both machines

```
docker build -t team12 -f docker/Dockerfile .
docker network create team-net
docker run -d --init --name server --hostname server --network team-net team12
docker run -d --init --name worker --hostname worker --network team-net team12
```

On `team-net` Docker resolves a container's name to its address, so `server`
works as a host name. `--init` gives each machine a process 1 that reaps
orphans, as `systemd` does on a real one.

### 2. Check the network

```
docker exec server ip -4 -br a
docker exec worker ip -4 -br a
docker exec server ping -c 2 worker
docker exec worker ping -c 2 server
```

In our run `server` was 172.28.0.2 and `worker` 172.28.0.3, with 0% packet loss
both ways. Docker may give other addresses.

### 3. Start the programs, each in its own terminal

```
docker exec -it server ./server 5000
docker exec -it worker ./worker server 5000
```

Expected: `server: listening on port 5000` in the first terminal,
`worker: connected to server:5000, K=1` in the second, and then
`server: worker 0 connected, K=1` in the first.

### 4. Submit a job from a third terminal

```
docker exec worker ./client server 5000 submit 'echo hello from $(hostname)' 10
docker exec worker ./client server 5000 status T12-1
docker exec worker ./client server 5000 fetch  T12-1
```

`fetch` prints `hello from worker`: the job ran on machine 2, and its output
came back through the server on machine 1.

### 5. Kill the server and lose nothing

```
docker exec worker ./client server 5000 submit "sleep 5; echo survived" 30
docker exec server pkill -KILL -x server
```

The worker sees EOF, kills its job and exits. Start both programs again as in
step 3. The server prints `replayed ... 1 requeued`, the job runs again from
the start, and `fetch` of its id prints `survived`.

### 6. Clean up

```
docker rm -f server worker
docker network rm team-net
```

`jobs.log` and `out/` live inside the `server` container: they survive
`kill -9` of the program, and are deleted together with the container. After a
change in the code, clean up and start again from step 1.

### Repeat the policy trace of the report

It needs a fresh server and one worker with K=1: steps 6, 1 and 3, then

```
docker exec worker ./docs/policy_trace.sh server 5000
```

and read the `server: dispatch` lines in the server's terminal (about 70 s).

### All 13 test rows

```
docker run --rm --init team12 ./tests/check.sh
```

## B. Two laptops or two VMs

The programs and the commands are the same; only the address changes.

1. Both machines must be on the same network. For VirtualBox VMs: *Settings →
   Network → Attached to: Bridged Adapter* on both, so that each gets its own
   address from the router. (With the default NAT they cannot see each other.)
2. On both: `sudo apt install build-essential`, clone the repository, `make`.
3. On both: `ip a`. Take the `inet` address that is not `127.0.0.1`.
4. From each machine `ping -c 2 <address of the other>`.
5. On machine 1: `./server 5000`.
6. On machine 2: `./worker <address of machine 1> 5000`.
7. On either: `./client <address of machine 1> 5000 submit "echo hello" 10`.

## If it does not connect

| What you see | Why | What to do |
|---|---|---|
| `worker: cannot connect to ...` | the server is not started, or the address is wrong | start the server first; check `ip a` and `ping` |
| `ping` works, the worker does not connect | a firewall on machine 1 | `sudo ufw allow 5000/tcp` |
| `ping` does not work between two VMs | the network is NAT | change it to Bridged |
| `bind: Address already in use` | another server already runs on this port | stop it, or use another port in all three programs |
| `docker: ... name "/server" is already in use` | containers from the last run | step 6, then step 1 |
