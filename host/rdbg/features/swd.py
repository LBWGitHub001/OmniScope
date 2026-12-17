"""SWD 调试：OpenOCD 不 halt，Plot 示波 + Watch 调参/监视。

Watch 预留小配额轮询标签变量与用户勾选的全局量；剩余带宽动态排空 plot FIFO。
"""

from __future__ import annotations

import base64
import json
import time
from pathlib import Path
from typing import Dict, List, Optional

# #region agent log
def _agent_dbg(hypothesis_id: str, location: str, message: str, data: dict) -> None:
    rec = {
        "sessionId": "b95436",
        "runId": "pre",
        "hypothesisId": hypothesis_id,
        "location": location,
        "message": message,
        "data": data,
        "timestamp": int(time.time() * 1000),
    }
    with open("/home/lbw/Project/RM2027/test_gimbal/.cursor/debug-b95436.log", "a", encoding="utf-8") as logf:
        logf.write(json.dumps(rec, ensure_ascii=False) + "\n")
# #endregion

from ..http.sse import SSEQueue, write_sse
from ..swd.bandwidth import BandwidthMeter
from ..swd.client import (
    ACCESS_RW,
    DEFAULT_HOST,
    DEFAULT_HZ,
    DEFAULT_SYMBOL,
    KIND_PARAM,
    Stats,
    _f32,
    _i32,
    encode_scalar,
    find_latest_elf,
    list_data_symbols,
    resolve_symbol,
)
from ..swd.link import SwdLink
from ..swd.omsu import OmsuDecoder
from ..swd.plot_out import emit_swd_plot
from ..swd.recorder import Recorder
from ..swd.sampler import MAX_ARRAY_BYTES, Sampler
from ..swd.serial_link import SerialLink, parse_hex_payload
from .base import Feature, json_body, send_json

MAX_SYMBOLS = 64
DEFAULT_RATE_LIMIT_BPS = 8192
# 1 kHz OMSU 逐帧 SSE 会把浏览器打满，16ms 合一批。
PLOT_BATCH_S = 0.016
PLOT_BATCH_MAX = 256


