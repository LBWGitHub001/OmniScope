"""OpenOCD 连接循环：探测 OMPL/OMWT 并按优先级采样。"""

from __future__ import annotations

import base64
import struct
import time
from pathlib import Path
from typing import Dict, List, Optional

from .client import (
    BLOCK_CHUNK_BYTES,
    OpenOcdTelnet,
    candidate_ports,
    find_latest_elf,
    resolve_symbol,
    tcp_open,
)
from .proto import (
    KIND_PARAM,
    PLOT_CHANNEL_SIZE,
    PLOT_HEADER_SIZE,
    PLOT_MAX_CHANNELS,
    PLOT_POINT_SIZE,
    PLOT_POINTS_OFFSET,
    WATCH_ENTRY_SIZE,
    WATCH_HEADER_SIZE,
    WATCH_MAX_ENTRIES,
    decode_scalar,
    parse_plot_channels,
    parse_plot_header,
    parse_plot_points,
    parse_watch_table,
)

SYM_PLOT = "g_omniscope_plot"
SYM_WATCH = "g_omniscope_watch"
SYM_MAILBOX = "g_omniscope_mailbox"

MAX_ARRAY_BYTES = 256 * 1024
PLOT_MAX_BATCH = 256
TABLE_RELOAD_S = 2.0
PARAM_PERIOD_S = 1.0


