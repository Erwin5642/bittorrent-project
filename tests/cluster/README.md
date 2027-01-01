# Distributed harness

Starts Super Peers and clients on several machines over ssh, from a configuration
file, and runs the demonstration scenarios of the complete system.

Clients **do not exit after one command**: each one is a
`bin/client --interactive` that stays open until it receives `quit`, and accepts commands
in interactive or batch mode.

## Requirements

- On the operator machine: `bash` 5, `ssh`, `tar`, `tmux` (only for the TUI) and, to copy
  the keys, `ssh-copy-id` and `sshpass`.
- On each machine: `gcc`, `make`, `libssl`, `liblz4`, `zlib`, `stdbuf`, `setsid` (`check`
  verifies them). Linux x86-64, as the spec requires.
- The machines can reach each other on the same network, and the Super Peer ports are open.

## Getting started

```bash
cp tests/cluster/cluster.conf.example tests/cluster/cluster.conf   # adjust hosts and users
tests/cluster/cluster.sh list          # check the generated topology
tests/cluster/cluster.sh copy-keys     # copy the ssh key (asks for the password, does not store it)
tests/cluster/cluster.sh check         # ssh, compiler, libraries, clock, ports
tests/cluster/cluster.sh deploy        # send the code, build and send the test files
tests/cluster/run.sh smoke             # check network, ssh and roster
tests/cluster/watch.sh final           # final scenario with tmux panes
```

`copy-keys` generates `~/.ssh/id_ed25519` if there is no key, asks for the password once
(or uses `$SSHPASS`) and runs `ssh-copy-id` on the machines where the key does not work
yet. Use `--per-host` if each machine has its own password. The password is never
written to a file.

## `cluster.conf`

Each `host` generates its own Super Peers and clients. The defaults are
**3 Super Peers and 30 clients per machine**:

```text
set sp_per_host      3
set clients_per_host 30
set sp_port_base     5100        # SP k (global) uses port base+k
set client_port_base 9000
host m1  user@192.168.18.11
host m2  user@192.168.18.12
host m3  user@lab-pc3.local  ip=192.168.18.13  sps=2  clients=10
host m4  user@192.168.18.14  sp_ports=5201,5202,5203
```

Names are global (`SP1`…`SPn`, `C1`…`Cm`). Ports come from the file: from the base,
from `sp_ports=` or from standalone `node` lines. The Super Peer roster and each client's
`.conf` are **generated** in `tests/cluster/out/stage/<host>/` and sent to the
machines; nobody edits those files. Details of each directive are in
`cluster.conf.example`.

Limits enforced by `check` and by the file parser:

- Super Peer ports are unique across the whole cluster, even on different machines:
  the roster identifies the node by port only (`node_roster_load`).
- At most 64 Super Peers (the roster parser limit), i.e. about 21 machines with 3 each.
- The roster's `ip` column is the IP the other machines use. Set `ip=` when the ssh
  target name does not resolve to it.

## Commands

| Command | Effect |
| --- | --- |
| `list`, `check`, `net` | Topology, machine diagnostics and TCP reachability to each Super Peer |
| `sync`, `build`, `fixtures`, `deploy` | Code, build and test files on the machines |
| `up [--clients] [--keep]` | Resets the state, starts the Super Peers (and the clients) |
| `down` | Closes clients and Super Peers, stops the log mirrors |
| `status [--clients]` | State of each process |
| `kill`, `stop`, `start`, `restart <name>` | Fault injection and recovery (`kill` is `kill -9`) |
| `client start\|stop\|status` | Starts and closes persistent clients |
| `client do <name> <command...>` | Sends, waits for `[done]` and shows the output |
| `client send <name> <command...>` / `client wait <name> <N>` | Send without waiting, and wait for command `N` |
| `client batch <name> <file>` | Sends a file of commands |
| `client attach <name>` | Types directly into the client session |
| `console` | Interactive loop |
| `watch [scenario\|--console]` | tmux panes |
| `run <scenario>` | Runs `scenarios/<scenario>.sh` |
| `exec <host> <cmd...>`, `logs <name>`, `clean [--data]` | Debugging and cleanup |
| `overview`, `members`, `chord`, `coordinator`, `state`, `metadata`, `lookup`, `events` | Super Peer inspection (below) |

## Super Peer inspection

These commands show the internal state of the Super Peers. None of them touches the node code:
they read the mirrored logs in `tests/cluster/logs` and, for `state` and `lookup`, query
the live Super Peer (`GET_STATE` and `LOOKUP`). Super Peer names are optional; without
them, all apply.

| Command | What it shows | Source |
| --- | --- | --- |
| `overview [SP...]` | One line per Super Peer: process alive or not, NodeID, successor, coordinator, last `LogIndex` and ALIVE/SUSPECT/FAILED members | logs and ssh |
| `members [SP...]` | Observer x member matrix with what each Super Peer's table says about each one | logs |
| `chord [SP...] [--fingers]` | Ring by NodeID, the successor each node reports against the expected one (`ok` or `DIVERGES`) and, with `--fingers`, the finger table in ranges | logs |
| `coordinator [SP...]` | Who each Super Peer recognizes as coordinator, how many elections it saw and whether they all agree | logs |
| `state [SP...] [--files]` | `LogIndex`, objects and LFU cache metrics of each Super Peer, with a divergence warning. `--files` adds the file x version matrix | live |
| `metadata [filter]` | File, size, ObjectID and chunks, and in which logs the record appeared | logs |
| `lookup <name\|object-id> [SP]` | Chord path to the object's owner, with the Super Peer names. By name, the ObjectID comes from the metadata logs | live |
| `events <SP> [cat] [N]` | Last N events. `cat`: `membership`, `election`, `chord`, `2pc`, `ist`, `lfu`, `log`, `metadata`, `all` or a regex. Without `cat`, hides HEARTBEAT, GOSSIP, PING and finger | logs |

