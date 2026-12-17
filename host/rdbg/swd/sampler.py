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
from .plot_out import emit_swd_plot
from .proto import (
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
SYM_UART_EN = "omniscope_plot_uart_en"

MAX_ARRAY_BYTES = 256 * 1024
PLOT_MAX_BATCH = 256
TABLE_HEADER_PERIOD_S = 10.0
WATCH_RESERVE_BPS = 2048


class Sampler:
    """发现固件结构、限速采样。HTTP 仍由 Feature 提供。"""

    def __init__(self, owner, link, meter):
        self.owner = owner
        self.link = link
        self.meter = meter
        self.plot_addr: Optional[int] = None
        self.watch_addr: Optional[int] = None
        self.uart_en_addr: Optional[int] = None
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
                                self._tick_watch()
                                if owner.symbols:
                                    for name in owner.symbols:
                                        if name not in resolved:
                                            continue
                                        if not self.meter.budget_ok(4, WATCH_RESERVE_BPS):
                                            break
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
        addrs = {"plot": None, "watch": None, "uart_en": None}
        for key, sym in (
            ("plot", SYM_PLOT),
            ("watch", SYM_WATCH),
            ("uart_en", SYM_UART_EN),
        ):
            try:
                addr, _size = resolve_symbol(elf, sym)
                addrs[key] = addr
            except RuntimeError:
                pass
        with self.owner._swd_lock:
            self.plot_addr = addrs["plot"]
            self.watch_addr = addrs["watch"]
            self.uart_en_addr = addrs["uart_en"]
            self.plot_ok = False
            self.watch_ok = False
            self.plot_channels = []
            self.plot_last_seq = 0
            self.plot_dropped = 0
            self.watch_table = None
            self.array_fetch = None
        if addrs["uart_en"] is not None:
            self.clear_uart_en()

    def _probe_omniscope(self) -> None:
        """校验魔数并加载通道/表项，失败则下次再试。

        通道是固件第一次 OMNISCOPE_PLOT 才注册的。若先探到 count=0 就
        把 plot_ok 钉死，UART 侧会一直只能显示 chN。count 变了要重读表。
        """
        if self.plot_addr is not None:
            try:
                hdr = parse_plot_header(self.link.read(self.plot_addr, PLOT_HEADER_SIZE))
            except RuntimeError:
                hdr = {"valid": False}
            if hdr["valid"]:
                count = hdr["channel_count"]
                if not self.plot_ok or count != len(self.plot_channels):
                    raw = self.link.read(
                        self.plot_addr + PLOT_HEADER_SIZE,
                        PLOT_MAX_CHANNELS * PLOT_CHANNEL_SIZE,
                    )
                    channels = parse_plot_channels(raw, count)
                    # SWD 读与固件注册通道不是原子的，空名先丢掉这次缓存。
                    if any(channel["active"] and not channel["name"] for channel in channels):
                        return
                    was_ok = self.plot_ok
                    with self.owner._swd_lock:
                        self.plot_ok = True
                        self.plot_channels = channels
                        self.plot_fifo_size = hdr["fifo_size"] or 1
                        if not was_ok:
                            self.plot_last_seq = hdr["write_seq"]
                    self.owner.publish({"type": "state", **self.owner.snapshot()})

        if self.watch_addr is not None and (
            not self.watch_ok or time.monotonic() >= self._table_due
        ):
            self._reload_watch_table()

    def _reload_watch_table(self) -> None:
        """首次读整表；之后只读 16B 头，count 变了才整表重载。"""
        try:
            if self.watch_ok and self.watch_table:
                hdr = self.link.read(self.watch_addr, WATCH_HEADER_SIZE)
                magic, _ver, count, _cap = struct.unpack_from("<4I", hdr)
                if magic != self.watch_table.get("magic"):
                    self.watch_ok = False
                    return
                if count == self.watch_table.get("count"):
                    self._table_due = time.monotonic() + TABLE_HEADER_PERIOD_S
                    return
            raw = self.link.read(
                self.watch_addr,
                WATCH_HEADER_SIZE + WATCH_ENTRY_SIZE * WATCH_MAX_ENTRIES,
            )
            table = parse_watch_table(raw)
        except RuntimeError:
            return
        if not table.get("valid"):
            return
        first = not self.watch_ok
        with self.owner._swd_lock:
            self.watch_ok = True
            self.watch_table = table
            self._table_due = time.monotonic() + TABLE_HEADER_PERIOD_S
        self.owner.publish({"type": "watch_table", "entries": table["entries"]})
        if first:
            self.owner.publish({"type": "state", **self.owner.snapshot()})

    def _tick_watch(self) -> None:
        """Watch 轮询：占用不超过 WATCH_RESERVE_BPS，剩余给 plot。"""
        if not self.watch_ok:
            return
        table = self.watch_table or {}
        for entry in table.get("entries", []):
            if not self.meter.budget_ok(entry["elem_size"] or 4, WATCH_RESERVE_BPS):
                return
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

    def plot_name_map(self) -> dict:
        """SWD 已读的 plot.channels：id → 名字。

        只收 ``active`` 且名字非空的项。UART 示波把这张表当合法 id 集，
        表空则全部丢掉，避免错帧冒出 chN。
        """
        return {
            channel["index"]: channel["name"]
            for channel in self.plot_channels
            if channel["active"] and channel["name"]
        }

    def write_uart_en(self, channel: int, enable: bool) -> None:
        """把 MCU ``omniscope_plot_uart_en[channel]`` 写成 0/1。

        Host 勾选通道时调用，不进 Watch。关某一路只挡串口。

        @param channel: 与 ``plot.channels[]`` 相同的下标。
        @param enable: 真则该路开始组 OMSU。
        """
        addr = self.uart_en_addr + channel
        self.link.write(addr, b"\x01" if enable else b"\x00")

    def clear_uart_en(self) -> None:
        """16 路全部关掉。切回 SWD FIFO 或断开串口时调用。"""
        for i in range(PLOT_MAX_CHANNELS // 4):
            self.link.mww(self.uart_en_addr + 4 * i, 0, "u32")

    def _tick_plot(self) -> None:
        """Plot 吃 Watch 预留之外的剩余带宽。数据源为 uart 时不排空 FIFO。"""
        if getattr(self.owner, "plot_source", "swd") == "uart":
            return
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
        emit_swd_plot(
            self.owner.publish,
            self.plot_name_map(),
            [[ch, ts, val] for (_seq, ch, ts, val) in points],
            dropped,
        )

    def _tick_array(self) -> None:
        """Watch 数组分块拉取，同样占用 WATCH_RESERVE_BPS。"""
        fetch = self.array_fetch
        if fetch is None:
            return
        if not self.meter.budget_ok(BLOCK_CHUNK_BYTES, WATCH_RESERVE_BPS):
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
