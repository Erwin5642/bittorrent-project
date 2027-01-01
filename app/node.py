"""App back end: configuration, rendezvous registration, and the Super Peer and client processes.

Each machine runs exactly one Super Peer and one client, both children of this process.
"""

from __future__ import annotations

import asyncio
import json
import os
import re
import signal
import socket
import time
import zipfile
from dataclasses import asdict, dataclass
from pathlib import Path
from typing import Callable

APP_DIR = Path(__file__).resolve().parent
ROOT = APP_DIR.parent
BIN_DIR = Path(os.environ.get("BT_BIN_DIR", ROOT / "bin"))
RDV_SCRIPT = ROOT / "rendezvous" / "rdv.sh"
DATA = Path(os.environ.get("BT_DATA_DIR", APP_DIR / "data"))
SP_DIR = DATA / "superpeer"
CLIENT_DIR = DATA / "client"
CONFIG_FILE = DATA / "config.json"
UPLOAD_DIR = CLIENT_DIR / "uploads"   # temporary zips for folder uploads
ZIP_NAME_MAX = 200                    # the metadata accepts 256 characters in the name

_ANSI = re.compile(r"\x1b\[[0-9;?]*[A-Za-z]")
_DONE = re.compile(r"^\[done (\d+) rc=(-?\d+)\]$")
_ADDR = re.compile(r"^(\d{1,3}(?:\.\d{1,3}){3}):(\d{1,5})$")


@dataclass
class Config:
    rendezvous: str = ""        # host:port; empty = no registration (standalone Super Peer)
    sp_port: int = 5100         # Super Peer listening port
    client_port: int = 9000     # client identity (it does not listen)
    punch_port: int = 5200      # local tunnel port (hole punching and rendezvous communication)
    announce_ip: str = ""       # empty = the IP the rendezvous sees (or the local IP without a rendezvous)

    @classmethod
    def load(cls) -> "Config":
        try:
            return cls(**{**asdict(cls()), **json.loads(CONFIG_FILE.read_text())})
        except (OSError, ValueError, TypeError):
            return cls()

    def save(self) -> None:
        DATA.mkdir(parents=True, exist_ok=True)
        CONFIG_FILE.write_text(json.dumps(asdict(self), indent=2) + "\n")

    def errors(self) -> list[str]:
        errs = []
        if self.rendezvous and not re.match(r"^[^\s:]+:\d{1,5}$", self.rendezvous):
            errs.append("Rendezvous must be host:port (e.g. 192.168.0.10:7000).")
        for name, p in (("Super Peer port", self.sp_port), ("client port", self.client_port)):
            if not 1 <= p <= 65535:
                errs.append(f"{name} out of range 1–65535.")
        if not 1 <= self.punch_port <= 65535:
            errs.append("tunnel port out of range 1–65535.")
        if len({self.sp_port, self.client_port, self.punch_port}) < 3:
            errs.append("The Super Peer, client and tunnel ports must be different.")
        if self.announce_ip and not re.match(r"^\d{1,3}(\.\d{1,3}){3}$", self.announce_ip):
            errs.append("Invalid announced IP.")
        return errs


def clean(line: str) -> str:
    return _ANSI.sub("", line.rstrip("\r\n"))


def local_ip() -> str:
    """IP of the outgoing interface (no packet is sent)."""
    try:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
            s.connect(("192.0.2.1", 9))
            return s.getsockname()[0]
    except OSError:
        return "127.0.0.1"


# ---------------------------------------------------------------------------
# Rendezvous
# ---------------------------------------------------------------------------


@dataclass
class Registration:
    ok: bool
    public: str = ""            # ip:port as the server sees us
    peers: list[str] = None     # other Super Peers (ip:port)
    message: str = ""

    def __post_init__(self) -> None:
        self.peers = self.peers or []


RDV_TIMEOUT = 8.0   # bash /dev/tcp has no connect timeout; without this, an unreachable rendezvous hangs the app


