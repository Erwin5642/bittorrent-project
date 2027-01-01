"""TCP tunnel between Super Peers behind NAT (hole punching), without changing the Super Peer code.

Idea: the Super Peer only speaks TCP to loopback addresses. For every other Super Peer known to
the rendezvous, this module:

  1. listens on 127.x.y.z:<remote SP port>, where 127.x.y.z is that node's VIRTUAL address
     (derived from its id, identical on every machine, because it is the ip= the node advertises);
  2. opens ONE direct TCP connection to its machine via hole punching (simultaneous open): both
     ends connect to each other at the same time, always from the SAME local port P, which is
     also the port used to talk to the rendezvous (so the NAT uses the same mapping);
  3. multiplexes over that connection every connection the Super Peer opens to the remote node.

On the other side, each open request becomes a connection to 127.0.0.1:<the local SP's own port>.
Only that port is accepted (otherwise the machine would become a relay to any local service).

Limitations: no encryption or authentication (the traffic was already plain TCP); symmetric NAT
prevents punching; the remote Super Peer's port cannot equal the local one (the SP listens on
0.0.0.0 and would occupy the virtual address).
"""

from __future__ import annotations

import asyncio
import hashlib
import os
import random
import socket
import struct
import time
from dataclasses import dataclass, field
from typing import Callable

T_HELLO, T_OPEN, T_DATA, T_CLOSE, T_PING, T_RESET = 1, 2, 3, 4, 5, 6
# T_CLOSE = end of ONE direction (half-close); T_RESET = aborts the stream in both
_HDR = struct.Struct("!BII")  # type, stream, payload size
MAX_PAYLOAD = 64 * 1024
CHUNK = 16 * 1024
PUNCH_INTERVAL = 3.0       # renews the registration and reads the other nodes
KEEPALIVE = 15.0
DEAD_AFTER = 60.0
LOCAL_WAIT = 20.0          # how long the SP waits for the tunnel before its connection is closed


def vip(node_id: str) -> str:
    """Virtual address of a node: stable 127.x.y.z derived from the id (`ip:port`)."""
    h = hashlib.sha256(node_id.encode()).digest()
    return f"127.{1 + h[0] % 253}.{h[1]}.{1 + h[2] % 254}"


def split_id(node_id: str) -> tuple[str, int]:
    ip, _, port = node_id.rpartition(":")
    return ip, int(port)


def split_addr(text: str) -> tuple[str, int]:
    return split_id(text)


def make_socket(port: int = 0) -> socket.socket:
    """Non-blocking TCP socket that shares the local port (listening + outgoing connections)."""
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    if hasattr(socket, "SO_REUSEPORT"):
        s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEPORT, 1)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_KEEPALIVE, 1)
    s.bind(("0.0.0.0", port))
    s.setblocking(False)
    return s


class Stream:
    """One Super Peer connection carried by the tunnel. Each direction ends separately."""

    def __init__(self, writer: asyncio.StreamWriter) -> None:
        self.writer = writer
        self.sent_close = False   # we read EOF on the local side and notified the other side
        self.got_close = False    # the other side finished its direction


