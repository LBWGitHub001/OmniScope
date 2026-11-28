"""按块加载 .rlog：索引全文件，只解码当前块并预取相邻块。"""

from __future__ import annotations

import json
import threading
from bisect import bisect_right
from collections import defaultdict
from pathlib import Path

from .rlog import iter_record_locs, read_bytes
from .session import ingest_record, session_from_parts

# 读取粒度，不是必须占满的内存配额。
CHUNK_BYTES = 100 << 20


def build_index(path, chunk_bytes=CHUNK_BYTES):
    """扫描记录偏移并按载荷字节切块，不读 JPEG 正文。

    @param path: `.rlog` 路径。
    @param chunk_bytes: 每块目标载荷大小；单条超过该值时独占一块。
    @return: 含 records/chunks/frames 的索引 dict。
    @raises FileNotFoundError: 路径不是文件。
    @raises ValueError: 文件为空或没有可读记录。
    """
    p = Path(path)
    if not p.is_file():
        raise FileNotFoundError(p)

    records = []
    frames = []
    sender = ""
    t0 = None
    payload_sum = 0
    chunks = []
    rec_begin = 0
    chunk_payload = 0
    chunk_t_begin = 0.0

    for loc in iter_record_locs(p):
        ts = int(loc.get("ts") or 0)
        if t0 is None:
            t0 = ts
        t_sec = (ts - t0) / 1e9
        payload_len = int(loc.get("payload_len") or 0)
        # 当前块已有内容且再塞这条会超过粒度时切新块。
        if chunk_payload and chunk_payload + payload_len > chunk_bytes:
            chunks.append({
                "i": len(chunks),
                "rec_begin": rec_begin,
                "rec_end": len(records),
                "t_begin": chunk_t_begin,
                "t_end": records[-1]["t"],
                "payload_bytes": chunk_payload,
            })
            rec_begin = len(records)
            chunk_payload = 0
            chunk_t_begin = t_sec

        rec = {
            "kind": loc["kind"],
            "ts": ts,
            "t": t_sec,
            "payload_off": int(loc["payload_off"]),
            "payload_len": payload_len,
        }
        if loc["kind"] == "img":
            meta = loc.get("meta") or {}
            rec["meta"] = meta
            rec["frame_i"] = len(frames)
            frames.append({
                "i": len(frames),
                "t": t_sec,
                "meta": meta,
                "jpeg_off": rec["payload_off"],
                "jpeg_len": payload_len,
            })
            if not sender:
                frm = meta.get("_from")
                if isinstance(frm, str) and frm:
                    sender = frm
        records.append(rec)
        payload_sum += payload_len
        if chunk_payload == 0:
            chunk_t_begin = t_sec
        chunk_payload += payload_len

    if t0 is None or not records:
        raise ValueError("empty log")

    chunks.append({
        "i": len(chunks),
        "rec_begin": rec_begin,
        "rec_end": len(records),
        "t_begin": chunk_t_begin,
        "t_end": records[-1]["t"],
        "payload_bytes": chunk_payload,
    })

    t0_mark = _peek_t0_mark(p, records, t0)
    if not sender:
        sender = _peek_sender(p, records) or p.stem

    duration = records[-1]["t"]
    return {
        "file": p.name,
        "path": str(p.resolve()),
        "sender": sender,
        "t0_ns": t0,
        "t0_mark_ns": t0_mark,
        "duration": duration,
        "payload_bytes": payload_sum,
        "records": records,
        "chunks": chunks,
        "frames": frames,
        "chunk_bytes": int(chunk_bytes),
    }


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


