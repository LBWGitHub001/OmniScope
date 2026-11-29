"""OMPL / OMWT 结构体解析和标量编解码。不含 OpenOCD 连接。"""

from __future__ import annotations

import struct
from typing import Dict, List, Tuple

PLOT_MAGIC = 0x4F4D504C  # "OMPL"
PLOT_VERSION = 1
PLOT_HEADER_SIZE = 28  # magic..channel_count (7 words)
PLOT_MAX_CHANNELS = 16
PLOT_CHANNEL_SIZE = 28  # name[24] + active u32
PLOT_POINT_SIZE = 16  # seq, ts_us, channel, value
PLOT_POINTS_OFFSET = PLOT_HEADER_SIZE + PLOT_MAX_CHANNELS * PLOT_CHANNEL_SIZE  # 476

WATCH_MAGIC = 0x4F4D5754  # "OMWT"
WATCH_VERSION = 1
WATCH_HEADER_SIZE = 16  # magic, version, count, capacity
WATCH_MAX_ENTRIES = 32
WATCH_ENTRY_SIZE = 52
WATCH_NAME_LEN = 24

# omniscope_watch_entry_t.kind
KIND_MONITOR = 0
KIND_PARAM = 1
# omniscope_watch_entry_t.access
ACCESS_RO = 0
ACCESS_RW = 1

# elem_type -> (struct fmt char, size in bytes)
ELEM_TYPES: Dict[int, Tuple[str, int]] = {
    0: ("f", 4),  # OMNISCOPE_TYPE_F32
    1: ("i", 4),  # OMNISCOPE_TYPE_I32
    2: ("I", 4),  # OMNISCOPE_TYPE_U32
    3: ("h", 2),  # OMNISCOPE_TYPE_I16
    4: ("H", 2),  # OMNISCOPE_TYPE_U16
    5: ("b", 1),  # OMNISCOPE_TYPE_I8
    6: ("B", 1),  # OMNISCOPE_TYPE_U8
}
ELEM_TYPE_NAMES = {0: "f32", 1: "i32", 2: "u32", 3: "i16", 4: "u16", 5: "i8", 6: "u8"}


def parse_plot_header(data: bytes) -> dict:
    """解析 OMPL 公共头。

    @param data: 至少 ``PLOT_HEADER_SIZE`` 字节。
    @return: 含 magic / valid / FIFO 游标 / 通道数的 dict。
    @raises RuntimeError: 长度不够。
    """
    if len(data) < PLOT_HEADER_SIZE:
        raise RuntimeError("plot header short read")
    magic, version, write_seq, read_seq, dropped, fifo_size, channel_count = (
        struct.unpack_from("<7I", data)
    )
    return {
        "magic": magic,
        "valid": magic == PLOT_MAGIC,
        "version": version,
        "write_seq": write_seq,
        "read_seq": read_seq,
        "dropped": dropped,
        "fifo_size": fifo_size,
        "channel_count": min(channel_count, PLOT_MAX_CHANNELS),
    }


def parse_plot_channels(data: bytes, count: int) -> List[dict]:
    """解析通道名表。

    @param data: 紧跟公共头的通道数组。
    @param count: 固件声明的通道数。
    @return: 每项含 index / name / active。
    """
    channels: List[dict] = []
    for i in range(min(count, PLOT_MAX_CHANNELS)):
        off = i * PLOT_CHANNEL_SIZE
        if len(data) < off + PLOT_CHANNEL_SIZE:
            break
        raw = data[off:off + 24].split(b"\x00", 1)[0]
        active = struct.unpack_from("<I", data, off + 24)[0]
        channels.append({
            "index": i,
            "name": raw.decode("utf-8", errors="replace"),
            "active": bool(active),
        })
    return channels


def parse_plot_points(data: bytes, count: int) -> List[Tuple[int, int, int, float]]:
    """解码 FIFO 点为 ``(seq, channel, ts_us, value)``。

    @param data: 点数组原始字节。
    @param count: 期望点数。
    @return: 能完整解开的点；尾部截断则提前结束。
    """
    pts: List[Tuple[int, int, int, float]] = []
    for i in range(count):
        off = i * PLOT_POINT_SIZE
        if len(data) < off + PLOT_POINT_SIZE:
            break
        seq, ts_us, channel, value = struct.unpack_from("<3If", data, off)
        pts.append((seq, channel, ts_us, value))
    return pts


def _decode_name(raw: bytes) -> str:
    return raw.split(b"\x00", 1)[0].decode("utf-8", errors="replace")


def parse_watch_table(data: bytes) -> dict:
    """解析 OMWT 表头和全部条目。

    @param data: 从表头起的连续字节。
    @return: 含 valid / entries 的 dict。
    @raises RuntimeError: 表头长度不够。
    """
    if len(data) < WATCH_HEADER_SIZE:
        raise RuntimeError("watch table header short read")
    magic, version, count, capacity = struct.unpack_from("<4I", data)
    entries: List[dict] = []
    n = min(count, WATCH_MAX_ENTRIES)
    for i in range(n):
        off = WATCH_HEADER_SIZE + i * WATCH_ENTRY_SIZE
        if len(data) < off + WATCH_ENTRY_SIZE:
            break
        name = _decode_name(data[off:off + WATCH_NAME_LEN])
        ptr = struct.unpack_from("<I", data, off + 24)[0]
        elem_type, kind, access, _flags = struct.unpack_from("<4B", data, off + 28)
        rows, cols = struct.unpack_from("<2H", data, off + 32)
        ver = struct.unpack_from("<I", data, off + 36)[0]
        vmin, vmax, vstep = struct.unpack_from("<3f", data, off + 40)
        etype = ELEM_TYPES.get(elem_type)
        entries.append({
            "index": i,
            "name": name,
            "ptr": ptr,
            "elem_type": elem_type,
            "elem_name": ELEM_TYPE_NAMES.get(elem_type, "?"),
            "elem_size": etype[1] if etype else 0,
            "kind": kind,
            "access": access,
            "rows": rows,
            "cols": cols,
            "version": ver,
            "min": vmin,
            "max": vmax,
            "step": vstep,
            "is_array": rows * cols > 1,
            "nbytes": (etype[1] if etype else 0) * rows * cols,
        })
    return {
        "magic": magic,
        "valid": magic == WATCH_MAGIC,
        "version": version,
        "count": n,
        "capacity": capacity,
        "entries": entries,
    }


def decode_scalar(elem_type: int, data: bytes, offset: int = 0):
    """按固件 ``elem_type`` 解一个标量。

    @param elem_type: ``OMNISCOPE_TYPE_*``。
    @param data: 原始字节。
    @param offset: 起始偏移。
    @return: float 或 int。
    @raises RuntimeError: 未知类型。
    """
    fmt_size = ELEM_TYPES.get(elem_type)
    if not fmt_size:
        raise RuntimeError(f"unknown elem_type {elem_type}")
    return struct.unpack_from("<" + fmt_size[0], data, offset)[0]


def encode_scalar(elem_type: int, value) -> bytes:
    """把标量编成固件布局。

    @param elem_type: ``OMNISCOPE_TYPE_*``。
    @param value: 写入值。
    @return: 小端打包字节。
    @raises RuntimeError: 未知类型。
    """
    fmt_size = ELEM_TYPES.get(elem_type)
    if not fmt_size:
        raise RuntimeError(f"unknown elem_type {elem_type}")
    fmt, _size = fmt_size
    if fmt == "f":
        value = float(value)
    else:
        value = int(float(value))
    return struct.pack("<" + fmt, value)