class Link:
    """Punched TCP connection to a node, multiplexing the Super Peer streams."""

    def __init__(self, tunnel: "Tunnel", node: "Node", reader: asyncio.StreamReader,
                 writer: asyncio.StreamWriter, key: bytes, low: bool) -> None:
        self.tunnel, self.node, self.reader, self.writer, self.key = tunnel, node, reader, writer, key
        self.streams: dict[int, Stream] = {}
        self.closed = asyncio.Event()
        self.last_rx = time.monotonic()
        self._next = 2 if low else 1   # even ids for the lower id, odd for the other: no collisions

    @property
    def alive(self) -> bool:
        return not self.closed.is_set()

    async def send(self, typ: int, sid: int, payload: bytes = b"") -> None:
        if self.closed.is_set():
            raise ConnectionError("tunnel closed")
        self.writer.write(_HDR.pack(typ, sid, len(payload)) + payload)
        await self.writer.drain()

    async def open_stream(self, port: int, reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> None:
        """Binds a local Super Peer connection to a new stream in the tunnel."""
        sid, self._next = self._next, self._next + 2
        self.streams[sid] = Stream(writer)
        try:
            await self.send(T_OPEN, sid, struct.pack("!H", port))
        except (ConnectionError, OSError):
            await self._drop(sid)
            return
        await self._pump_local(sid, reader)

    async def _pump_local(self, sid: int, reader: asyncio.StreamReader) -> None:
        """Local side -> tunnel. Local EOF becomes a half-close; an error becomes a reset."""
        try:
            while True:
                data = await reader.read(CHUNK)
                if not data:
                    break
                await self.send(T_DATA, sid, data)
        except (ConnectionError, OSError):
            await self._reset(sid)
            return
        st = self.streams.get(sid)
        if st is None:
            return
        st.sent_close = True
        try:
            await self.send(T_CLOSE, sid)
        except (ConnectionError, OSError):
            await self._drop(sid)
            return
        await self._maybe_finish(sid)

    async def _maybe_finish(self, sid: int) -> None:
        st = self.streams.get(sid)
        if st and st.sent_close and st.got_close:
            await self._drop(sid)

    async def _drop(self, sid: int) -> None:
        """Discards the stream locally (without notifying the other side)."""
        st = self.streams.pop(sid, None)
        if st:
            try:
                st.writer.close()
            except OSError:
                pass

    async def _reset(self, sid: int) -> None:
        """Aborts the stream on both ends."""
        if sid in self.streams:
            await self._drop(sid)
            if self.alive:
                try:
                    await self.send(T_RESET, sid)
                except (ConnectionError, OSError):
                    pass

    async def run(self) -> None:
        """Reads frames until the connection drops."""
        tasks = [asyncio.create_task(self._keepalive())]
        try:
            while True:
                hdr = await self.reader.readexactly(_HDR.size)
                typ, sid, ln = _HDR.unpack(hdr)
                if ln > MAX_PAYLOAD:
                    break
                payload = await self.reader.readexactly(ln) if ln else b""
                self.last_rx = time.monotonic()
                if typ == T_OPEN:
                    await self._on_open(sid, payload)
                elif typ == T_DATA:
                    st = self.streams.get(sid)
                    if st is not None:
                        try:
                            st.writer.write(payload)
                            await st.writer.drain()
                        except (ConnectionError, OSError):
                            await self._reset(sid)
                elif typ == T_CLOSE:
                    st = self.streams.get(sid)
                    if st is not None:
                        st.got_close = True
                        try:
                            if st.writer.can_write_eof():
                                st.writer.write_eof()
                        except (ConnectionError, OSError):
                            await self._reset(sid)
                            continue
                        await self._maybe_finish(sid)
                elif typ == T_RESET:
                    await self._drop(sid)
        except (asyncio.IncompleteReadError, ConnectionError, OSError):
            pass
        finally:
            for t in tasks:
                t.cancel()
            await self.close()

    async def _on_open(self, sid: int, payload: bytes) -> None:
        port = struct.unpack("!H", payload[:2])[0] if len(payload) >= 2 else 0
        if port != self.tunnel.allowed_port:
            await self.send(T_RESET, sid)
            return
        try:
            r, w = await asyncio.wait_for(asyncio.open_connection("127.0.0.1", port), 5)
        except (OSError, asyncio.TimeoutError):
            await self.send(T_RESET, sid)
            return
        self.streams[sid] = Stream(w)
        asyncio.create_task(self._pump_local(sid, r))

    async def _keepalive(self) -> None:
        while True:
            await asyncio.sleep(KEEPALIVE)
            if time.monotonic() - self.last_rx > DEAD_AFTER:
                await self.close()
                return
            try:
                await self.send(T_PING, 0)
            except (ConnectionError, OSError):
                return

    async def close(self) -> None:
        if self.closed.is_set():
            return
        self.closed.set()
        for sid in list(self.streams):
            await self._drop(sid)
        try:
            self.writer.close()
        except OSError:
            pass


@dataclass
class Node:
    id: str
    ip: str                       # virtual address (127.x.y.z)
    port: int                     # its Super Peer port
    obs: tuple[str, int] | None = None   # external address (where to punch), from the rendezvous
    link: Link | None = None
    server: asyncio.AbstractServer | None = None
    task: asyncio.Task | None = None
    link_up: asyncio.Event = field(default_factory=asyncio.Event)
    error: str = ""


class Tunnel:
    def __init__(self, rendezvous: str, punch_port: int, sp_port: int, announce_ip: str = "",
                 on_event: Callable[[str], None] | None = None) -> None:
        self.rendezvous = rendezvous
        self.punch_port = punch_port
        self.sp_port = sp_port
        self.allowed_port = sp_port
        self.announce_ip = announce_ip
        self.me: str | None = None
        self.nodes: dict[str, Node] = {}
        self._event = on_event or (lambda m: None)
        self._listener: socket.socket | None = None
        self._server: asyncio.AbstractServer | None = None
        self._punch_task: asyncio.Task | None = None
        self._rdv: tuple[str, int] | None = None
        self._running = False
        self._last_punch_err = ""

    def event(self, msg: str) -> None:
        self._event(msg)

    # --- lifecycle -----------------------------------------------------

    async def start(self) -> str | None:
        """Starts the tunnel. Returns an error message, or None on success."""
        host, port = split_addr(self.rendezvous)
        loop = asyncio.get_running_loop()
        try:
            self._rdv = (socket.gethostbyname(host), port)
            self._listener = make_socket(self.punch_port)
            self._listener.listen(16)
        except OSError as exc:
            return f"punching port {self.punch_port}: {exc}"
        self._server = await asyncio.start_server(self._on_incoming, sock=self._listener)
        self._running = True
        err = await self._punch_once()
        if err:
            await self.stop()
            return err
        self._punch_task = loop.create_task(self._punch_loop())
        return None

    async def stop(self) -> None:
        self._running = False
        if self._punch_task:
            self._punch_task.cancel()
        for node in self.nodes.values():
            if node.task:
                node.task.cancel()
            if node.server:
                node.server.close()
            if node.link:
                await node.link.close()
        if self._server:
            self._server.close()
        elif self._listener:
            self._listener.close()
        self.nodes.clear()
        self._server = self._listener = None

    # --- rendezvous (from port P) --------------------------------------

    async def _punch_once(self) -> str | None:
        assert self._rdv
        loop = asyncio.get_running_loop()
        s = make_socket(self.punch_port)
        try:
            await asyncio.wait_for(loop.sock_connect(s, self._rdv), 5)
            reader, writer = await asyncio.open_connection(sock=s)
        except (OSError, asyncio.TimeoutError) as exc:
            s.close()
            return f"rendezvous unreachable: {exc or 'timeout'}"
        try:
            writer.write(f"PUNCH {self.sp_port}{' ' + self.announce_ip if self.announce_ip else ''}\n".encode())
            await writer.drain()
            buf = b""
            while b"END\n" not in buf and not buf.startswith(b"ERR"):
                chunk = await asyncio.wait_for(reader.read(4096), 5)
                if not chunk:
                    break
                buf += chunk
        except (OSError, asyncio.TimeoutError) as exc:
            return f"rendezvous did not respond: {exc or 'timeout'}"
        finally:
            writer.close()
        lines = buf.decode(errors="replace").splitlines()
        if not lines or not lines[0].startswith("OK "):
            return "unexpected rendezvous response: " + " | ".join(lines)
        parts = lines[0].split()
        if len(parts) != 3:
            return f"the rendezvous does not support PUNCH (outdated server?): {lines[0]}"
        if self.me != parts[1]:
            self.me = parts[1]
            self.event(f"my id: {self.me}; external address of port {self.punch_port}: {parts[2]}")
        for line in lines[1:]:
            p = line.split()
            if len(p) == 3 and p[0] == "NODE" and p[1] != self.me:
                node = self.ensure_node(p[1])
                if node:
                    node.obs = split_addr(p[2])
        return None

    async def _punch_loop(self) -> None:
        while self._running:
            await asyncio.sleep(PUNCH_INTERVAL)
            try:
                err = await self._punch_once()
            except Exception as exc:  # the loop must not die
                err = str(exc)
            if err and err != self._last_punch_err:
                self.event(err)
            self._last_punch_err = err or ""

    # --- nodes ------------------------------------------------------------------------

    def ensure_node(self, node_id: str) -> Node | None:
        """Creates (once) the virtual listener and the connection loop of a remote node."""
        if node_id == self.me:
            return None
        node = self.nodes.get(node_id)
        if node:
            return node
        ip, port = split_id(node_id)
        node = Node(node_id, vip(node_id), port)
        self.nodes[node_id] = node
        if port == self.sp_port:
            node.error = (f"the port of Super Peer {node_id} ({port}) is the same as yours; "
                          "change your sp_port, otherwise its virtual address cannot be created")
            self.event(node.error)
            return node
        loop = asyncio.get_running_loop()
        loop.create_task(self._serve_local(node))
        node.task = loop.create_task(self._connector(node))
        return node

    async def _serve_local(self, node: Node) -> None:
        try:
            node.server = await asyncio.start_server(
                lambda r, w: self._on_local(node, r, w), host=node.ip, port=node.port, reuse_address=True)
            self.event(f"node {node.id}: virtual address {node.ip}:{node.port}")
        except OSError as exc:
            node.error = f"could not listen on {node.ip}:{node.port}: {exc}"
            self.event(node.error)

    async def _on_local(self, node: Node, reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> None:
        """A connection from the local Super Peer to a remote node: waits for the tunnel and forwards it."""
        try:
            await asyncio.wait_for(node.link_up.wait(), LOCAL_WAIT)
        except asyncio.TimeoutError:
            writer.close()
            return
        link = node.link
        if link is None or not link.alive:
            writer.close()
            return
        await link.open_stream(node.port, reader, writer)

    async def wait_links(self, ids: list[str], timeout: float) -> list[str]:
        """Waits up to `timeout` s for at least one open tunnel; returns the ids that have a tunnel."""
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            up = [i for i in ids if (n := self.nodes.get(i)) and n.link and n.link.alive]
            if up:
                return up
            await asyncio.sleep(0.3)
        return []

    def status(self) -> tuple[int, int]:
        """(open tunnels, known nodes)."""
        return sum(1 for n in self.nodes.values() if n.link and n.link.alive), len(self.nodes)

    # --- punched connections ------------------------------------------------------------

    async def _connector(self, node: Node) -> None:
        loop = asyncio.get_running_loop()
        while self._running:
            if node.link and node.link.alive:
                await node.link.closed.wait()
                await asyncio.sleep(0.5)
                continue
            if node.obs is None:
                await asyncio.sleep(1)
                continue
            s = make_socket(self.punch_port)
            try:
                await asyncio.wait_for(loop.sock_connect(s, node.obs), 2.0)
                reader, writer = await asyncio.open_connection(sock=s)
            except (OSError, asyncio.TimeoutError):
                s.close()
                await asyncio.sleep(0.3 + random.random() * 0.4)
                continue
            await self._setup_link(reader, writer, expected=node)

    async def _on_incoming(self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> None:
        peer = writer.get_extra_info("peername")
        await self._setup_link(reader, writer, remote_ip=peer[0] if peer else None)

    async def _setup_link(self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter,
                          expected: Node | None = None, remote_ip: str | None = None) -> None:
        """Exchanges HELLO, resolves duplicates and runs the link until it drops."""
        if not self.me:
            writer.close()
            return
        mine = os.urandom(8)
        try:
            body = mine + self.me.encode()
            writer.write(_HDR.pack(T_HELLO, 0, len(body)) + body)
            await writer.drain()
            typ, _, ln = _HDR.unpack(await asyncio.wait_for(reader.readexactly(_HDR.size), 5))
            if typ != T_HELLO or not 9 <= ln <= 100:
                raise ValueError("invalid HELLO")
            data = await asyncio.wait_for(reader.readexactly(ln), 5)
        except (asyncio.IncompleteReadError, asyncio.TimeoutError, ConnectionError, OSError, ValueError):
            writer.close()
            return
        theirs, peer_id = data[:8], data[8:].decode(errors="replace")
        node = self.nodes.get(peer_id) or (self.ensure_node(peer_id) if ":" in peer_id else None)
        if node is None or peer_id == self.me or (expected and node is not expected):
            writer.close()
            return
        if remote_ip and node.obs and node.obs[0] != remote_ip:
            self.event(f"connection from {remote_ip} claiming to be {peer_id} refused (the rendezvous says {node.obs[0]})")
            writer.close()
            return
        key = min(mine, theirs) + max(mine, theirs)   # same on both ends
        link = Link(self, node, reader, writer, key, low=self.me < peer_id)
        old = node.link
        if old and old.alive:
            if key >= old.key:      # the link with the lower key stays, on both ends
                writer.close()
                return
            await old.close()
        node.link = link
        node.link_up.set()
        self.event(f"tunnel opened with {node.id}")
        try:
            await link.run()
        finally:
            if node.link is link:
                node.link = None
                node.link_up.clear()
            self.event(f"tunnel closed with {node.id}")
