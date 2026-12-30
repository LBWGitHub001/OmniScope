"""Load .rlog into memory for local playback."""

import sys
from collections import defaultdict
from pathlib import Path

from .rlog import iter_records

SKIP_KEYS = frozenset({"_from", "_cache", "ts", "t_mark", "hb", "marker", "markers", "tf", "tfs"})


def _is_number(v):
    return isinstance(v, (int, float)) and not isinstance(v, bool)


def ingest_record(rec, t0, t0_mark, frames, logs, markers, series, sender):
    """把一条已解码记录写入曲线 / 日志 / 图像列表。

    @param rec: ``iter_records`` 风格的记录。
    @param t0: 文件首条时间戳（ns）。
    @param t0_mark: 曲线 mark 轴原点（ns）。
    @param frames: 图像列表，原地追加。
    @param logs: 日志列表，原地追加。
    @param markers: marker 列表，原地追加。
    @param series: ``defaultdict(list)``，原地追加。
    @param sender: 当前已知发送者，仅用于判断是否还要推断。
    @return: 本条计入的 JPEG 字节数。
    """
    ts = int(rec.get("ts") or 0)
    t_sec = (ts - t0) / 1e9
    mem = 0

    if rec.get("kind") == "img":
        jpeg = rec.get("jpeg") or b""
        mem = len(jpeg)
        meta = rec.get("meta") or {}
        frames.append({
            "t": t_sec,
            "meta": meta,
            "jpeg": jpeg,
        })
        return mem

    obj = rec.get("obj") or {}
    mark_raw = obj.get("t_mark", ts)
    try:
        mark_ns = int(mark_raw)
    except (TypeError, ValueError):
        mark_ns = ts
    t_mark_sec = (mark_ns - t0_mark) / 1e9
    if "hb" in obj:
        return 0
    if obj.get("_cache"):
        return 0
    if isinstance(obj.get("level"), str) and isinstance(obj.get("msg"), str):
        logs.append({
            "t": t_sec,
            "ts": ts,
            "level": obj["level"],
            "msg": obj["msg"],
        })
        return 0
    if "marker" in obj and isinstance(obj["marker"], dict):
        markers.append({"t": t_sec, "ts": ts, "marker": obj["marker"]})
    elif "markers" in obj and isinstance(obj["markers"], list):
        for m in obj["markers"]:
            if isinstance(m, dict):
                markers.append({"t": t_sec, "ts": ts, "marker": m})
    for k, v in obj.items():
        if k in SKIP_KEYS or k in ("level", "msg"):
            continue
        if _is_number(v):
            series[k].append([t_sec, t_mark_sec, float(v)])
    return 0


def session_from_parts(
    file_name,
    path,
    sender,
    t0,
    duration,
    mem,
    frames,
    logs,
    markers,
    series,
    fields,
    **extra
):
    """组装 session dict。

    @return: 与历史 ``load_session`` 相同键的字典，可带额外字段。
    """
    out = {
        "file": file_name,
        "path": path,
        "sender": sender,
        "t0_ns": t0,
        "duration": duration,
        "memory_bytes": mem,
        "frames": frames,
        "logs": logs,
        "markers": markers,
        "series": series,
        "fields": fields,
    }
    out.update(extra)
    return out


def load_session(path, max_bytes=None):
    """顺序读入整份日志。``max_bytes`` 已忽略，大文件请用按块加载。

    @param path: `.rlog` 路径。
    @param max_bytes: 保留参数，不再限制内存。
    @return: session dict。
    @raises FileNotFoundError: 不是文件。
    @raises ValueError: 空日志。
    """
    del max_bytes
    p = Path(path)
    if not p.is_file():
        raise FileNotFoundError(p)

    frames = []
    logs = []
    markers = []
    series = defaultdict(list)
    t0 = None
    t0_mark = None
    mem = 0
    sender = ""

    for rec in iter_records(p):
        ts = int(rec.get("ts") or 0)
        if t0 is None:
            t0 = ts
        if rec.get("kind") != "img" and t0_mark is None:
            obj = rec.get("obj") or {}
            if "hb" not in obj and not obj.get("_cache"):
                mark_raw = obj.get("t_mark", ts)
                try:
                    t0_mark = int(mark_raw)
                except (TypeError, ValueError):
                    t0_mark = ts
        if t0_mark is None:
            t0_mark = t0
        before = len(frames)
        mem += ingest_record(
            rec, t0, t0_mark, frames, logs, markers, series, sender
        )
        if not sender:
            if rec.get("kind") == "img":
                frm = (rec.get("meta") or {}).get("_from")
            else:
                frm = (rec.get("obj") or {}).get("_from")
            if isinstance(frm, str) and frm:
                sender = frm
        if rec.get("kind") == "img" and len(frames) > before:
            frames[-1]["i"] = len(frames) - 1

    if t0 is None:
        raise ValueError("empty log")

    frames.sort(key=lambda f: f["t"])
    logs.sort(key=lambda e: e["t"])
    duration = frames[-1]["t"] if frames else 0.0
    if series:
        last_t = max(max(pts[-1][0], pts[-1][1]) for pts in series.values() if pts)
        duration = max(duration, last_t)
    if logs:
        duration = max(duration, logs[-1]["t"])

    fields = sorted(series.keys())
    return session_from_parts(
        p.name,
        str(p.resolve()),
        sender or p.stem,
        t0,
        duration,
        mem,
        frames,
        logs,
        markers,
        {k: series[k] for k in fields},
        fields,
        t0_mark_ns=t0_mark,
    )


def load_session_or_exit(path, max_bytes=None):
    try:
        sess = load_session(path, max_bytes=max_bytes)
    except (FileNotFoundError, ValueError) as e:
        print(f"[replay] {e}", file=sys.stderr)
        raise SystemExit(1) from e
    mb = sess["memory_bytes"] / (1 << 20)
    print(
        f"[replay] loaded {sess['file']}  "
        f"frames={len(sess['frames'])} logs={len(sess.get('logs') or [])} "
        f"fields={len(sess['fields'])}  "
        f"duration={sess['duration']:.2f}s  mem≈{mb:.1f}MiB",
        file=sys.stderr,
    )
    return sess