class ChunkedReplay:
    """按播放头维护当前块 + 预取块。线程安全。"""

    def __init__(self, path, chunk_bytes=CHUNK_BYTES):
        self.index = build_index(path, chunk_bytes=chunk_bytes)
        self._lock = threading.RLock()
        self._decoded = {}
        self._t = 0.0
        self._direction = 1
        self._gen = 0
        self._token = 0
        self._current = 0

    def bootstrap(self):
        """同步解码第 0 块并预取第 1 块。"""
        self.maintain(force=True)

    def set_cursor(self, t):
        """更新播放头。快速拖动会作废进行中的解码。

        @param t: 相对秒。
        """
        dur = self.index["duration"]
        nt = max(0.0, min(float(t), dur))
        with self._lock:
            prev_t = self._t
            self._t = nt
            if nt < prev_t - 1e-9:
                self._direction = -1
            elif nt > prev_t + 1e-9:
                self._direction = 1
            target = chunk_at_time(self.index, nt)
            if target != self._current:
                self._token += 1

    def maintain(self, force=False):
        """保证当前块在内存中，并预取相邻块、丢掉离开的块。

        @param force: 为真时即使块未变也检查预取。
        @return: 世代是否变化。
        """
        with self._lock:
            t = self._t
            direction = self._direction
            token = self._token
            current = chunk_at_time(self.index, t)
            self._current = current
            n = len(self.index["chunks"])
            prefetch = current + direction
            if prefetch < 0 or prefetch >= n:
                # 播放方向没有下一块时，留着另一侧，避免文件头尾只剩空块。
                other = current - direction
                prefetch = other if 0 <= other < n else None
            want = {current}
            if prefetch is not None:
                want.add(prefetch)
            missing = [i for i in sorted(want) if i not in self._decoded]

        changed = False
        for idx in missing:
            part = decode_chunk(
                self.index, idx, cancel=lambda tok=token: self._cancelled(tok)
            )
            if part is None:
                return changed
            with self._lock:
                if self._cancelled(token):
                    return changed
                self._decoded[idx] = part
                changed = True

        with self._lock:
            drop = [i for i in self._decoded if i not in want]
            for i in drop:
                del self._decoded[i]
                changed = True
            if changed or force:
                if changed:
                    self._gen += 1
        return changed

    def snapshot(self):
        """当前已加载块的对外快照。"""
        with self._lock:
            parts = [self._decoded[i] for i in sorted(self._decoded)]
            gen = self._gen
            current = self._current
            loaded = sorted(self._decoded)
        merged = merge_decoded(parts, self.index)
        merged["gen"] = gen
        merged["chunk"] = current
        merged["loaded"] = loaded
        merged["chunks"] = len(self.index["chunks"])
        return merged

    def read_frame(self, frame_i):
        """优先用已解码块，否则按目录从磁盘读一帧 JPEG。

        @param frame_i: 全文件帧序号。
        @return: JPEG 字节；没有则 ``None``。
        """
        frames = self.index.get("frames") or []
        if frame_i < 0 or frame_i >= len(frames):
            return None
        with self._lock:
            for part in self._decoded.values():
                for fr in part.get("frames") or []:
                    if fr.get("i") == frame_i and fr.get("jpeg"):
                        return fr["jpeg"]
        cat = frames[frame_i]
        return read_bytes(self.index["path"], cat["jpeg_off"], cat["jpeg_len"])

    def _cancelled(self, token):
        with self._lock:
            return self._token != token


def _peek_t0_mark(path, records, t0):
    for rec in records:
        if rec["kind"] != "json":
            continue
        raw = read_bytes(path, rec["payload_off"], rec["payload_len"])
        if raw is None:
            continue
        try:
            obj = json.loads(raw.decode("utf-8"))
        except Exception:
            continue
        if not isinstance(obj, dict) or "hb" in obj:
            continue
        mark_raw = obj.get("t_mark", rec["ts"])
        try:
            return int(mark_raw)
        except (TypeError, ValueError):
            return rec["ts"]
    return t0


def _peek_sender(path, records):
    for rec in records:
        if rec["kind"] != "json":
            continue
        raw = read_bytes(path, rec["payload_off"], rec["payload_len"])
        if raw is None:
            continue
        try:
            obj = json.loads(raw.decode("utf-8"))
        except Exception:
            continue
        if not isinstance(obj, dict):
            continue
        frm = obj.get("_from")
        if isinstance(frm, str) and frm:
            return frm
    return ""
