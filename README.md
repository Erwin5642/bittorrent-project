# Hybrid BitTorrent P2P Network

![C](https://img.shields.io/badge/Language-C-blue.svg)
![Platform](https://img.shields.io/badge/Platform-Linux-lightgrey.svg)
![License](https://img.shields.io/badge/License-MIT-green.svg)

A peer-to-peer file-sharing network written in C, with client peers and a self-healing overlay of Super Peers. Files are split into compressed, hash-verified chunks, located through a Chord DHT, and their metadata stays consistent across Super Peers through replicated state, two-phase commit and state transfer, even while nodes crash and rejoin.

## Features

- **Chunked transfer:** files are split into chunks of up to 4 MiB, compressed with LZ4 and verified with SHA-256. Chunks download in parallel and switch to another replica when one fails.
- **Chord DHT:** objects are located by `ObjectID = SHA-256(file)`, with `join`, `stabilize`, `notify` and `fix_fingers`.
- **Gossip membership:** heartbeat-based failure detection (`ALIVE` → `SUSPECT` → `FAILED`).
- **Bully election:** one Super Peer is elected coordinator and replaced automatically when it fails.
- **Replicated metadata:** state machine replication over an operation log, with **2PC** for every write and **incremental state transfer (IST)** for nodes that fall behind.
- **LFU cache:** metadata lookups are cached, and entries are invalidated when a record changes.
- **Framed TCP protocol:** a 99-byte header with transaction ID, timestamp, payload length and checksum.
- **Multi-machine test harness:** starts Super Peers and clients over ssh, injects `kill -9` failures, inspects the ring, election and replicated state, and reports timing metrics. It also has a terminal UI.
- **End-user app:** a terminal app that runs a Super Peer and a client on each machine. It finds other nodes through a rendezvous server and connects machines behind NAT with TCP hole punching.

## Tech stack

| Layer | Tools |
| --- | --- |
| Core network (Super Peer, client) | C, POSIX sockets and threads, OpenSSL `libcrypto` (SHA-256), zlib, LZ4, GNU Make |
| Rendezvous server | C (no dependencies), Docker, AWS CloudFormation (EC2, ECR, CloudWatch) |
| App and harness UI | Python 3, [Textual](https://textual.textualize.io/) |
| Test harnesses | Bash, ssh, tmux (optional) |
| CI | GitHub Actions (build, unit tests, markdown lint) |

## Project structure

```text
.
├── src/
│   ├── common/        # protocol, framing, networking, node identity, config, compression
│   ├── peer/          # client: upload, download, chunking, replicas, storage, session mode
│   └── superpeer/     # Chord, gossip, Bully, SMR/2PC/IST, metadata, LFU cache
├── include/           # public headers, mirroring src/
├── config/            # sample node configurations
├── app/               # end-user terminal app (Super Peer + client per machine, NAT tunnel)
├── rendezvous/        # rendezvous server, CLI helper, NAT probe, AWS deployment
├── tests/
│   ├── unit/          # unit tests (make test)
│   ├── checkpoints/   # single-machine acceptance scripts, one per feature set
│   ├── e2e/           # single-machine end-to-end scenario
│   ├── cluster/       # multi-machine harness, scenarios and TUI
│   └── shared/        # shared harness helpers, configs and test fixtures
├── docs/
│   ├── REPORT.md      # what was built and how it was tested
│   └── specification.pdf
└── Makefile
```

## Getting started

### Prerequisites

Linux x86-64, `gcc`, `make`, and the OpenSSL, zlib and LZ4 development headers. Python 3 is also required for the app, the harness UI and the test fixtures.

```bash
# Debian / Ubuntu
sudo apt install build-essential libssl-dev zlib1g-dev liblz4-dev python3 python3-venv

# Fedora
sudo dnf install gcc make openssl-devel zlib-ng-compat-devel lz4-devel python3
```

### Build and test

```bash
make          # builds bin/superpeer, bin/client (and bin/node, used by the harnesses)
make test     # runs the unit tests; every binary ends with "testes ok"
```

### Run a local network

Start two Super Peers. The second one joins the overlay through the first:

```bash
./bin/superpeer config/sp1.conf     # listens on 127.0.0.1:8001
./bin/superpeer config/sp2.conf     # listens on 127.0.0.1:8002, bootstraps from 8001
```

From another terminal, upload a file through one Super Peer and download it through the other:

```bash
./bin/client --cmd upload   --file report.pdf --host 127.0.0.1 --port 8001
./bin/client --cmd download --name report.pdf --output copy.pdf --host 127.0.0.1 --port 8002
./bin/client --cmd state    --host 127.0.0.1 --port 8002     # LogIndex, objects, cache stats
./bin/client --interactive  --host 127.0.0.1 --port 8001     # session: upload, download, lookup, put, state, ...
```

A `.conf` file has four keys: `ip`, `port`, `type` and `bootstrap`. Run `./bin/client` with no arguments to list its commands. Chunks are stored under `storage/`, relative to the working directory.

### Test scenarios

```bash
tests/e2e/run.sh                 # 3 Super Peers: uploads, crash and rejoin, IST, cache, byte-by-byte download check
tests/e2e/watch.sh               # the same scenario in tmux panes
tests/checkpoints/c2/run.sh      # c1/demo.sh, c2 … c5: one acceptance script per feature set
```

### Multi-machine cluster

The harness reads a list of machines from `tests/cluster/cluster.conf`. By default it starts 3 Super Peers and 30 clients on each machine. A `host <name> local` line runs everything on the current machine, with no ssh. See [`tests/cluster/README.md`](tests/cluster/README.md) for details.

```bash
cp tests/cluster/cluster.conf.example tests/cluster/cluster.conf   # edit hosts and users
tests/cluster/cluster.sh copy-keys && tests/cluster/cluster.sh check
tests/cluster/cluster.sh deploy
tests/cluster/run.sh smoke       # one upload and one download across machines
tests/cluster/run.sh final       # one phase per requirement; writes tests/cluster/out/relatorio.md
tests/cluster/run.sh carga       # every client uploading and downloading at once
tests/cluster/tui/run.sh         # terminal UI on top of the harness
```

Useful variables: `CLUSTER_CONF` (alternative config file), `CLUSTER_KEEP=1` (keep the cluster running after a scenario) and `WAVE=<n>` (limit how many clients act at once in `carga`).

### End-user app

```bash
make -C rendezvous && rendezvous/rendezvous -p 7000 -t 60 -v   # on a reachable host
make && app/run.sh                                             # on each user machine
```

The app creates `app/.venv` on its first run. Enter the rendezvous address in the *Configuração* tab. `rendezvous/deploy.sh up` deploys the server to an AWS EC2 instance. The app reads two optional variables: `BT_BIN_DIR` (default `bin/`) and `BT_DATA_DIR` (default `app/data/`). See [`app/README.md`](app/README.md) and [`rendezvous/README.md`](rendezvous/README.md).

## Results

All 19 unit test binaries pass, as do the single-machine harnesses and the multi-machine `final` scenario. The reference run of `final` used 5 Super Peers on 5 machines: election took 4.8 s, failure detection 14.2 s and IST catch-up 0.33 s. A load run with 60 concurrent clients ended with the same replicated state on every node. Full details are in [`docs/REPORT.md`](docs/REPORT.md).

Known limitations:

- The operation log is in memory and capped at 256 entries.
- Chunk uploads have no timeout.
- The app tunnel and the rendezvous server are neither authenticated nor encrypted.

## Context

This is a finished academic project, built for the Distributed Programming course (Programação Distribuída) of the Computer Science program at UEMS (Universidade Estadual de Mato Grosso do Sul) in 2026. Some log messages and component READMEs are in Portuguese.

**Authors:** Joao Vitor Antunes da Silva and Guilherme Zanan Piveta.

## License

Released under the [MIT License](LICENSE).
