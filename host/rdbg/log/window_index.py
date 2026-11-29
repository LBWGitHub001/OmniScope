"""全文件 .rlog 索引：记录偏移和块边界。不解码 JPEG。"""

from __future__ import annotations

import json
from pathlib import Path

from .rlog import iter_record_locs, read_bytes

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
