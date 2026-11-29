"""Read RemoteLogger local .rlog (v1 JSON-only RLOG, v2 RLG2 json+jpeg)."""

import json
import os
import struct
import sys
from pathlib import Path

MAGIC_V1 = 0x524C4F47  # numeric "RLOG" (legacy)
MAGIC_V2 = 0x32474C52  # LE bytes "RLG2"
REC_JSON = 0x00
REC_IMG = 0x01


def identify_magic(hdr):
    """从 4 字节文件头识别 .rlog 版本。

    @param hdr: 文件开头的字节；不足 4 字节视为无效。
    @return: ``(magic, version, fmt)``，例如 ``(MAGIC_V2, "v2", "RLG2")``。
    @raises ValueError: 过短或魔数未知。
    """
    if hdr is None or len(hdr) < 4:
        raise ValueError("too short")
    magic = struct.unpack("<I", hdr)[0]
    if magic == MAGIC_V1:
        return magic, "v1", "RLOG"
    if magic == MAGIC_V2:
        return magic, "v2", "RLG2"
    raise ValueError(
        f"bad magic 0x{magic:08x} "
        f"(want 0x{MAGIC_V1:08x} or 0x{MAGIC_V2:08x})"
    )


def _read_exact(fp, n):
    buf = fp.read(n)
    if len(buf) != n:
        return None
    return buf


def _parse_json(ts, raw):
    try:
        obj = json.loads(raw.decode("utf-8"))
    except Exception:
        obj = {"raw": raw.decode("utf-8", errors="replace")}
    if not isinstance(obj, dict):
        obj = {"value": obj}
    if "ts" not in obj:
        obj["ts"] = ts
    return {"kind": "json", "ts": ts, "obj": obj}


def _meta_from(raw):
    try:
        meta = json.loads(raw.decode("utf-8"))
    except Exception:
        meta = {"raw": raw.decode("utf-8", errors="replace")}
    if not isinstance(meta, dict):
        meta = {"value": meta}
    return meta


def iter_records(path, include_jpeg=True):
    """Yield records in file order.

    json: {"kind": "json", "ts": int, "obj": dict}
    img:  {"kind": "img",  "ts": int, "meta": dict, "jpeg": bytes}
    """
    p = Path(path)
    try:
        fp = p.open("rb")
    except OSError as e:
        print(f"[rlog] open failed: {e}", file=sys.stderr)
        return

    with fp:
        try:
            magic, _version, _fmt = identify_magic(_read_exact(fp, 4))
        except ValueError as e:
            print(f"[rlog] {e}: {p}", file=sys.stderr)
            return
        if magic == MAGIC_V1:
            yield from _iter_v1(fp)
        else:
            yield from _iter_v2(fp, include_jpeg)


def iter_record_locs(path):
    """Yield record locations without loading JPEG bytes.

    JSON records skip the body as well; callers seek ``payload_off`` when they
    need the text. Image records still parse the small JSON meta header.

    Each item::

        {
          "kind": "json" | "img",
          "ts": int,
          "payload_off": int,  # JSON body or JPEG bytes
          "payload_len": int,
          "meta": dict,        # images only
        }

    @param path: `.rlog` 文件路径。
    @return: 记录位置的迭代器；打不开或魔数错误时为空。
    """
    p = Path(path)
    try:
        fp = p.open("rb")
    except OSError as e:
        print(f"[rlog] open failed: {e}", file=sys.stderr)
        return

    with fp:
        try:
            magic, _version, _fmt = identify_magic(_read_exact(fp, 4))
        except ValueError as e:
            print(f"[rlog] {e}: {p}", file=sys.stderr)
            return
        fp.seek(0, os.SEEK_END)
        end = fp.tell()
        fp.seek(4)
        if magic == MAGIC_V1:
            yield from _iter_v1_locs(fp, end)
        else:
            yield from _iter_v2_locs(fp, end)


def read_bytes(path, offset, length):
    """Read ``length`` bytes at ``offset``.

    @param path: 文件路径。
    @param offset: 起始偏移。
    @param length: 字节数。
    @return: 读到的字节；截断时返回 ``None``。
    @raises OSError: 打开失败。
    """
    with Path(path).open("rb") as fp:
        fp.seek(offset)
        buf = fp.read(length)
        if len(buf) != length:
            return None
        return buf


def summarize(path):
    """Count records and infer sender without keeping JPEG payloads."""
    n_json = n_img = 0
    name = ""
    for rec in iter_records(path, include_jpeg=False):
        if rec.get("kind") == "img":
            n_img += 1
            frm = (rec.get("meta") or {}).get("_from")
        else:
            n_json += 1
            frm = (rec.get("obj") or {}).get("_from")
        if not name and isinstance(frm, str) and frm:
            name = frm
    return n_json, n_img, name


