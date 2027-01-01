#!/usr/bin/env python3
"""TCP hole punching test between two machines, using the rendezvous server.

Each machine runs the script at the same time with a different label:

    python3 nat-probe.py 13.184.245.205:7000 alice
    python3 nat-probe.py 13.184.245.205:7000 bob

How it works: the script picks a local port P and, ALWAYS from that port, (1) asks the
rendezvous which external address the NAT gave P, (2) discovers the other side's external address
and (3) tries to connect to it from P, while listening on P. Both sides doing this at the
same time is the TCP "simultaneous open". Uses only the Python 3 standard library.

Output: "PUNCH OK" if a direct TCP connection was opened and both ends exchanged a message.
Exit code: 0 ok, 1 failed, 2 wrong usage.
"""

from __future__ import annotations

import argparse
import errno
import socket
import sys
import threading
import time


def make_socket(port: int = 0) -> socket.socket:
    """TCP socket that can share the local port (listening + outgoing connections)."""
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    if hasattr(socket, "SO_REUSEPORT"):
        s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEPORT, 1)
    s.bind(("0.0.0.0", port))
    return s


def ask_rendezvous(server: tuple[str, int], port: int, line: str, timeout: float = 5.0) -> list[str]:
    """Sends a command to the rendezvous FROM local port `port` and returns the lines up to END."""
    s = make_socket(port)
    s.settimeout(timeout)
    try:
        s.connect(server)
        s.sendall((line + "\n").encode())
        buf = b""
        while b"END\n" not in buf and not buf.startswith(b"ERR") and not buf.startswith(b"PONG"):
            chunk = s.recv(4096)
            if not chunk:
                break
            buf += chunk
        return [l for l in buf.decode(errors="replace").splitlines() if l and l != "END"]
    finally:
        s.close()


def parse_addr(text: str) -> tuple[str, int]:
    host, _, port = text.rpartition(":")
    return host, int(port)


def log(msg: str) -> None:
    print(f"{time.strftime('%H:%M:%S')} {msg}", flush=True)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("rendezvous", help="host:port of the rendezvous server")
    ap.add_argument("label", help="name of this machine (different on each end)")
    ap.add_argument("--timeout", type=float, default=90, help="seconds before giving up (default 90)")
    ap.add_argument("--local-port", type=int, default=0, help="local port P (default: a free one)")
    args = ap.parse_args()
    try:
        server = parse_addr(args.rendezvous)
        server = (socket.gethostbyname(server[0]), server[1])
    except (ValueError, OSError) as exc:
        print(f"invalid rendezvous: {exc}", file=sys.stderr)
        return 2

    # Reserves port P and listens on it: the other side's SYN may arrive before ours.
    listener = make_socket(args.local_port)
    listener.listen(8)
    port = listener.getsockname()[1]
    log(f"local port P = {port}")

    done = threading.Event()
    result: dict = {}

    def finish(conn: socket.socket, how: str) -> None:
        if done.is_set():
            conn.close()
            return
        result["conn"], result["how"] = conn, how
        done.set()

    def accept_loop() -> None:
        listener.settimeout(0.5)
        while not done.is_set():
            try:
                conn, addr = listener.accept()
            except (socket.timeout, OSError):
                continue
            log(f"connection ACCEPTED from {addr[0]}:{addr[1]}")
            finish(conn, f"accepted from {addr[0]}:{addr[1]}")

    def connect_loop(peer: tuple[str, int]) -> None:
        attempts = 0
        while not done.is_set():
            attempts += 1
            s = make_socket(port)
            s.settimeout(2.0)
            try:
                s.connect(peer)
            except OSError as exc:
                s.close()
                result["last_error"] = errno.errorcode.get(exc.errno or 0, str(exc))
                time.sleep(0.3)
                continue
            log(f"connection OPENED to {peer[0]}:{peer[1]} (attempt {attempts})")
            finish(s, f"opened to {peer[0]}:{peer[1]} on attempt {attempts}")
            return
        result["attempts"] = attempts

    threading.Thread(target=accept_loop, daemon=True).start()

    my_external: str | None = None
    punching: set[tuple[str, int]] = set()
    deadline = time.time() + args.timeout
    while not done.is_set() and time.time() < deadline:
        try:
            lines = ask_rendezvous(server, port, f"PROBE {args.label}")
        except OSError as exc:
            log(f"rendezvous unreachable: {exc}")
            time.sleep(2)
            continue
        if not lines or not lines[0].startswith("OK "):
            log(f"unexpected rendezvous response: {lines}")
            time.sleep(2)
            continue
        external = lines[0][3:]
        if external != my_external:
            if my_external:
                log(f"WARNING: the external port changed between queries ({my_external} -> {external}); "
                    "the NAT does not keep the mapping for P (bad for punching)")
            my_external = external
            _, ext_port = parse_addr(external)
            log(f"external address of P: {external}  ("
                + ("the NAT PRESERVES the port" if ext_port == port else "the NAT REMAPS the port") + ")")
        for l in lines[1:]:
            parts = l.split()
            if len(parts) == 3 and parts[0] == "PEER":
                peer = parse_addr(parts[2])
                if peer not in punching:
                    punching.add(peer)
                    log(f"peer '{parts[1]}' at {parts[2]}: trying to connect from P")
                    threading.Thread(target=connect_loop, args=(peer,), daemon=True).start()
        if not punching:
            log("waiting for the other side to run the script…")
        done.wait(2.0)

    conn = result.get("conn")
    if conn is None:
        done.set()
        log(f"FAILED after {args.timeout:.0f} s. Last connection error: {result.get('last_error', 'none')}")
        log("Possible causes: the other side did not run at the same time, symmetric NAT, or the NAT blocks inbound TCP.")
        return 1

    try:
        conn.settimeout(5)
        conn.sendall(f"HELLO {args.label}\n".encode())
        data = conn.recv(256).decode(errors="replace").strip()
        log(f"PUNCH OK: direct TCP connection {result['how']}; the other side said: {data!r}")
        return 0
    except OSError as exc:
        log(f"the connection opened but the message exchange failed: {exc}")
        return 1
    finally:
        conn.close()


if __name__ == "__main__":
    sys.exit(main())