```text
tests/cluster/cluster.sh overview
tests/cluster/cluster.sh state --files
tests/cluster/cluster.sh chord --fingers SP1
tests/cluster/cluster.sh events SP3 election
tests/cluster/cluster.sh lookup document_a.pdf SP2
```

Limits of what the Super Peer logs today:

- **Membership.** The member table only goes to the log at startup and on each handled
  `JOIN`, so only the bootstrap Super Peer shows the full table. After startup,
  `members` tracks `SUSPECT` and `FAILED` transitions, not gossip updates.
  `-` in the matrix means that node never printed the member.
- **Chord.** The predecessor is not logged. The successor and the finger table are the last
  values printed; entries that never changed do not appear.
- **Chunks and replicas.** They live in the `peer`, not in the Super Peer. `metadata` shows
  only what the Super Peer recorded at `UPLOAD` time.

## Client commands

The same ones in interactive mode (`bin/client --interactive`), in batch mode
(`bin/client --batch file`, `-` reads from stdin; `--keep-going` does not stop at the first
error) and in the files under `batch/`:

```text
upload <file>                download <name> <output>
lookup <name|object-id>     put <name> <value...>
state [host port]           ping|join|leave [host port]
sleep <seconds>             help | quit
```

Blank lines and lines starting with `#` are ignored; double quotes group an argument
with spaces. The session has a single NodeID and writes these markers to its output:

```text
[ready]            session ready
[done N rc=R]      end of command N with code R (this is what the harness waits for)
[bye]              session closed
```

Each client runs inside `run/<name>/` on its machine, so the test files are in
`../files/` (for example `upload ../files/document_a.pdf`).

## Console

```text
cluster> C1 upload ../files/document_a.pdf     # sends to C1 and shows the output and rc
cluster> C1,C5 state                            # several clients at once
cluster> @SP2 kill                              # kill -9 of Super Peer SP2 (also stop, start)
cluster> status
```

Any `cluster.sh` command works in the console. Ctrl-D exits without bringing the cluster down.

## Scenarios

| Scenario | What it does |
| --- | --- |
| `smoke` | Starts everything, one upload, one download on another machine and checks the `LogIndex` |
| `final` | Full script, one phase per specification requirement (below) |
| `load` | All clients at once: each uploads a file and downloads the next one's. `WAVE=<n>` limits how many act at a time |

Phases of `final`: Bully and Chord at boot, SMR and 2PC (uploads A, B, C), lookup by
ObjectID, Gossip and detection (`kill -9`), 2PC with a participant down (D, E), IST on
return, LFU cache, download with `sha256` checked on two machines, chunks and compression
(9 MiB file) and replica (takes down A's owner and downloads again).

When it finishes, `run.sh` writes `tests/cluster/out/report.md` (phases, timing metrics and
log paths) and brings the cluster down. `CLUSTER_KEEP=1` leaves everything running.

## Logs

Each remote process writes to `run/<name>/proc.log`. One mirror per machine reads all
those logs (`ssh tail -F`), stamps each line with **the operator machine's clock**
(the spec assumes independent clocks) and writes it to `tests/cluster/logs/<name>.<life>.log`.
`<name>.log` points to the most recent life, and a new life starts when the process is
restarted.

## Notes

- The remote machine's `ssh` may print noise before the command (`.bashrc`, `motd`). The
  harness discards everything up to a marker, so this is harmless.
- An `upload` made after a `kill -9` and before the failure is detected (about 15 s) may be
  rejected by 2PC. The scenarios wait for `SUSPECT`/`FAILED` before uploading.
- To rehearse without a network, use `host m1 local`: it runs in the same checkout, without ssh.

## TUI (Textual)

`tests/cluster/tui/run.sh` opens a terminal interface on top of `cluster.sh` (on first
run it creates `tui/.venv` and installs `textual`; network access required). `F1` and `F2` switch views:

- **Client (F1)**: a traditional BitTorrent application. Pick a client (`C1`…) and use
  upload (file picker over `out/files`), download, lookup, store value, ping/join/leave,
  the transfers table, command output, a free command line and node metrics
  (`state`, with optional auto-refresh).
- **Management (F2)**: Configuration tab (edits the defaults, machines and standalone entries of `cluster.conf`;
  "Save" validates with `cluster.sh list`, keeps `cluster.conf.bak` and only then writes; starting or
  deploying with unsaved changes is blocked), Cluster tab (start/stop, deploy, check, net, kill/stop/start/restart),
  Metrics (overview, membership, Chord, coordinator, LFU, metadata, lookup, events),
  Tests (runs `scenarios/*.sh` and shows the report), Commands (shell on any machine
  via `exec`) and Logs (follows a process's mirrored log).

To point at another script (for tests), use `CLUSTER_SH=/path/cluster.sh`.