async def rdv(server: str, *args: str, timeout: float = RDV_TIMEOUT) -> tuple[int, list[str]]:
    proc = await asyncio.create_subprocess_exec(
        "bash", str(RDV_SCRIPT), server, *args,
        stdin=asyncio.subprocess.DEVNULL, stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.STDOUT,
        start_new_session=True,
    )
    try:
        out, _ = await asyncio.wait_for(proc.communicate(), timeout)
    except asyncio.TimeoutError:
        try:
            os.killpg(proc.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        await proc.wait()
        return 3, [f"ERR no response from {server} within {timeout:.0f} s"]
    return proc.returncode or 0, [clean(l) for l in out.decode(errors="replace").splitlines()]


async def register(cfg: Config) -> Registration:
    """Registers the intent to create the Super Peer and reads the returned bootstrap."""
    if not cfg.rendezvous:
        return Registration(False, message="rendezvous not configured; starting as a standalone Super Peer")
    args = ["register", str(cfg.sp_port)] + ([cfg.announce_ip] if cfg.announce_ip else [])
    rc, lines = await rdv(cfg.rendezvous, *args)
    if rc != 0:
        return Registration(False, message=" ".join(lines) or f"rdv.sh rc={rc}")
    reg = Registration(True)
    for line in lines:
        kind, _, val = line.partition(" ")
        if kind == "OK" and _ADDR.match(val):
            reg.public = val
        elif kind == "PEER" and _ADDR.match(val):
            reg.peers.append(val)
    if not reg.public:
        return Registration(False, message="unexpected rendezvous response: " + " | ".join(lines))
    return reg


async def unregister(cfg: Config) -> None:
    if cfg.rendezvous:
        # courtesy to the server: not worth waiting long for it on exit
        await rdv(cfg.rendezvous, "unregister", str(cfg.sp_port), *([cfg.announce_ip] if cfg.announce_ip else []),
                  timeout=4.0)


# ---------------------------------------------------------------------------
# .conf
# ---------------------------------------------------------------------------


def write_confs(cfg: Config, ip: str, peers: list[str]) -> tuple[Path, Path]:
    """Writes sp.conf (with bootstrap only if there are other Super Peers) and peer.conf."""
    SP_DIR.mkdir(parents=True, exist_ok=True)
    CLIENT_DIR.mkdir(parents=True, exist_ok=True)
    sp = ["# Generated by the app. Do not edit.", f"ip={ip}", f"port={cfg.sp_port}", "type=superpeer"]
    if peers:
        sp.append("bootstrap=" + ",".join(peers))
    sp_conf = SP_DIR / "sp.conf"
    sp_conf.write_text("\n".join(sp) + "\n")
    peer_conf = CLIENT_DIR / "peer.conf"
    peer_conf.write_text(
        "\n".join(["# Generated by the app. Do not edit.", f"ip={ip}", f"port={cfg.client_port}", "type=peer",
                   f"bootstrap=127.0.0.1:{cfg.sp_port}"]) + "\n"
    )
    return sp_conf, peer_conf


# ---------------------------------------------------------------------------
# Processes
# ---------------------------------------------------------------------------


class SuperPeerProc:
    """This machine's Super Peer; output goes to data/superpeer/proc.log."""

    def __init__(self) -> None:
        self.proc: asyncio.subprocess.Process | None = None

    @property
    def alive(self) -> bool:
        return self.proc is not None and self.proc.returncode is None

    @property
    def log_path(self) -> Path:
        return SP_DIR / "proc.log"

    async def start(self, conf: Path) -> str | None:
        """Returns an error message, or None if it started."""
        if self.alive:
            return "already running"
        exe = BIN_DIR / "superpeer"
        if not exe.exists():
            return f"{exe} does not exist; run `make` at the project root"
        SP_DIR.mkdir(parents=True, exist_ok=True)
        log = open(self.log_path, "ab")
        log.write(b"### new run\n")
        self.proc = await asyncio.create_subprocess_exec(
            "stdbuf", "-oL", "-eL", str(exe), "--config", str(conf),
            stdin=asyncio.subprocess.DEVNULL, stdout=log, stderr=log, cwd=str(SP_DIR), start_new_session=True,
        )
        log.close()
        await asyncio.sleep(0.5)
        if not self.alive:
            return f"the Super Peer died on startup (see {self.log_path})"
        return None

    async def stop(self) -> None:
        if self.proc and self.proc.returncode is None:
            try:
                os.killpg(self.proc.pid, signal.SIGTERM)
            except ProcessLookupError:
                pass
            try:
                await asyncio.wait_for(self.proc.wait(), 5)
            except asyncio.TimeoutError:
                os.killpg(self.proc.pid, signal.SIGKILL)
                await self.proc.wait()


class ClientSession:
    """`bin/client --interactive`: sends a command and waits for the `[done N rc=R]` marker."""

    def __init__(self) -> None:
        self.proc: asyncio.subprocess.Process | None = None
        self._lock = asyncio.Lock()
        self._lines: asyncio.Queue[str | None] = asyncio.Queue()
        self._reader: asyncio.Task | None = None
        self._seq = 0
        self.ready = False

    @property
    def alive(self) -> bool:
        return self.proc is not None and self.proc.returncode is None

    async def start(self, conf: Path) -> str | None:
        if self.alive:
            return "already running"
        exe = BIN_DIR / "client"
        if not exe.exists():
            return f"{exe} does not exist; run `make` at the project root"
        CLIENT_DIR.mkdir(parents=True, exist_ok=True)
        self._lines = asyncio.Queue()
        self._seq = 0
        self.ready = False
        self.proc = await asyncio.create_subprocess_exec(
            "stdbuf", "-oL", "-eL", str(exe), "--interactive", "--config", str(conf),
            stdin=asyncio.subprocess.PIPE, stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.STDOUT,
            cwd=str(CLIENT_DIR), start_new_session=True,
        )
        self._reader = asyncio.create_task(self._read())
        try:
            while True:
                line = await asyncio.wait_for(self._lines.get(), 5)
                if line is None:
                    return "the client exited on startup"
                if line == "[ready]":
                    self.ready = True
                    return None
        except asyncio.TimeoutError:
            return "the client was not ready within 5 s"

    async def _read(self) -> None:
        assert self.proc and self.proc.stdout
        while True:
            raw = await self.proc.stdout.readline()
            if not raw:
                await self._lines.put(None)
                return
            await self._lines.put(clean(raw.decode(errors="replace")))

    async def run(self, command: str, on_line: Callable[[str], None] | None = None, timeout: float = 120) -> tuple[int, list[str]]:
        """Runs a client command. Returns (rc, output lines)."""
        async with self._lock:
            if not self.alive or not self.ready or self.proc is None or self.proc.stdin is None:
                return 1, ["client is not running"]
            self._seq += 1
            seq = self._seq
            self.proc.stdin.write((command + "\n").encode())
            await self.proc.stdin.drain()
            out: list[str] = []
            try:
                while True:
                    line = await asyncio.wait_for(self._lines.get(), timeout)
                    if line is None:
                        return 1, out + ["[the client exited]"]
                    m = _DONE.match(line)
                    if m and int(m.group(1)) == seq:
                        return int(m.group(2)), out
                    out.append(line)
                    if on_line:
                        on_line(line)
            except asyncio.TimeoutError:
                return 124, out + [f"[no response within {timeout:.0f} s]"]

    async def stop(self) -> None:
        if self.proc and self.proc.returncode is None:
            try:
                if self.proc.stdin:
                    self.proc.stdin.write(b"quit\n")
                    await self.proc.stdin.drain()
                await asyncio.wait_for(self.proc.wait(), 3)
            except (asyncio.TimeoutError, ConnectionError, BrokenPipeError):
                try:
                    os.killpg(self.proc.pid, signal.SIGTERM)
                except ProcessLookupError:
                    pass
                await self.proc.wait()
        if self._reader:
            self._reader.cancel()
        self.ready = False


async def sp_state(cfg: Config) -> tuple[int, list[str]]:
    """Live state of the local Super Peer (`bin/client --cmd state`)."""
    exe = BIN_DIR / "client"
    if not exe.exists():
        return 1, [f"{exe} does not exist"]
    CLIENT_DIR.mkdir(parents=True, exist_ok=True)
    proc = await asyncio.create_subprocess_exec(
        str(exe), "--cmd", "state", "--host", "127.0.0.1", "--port", str(cfg.sp_port),
        stdin=asyncio.subprocess.DEVNULL, stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.STDOUT,
        cwd=str(CLIENT_DIR),
    )
    try:
        out, _ = await asyncio.wait_for(proc.communicate(), 20)
    except asyncio.TimeoutError:
        proc.kill()
        return 124, ["no response within 20 s"]
    return proc.returncode or 0, [clean(l) for l in out.decode(errors="replace").splitlines()]


def tail(path: Path, n: int = 400, pattern: str = "") -> list[str]:
    try:
        lines = path.read_text(errors="replace").splitlines()
    except OSError:
        return []
    if pattern:
        try:
            rx = re.compile(pattern, re.I)
            lines = [l for l in lines if rx.search(l)]
        except re.error:
            lines = [l for l in lines if pattern.lower() in l.lower()]
    return lines[-n:]


def parse_metrics(lines: list[str]) -> list[tuple[str, str]]:
    rows = []
    for line in lines:
        m = re.match(r"^\s*([^:=\[]{1,40}?)\s*[:=]\s*(.+?)\s*$", line)
        if m and not line.startswith("["):
            rows.append((m.group(1), m.group(2)))
    return rows


# ---------------------------------------------------------------------------
# Client commands and folder uploads
# ---------------------------------------------------------------------------


def session_quote(arg: str) -> str:
    """Quotes an argument for the client session, which only understands double quotes (no escaping)."""
    if arg and not any(c.isspace() for c in arg) and '"' not in arg and not arg.startswith("#"):
        return arg
    if '"' in arg or "\n" in arg or "\r" in arg:
        raise ValueError(f"the argument cannot contain double quotes or line breaks: {arg!r}")
    return f'"{arg}"'


def safe_zip_name(dirname: str) -> str:
    """`<folder>.zip` without quotes, backslashes or control characters, with limited length."""
    base = re.sub(r'["\\\x00-\x1f]+', "_", dirname).strip(" .") or "folder"
    return base[: ZIP_NAME_MAX - len(".zip")] + ".zip"


@dataclass
class ZipResult:
    path: Path
    files: int
    skipped: list[str]
    size_in: int
    size_out: int


def zip_directory(src: Path, dest_dir: Path = UPLOAD_DIR) -> ZipResult:
    """Zips a folder into `dest_dir/<folder name>.zip` (the zip name becomes the network name).

    The top-level folder (`<folder>/...`) is kept inside the zip. Symlinks and unreadable files are
    skipped and listed in `skipped`; empty folders become entries. Raises ValueError if there are
    no files to send.
    """
    src = src.expanduser().resolve()
    if not src.is_dir():
        raise ValueError(f"not a folder: {src}")
    if src == src.parent:
        raise ValueError("choose a folder, not the filesystem root")
    dest_dir.mkdir(parents=True, exist_ok=True)
    dest = dest_dir / safe_zip_name(src.name)
    tmp = dest.with_name(dest.name + ".part")   # only becomes .zip once complete
    files, size_in, skipped = 0, 0, []
    now = time.localtime()[:6]
    try:
        with zipfile.ZipFile(tmp, "w", zipfile.ZIP_DEFLATED, compresslevel=6) as z:
            for root, dirs, names in os.walk(src, followlinks=False):
                root_p = Path(root)
                dirs.sort()
                names.sort()
                for d in list(dirs):
                    if (root_p / d).is_symlink():
                        skipped.append(f"{root_p / d}: symbolic link")
                        dirs.remove(d)
                rel_root = root_p.relative_to(src.parent)
                if not names and not dirs:
                    info = zipfile.ZipInfo(f"{rel_root.as_posix()}/", date_time=now)
                    info.external_attr = (0o40755 << 16) | 0x10
                    z.writestr(info, b"")
                for name in names:
                    f = root_p / name
                    if f == dest or f == tmp:
                        continue                      # do not include the zip itself
                    if f.is_symlink() or not f.is_file():
                        skipped.append(f"{f}: symbolic link or special file")
                        continue
                    try:
                        z.write(f, arcname=(rel_root / name).as_posix())
                        files += 1
                        size_in += f.stat().st_size
                    except OSError as exc:
                        skipped.append(f"{f}: {exc.strerror or exc}")
        if files == 0:
            raise ValueError("the folder has no files to send")
        os.replace(tmp, dest)
    finally:
        tmp.unlink(missing_ok=True)
    return ZipResult(dest, files, skipped, size_in, dest.stat().st_size)
