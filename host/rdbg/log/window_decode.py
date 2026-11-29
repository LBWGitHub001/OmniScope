"""按块解码 .rlog：JSON / JPEG，以及块合并。"""

from __future__ import annotations

import json
from bisect import bisect_right
from collections import defaultdict
from pathlib import Path

from .rlog import read_bytes
from .session import ingest_record, session_from_parts


def decode_chunk(index, chunk_i, cancel=None):
    """解码一块内的 JSON / JPEG。

    @param index: ``build_index`` 的返回值。
    @param chunk_i: 块序号。
    @param cancel: 可选，无参可调用对象，返回真则中止。
    @return: 解码后的 session 片段；被取消时返回 ``None``。
    @raises IndexError: 块序号越界。
    """
    chunks = index["chunks"]
    if chunk_i < 0 or chunk_i >= len(chunks):
        raise IndexError(chunk_i)
    spec = chunks[chunk_i]
    path = index["path"]
    t0 = index["t0_ns"]
    t0_mark = index["t0_mark_ns"]
    frames = []
    logs = []
    markers = []
    series = defaultdict(list)
    mem = 0
    sender = index.get("sender") or ""

    for rec in index["records"][spec["rec_begin"]:spec["rec_end"]]:
        if cancel is not None and cancel():
            return None
        raw = read_bytes(path, rec["payload_off"], rec["payload_len"])
        if raw is None:
            continue
        if rec["kind"] == "img":
            decoded = {
                "kind": "img",
                "ts": rec["ts"],
                "meta": rec.get("meta") or {},
                "jpeg": raw,
            }
        else:
            try:
                obj = json.loads(raw.decode("utf-8"))
            except Exception:
                obj = {"raw": raw.decode("utf-8", errors="replace")}
            if not isinstance(obj, dict):
                obj = {"value": obj}
            decoded = {"kind": "json", "ts": rec["ts"], "obj": obj}
        mem += ingest_record(
            decoded, t0, t0_mark, frames, logs, markers, series, sender
        )
        if rec["kind"] == "img":
            frames[-1]["i"] = rec["frame_i"]

    fields = sorted(series.keys())
    return session_from_parts(
        index["file"],
        index["path"],
        sender or index.get("sender") or Path(index["path"]).stem,
        t0,
        spec["t_end"],
        mem,
        frames,
        logs,
        markers,
        {k: series[k] for k in fields},
        fields,
        t0_mark_ns=t0_mark,
        chunk_i=chunk_i,
        t_begin=spec["t_begin"],
        t_end=spec["t_end"],
    )


def chunk_at_time(index, t):
    """返回时间 ``t`` 所在块序号。

    @param index: 索引 dict。
    @param t: 相对秒。
    @return: 块序号。
    """
    chunks = index["chunks"]
    if not chunks:
        return 0
    starts = [c["t_begin"] for c in chunks]
    i = bisect_right(starts, t) - 1
    if i < 0:
        return 0
    if i >= len(chunks):
        return len(chunks) - 1
    return i


def merge_decoded(parts, index):
    """合并已解码块，帧目录用全文件索引（不含像素）。

    @param parts: 解码块列表。
    @param index: 全文件索引。
    @return: 可供 ``public_meta`` 使用的 session dict。
    """
    frames_cat = sorted(
        (
            {"i": f["i"], "t": f["t"], "meta": f.get("meta") or {}}
            for f in index.get("frames") or []
        ),
        key=lambda f: (f["t"], f["i"]),
    )
    logs = []
    markers = []
    series = defaultdict(list)
    mem = 0
    fields_seen = []
    for part in parts:
        if not part:
            continue
        mem += int(part.get("memory_bytes") or 0)
        logs.extend(part.get("logs") or [])
        markers.extend(part.get("markers") or [])
        for name, pts in (part.get("series") or {}).items():
            series[name].extend(pts)
            if name not in fields_seen:
                fields_seen.append(name)
    logs.sort(key=lambda e: e["t"])
    markers.sort(key=lambda e: e["t"])
    for pts in series.values():
        pts.sort(key=lambda row: row[0])
    fields = sorted(series.keys())
    t_begin = min((p.get("t_begin") or 0.0) for p in parts) if parts else 0.0
    t_end = max((p.get("t_end") or 0.0) for p in parts) if parts else 0.0
    return {
        "file": index["file"],
        "path": index["path"],
        "sender": index["sender"],
        "t0_ns": index["t0_ns"],
        "t0_mark_ns": index["t0_mark_ns"],
        "duration": index["duration"],
        "memory_bytes": mem,
        "frames": frames_cat,
        "logs": logs,
        "markers": markers,
        "series": {k: series[k] for k in fields},
        "fields": fields,
        "t_begin": t_begin,
        "t_end": t_end,
    }


