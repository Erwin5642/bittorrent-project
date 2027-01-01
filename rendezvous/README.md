# Servidor de rendezvous

Stores the public address of each Super Peer that registers and returns the addresses of other
Super Peers for the newcomer to use as `bootstrap`. A single C process with no dependencies.

## Protocolo

Text over TCP, **one connection = one command** (default port 7000):

| Command | Response |
|---|---|
| `REGISTER <port> [ip]` | `OK <ip>:<port>`, up to 3 `PEER <ip>:<port>` lines (the oldest, excluding itself), `END` |
| `UNREGISTER <port> [ip]` | `OK` |
| `LIST` | `PEER <ip>:<port>` for each registration, `END` |
| `PING` | `PONG` |
| `PUNCH <port> [ip]` | `OK <ip>:<port> <ext_ip>:<ext_port>`, one `NODE <ip>:<port> <ext_ip>:<ext_port>` line per other node, `END`. Like `REGISTER`, and also stores the connection's **external** address (where the NAT opened the mapping) for the app's hole punching |
| `WHOAMI` | `OK <ip>:<port>`: the external address (with port) the server sees for this connection |
| `PROBE <label>` | `OK <ip>:<port>`, one `PEER <label> <ip>:<port>` line per other label, `END` (used by `nat-probe.py`) |
| error | `ERR <reason>` |

The registered IP is the one the server sees on the connection; the port is the Super Peer's
listening port, reported by it. The optional `[ip]` overrides the IP seen (behind NAT or a proxy). `REGISTER`
also renews the registration: without renewal, it expires after the TTL (default 60 s).

## Script usage

```bash
rendezvous/rdv.sh 192.168.0.10:7000 register 5100   # OK 192.168.0.20:5100 / PEER ...
rendezvous/rdv.sh 192.168.0.10:7000 list
rendezvous/rdv.sh 192.168.0.10:7000 unregister 5100
```

Only needs bash (uses `/dev/tcp`). Output: the server response without `END`. Exit
code: `0` ok, `1` the server answered `ERR`, `2` wrong usage, `3` no connection or timeout.

## Running

```bash
make -C rendezvous && rendezvous/rendezvous -p 7000 -t 60 -v
```

Docker (use `--network host`: with the bridge network, a client on the same machine as the server
shows up with the Docker gateway IP instead of its own):

```bash
docker build -t bt-rendezvous rendezvous/
docker run --rm --network host bt-rendezvous                 # port 7000
docker run --rm -p 7000:7000 bt-rendezvous -t 120 -v         # without host network
```

## TCP hole punching test

`nat-probe.py` tells whether two machines behind NAT can open a direct TCP connection (needs only
Python 3). Each one runs, at the same time and with different labels:

```bash
python3 rendezvous/nat-probe.py <rendezvous-host:port> alice   # on one machine
python3 rendezvous/nat-probe.py <rendezvous-host:port> bob     # on the other
```

It picks a local port P and, always from it, discovers the external address the NAT assigned,
finds the other side's address and tries to connect to it while listening on P (simultaneous open). It prints
`PUNCH OK` on success. It also reports whether the NAT preserves or remaps the port and whether the external port
changed between queries.

## Deploying to AWS

`deploy.sh` and `aws-template.yaml` deploy the server to an EC2 instance (Amazon Linux 2023, `t3.micro`) with an **Elastic
IP**, image in ECR and logs in CloudWatch. Requires an authenticated `aws` CLI v2 and `docker`.

```bash
rendezvous/deploy.sh up        # ECR + image + CloudFormation stack; prints host:port
rendezvous/deploy.sh status    # address + PING to the server
rendezvous/deploy.sh logs      # recent log (CloudWatch)
rendezvous/deploy.sh update    # new image and container restart, without recreating the instance
rendezvous/deploy.sh destroy [--purge]
```

The printed address (`<elastic-ip>:7000`) is what goes in the app's Settings tab. Variables:
`AWS_REGION`, `STACK`, `PORT`, `TTL`, `ALLOWED_CIDR` (default `0.0.0.0/0`), `INSTANCE_TYPE`.

Design choices: EC2 with `--network host` (the server needs each Super Peer's real IP; NAT,
a proxy or Fargate without IP preservation would register the wrong address); an Elastic IP so the
address survives restarts; no SSH, access is through Session Manager (SSM); uses the region's
default VPC. The server keeps state in memory only: restarting the instance empties the
list until the apps renew (every 20 s). Note: the server has no authentication; anyone
who can reach the port can register addresses. Restrict it with `ALLOWED_CIDR` if possible.

## Limitations

Serves one connection at a time, with a 2 s timeout, and stores at most 256 registrations. The server
does not check whether the Super Peer is reachable: it only trusts the registration and the TTL.
