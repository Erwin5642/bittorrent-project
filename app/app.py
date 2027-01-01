"""BitTorrent app: one Super Peer and one client on this machine, with a terminal UI (Textual).

On startup it registers the intent to create the Super Peer with the rendezvous server, writes the
returned bootstrap to sp.conf, and only then starts the Super Peer and the client.
Run with: app/run.sh
"""

from __future__ import annotations

import asyncio
import os
import re
import shlex
import signal
import time
from pathlib import Path

from textual import on
from textual.app import App, ComposeResult
from textual.binding import Binding
from textual.containers import Horizontal, Vertical, VerticalScroll
from textual.screen import ModalScreen
from textual.widgets import (
    Button,
    DataTable,
    DirectoryTree,
    Footer,
    Header,
    Input,
    Label,
    RichLog,
    Static,
    Switch,
    TabbedContent,
    TabPane,
)

import node
import tunnel as tn

# Line emitted by the client during a download: "Transfer <name> PROGRESS <done> <total>".
_PROGRESS = re.compile(r"^Transfer .+ PROGRESS (\d+) (\d+)$")
_BAR_WIDTH = 12


def progress_bar(done: int, total: int) -> str:
    """Text bar, e.g. `████████░░░░ 62%`."""
    pct = min(100, done * 100 // total) if total else 0
    filled = pct * _BAR_WIDTH // 100
    return f"[cyan]{'█' * filled}{'░' * (_BAR_WIDTH - filled)}[/] {pct}%"


def human_size(n: int) -> str:
    for unit in ("B", "KiB", "MiB", "GiB"):
        if n < 1024 or unit == "GiB":
            return f"{n:.0f} {unit}" if unit == "B" else f"{n:.1f} {unit}"
        n /= 1024
    return f"{n} B"


def download_target(out: str, name: str) -> str:
    """Download destination. Empty, ending in '/' or an existing folder becomes `<folder>/<name>`."""
    out = out.strip() or "downloads/"
    resolved = Path(out) if os.path.isabs(out) else node.CLIENT_DIR / out
    if out.endswith("/") or resolved.is_dir():
        out = out.rstrip("/") + "/" + Path(name).name
        resolved = Path(out) if os.path.isabs(out) else node.CLIENT_DIR / out
    resolved.parent.mkdir(parents=True, exist_ok=True)
    return out


class FormModal(ModalScreen["list[str] | None"]):
    DEFAULT_CSS = """
    FormModal { align: center middle; }
    FormModal > Vertical { width: 70; height: auto; border: thick $accent; background: $surface; padding: 1 2; }
    FormModal Horizontal { height: auto; margin-top: 1; align-horizontal: right; }
    FormModal Button { margin-left: 1; }
    """
    BINDINGS = [Binding("escape", "cancel", "Cancel")]

    def __init__(self, title: str, fields: list[tuple[str, str]]) -> None:
        super().__init__()
        self._title, self._fields = title, fields

    def compose(self) -> ComposeResult:
        with Vertical():
            yield Label(f"[b]{self._title}[/b]")
            for i, (label, default) in enumerate(self._fields):
                yield Label(label)
                yield Input(value=default, id=f"f{i}")
            with Horizontal():
                yield Button("Cancel", id="cancel")
                yield Button("OK", id="ok", variant="primary")

    def on_mount(self) -> None:
        self.query_one("#f0", Input).focus()

    @on(Button.Pressed, "#ok")
    @on(Input.Submitted)
    def _ok(self) -> None:
        self.dismiss([self.query_one(f"#f{i}", Input).value.strip() for i in range(len(self._fields))])

    @on(Button.Pressed, "#cancel")
    def action_cancel(self) -> None:
        self.dismiss(None)


class UploadModal(ModalScreen["str | None"]):
    """Pick a file or folder on this machine (starting from home) or type the path.

    A folder is zipped into `<folder>.zip` and the zip is uploaded (see BitTorrentApp.begin_upload)."""

    DEFAULT_CSS = """
    UploadModal { align: center middle; }
    UploadModal > Vertical { width: 84; height: 30; border: thick $accent; background: $surface; padding: 1 2; }
    UploadModal DirectoryTree { height: 1fr; }
    UploadModal Horizontal { height: auto; margin-top: 1; align-horizontal: right; }
    UploadModal Button { margin-left: 1; }
    """
    BINDINGS = [Binding("escape", "cancel", "Cancel")]

    def compose(self) -> ComposeResult:
        with Vertical():
            yield Label("[b]Upload[/b] — choose a file or folder (a folder is sent as .zip)")
            yield DirectoryTree(str(Path.home()))
            yield Input(placeholder="/path/to/file/or/folder", id="path")
            yield Static("", id="hint")
            with Horizontal():
                yield Button("Cancel", id="cancel")
                yield Button("Send", id="ok", variant="primary")

    @on(DirectoryTree.FileSelected)
    def _picked(self, event: DirectoryTree.FileSelected) -> None:
        self.query_one("#path", Input).value = str(event.path)

    @on(DirectoryTree.DirectorySelected)
    def _picked_dir(self, event: DirectoryTree.DirectorySelected) -> None:
        self.query_one("#path", Input).value = str(event.path)

    @on(Input.Changed, "#path")
    def _hint(self, event: Input.Changed) -> None:
        text = event.value.strip()
        p = Path(text).expanduser() if text else None
        hint = ""
        if p is not None and p.is_dir():
            hint = f"[yellow]folder[/]: will be zipped and sent as [b]{node.safe_zip_name(p.resolve().name)}[/b]"
        elif p is not None and p.is_file():
            hint = "file"
        self.query_one("#hint", Static).update(hint)

    @on(Button.Pressed, "#ok")
    @on(Input.Submitted)
    def _ok(self) -> None:
        self.dismiss(self.query_one("#path", Input).value.strip() or None)

    @on(Button.Pressed, "#cancel")
    def action_cancel(self) -> None:
        self.dismiss(None)


class BitTorrentApp(App):
    TITLE = "BitTorrent"
    CSS = """
    #status { height: auto; padding: 0 1; background: $boost; }
    .bar { height: auto; margin-bottom: 1; }
    .bar Button { margin-right: 1; }
    .bar Label { margin: 1 1 0 0; }
    #transfers { height: 1fr; min-height: 6; }
    #console, #sp-log { height: 1fr; min-height: 6; border: round $primary; }
    #metrics, #sp-metrics { height: 1fr; min-height: 5; }
    #cfg-log { height: 8; border: round $primary; }
    .cfg Input { width: 60; }
    #client-side { width: 36; border-right: solid $primary; padding: 0 1; }
    """
    BINDINGS = [
        Binding("u", "upload", "Upload"),
        Binding("d", "download", "Download"),
        Binding("l", "lookup", "Lookup"),
        Binding("ctrl+q", "quit", "Quit"),
    ]

    def __init__(self) -> None:
        super().__init__()
        self.cfg = node.Config.load()
        self.sp = node.SuperPeerProc()
        self.client = node.ClientSession()
        self.reg = node.Registration(False, message="not registered yet")
        self.tunnel: tn.Tunnel | None = None
        self.ip = ""
        self._seq = 0
        self._stats = {"ok": 0, "error": 0}
        self._booting = False
        self._quitting = False
        self._log_size = -1

    # --- layout -----------------------------------------------------------

    def compose(self) -> ComposeResult:
        yield Header()
        yield Static("starting…", id="status")
        with TabbedContent(id="tabs"):
            with TabPane("Client", id="tab-client"):
                with Horizontal():
                    with Vertical(id="client-side"):
                        yield Label("[b]My node[/b] (state)")
                        yield DataTable(id="metrics", show_cursor=False)
                        yield Static("", id="summary")
                        with Horizontal(classes="bar"):
                            yield Switch(id="auto", value=False)
                            yield Label("auto (5 s)")
                            yield Button("Refresh", id="refresh")
                    with Vertical():
                        with Horizontal(classes="bar"):
                            yield Button("⬆ Upload", id="b-upload", variant="primary")
                            yield Button("⬇ Download", id="b-download", variant="primary")
                            yield Button("🔍 Lookup", id="b-lookup")
                            yield Button("Store value", id="b-put")
                        yield Label("[b]Transfers and operations[/b]")
                        yield DataTable(id="transfers", cursor_type="row")
                        yield Label("[b]Output[/b]")
                        yield RichLog(id="console", wrap=True, markup=False)
                        yield Input(placeholder="free-form client command (e.g. lookup file.pdf) and Enter", id="cmd")
            with TabPane("Super Peer", id="tab-sp"):
                with Horizontal(classes="bar"):
                    yield Button("Restart node", id="sp-restart", variant="warning")
                    yield Button("Stop Super Peer", id="sp-stop", variant="error")
                    yield Button("Start Super Peer", id="sp-start", variant="success")
                    yield Button("Re-register", id="sp-register")
                    yield Button("Super Peers on rendezvous", id="sp-list")
                yield Static("", id="sp-info")
                yield Label("[b]Live state of my Super Peer[/b]")
                yield DataTable(id="sp-metrics", show_cursor=False)
                with Horizontal(classes="bar"):
                    yield Switch(id="sp-auto", value=False)
                    yield Label("auto (5 s)")
                    yield Button("Refresh state", id="sp-refresh")
                    yield Label("log filter")
                    yield Input(placeholder="regex (ex.: election|chord)", id="sp-filter")
                yield RichLog(id="sp-log", wrap=False, markup=False, max_lines=3000)
            with TabPane("Settings", id="tab-cfg"):
                with VerticalScroll(classes="cfg"):
                    yield Label("Rendezvous server (host:port; empty = standalone Super Peer)")
                    yield Input(id="cfg-rendezvous", placeholder="192.168.0.10:7000")
                    yield Label("Super Peer port")
                    yield Input(id="cfg-sp_port", restrict=r"\d*")
                    yield Label("Client port")
                    yield Input(id="cfg-client_port", restrict=r"\d*")
                    yield Label("Tunnel port (hole punching; also the local port used with the rendezvous)")
                    yield Input(id="cfg-punch_port", restrict=r"\d*")
                    yield Label("Announced IP (optional; empty = the IP the rendezvous sees)")
                    yield Input(id="cfg-announce_ip", placeholder="e.g. 200.1.2.3")
                    with Horizontal(classes="bar"):
                        yield Button("Save", id="cfg-save", variant="primary")
                        yield Button("Save and restart node", id="cfg-apply", variant="success")
                        yield Button("Test rendezvous", id="cfg-test")
                    yield RichLog(id="cfg-log", wrap=True, markup=False)
        yield Footer()

    async def on_mount(self) -> None:
        self.sub_title = "Super Peer + client on this machine"
        self.query_one("#transfers", DataTable).add_columns("Time", "Operation", "Target", "Status")
        self.query_one("#metrics", DataTable).add_columns("Metric", "Value")
        self.query_one("#sp-metrics", DataTable).add_columns("Metric", "Value")
        self._load_cfg_form()
        self.set_interval(5, self._tick)
        self.set_interval(20, self._renew)
        self.set_interval(1.5, self._follow_log)
        loop = asyncio.get_running_loop()
        for sig in (signal.SIGTERM, signal.SIGHUP):
            loop.add_signal_handler(sig, lambda: asyncio.ensure_future(self.action_quit()))
        self.run_worker(self.boot(), group="boot", exclusive=True)

    # --- startup -------------------------------------------------------------

    def _status(self, text: str) -> None:
        self.query_one("#status", Static).update(text)

    def _refresh_status(self) -> None:
        sp = "[green]running[/]" if self.sp.alive else "[red]stopped[/]"
        cl = "[green]running[/]" if self.client.alive else "[red]stopped[/]"
        rdv = (f"[green]registered as {self.reg.public}[/]" if self.reg.ok
               else f"[yellow]no rendezvous[/] ({self.reg.message})")
        boot = ", ".join(self.reg.peers) if self.reg.peers else "none (first Super Peer)"
        up, known = self.tunnel.status() if self.tunnel else (0, 0)
        tun = f"{up}/{known} tunnels" if self.tunnel else "stopped"
        self._status(f"Super Peer: {sp}   Client: {cl}   Rendezvous: {rdv}   Tunnel: {tun}\nBootstrap: {boot}")
        self.query_one("#sp-info", Static).update(
            f"Announced virtual address: [b]{self.ip or '—'}:{self.cfg.sp_port}[/b]   "
            f"rendezvous id: {self.tunnel.me if self.tunnel else '—'}   tunnels: {tun}\n"
            f"Config: {node.SP_DIR / 'sp.conf'}   Log: {self.sp.log_path}   Tunnel: {node.DATA / 'tunnel.log'}"
        )

    def _blocked(self, reason: str) -> None:
        """Without a rendezvous there is no Super Peer or client: shows the reason in Settings."""
        self.query_one("#tabs", TabbedContent).active = "tab-cfg"
        self.query_one("#cfg-log", RichLog).write("✘ " + reason + "\nThe Super Peer and client were not started.")
        self._refresh_status()
        self._status(f"[red]{reason}[/]\nThe Super Peer and client were not started.")
        self.notify(reason, severity="error", timeout=10)

    async def boot(self) -> None:
        if self._booting:
            return
        self._booting = True
        log = self.query_one("#console", RichLog)
        try:
            self.cfg = node.Config.load()
            errs = self.cfg.errors()
            if errs:
                self.query_one("#tabs", TabbedContent).active = "tab-cfg"
                self.query_one("#cfg-log", RichLog).write("Fix the configuration:\n" + "\n".join(errs))
                self._status("[red]invalid configuration[/] — nothing was started")
                return
            if not self.cfg.rendezvous:
                self._blocked("Rendezvous not configured. Enter host:port in the Settings tab.")
                return
            self._status("registering with the rendezvous…")
            self.reg = await node.register(self.cfg)
            if not self.reg.ok:
                self._blocked(f"Could not use rendezvous {self.cfg.rendezvous}: {self.reg.message}")
                return
            # The Super Peer only talks to virtual loopback addresses; the tunnel carries the traffic to the
            # other Super Peers via TCP hole punching. It must be up before the Super Peer.
            self._status("opening the tunnel (hole punching)…")
            self.tunnel = tn.Tunnel(self.cfg.rendezvous, self.cfg.punch_port, self.cfg.sp_port,
                                    self.cfg.announce_ip, on_event=self._tunnel_event)
            err = await self.tunnel.start()
            if err:
                await self._stop_tunnel()
                self._blocked(f"Tunnel: {err}")
                return
            self.ip = tn.vip(self.tunnel.me or self.reg.public)
            peers = []
            if self.reg.peers:
                for p in self.reg.peers:
                    self.tunnel.ensure_node(p)
                self._status(f"opening tunnel to {len(self.reg.peers)} Super Peer(s)… (up to 45 s)")
                linked = await self.tunnel.wait_links(self.reg.peers, 45)
                if not linked:
                    await self._stop_tunnel()
                    self._blocked("No Super Peer answered the hole punching (is it online? symmetric NAT? "
                                  "see app/data/tunnel.log). To avoid creating a separate network, nothing was started")
                    return
                peers = [f"{tn.vip(p)}:{tn.split_id(p)[1]}" for p in linked]
            sp_conf, peer_conf = node.write_confs(self.cfg, self.ip, peers)
            (node.CLIENT_DIR / "downloads").mkdir(parents=True, exist_ok=True)
            self._status("starting the Super Peer…")
            err = await self.sp.start(sp_conf)
            if err:
                self.notify(f"Super Peer: {err}", severity="error", timeout=10)
            self._status("starting the client…")
            err = await self.client.start(peer_conf)
            if err:
                self.notify(f"Client: {err}", severity="error", timeout=10)
            self._refresh_status()
            log.write(f"node started at {self.ip}:{self.cfg.sp_port}")
            self.refresh_metrics()
        finally:
            self._booting = False

    async def _stop_tunnel(self) -> None:
        if self.tunnel:
            await self.tunnel.stop()
            self.tunnel = None

    def _tunnel_event(self, msg: str) -> None:
        """Tunnel events go to app/data/tunnel.log and to the log panel."""
        line = f"{time.strftime('%H:%M:%S')} {msg}"
        try:
            node.DATA.mkdir(parents=True, exist_ok=True)
            with open(node.DATA / "tunnel.log", "a") as f:
                f.write(line + "\n")
        except OSError:
            pass
        try:
            self.query_one("#sp-log", RichLog).write("[tunnel] " + msg)
        except Exception:
            pass

    async def shutdown_node(self) -> None:
        await self.client.stop()
        await self.sp.stop()
        await self._stop_tunnel()
        await node.unregister(self.cfg)

    def _kill_children_now(self) -> None:
        """Last resort on forced exit: does not leave the Super Peer or client orphaned."""
        for proc in (self.sp.proc, self.client.proc):
            if proc is not None and proc.returncode is None:
                try:
                    os.killpg(proc.pid, signal.SIGTERM)
                except ProcessLookupError:
                    pass

    async def action_quit(self) -> None:
        if self._quitting:          # second Ctrl+Q: stop waiting
            self._kill_children_now()
            self.exit()
            return
        self._quitting = True
        self._status("shutting down… (Ctrl+Q again forces exit)")
        try:
            await asyncio.wait_for(self.shutdown_node(), 20)
        except asyncio.TimeoutError:
            self._kill_children_now()
        self.exit()

    async def restart_node(self) -> None:
        self._status("restarting…")
        await self.shutdown_node()
        await self.boot()

    # --- client commands ---------------------------------------------------

    def _need_client(self) -> bool:
        if not self.client.alive or not self.client.ready:
            self.notify("The client is not running.", severity="warning")
            return False
        return True

    def run_client(self, *cmd: str, cleanup: Path | None = None) -> None:
        if not cmd or not self._need_client():
            return
        self._seq += 1
        key = f"r{self._seq}"
        self.query_one("#transfers", DataTable).add_row(
            time.strftime("%H:%M:%S"), cmd[0], " ".join(cmd[1:]),
            progress_bar(0, 1) if cmd[0] == "download" else "⏳ running", key=key)
        self.run_worker(self._client_job(list(cmd), key, cleanup), group=f"cmd-{key}")

    async def _client_job(self, cmd: list[str], key: str, cleanup: Path | None = None) -> None:
        table = self.query_one("#transfers", DataTable)
        console = self.query_one("#console", RichLog)
        status_col = list(table.columns.keys())[3]
        try:
            line = " ".join(node.session_quote(c) for c in cmd)   # the session only understands double quotes
        except ValueError as exc:
            console.write(f"✘ {exc}")
            table.update_cell(key, status_col, "[red]✘ invalid argument[/]")
            if cleanup:
                cleanup.unlink(missing_ok=True)
            return
        console.write("$ " + line)

        def on_line(out: str) -> None:
            m = _PROGRESS.match(out)
            if m:  # only update the bar; do not clutter the console
                table.update_cell(key, status_col, progress_bar(int(m.group(1)), int(m.group(2))))
            else:
                console.write(out)

        try:
            rc, lines = await self.client.run(line, on_line)
        finally:
            if cleanup:
                cleanup.unlink(missing_ok=True)   # temporary zip from a folder upload
        ok = rc == 0
        self._stats["ok" if ok else "error"] += 1
        self.query_one("#summary", Static).update(
            f"Operations: {sum(self._stats.values())}  [green]ok {self._stats['ok']}[/]  [red]error {self._stats['error']}[/]")
        col = list(table.columns.keys())[3]
        table.update_cell(key, col, "[green]✔ done[/]" if ok else f"[red]✘ error (rc={rc})[/]")
        if cmd[0] == "state":
            self._show_metrics("#metrics", lines)

    def action_upload(self) -> None:
        if self._need_client():
            self.push_screen(UploadModal(), lambda p: p and self.begin_upload(p))

    def begin_upload(self, path: str) -> None:
        """File: uploads directly. Folder: zips it (in another thread) and uploads the zip."""
        base = Path(path).expanduser()
        if not base.is_absolute():
            base = node.CLIENT_DIR / base      # the client resolves relative paths against data/client/
        if base.is_dir():
            self.run_worker(self._upload_dir(base), group="zip")
        else:
            self.run_client("upload", path)

    async def _upload_dir(self, src: Path) -> None:
        console = self.query_one("#console", RichLog)
        self.notify(f"Zipping {src.name}…")
        console.write(f"zipping folder {src} …")
        try:
            res = await asyncio.to_thread(node.zip_directory, src)
        except (ValueError, OSError) as exc:
            console.write(f"✘ could not zip: {exc}")
            self.notify(f"Zipping failed: {exc}", severity="error", timeout=10)
            return
        console.write(f"folder zipped: {res.files} file(s), {human_size(res.size_in)} → "
                      f"{res.path.name} ({human_size(res.size_out)})")
        for line in res.skipped[:5]:
            console.write(f"  skipped: {line}")
        if len(res.skipped) > 5:
            console.write(f"  … and {len(res.skipped) - 5} more skipped")
        self.run_client("upload", str(res.path), cleanup=res.path)

    def action_download(self) -> None:
        if not self._need_client():
            return

        def done(v: list[str] | None) -> None:
            if v and v[0]:
                self.run_client("download", v[0], download_target(v[1], v[0]))

        self.push_screen(FormModal("Download", [("File name on the network", ""),
                                                ("Save as (relative to data/client/)", "downloads/")]), done)

    def action_lookup(self) -> None:
        if self._need_client():
            self.push_screen(FormModal("Lookup", [("Name or ObjectID", "")]),
                             lambda v: v and v[0] and self.run_client("lookup", v[0]))

    @on(Button.Pressed, "#b-upload")
    def _b_upload(self) -> None:
        self.action_upload()

    @on(Button.Pressed, "#b-download")
    def _b_download(self) -> None:
        self.action_download()

    @on(Button.Pressed, "#b-lookup")
    def _b_lookup(self) -> None:
        self.action_lookup()

    @on(Button.Pressed, "#b-put")
    def _b_put(self) -> None:
        if self._need_client():
            self.push_screen(FormModal("Store value", [("Name", ""), ("Value", "")]),
                             lambda v: v and v[0] and self.run_client("put", v[0], v[1]))

    @on(Input.Submitted, "#cmd")
    def _free_cmd(self, event: Input.Submitted) -> None:
        try:
            parts = shlex.split(event.value)
        except ValueError as exc:
            self.notify(str(exc), severity="error")
            return
        event.input.value = ""
        if parts:
            self.run_client(*parts)

    # --- metrics ----------------------------------------------------------------

    def _show_metrics(self, table_id: str, lines: list[str]) -> None:
        table = self.query_one(table_id, DataTable)
        table.clear()
        for k, v in node.parse_metrics(lines) or [("output", lines[-1] if lines else "—")]:
            table.add_row(k, v)

    def refresh_metrics(self) -> None:
        if self.client.alive and self.client.ready:
            self.run_worker(self._metrics_job(), group="metrics", exclusive=True)

    async def _metrics_job(self) -> None:
        _, lines = await self.client.run("state", timeout=20)
        self._show_metrics("#metrics", lines)

    @on(Button.Pressed, "#refresh")
    def _refresh_btn(self) -> None:
        self.refresh_metrics()

    def refresh_sp(self) -> None:
        self.run_worker(self._sp_job(), group="sp-metrics", exclusive=True)

    async def _sp_job(self) -> None:
        if not self.sp.alive:
            self._show_metrics("#sp-metrics", ["Super Peer stopped"])
            return
        _, lines = await node.sp_state(self.cfg)
        self._show_metrics("#sp-metrics", lines)

    def _tick(self) -> None:
        if self.sp.alive or self.tunnel:
            self._refresh_status()
        if self.query_one("#auto", Switch).value:
            self.refresh_metrics()
        if self.query_one("#sp-auto", Switch).value:
            self.refresh_sp()

    def _follow_log(self) -> None:
        path = self.sp.log_path
        try:
            size = path.stat().st_size
        except OSError:
            return
        if size == self._log_size:
            return
        self._log_size = size
        self._render_log()

    def _render_log(self) -> None:
        log = self.query_one("#sp-log", RichLog)
        log.clear()
        for line in node.tail(self.sp.log_path, 300, self.query_one("#sp-filter", Input).value.strip()):
            log.write(line)

    @on(Input.Changed, "#sp-filter")
    def _filter_changed(self) -> None:
        self._render_log()

    # --- Super Peer tab --------------------------------------------------------------

    @on(Button.Pressed, "#sp-refresh")
    def _sp_refresh(self) -> None:
        self.refresh_sp()

    @on(Button.Pressed, "#sp-restart")
    def _sp_restart(self) -> None:
        self.run_worker(self.restart_node(), group="boot", exclusive=True)

    @on(Button.Pressed, "#sp-stop")
    def _sp_stop(self) -> None:
        async def job() -> None:
            await self.sp.stop()
            await node.unregister(self.cfg)
            self._refresh_status()

        self.run_worker(job(), group="sp-ctl", exclusive=True)

    @on(Button.Pressed, "#sp-start")
    def _sp_start(self) -> None:
        async def job() -> None:
            if not self.cfg.rendezvous:
                self._blocked("Rendezvous not configured.")
                return
            reg = await node.register(self.cfg)
            if not reg.ok:
                self._blocked(f"Could not use rendezvous {self.cfg.rendezvous}: {reg.message}")
                return
            self.reg = reg
            err = await self.sp.start(node.SP_DIR / "sp.conf")
            if err:
                self.notify(f"Super Peer: {err}", severity="error")
            self._refresh_status()

        self.run_worker(job(), group="sp-ctl", exclusive=True)

    @on(Button.Pressed, "#sp-register")
    def _sp_register(self) -> None:
        async def job() -> None:
            self.reg = await node.register(self.cfg)
            self._refresh_status()
            self.notify("Registered." if self.reg.ok else f"Failed: {self.reg.message}",
                        severity="information" if self.reg.ok else "error")

        self.run_worker(job(), group="sp-ctl", exclusive=True)

    @on(Button.Pressed, "#sp-list")
    def _sp_list(self) -> None:
        async def job() -> None:
            if not self.cfg.rendezvous:
                self.notify("Rendezvous not configured.", severity="warning")
                return
            rc, lines = await node.rdv(self.cfg.rendezvous, "list")
            log = self.query_one("#sp-log", RichLog)
            log.write(f"── Super Peers on rendezvous (rc={rc}):")
            for l in lines or ["(none)"]:
                log.write("  " + l)

        self.run_worker(job(), group="sp-ctl", exclusive=True)

    async def _renew(self) -> None:
        if self.sp.alive and self.cfg.rendezvous and not self._booting:
            self.reg = await node.register(self.cfg)
            self._refresh_status()

    # --- settings -------------------------------------------------------------------

    def _load_cfg_form(self) -> None:
        for key in ("rendezvous", "sp_port", "client_port", "punch_port", "announce_ip"):
            self.query_one(f"#cfg-{key}", Input).value = str(getattr(self.cfg, key))

    def _form_cfg(self) -> node.Config:
        def num(key: str, default: int) -> int:
            v = self.query_one(f"#cfg-{key}", Input).value.strip()
            return int(v) if v.isdigit() else default

        return node.Config(
            rendezvous=self.query_one("#cfg-rendezvous", Input).value.strip(),
            sp_port=num("sp_port", 0),
            client_port=num("client_port", 0),
            punch_port=num("punch_port", 0),
            announce_ip=self.query_one("#cfg-announce_ip", Input).value.strip(),
        )

    def _save_cfg(self) -> bool:
        log = self.query_one("#cfg-log", RichLog)
        cfg = self._form_cfg()
        errs = cfg.errors()
        if errs:
            log.write("✘ not saved:\n" + "\n".join(f"  - {e}" for e in errs))
            return False
        cfg.save()
        self.cfg = cfg
        log.write(f"✔ saved to {node.CONFIG_FILE}")
        return True

    @on(Button.Pressed, "#cfg-save")
    def _cfg_save(self) -> None:
        if self._save_cfg():
            self.query_one("#cfg-log", RichLog).write("Takes effect the next time the node starts.")

    @on(Button.Pressed, "#cfg-apply")
    def _cfg_apply(self) -> None:
        if self._save_cfg():
            self.run_worker(self.restart_node(), group="boot", exclusive=True)

    @on(Button.Pressed, "#cfg-test")
    def _cfg_test(self) -> None:
        async def job() -> None:
            cfg = self._form_cfg()
            log = self.query_one("#cfg-log", RichLog)
            if not cfg.rendezvous:
                log.write("Enter the rendezvous (host:port).")
                return
            rc, lines = await node.rdv(cfg.rendezvous, "ping")
            log.write(f"ping {cfg.rendezvous}: " + (" ".join(lines) or "no response") + f" (rc={rc})")

        self.run_worker(job(), group="cfg-test", exclusive=True)


if __name__ == "__main__":
    BitTorrentApp().run()
