# Technical Report

A short account of what was built and how it was verified. The original course specification (in Portuguese) is in [`specification.pdf`](specification.pdf).

## 1. What was built

| Area | Implementation | Source |
| --- | --- | --- |
| Transport | TCP with POSIX sockets and threads; 99-byte frame header with `TransactionID`, timestamp, payload length and checksum | `src/common/protocol.c`, `src/common/network.c` |
| Files | Files split into chunks of up to 4 MiB, LZ4 compression, SHA-256 per file (`ObjectID`) and per chunk | `src/peer/file_pipeline.c`, `src/common/compression.c`, `src/peer/storage.c` |
| Transfer | Parallel chunk download, fallback to another replica when one fails, progress reporting | `src/peer/upload.c`, `src/peer/download.c`, `src/peer/replica.c` |
| Lookup | Chord DHT across Super Peers: `lookup`, `join`, `stabilize`, `notify`, `fix_fingers` | `src/superpeer/chord.c` |
| Membership | Gossip with heartbeat-based failure detection (`ALIVE` → `SUSPECT` → `FAILED`) | `src/superpeer/superpeer.c` |
| Coordination | Bully election; the coordinator is a role taken by one Super Peer, not a separate process | `src/superpeer/superpeer.c` |
| Consistency | State machine replication over an operation log; every write goes through 2PC; a lagging node catches up with Incremental State Transfer (IST) | `src/superpeer/smr.c`, `src/superpeer/metadata.c` |
| Cache | LFU cache for metadata lookups, invalidated when a record changes | `src/superpeer/lfu.c` |
| Client | One-shot commands (`--cmd`) and a session mode (`--interactive`, `--batch`) | `src/peer/peer.c`, `src/peer/session.c` |
| Tooling | Multi-machine test harness over ssh, terminal UI, end-user app with rendezvous server and TCP hole punching | `tests/cluster/`, `app/`, `rendezvous/` |

Metadata lives in in-memory hash tables replicated by SMR; there is no database.

## 2. How it was tested

### Unit tests (`make test`)

19 test binaries, 954 checks, all passing:

| Module | Checks | Module | Checks |
| --- | --- | --- | --- |
| node | 52 | chunk wire format | 31 |
| config | 86 | chunk service | 21 |
| superpeer | 109 | chord | 131 |
| metadata | 57 | chord ring | 15 |
| compression | 16 | SMR | 143 |
| file pipeline | 37 | 2PC | 58 |
| storage | 24 | IST | 45 |
| session | 22 | LFU | 33 |
| upload | 28 | network | 19 |
| download | 27 | | |

### Single-machine integration

| Harness | What it checks | Result |
| --- | --- | --- |
| `tests/checkpoints/c1` | TCP server, framing, `PING`/`JOIN`/`LEAVE`, 20 concurrent clients, rejection of an invalid header | 10/10 |
| `tests/checkpoints/c2` | Upload and download of a small, a 4 MiB, a 4 MiB + 1 B and a 10 MiB file, compared byte by byte; chunking, LZ4, SHA-256 | 8/8 |
| `tests/checkpoints/c3` | Chord successor and finger table, Gossip heartbeats, failure detection after timeout | 5/5 |
| `tests/checkpoints/c4` | Bully election and coordinator announcement, SMR operation log | 4/4 |
| `tests/checkpoints/c5` | 2PC `PREPARE` and `COMMIT`/`ABORT`, LFU cache, IST | 5/5 |
| `tests/e2e` | Three Super Peers, uploads, node crash and rejoin, IST, cache hit/miss, byte-by-byte download comparison | 13/13 |

### Distributed run (`tests/cluster/run.sh final`)

One phase per requirement of the specification. Reference run on 13/11/2026 with 5 Super Peers on 5 physical machines and 15 clients:

| Phase | Requirement | Result |
| --- | --- | --- |
| Boot of 5 Super Peers | Bully, Chord | PASS |
| Uploads A, B, C | SMR, 2PC, upload | PASS (same log and state on all 5 nodes) |
| Lookup of A by `ObjectID` | Chord | PASS |
| `kill -9` of one Super Peer | Gossip, failure detection | PASS |
| Uploads D, E with one participant down | 2PC | PASS |
| Crashed node comes back | IST | PASS (receives A–E) |
| Two lookups of A | LFU cache | PASS (miss, then hit) |
| Download of A on two machines | download | PASS (`sha256` matches) |
| 9 MiB file | chunks, compression | PASS (3 chunks, `sha256` matches) |
| Owner of A killed, A downloaded again | replication | PASS |

| Metric | Measured | Target |
| --- | --- | --- |
| Election at boot | 4.79 s | < 5 s |
| Failure detection (kill → `SUSPECT`) | 14.2 s | ~15 s (5 s heartbeat, 15 s timeout) |
| IST catch-up | 0.33 s | < 2 s |

The election margin is small: earlier runs with 3 Super Peers on 2 machines took 5.0–5.5 s, because the measurement includes process start-up. A load run with 60 persistent clients and 6 Super Peers on 2 machines finished with the same `LogIndex` (60) on every node. The cluster was run on lab machines in three different subnets, and the app was tested between machines in different countries behind NAT.

After the repository was reorganized (01/01/2027), the unit tests, all single-machine harnesses, and the `smoke` and `final` cluster scenarios were run again on a single host. All passed.

## 3. Known limitations

- The SMR operation log is in memory and capped at 256 entries, which limits what IST can rebuild.
- Chunk sends during upload have no timeout.
- The cluster harness and the app support at most 64 Super Peers per roster.
- The rendezvous server and the app tunnel have no authentication or encryption, and symmetric NAT prevents hole punching.