class SwdFeature(Feature):
    id = "swd"
    title = "SWD Monitor"
    description = "OpenOCD SWD 内存符号非侵入式实时监视与调试"

    def __init__(self):
        super().__init__()
        self.sse = SSEQueue()
        self._clients: List[SSEQueue] = []
        self._swd_lock = self._lock

        # Default project fallback: check if ../radar or ./ exists
        default_proj = Path.cwd().parent / "radar"
        if not default_proj.exists():
            default_proj = Path.cwd()

        self.project = str(default_proj)
        # Manual symbols are opt-in. OmniScope data structures are discovered
        # independently from the ELF well-known symbols.
        self.symbols: List[str] = []
        self.hz = DEFAULT_HZ
        self.host = DEFAULT_HOST
        self.telnet_port: Optional[int] = None
        self.phase = "waiting"
        self.message = "等待 CLion / OpenOCD"
        self.elf: Optional[str] = None
        self.latest: Dict[str, dict] = {}
        self.stats = Stats()
        self.rate_limit_bps = DEFAULT_RATE_LIMIT_BPS
        self.plot_source = "uart"
        self.meter = BandwidthMeter()
        self.link = SwdLink(self.meter)
        self.sampler = Sampler(self, self.link, self.meter)
        self._omsu = OmsuDecoder()
        self._uart_plot_names: Dict[int, str] = {}
        self._dbg_uart_n = 0
        self._plot_batch_channels: Dict[int, str] = {}
        self._plot_batch_points: List[list] = []
        self._plot_batch_mono = 0.0

        log_dir = Path.cwd() / "logs" / "swd"
        self.recorder = Recorder(log_dir)
        self.serial = SerialLink(self.publish, self._on_uart_bytes)

    def attach(self, shell):
        p = getattr(self, "api_prefix", f"/api/{self.id}")
        shell.route(p + "/events", self._handle_events)
        shell.route(p + "/snapshot", self._handle_snapshot)
        shell.route(p + "/symbols", self._handle_symbols)
        shell.route(p + "/symbols/add", self._handle_symbols_add, methods=("POST",))
        shell.route(p + "/symbols/remove", self._handle_symbols_remove, methods=("POST",))
        shell.route(p + "/symbols/write", self._handle_symbols_write, methods=("POST",))
        shell.route(p + "/watch/table", self._handle_watch_table)
        shell.route(p + "/watch/array", self._handle_watch_array)
        shell.route(p + "/watch/write", self._handle_watch_write, methods=("POST",))
        shell.route(p + "/plot/uart_en", self._handle_plot_uart_en, methods=("POST",))
        shell.route(p + "/settings", self._handle_settings, methods=("POST",))
        shell.route(p + "/serial/ports", self._handle_serial_ports)
        shell.route(p + "/serial/open", self._handle_serial_open, methods=("POST",))
        shell.route(p + "/serial/close", self._handle_serial_close, methods=("POST",))
        shell.route(p + "/serial/send", self._handle_serial_send, methods=("POST",))
        shell.route(p + "/logs", self._handle_logs)
        shell.route(p + "/logs/stop", self._handle_logs_stop, methods=("POST",))
        shell.route(p + "/logs/resume", self._handle_logs_resume, methods=("POST",))

    def on_start(self, config):
        if "project" in config and config["project"]:
            self.project = str(Path(config["project"]).expanduser())
        if "symbols" in config and isinstance(config["symbols"], list):
            self.symbols = [str(s).strip() for s in config["symbols"]
                            if str(s).strip() and str(s).strip() != DEFAULT_SYMBOL][:MAX_SYMBOLS]
        if "hz" in config:
            self.hz = float(config["hz"])
        if "host" in config:
            self.host = str(config["host"])
        if "telnet_port" in config:
            tp = config["telnet_port"]
            self.telnet_port = int(tp) if tp not in (None, "", 0) else None
        if "rate_limit_bps" in config:
            try:
                self.rate_limit_bps = int(config["rate_limit_bps"])
            except (TypeError, ValueError):
                pass
        if "plot_source" in config and config["plot_source"]:
            source = str(config["plot_source"])
            if source not in ("swd", "uart"):
                raise ValueError("plot_source must be swd or uart")
            self.plot_source = source

    def on_stop(self):
        self._flush_plot_batch()
        self.recorder.stop()
        self.serial.close()

    # ------------------------------------------------------------------
    # SSE / state
    # ------------------------------------------------------------------
    def publish(self, event: dict) -> None:
        line = json.dumps(event, ensure_ascii=False)
        self.sse.put(line)
        with self._swd_lock:
            clients = list(self._clients)
        for q in clients:
            try:
                q.put(line)
            except Exception:
                pass

    def _flush_plot_batch(self) -> None:
        """把合批点一次性发给前端，避免 1 kHz 打爆 SSE。"""
        if not self._plot_batch_points:
            return
        emit_swd_plot(self.publish, self._plot_batch_channels, self._plot_batch_points)
        self._plot_batch_channels = {}
        self._plot_batch_points = []
        self._plot_batch_mono = 0.0

    def _queue_plot_points(self, channels: Dict[int, str], points: List[list]) -> None:
        """追加一批点；满 16ms 或 256 点再发射。"""
        self._plot_batch_channels.update(channels)
        self._plot_batch_points.extend(points)
        now = time.monotonic()
        if self._plot_batch_mono == 0.0:
            self._plot_batch_mono = now
        aged = now - self._plot_batch_mono >= PLOT_BATCH_S
        full = len(self._plot_batch_points) >= PLOT_BATCH_MAX
        if aged or full:
            self._flush_plot_batch()

    def _on_uart_bytes(self, chunk: bytes) -> None:
        """串口字节只认 OMSU+CRC；名字用 SWD 对照表。

        合批满 16ms 会 ``publish``，而 ``publish`` 还要拿 ``_swd_lock``。
        无 id / CRC 错当干扰丢掉。对照表本拍为空时沿用上次 SWD 读到的
        id→名字，避免 UART 已经在流、SWD 表还没灌上就把解开的帧扔掉。
        """
        with self._swd_lock:
            if self.plot_source != "uart":
                # #region agent log
                self._dbg_uart_n += 1
                if self._dbg_uart_n <= 8 or self._dbg_uart_n % 80 == 0:
                    _agent_dbg("E", "swd.py:_on_uart_bytes", "drop_not_uart", {
                        "plot_source": self.plot_source, "nchunk": len(chunk), "n": self._dbg_uart_n,
                    })
                # #endregion
                return
            names = self.sampler.plot_name_map()
            if names:
                self._uart_plot_names = names
            else:
                names = self._uart_plot_names
        omsu_frames = self._omsu.feed(chunk)
        # #region agent log
        self._dbg_uart_n += 1
        queued = 0
        if names:
            for frame in omsu_frames:
                queued += sum(1 for ch, _ts, _val in frame["points"] if names.get(ch))
        if self._dbg_uart_n <= 12 or self._dbg_uart_n % 40 == 0:
            _agent_dbg("C", "swd.py:_on_uart_bytes", "uart_rx", {
                "n": self._dbg_uart_n,
                "nchunk": len(chunk),
                "magic": chunk.find(b"OMSU") >= 0,
                "nframes": len(omsu_frames),
                "nnames": len(names),
                "names": list(names.values())[:8],
                "queued": queued,
                "serial_open": self.serial.status().get("open"),
            })
        # #endregion
        if not names:
            return
        rx_ts = int(time.time() * 1e6)
        for frame in omsu_frames:
            channels = {}
            points = []
            for ch, _ts, val in frame["points"]:
                name = names.get(ch)
                if not name:
                    continue
                channels[ch] = name
                points.append([ch, rx_ts, val])
            if points:
                self._queue_plot_points(channels, points)

    @staticmethod
    def _hex(addr: Optional[int]) -> Optional[str]:
        return f"0x{addr:08X}" if addr is not None else None

    def snapshot(self) -> dict:
        with self._swd_lock:
            return {
                "phase": self.phase,
                "message": self.message,
                "project": self.project,
                "elf": self.elf,
                "hz": self.hz,
                "host": self.host,
                "telnet_port": self.telnet_port,
                "symbols": [self.latest.get(name, {"name": name}) for name in self.symbols],
                "stats": {
                    "ok": self.stats.ok,
                    "fail": self.stats.fail,
                    "hz": round(self.stats.hz(), 2),
                    "rtt_p50": round(self.stats.percentile(50), 2),
                    "rtt_p95": round(self.stats.percentile(95), 2),
                },
                "rate_limit_bps": self.rate_limit_bps,
                "bps_used": round(self.meter.bps(), 1),
                "omniscope": {
                    "plot_addr": self._hex(self.sampler.plot_addr),
                    "watch_addr": self._hex(self.sampler.watch_addr),
                    "plot_ok": self.sampler.plot_ok,
                    "watch_ok": self.sampler.watch_ok,
                    "plot_channels": list(self.sampler.plot_channels),
                    "plot_dropped": self.sampler.plot_dropped,
                    "watch_count": (
                        len(self.sampler.watch_table["entries"])
                        if self.sampler.watch_table else 0
                    ),
                },
                "recording": bool(self.recorder and self.recorder.active),
                "log": self.recorder.path.name if self.recorder and self.recorder.path else "",
                "plot_source": self.plot_source,
                "serial": self.serial.status(),
            }

    def set_phase(self, phase: str, message: str, reset_stats: bool = False) -> None:
        with self._swd_lock:
            changed = phase != self.phase or message != self.message
            self.phase = phase
            self.message = message
            if reset_stats:
                self.stats = Stats()
        if changed or reset_stats:
            self.publish({"type": "state", **self.snapshot()})
            if phase == "streaming" and self.recorder is not None:
                self.recorder.ensure_started()

    def update_settings(self, body: dict) -> None:
        clear_uart = False
        with self._swd_lock:
            if "project" in body and body["project"]:
                self.project = str(Path(body["project"]).expanduser())
            if "hz" in body:
                hz = float(body["hz"])
                if hz <= 0 or hz > 50:
                    raise ValueError("hz must be in (0, 50]")
                self.hz = hz
            if "host" in body and body["host"]:
                self.host = str(body["host"])
            if "telnet_port" in body:
                port = body["telnet_port"]
                self.telnet_port = int(port) if port not in (None, "", 0) else None
            if "rate_limit_bps" in body and body["rate_limit_bps"] is not None:
                bps = int(body["rate_limit_bps"])
                if bps < 512 or bps > 1048576:
                    raise ValueError("rate_limit_bps must be in [512, 1048576]")
                self.rate_limit_bps = bps
            if "plot_source" in body and body["plot_source"]:
                source = str(body["plot_source"])
                if source not in ("swd", "uart"):
                    raise ValueError("plot_source must be swd or uart")
                if source != self.plot_source:
                    self._flush_plot_batch()
                    self.plot_source = source
                    self._omsu.reset()
                    self._uart_plot_names = {}
                    clear_uart = source != "uart"
        if clear_uart and self.sampler.uart_en_addr is not None:
            self.sampler.clear_uart_en()
        self.publish({"type": "state", **self.snapshot()})

    def add_symbol(self, name: str) -> None:
        name = name.strip()
        if not name:
            raise ValueError("empty symbol")
        with self._swd_lock:
            if name in self.symbols:
                return
            if len(self.symbols) >= MAX_SYMBOLS:
                raise ValueError(f"at most {MAX_SYMBOLS} symbols")
            self.symbols.append(name)
        self.publish({"type": "state", **self.snapshot()})

    def remove_symbol(self, name: str) -> None:
        with self._swd_lock:
            self.symbols = [s for s in self.symbols if s != name]
            self.latest.pop(name, None)
        self.publish({"type": "state", **self.snapshot()})

    def note_elf(self, elf: str) -> None:
        with self._swd_lock:
            self.elf = elf

    def note_error(self, name: str, message: str) -> None:
        row = {"name": name, "error": message, "t": time.time()}
        with self._swd_lock:
            self.latest[name] = row
            self.stats.record_fail()
        self.publish({"type": "sample", **row})

    def note_sample(self, sample) -> None:
        word = sample.words[0] if sample.words else 0
        row = {
            "name": sample.symbol,
            "addr": f"0x{sample.addr:08X}",
            "size": sample.size,
            "words": [f"{w:08x}" for w in sample.words],
            "u32": word,
            "i32": _i32(word),
            "f32": _f32(word) if sample.size <= 4 else None,
            "rtt_ms": round(sample.latency_ms, 2),
            "error": None,
            "t": time.time(),
        }
        with self._swd_lock:
            self.latest[sample.symbol] = row
            self.stats.record_ok(sample.latency_ms)
            row["hz"] = round(self.stats.hz(), 2)
        self.publish({"type": "sample", **row})
        if self.recorder is not None:
            self.recorder.write({"kind": "sample", **row})

    def run(self, stop_event):
        """连接与采样交给 Sampler。"""
        self.sampler.run(stop_event)

    # ------------------------------------------------------------------
    # HTTP handlers
    # ------------------------------------------------------------------
    def _handle_events(self, handler):
        q = SSEQueue()
        with self._swd_lock:
            self._clients.append(q)

        def _cleanup():
            with self._swd_lock:
                if q in self._clients:
                    self._clients.remove(q)

        # Send initial snapshot on connect
        snap = self.snapshot()
        q.put(json.dumps({"type": "state", **snap}, ensure_ascii=False))

        try:
            write_sse(handler, q)
        finally:
            _cleanup()

    def _handle_snapshot(self, handler):
        send_json(handler, self.snapshot())

    def _handle_symbols(self, handler):
        query = (handler.query.get("q") or [""])[0] if handler.query else ""
        try:
            elf = find_latest_elf(Path(self.project))
            rows = list_data_symbols(elf, query)
            send_json(handler, {"elf": str(elf), "symbols": rows})
        except RuntimeError as exc:
            send_json(handler, {"error": str(exc)}, code=400)

    def _handle_symbols_add(self, handler):
        body = json_body(handler)
        name = str(body.get("name", "")).strip()
        try:
            self.add_symbol(name)
            send_json(handler, {"ok": True, **self.snapshot()})
        except ValueError as exc:
            send_json(handler, {"error": str(exc)}, code=400)

    def _handle_symbols_remove(self, handler):
        body = json_body(handler)
        name = str(body.get("name", "")).strip()
        self.remove_symbol(name)
        send_json(handler, {"ok": True, **self.snapshot()})

    def _handle_settings(self, handler):
        body = json_body(handler)
        try:
            self.update_settings(body)
            send_json(handler, {"ok": True, **self.snapshot()})
        except ValueError as exc:
            send_json(handler, {"error": str(exc)}, code=400)

    def _handle_serial_ports(self, handler):
        send_json(handler, {"ports": self.serial.list_ports(), **self.serial.status()})

    def _handle_serial_open(self, handler):
        body = json_body(handler)
        try:
            self._omsu.reset()
            st = self.serial.open(str(body.get("port", "")), int(body.get("baud", 921600)))
            send_json(handler, st)
        except Exception as exc:
            send_json(handler, {"error": str(exc)}, code=400)

    def _handle_serial_close(self, handler):
        if self.sampler.uart_en_addr is not None:
            self.sampler.clear_uart_en()
        st = self.serial.close()
        send_json(handler, st)

    def _handle_serial_send(self, handler):
        body = json_body(handler)
        mode = str(body.get("mode", "text"))
        payload = str(body.get("data", ""))
        try:
            if mode == "hex":
                data = parse_hex_payload(payload)
            else:
                if body.get("newline"):
                    payload += "\n"
                data = payload.encode("utf-8")
            st = self.serial.send(data)
            send_json(handler, st)
        except Exception as exc:
            send_json(handler, {"error": str(exc)}, code=400)

    def _handle_logs(self, handler):
        name = (handler.query.get("name") or [""])[0] if handler.query else ""
        if not name:
            send_json(handler, {
                "logs": self.recorder.names(),
                "recording": self.recorder.active,
                "log": self.snapshot()["log"],
            })
            return
        log_dir = self.recorder.directory
        path = (log_dir / Path(name).name).resolve()
        if path.parent != log_dir.resolve() or not path.is_file():
            send_json(handler, {"error": "找不到日志"}, code=404)
            return
        lines = []
        for line in path.read_text(encoding="utf-8").splitlines():
            if line.strip():
                try:
                    lines.append(json.loads(line))
                except Exception:
                    pass
        send_json(handler, {"name": path.name, "events": lines})

    def _handle_logs_stop(self, handler):
        self.recorder.stop()
        send_json(handler, self.snapshot())

    def _handle_logs_resume(self, handler):
        self.recorder.resume()
        send_json(handler, self.snapshot())

    def _handle_symbols_write(self, handler):
        body = json_body(handler)
        name = str(body.get("name", "")).strip()
        value = body.get("value")
        fmt = str(body.get("fmt", "f32")).lower()
        addr_in = body.get("addr")
        if value is None:
            send_json(handler, {"ok": False, "error": "value is required"}, code=400)
            return

        if not self.link.connected():
            send_json(handler, {"ok": False, "error": "OpenOCD SWD 未连接，无法写入内存"}, code=503)
            return

        try:
            with self._swd_lock:
                if addr_in is not None:
                    addr = int(str(addr_in), 16) if str(addr_in).startswith("0x") else int(addr_in)
                elif name in self.latest and "addr" in self.latest[name] and self.latest[name]["addr"]:
                    addr = int(self.latest[name]["addr"], 16)
                else:
                    elf = find_latest_elf(Path(self.project))
                    addr, _ = resolve_symbol(elf, name)
            val_int = self.link.mww(addr, value, fmt)
        except Exception as e:
            send_json(handler, {"ok": False, "error": str(e)}, code=500)
            return

        send_json(handler, {"ok": True, "name": name, "addr": f"0x{addr:08X}", "val_int": f"0x{val_int:08X}"})

    # ------------------------------------------------------------------
    # Watch table / parameter handlers
    # ------------------------------------------------------------------
    def _public_watch(self) -> dict:
        table = self.sampler.watch_table or {"entries": []}
        return {
            "ok": True,
            "valid": bool(self.sampler.watch_ok),
            "entries": table.get("entries", []),
            "values": self.sampler.watch_values,
        }

    def _handle_watch_table(self, handler):
        send_json(handler, self._public_watch())

    def _handle_watch_array(self, handler):
        name = (handler.query.get("name") or [""])[0] if handler.query else ""
        table = self.sampler.watch_table or {}
        entry = next((e for e in table.get("entries", []) if e["name"] == name), None)
        if entry is None:
            send_json(handler, {"ok": False, "error": f"未找到监视项 {name}"}, code=404)
            return
        if not entry["is_array"]:
            send_json(handler, {"ok": False, "error": "目标不是数组项"}, code=400)
            return
        if entry["nbytes"] > MAX_ARRAY_BYTES:
            send_json(handler, {"ok": False, "error": f"数组过大 ({entry['nbytes']}B > {MAX_ARRAY_BYTES}B)"}, code=400)
            return
        if not self.link.connected():
            send_json(handler, {"ok": False, "error": "OpenOCD SWD 未连接"}, code=503)
            return
        try:
            data = self.link.read(entry["ptr"], entry["nbytes"])
        except Exception as exc:
            send_json(handler, {"ok": False, "error": str(exc)}, code=500)
            return
        send_json(handler, {
            "ok": True,
            "name": entry["name"],
            "rows": entry["rows"],
            "cols": entry["cols"],
            "elem_type": entry["elem_type"],
            "min": entry["min"],
            "max": entry["max"],
            "nbytes": entry["nbytes"],
            "b64": base64.b64encode(data).decode("ascii"),
        })

    def _handle_watch_write(self, handler):
        body = json_body(handler)
        name = str(body.get("name", "")).strip()
        value = body.get("value")
        if value is None:
            send_json(handler, {"ok": False, "error": "value is required"}, code=400)
            return
        table = self.sampler.watch_table or {}
        entry = next((e for e in table.get("entries", []) if e["name"] == name), None)
        if entry is None:
            # #region agent log
            _agent_dbg("A", "swd.py:_handle_watch_write", "entry_missing", {
                "name": name,
                "value": value,
                "entries": [e.get("name") for e in table.get("entries", [])],
                "watch_ok": self.sampler.watch_ok,
            })
            # #endregion
            send_json(handler, {"ok": False, "error": f"未找到监视项 {name}"}, code=404)
            return
        # Permission gate: only RW parameter scalars may be written.
        if entry["kind"] != KIND_PARAM or entry["access"] != ACCESS_RW or entry["is_array"]:
            send_json(handler, {"ok": False, "error": "只读监视项，禁止写入"}, code=403)
            return

        v = float(value)
        vmin, vmax, vstep = entry["min"], entry["max"], entry["step"]
        if vmax > vmin:
            v = min(max(v, vmin), vmax)
        if vstep > 0:
            v = round(v / vstep) * vstep

        if not self.link.connected():
            # #region agent log
            _agent_dbg("B", "swd.py:_handle_watch_write", "swd_disconnected", {
                "name": name, "v": v,
            })
            # #endregion
            send_json(handler, {"ok": False, "error": "OpenOCD SWD 未连接"}, code=503)
            return

        try:
            data = encode_scalar(entry["elem_type"], v)
            self.link.write(entry["ptr"], data)
            # #region agent log
            _agent_dbg("B", "swd.py:_handle_watch_write", "write_ok", {
                "name": name, "v": v, "ptr": entry.get("ptr"),
                "elem_type": entry.get("elem_type"), "nbytes": len(data),
                "hex": data.hex(),
            })
            # #endregion
        except Exception as exc:
            # #region agent log
            _agent_dbg("B", "swd.py:_handle_watch_write", "write_fail", {
                "name": name, "v": v, "error": str(exc),
            })
            # #endregion
            send_json(handler, {"ok": False, "error": str(exc)}, code=500)
            return

        self.publish({
            "type": "watch_sample",
            "name": entry["name"],
            "value": v,
            "kind": entry["kind"],
            "elem_name": entry["elem_name"],
            "t": time.time(),
        })
        send_json(handler, {"ok": True, "name": name, "value": v})

    def _handle_plot_uart_en(self, handler):
        """勾选通道时写 MCU 对应 ``uart_en[id]``；``clear`` 关掉全部。"""
        body = json_body(handler)
        try:
            if body.get("clear"):
                self.sampler.clear_uart_en()
                # #region agent log
                _agent_dbg("D", "swd.py:_handle_plot_uart_en", "clear", {
                    "uart_en_addr": self.sampler.uart_en_addr,
                })
                # #endregion
                send_json(handler, {"ok": True, "clear": True})
                return
            channel = int(body["channel"])
            enable = bool(body["enable"])
            self.sampler.write_uart_en(channel, enable)
            # #region agent log
            _agent_dbg("D", "swd.py:_handle_plot_uart_en", "write", {
                "channel": channel,
                "name": body.get("name"),
                "enable": enable,
                "uart_en_addr": self.sampler.uart_en_addr,
                "byte_addr": (self.sampler.uart_en_addr or 0) + channel,
            })
            # #endregion
            send_json(handler, {"ok": True, "channel": channel, "enable": enable})
        except Exception as exc:
            # #region agent log
            _agent_dbg("D", "swd.py:_handle_plot_uart_en", "fail", {
                "body": body, "error": str(exc),
                "uart_en_addr": self.sampler.uart_en_addr,
            })
            # #endregion
            send_json(handler, {"ok": False, "error": str(exc)}, code=500)