class Sampler:
    """发现固件结构、限速采样。HTTP 仍由 Feature 提供。"""

    def __init__(self, owner, link, meter):
        self.owner = owner
        self.link = link
        self.meter = meter
        self.plot_addr: Optional[int] = None
        self.watch_addr: Optional[int] = None
        self.mailbox_addr: Optional[int] = None
        self.plot_ok = False
        self.watch_ok = False
        self.plot_channels: List[dict] = []
        self.plot_last_seq = 0
        self.plot_dropped = 0
        self.plot_fifo_size = 0
        self.watch_table: Optional[dict] = None
        self.watch_values: Dict[str, dict] = {}
        self.array_versions: Dict[str, int] = {}
        self.array_fetch: Optional[dict] = None
        self._param_due = 0.0
        self._table_due = 0.0
        self._state_due = 0.0

    def run(self, stop_event):
        """连 OpenOCD，直到停止事件。

        @param stop_event: 功能线程停止事件。
        """
        owner = self.owner
        while not stop_event.is_set():
            cfg = owner.snapshot()
            ports = candidate_ports(cfg["telnet_port"])
            port = next((p for p in ports if tcp_open(cfg["host"], p)), None)
            if port is None:
                owner.set_phase(
                    "waiting",
                    f"等待 OpenOCD telnet {cfg['host']}:{','.join(map(str, ports))}",
                )
                stop_event.wait(0.4)
                continue

            owner.set_phase("connecting", f"连接 {cfg['host']}:{port}", reset_stats=True)
            time.sleep(0.2)
            fail_streak = 0
            resolved: Dict[str, tuple] = {}
            elf_key = None
            try:
                with OpenOcdTelnet(cfg["host"], port, timeout=2.5) as client:
                    self.link.attach(client)
                    try:
                        owner.set_phase("streaming", f"正在读取 {cfg['host']}:{port}")
                        while not stop_event.is_set():
                            cfg = owner.snapshot()
                            interval = 1.0 / max(0.1, cfg["hz"])
                            t_loop = time.monotonic()
                            try:
                                elf = find_latest_elf(Path(cfg["project"]))
                            except RuntimeError as exc:
                                owner.set_phase("error", str(exc))
                                stop_event.wait(1.0)
                                break

                            key = (str(elf), elf.stat().st_mtime, tuple(owner.symbols))
                            if key != elf_key:
                                resolved = {}
                                owner.note_elf(str(elf))
                                for name in owner.symbols:
                                    try:
                                        resolved[name] = resolve_symbol(elf, name)
                                    except RuntimeError as exc:
                                        owner.note_error(name, str(exc))
                                elf_key = key
                                self._resolve_well_known(elf)

                            try:
                                self._probe_omniscope()
                            except (OSError, ConnectionError, TimeoutError):
                                raise
                            except Exception:
                                pass

                            if owner.phase != "streaming":
                                owner.set_phase("streaming", f"正在读取 {cfg['host']}:{port}")

                            now = time.monotonic()
                            try:
                                self._tick_params(now)
                                self._tick_monitors()
                                if owner.symbols:
                                    for name in owner.symbols:
                                        if name not in resolved:
                                            continue
                                        addr, size = resolved[name]
                                        try:
                                            sample = self.link.watch(addr, size, name)
                                        except RuntimeError as exc:
                                            owner.note_error(name, str(exc))
                                            fail_streak += 1
                                            continue
                                        owner.note_sample(sample)
                                        fail_streak = 0
                                self._tick_plot()
                                self._tick_array()
                            except (OSError, ConnectionError, TimeoutError) as exc:
                                owner.set_phase("reconnecting", str(exc))
                                break

                            if fail_streak >= 40:
                                owner.set_phase("reconnecting", "连续读取失败")
                                break
                            if fail_streak:
                                time.sleep(min(interval * (1.5 ** min(fail_streak, 6)), 1.0))
                                try:
                                    client.connect()
                                except OSError:
                                    break
                                continue

                            if t_loop >= self._state_due:
                                self._state_due = t_loop + 1.0
                                owner.publish({"type": "state", **owner.snapshot()})

                            spent = time.monotonic() - t_loop
                            stop_event.wait(max(0.0, interval - spent))
                    finally:
                        self.link.detach()
            except (OSError, ConnectionError, TimeoutError, RuntimeError) as exc:
                owner.set_phase("reconnecting", str(exc))
            stop_event.wait(0.5)

    def _resolve_well_known(self, elf: Path) -> None:
        addrs = {"plot": None, "watch": None, "mailbox": None}
        for key, sym in (("plot", SYM_PLOT), ("watch", SYM_WATCH), ("mailbox", SYM_MAILBOX)):
            try:
                addr, _size = resolve_symbol(elf, sym)
                addrs[key] = addr
            except RuntimeError:
                pass
        with self.owner._swd_lock:
            self.plot_addr = addrs["plot"]
            self.watch_addr = addrs["watch"]
            self.mailbox_addr = addrs["mailbox"]
            self.plot_ok = False
            self.watch_ok = False
            self.plot_channels = []
            self.plot_last_seq = 0
            self.plot_dropped = 0
            self.watch_table = None
            self.array_fetch = None

    def _probe_omniscope(self) -> None:
        """校验魔数并加载通道/表项，失败则下次再试。"""
        if self.plot_addr is not None and not self.plot_ok:
            try:
                hdr = parse_plot_header(self.link.read(self.plot_addr, PLOT_HEADER_SIZE))
            except RuntimeError:
                hdr = {"valid": False}
            if hdr["valid"]:
                raw = self.link.read(
                    self.plot_addr + PLOT_HEADER_SIZE,
                    PLOT_MAX_CHANNELS * PLOT_CHANNEL_SIZE,
                )
                channels = parse_plot_channels(raw, hdr["channel_count"])
                # SWD 读与固件注册通道不是原子的，空名先丢掉这次缓存。
                if any(channel["active"] and not channel["name"] for channel in channels):
                    return
                with self.owner._swd_lock:
                    self.plot_ok = True
                    self.plot_channels = channels
                    self.plot_fifo_size = hdr["fifo_size"] or 1
                    self.plot_last_seq = hdr["write_seq"]
                self.owner.publish({"type": "state", **self.owner.snapshot()})

        if self.watch_addr is not None and (
            not self.watch_ok or time.monotonic() >= self._table_due
        ):
            try:
                raw = self.link.read(
                    self.watch_addr,
                    WATCH_HEADER_SIZE + WATCH_ENTRY_SIZE * WATCH_MAX_ENTRIES,
                )
                table = parse_watch_table(raw)
            except RuntimeError:
                table = {"valid": False}
            if table.get("valid"):
                first = not self.watch_ok
                with self.owner._swd_lock:
                    self.watch_ok = True
                    self.watch_table = table
                    self._table_due = time.monotonic() + TABLE_RELOAD_S
                self.owner.publish({"type": "watch_table", "entries": table["entries"]})
                if first:
                    self.owner.publish({"type": "state", **self.owner.snapshot()})

    def _tick_params(self, now: float) -> None:
        """优先级 1：参数项 1 Hz。"""
        if not self.watch_ok or now < self._param_due:
            return
        self._param_due = now + PARAM_PERIOD_S
        table = self.watch_table or {}
        for entry in table.get("entries", []):
            if entry["kind"] != KIND_PARAM or entry["is_array"]:
                continue
            self._read_watch_scalar(entry)

    def _tick_monitors(self) -> None:
        """优先级 2：监视标量每拍；数组只探 version。"""
        if not self.watch_ok:
            return
        table = self.watch_table or {}
        for entry in table.get("entries", []):
            if entry["kind"] == KIND_PARAM:
                continue
            if entry["is_array"]:
                try:
                    ver_addr = (
                        self.watch_addr
                        + WATCH_HEADER_SIZE
                        + entry["index"] * WATCH_ENTRY_SIZE
                        + 36
                    )
                    ver = struct.unpack("<I", self.link.read(ver_addr, 4))[0]
                except RuntimeError:
                    continue
                entry["version"] = ver
                if ver != self.array_versions.get(entry["name"], None) and self.array_fetch is None:
                    if entry["nbytes"] <= MAX_ARRAY_BYTES:
                        self.array_fetch = {
                            "entry": dict(entry),
                            "offset": 0,
                            "buf": bytearray(),
                            "version": ver,
                        }
                continue
            self._read_watch_scalar(entry)

    def _read_watch_scalar(self, entry: dict) -> None:
        try:
            raw = self.link.read(entry["ptr"], entry["elem_size"])
            value = decode_scalar(entry["elem_type"], raw)
        except RuntimeError as exc:
            self.owner.note_error(entry["name"], str(exc))
            return
        row = {
            "type": "watch_sample",
            "name": entry["name"],
            "value": value,
            "kind": entry["kind"],
            "elem_name": entry["elem_name"],
            "t": time.time(),
        }
        with self.owner._swd_lock:
            self.watch_values[entry["name"]] = row
        self.owner.publish(row)

    def _tick_plot(self) -> None:
        """优先级 3：剩余带宽抽 plot FIFO。"""
        if not self.plot_ok or not self.meter.budget_ok(
            PLOT_HEADER_SIZE, self.owner.rate_limit_bps
        ):
            return
        try:
            hdr = parse_plot_header(self.link.read(self.plot_addr, PLOT_HEADER_SIZE))
        except RuntimeError:
            return
        if not hdr["valid"]:
            with self.owner._swd_lock:
                self.plot_ok = False
            return
        new = hdr["write_seq"] - self.plot_last_seq
        if new <= 0:
            return
        fifo = hdr["fifo_size"] or 1
        skipped = 0
        start = self.plot_last_seq
        if new > fifo:
            skipped = new - fifo
            start = hdr["write_seq"] - fifo
            new = fifo
        budget_bytes = max(0, int(self.owner.rate_limit_bps - self.meter.bps()))
        batch = min(new, PLOT_MAX_BATCH, budget_bytes // PLOT_POINT_SIZE)
        if batch <= 0:
            return

        base = self.plot_addr + PLOT_POINTS_OFFSET
        first_idx = start % fifo
        first_cnt = min(batch, fifo - first_idx)
        points: List[tuple] = []
        try:
            raw1 = self.link.read(base + first_idx * PLOT_POINT_SIZE, first_cnt * PLOT_POINT_SIZE)
            points.extend(parse_plot_points(raw1, first_cnt))
            rest = batch - first_cnt
            if rest > 0:
                raw2 = self.link.read(base, rest * PLOT_POINT_SIZE)
                points.extend(parse_plot_points(raw2, rest))
        except RuntimeError:
            return

        consumed = start + len(points)
        try:
            self.link.mww(self.plot_addr + 12, consumed, "u32")
        except RuntimeError:
            pass
        with self.owner._swd_lock:
            self.plot_last_seq = consumed
            self.plot_dropped += skipped
            dropped = self.plot_dropped
        self.owner.publish({
            "type": "swd_plot",
            "channels": {c["index"]: c["name"] for c in self.plot_channels},
            "points": [[ch, ts, val] for (_seq, ch, ts, val) in points],
            "dropped": dropped,
        })

    def _tick_array(self) -> None:
        """优先级 4：每拍一块数组载荷。"""
        fetch = self.array_fetch
        if fetch is None:
            return
        if not self.meter.budget_ok(BLOCK_CHUNK_BYTES, self.owner.rate_limit_bps):
            return
        entry = fetch["entry"]
        remaining = entry["nbytes"] - fetch["offset"]
        chunk = min(BLOCK_CHUNK_BYTES, remaining)
        try:
            data = self.link.read(entry["ptr"] + fetch["offset"], chunk)
        except RuntimeError:
            self.array_fetch = None
            return
        fetch["buf"].extend(data)
        fetch["offset"] += len(data)
        if fetch["offset"] >= entry["nbytes"]:
            self.array_versions[entry["name"]] = fetch["version"]
            self.array_fetch = None
            self.owner.publish({
                "type": "watch_array",
                "name": entry["name"],
                "rows": entry["rows"],
                "cols": entry["cols"],
                "elem_type": entry["elem_type"],
                "min": entry["min"],
                "max": entry["max"],
                "nbytes": entry["nbytes"],
                "b64": base64.b64encode(bytes(fetch["buf"])).decode("ascii"),
                "t": time.time(),
            })