def _iter_v1(fp):
    while True:
        hdr = _read_exact(fp, 12)
        if hdr is None:
            return
        ts, length = struct.unpack("<QI", hdr)
        raw = _read_exact(fp, length)
        if raw is None:
            print("[rlog] truncated v1 record, stop", file=sys.stderr)
            return
        yield _parse_json(ts, raw)


def _iter_v2(fp, include_jpeg):
    while True:
        hdr = _read_exact(fp, 1 + 8)
        if hdr is None:
            return
        typ = hdr[0]
        ts = struct.unpack_from("<Q", hdr, 1)[0]
        if typ == REC_JSON:
            ln = _read_exact(fp, 4)
            if ln is None:
                print("[rlog] truncated json header, stop", file=sys.stderr)
                return
            length = struct.unpack("<I", ln)[0]
            raw = _read_exact(fp, length)
            if raw is None:
                print("[rlog] truncated json, stop", file=sys.stderr)
                return
            yield _parse_json(ts, raw)
        elif typ == REC_IMG:
            ln = _read_exact(fp, 4)
            if ln is None:
                print("[rlog] truncated img meta header, stop", file=sys.stderr)
                return
            meta_len = struct.unpack("<I", ln)[0]
            meta_raw = _read_exact(fp, meta_len)
            if meta_raw is None:
                print("[rlog] truncated img meta, stop", file=sys.stderr)
                return
            ln = _read_exact(fp, 4)
            if ln is None:
                print("[rlog] truncated jpeg header, stop", file=sys.stderr)
                return
            jpg_len = struct.unpack("<I", ln)[0]
            if include_jpeg:
                jpeg = _read_exact(fp, jpg_len)
                if jpeg is None:
                    print("[rlog] truncated jpeg, stop", file=sys.stderr)
                    return
            else:
                cur = fp.tell()
                fp.seek(0, os.SEEK_END)
                end = fp.tell()
                if cur + jpg_len > end:
                    print("[rlog] truncated jpeg, stop", file=sys.stderr)
                    return
                fp.seek(cur + jpg_len)
                jpeg = b""
            yield {
                "kind": "img",
                "ts": ts,
                "meta": _meta_from(meta_raw),
                "jpeg": jpeg,
                "jpeg_len": jpg_len,
            }
        else:
            print(f"[rlog] unknown type 0x{typ:02x}, stop", file=sys.stderr)
            return


def _iter_v1_locs(fp, end):
    while True:
        hdr_off = fp.tell()
        hdr = _read_exact(fp, 12)
        if hdr is None:
            return
        ts, length = struct.unpack("<QI", hdr)
        payload_off = fp.tell()
        if payload_off + length > end:
            print("[rlog] truncated v1 record, stop", file=sys.stderr)
            return
        fp.seek(length, os.SEEK_CUR)
        yield {
            "kind": "json",
            "ts": ts,
            "payload_off": payload_off,
            "payload_len": length,
            "rec_off": hdr_off,
        }


def _iter_v2_locs(fp, end):
    while True:
        rec_off = fp.tell()
        hdr = _read_exact(fp, 1 + 8)
        if hdr is None:
            return
        typ = hdr[0]
        ts = struct.unpack_from("<Q", hdr, 1)[0]
        if typ == REC_JSON:
            ln = _read_exact(fp, 4)
            if ln is None:
                print("[rlog] truncated json header, stop", file=sys.stderr)
                return
            length = struct.unpack("<I", ln)[0]
            payload_off = fp.tell()
            if payload_off + length > end:
                print("[rlog] truncated json, stop", file=sys.stderr)
                return
            fp.seek(length, os.SEEK_CUR)
            yield {
                "kind": "json",
                "ts": ts,
                "payload_off": payload_off,
                "payload_len": length,
                "rec_off": rec_off,
            }
        elif typ == REC_IMG:
            ln = _read_exact(fp, 4)
            if ln is None:
                print("[rlog] truncated img meta header, stop", file=sys.stderr)
                return
            meta_len = struct.unpack("<I", ln)[0]
            meta_raw = _read_exact(fp, meta_len)
            if meta_raw is None:
                print("[rlog] truncated img meta, stop", file=sys.stderr)
                return
            ln = _read_exact(fp, 4)
            if ln is None:
                print("[rlog] truncated jpeg header, stop", file=sys.stderr)
                return
            jpg_len = struct.unpack("<I", ln)[0]
            payload_off = fp.tell()
            if payload_off + jpg_len > end:
                print("[rlog] truncated jpeg, stop", file=sys.stderr)
                return
            fp.seek(jpg_len, os.SEEK_CUR)
            yield {
                "kind": "img",
                "ts": ts,
                "payload_off": payload_off,
                "payload_len": jpg_len,
                "rec_off": rec_off,
                "meta": _meta_from(meta_raw),
            }
        else:
            print(f"[rlog] unknown type 0x{typ:02x}, stop", file=sys.stderr)
            return
