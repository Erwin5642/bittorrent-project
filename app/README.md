# BitTorrent App (final client)

Terminal UI (Textual) that runs **one Super Peer and one client** on this machine.

```bash
make                 # at the root: builds bin/superpeer and bin/client
app/run.sh           # creates app/.venv on the first run (needs network access)
```

## What happens on startup

1. Reads `app/data/config.json` (rendezvous, ports, announced IP).
2. Runs `rendezvous/rdv.sh <server> register <SP-port>`: the server stores the public address
   and returns up to 3 other Super Peers.
3. Brings up the **tunnel** (TCP hole punching, `app/tunnel.py`) and waits for the connection to one of the returned
   Super Peers to open (up to 45 s). With no tunnel, nothing is started (to avoid creating a separate network).
4. Writes `app/data/superpeer/sp.conf`: `ip=` is the public IP returned; `bootstrap=` only appears
   if the server returned any Super Peer.
   **Without a configured rendezvous, or if it does not respond, nothing is started**: the app opens the
   Settings tab with the reason.
5. Starts the Super Peer and the client (`bin/client --interactive`, talking to the local Super Peer).
6. Renews the registration every 20 s. On exit (`Ctrl+Q`), it runs `unregister` and stops the processes.

## How the tunnel works (without changing the Super Peer code)

The Super Peer only speaks TCP to loopback addresses. Each node has a **virtual address** `127.x.y.z`
derived from its id (`ip:port` on the rendezvous), identical on every machine; this is the `ip=` in
`sp.conf` and what the Super Peers advertise to each other. For each other Super Peer, the app listens on
`127.x.y.z:<its port>` and carries the connections over **one** direct TCP connection opened by hole punching:
both ends connect to each other at the same time, always from the same local port (the "tunnel
port", also used to talk to the rendezvous, `PUNCH` command). On the other side, the app delivers to
`127.0.0.1:<the Super Peer's own port>`; any other port is refused. Events go to `app/data/tunnel.log`.

Limitations: no encryption or authentication (the traffic was already plain TCP); symmetric NAT prevents punching (in that
case use a VPN or a relay); Linux only (uses several loopback addresses); **the Super Peer port must be
different on each machine** (the Super Peer listens on `0.0.0.0` and would occupy the virtual address of whoever uses the
same port); the app must be open on both ends.

## Tabs

- **Client**: upload of a file or **folder** (file and folder picker; a folder is zipped into
  `<folder>.zip` in `app/data/client/uploads/`, sent as a regular file, and the temporary zip is deleted;
  symbolic links and unreadable files are skipped and listed in the "Output" panel), download (to `app/data/client/downloads/`),
  lookup, store value, free-form command line, operations table and node metrics (`state`).
  During a download, the status column shows a progress bar (`████░░░░ 40%`), fed by the
  `Transfer <name> PROGRESS <chunks done> <total>` lines the client emits every 1% of chunks.
- **Super Peer**: live state, filterable log, restart/stop/start, re-register, and list
  the rendezvous Super Peers. Only shows this machine's Super Peer.
- **Settings**: rendezvous address, ports (Super Peer, client and tunnel), announced IP, test the server and restart the node.

Variables: `BT_BIN_DIR` (default `bin/`) and `BT_DATA_DIR` (default `app/data/`).
