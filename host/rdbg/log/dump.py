"""Export .rlog into a folder: log.txt, plot.txt, and images.mp4."""

from __future__ import annotations

import json
import sys
from pathlib import Path

from .rlog import iter_records


def _rel_t(ts, t0):
    return (ts - t0) / 1e9


def _is_log(obj):
    return isinstance(obj.get("level"), str) and "msg" in obj


def _fmt_line(t_rel, typ, body):
    return f"[{t_rel:.6f}][{typ}]-----{body}"


class _VideoSink:
    """逐帧解码写入 mp4，不把整段 JPEG 留在内存。"""

    def __init__(self, out_path, fps):
        self.out_path = Path(out_path)
        self.fps = float(fps)
        self.writer = None
        self.cv2 = None
        self.np = None
        self.w0 = 0
        self.h0 = 0
        self.n = 0
        self._failed = False

    def add(self, jpeg):
        if self._failed or not jpeg:
            return
        if self.cv2 is None:
            try:
                import cv2
                import numpy as np
            except ImportError:
                print(
                    "[dump] opencv not installed; skip video "
                    "(use host/.venv via dump.sh, or pip install "
                    "opencv-python-headless)",
                    file=sys.stderr,
                )
                self._failed = True
                return
            self.cv2 = cv2
            self.np = np

        arr = self.np.frombuffer(jpeg, dtype=self.np.uint8)
        img = self.cv2.imdecode(arr, self.cv2.IMREAD_COLOR)
        if img is None:
            return

        if self.writer is None:
            h0, w0 = img.shape[:2]
            w0 += w0 % 2
            h0 += h0 % 2
            fourcc = self.cv2.VideoWriter_fourcc(*"mp4v")
            writer = self.cv2.VideoWriter(
                str(self.out_path), fourcc, self.fps, (w0, h0)
            )
            if not writer.isOpened():
                print(f"[dump] VideoWriter failed: {self.out_path}", file=sys.stderr)
                self._failed = True
                return
            self.writer = writer
            self.w0 = w0
            self.h0 = h0

        h, w = img.shape[:2]
        if (h, w) != (self.h0, self.w0):
            canvas = self.np.zeros((self.h0, self.w0, 3), dtype=img.dtype)
            hh = min(h, self.h0)
            ww = min(w, self.w0)
            canvas[:hh, :ww] = img[:hh, :ww]
            img = canvas
        self.writer.write(img)
        self.n += 1

    def close(self):
        if self.writer is not None:
            self.writer.release()
            self.writer = None
        ok = (
            not self._failed
            and self.n > 0
            and self.out_path.is_file()
            and self.out_path.stat().st_size > 0
        )
        if not ok and self.out_path.exists() and self.n == 0:
            try:
                self.out_path.unlink()
            except OSError:
                pass
        return ok


def dump_rlog(path, out_dir, fps=10.0):
    """Write log.txt / plot.txt / images.mp4 under out_dir.

    按记录流式写出：日志/曲线立刻落盘，图像解码一帧写入一帧。

    @param path: `.rlog` 路径。
    @param out_dir: 输出目录。
    @param fps: 视频帧率。
    @return: 含计数的 dict。
    """
    p = Path(path)
    out = Path(out_dir)
    out.mkdir(parents=True, exist_ok=True)

    log_path = out / "log.txt"
    plot_path = out / "plot.txt"
    video_path = out / "images.mp4"
    sink = _VideoSink(video_path, fps)

    t0 = None
    n_log = n_plot = n_img = 0

    with log_path.open("w", encoding="utf-8") as log_fp, \
         plot_path.open("w", encoding="utf-8") as plot_fp:
        log_fp.write(f"# rlog dump log: {p.name}\n")
        plot_fp.write(f"# rlog dump plot: {p.name}\n")

        for rec in iter_records(p, include_jpeg=True):
            ts = int(rec.get("ts") or 0)
            if t0 is None:
                t0 = ts
                hdr = f"# source: {p}\n# t0_ns: {t0}\n"
                log_fp.write(hdr)
                plot_fp.write(hdr)
            t_rel = _rel_t(ts, t0)
            kind = rec.get("kind")

            if kind == "img":
                n_img += 1
                sink.add(rec.get("jpeg") or b"")
                continue

            obj = rec.get("obj") or {}
            if _is_log(obj):
                level = obj.get("level", "INFO")
                msg = obj.get("msg", "")
                log_fp.write(_fmt_line(t_rel, "LOG", f"[{level}] {msg}") + "\n")
                n_log += 1
            else:
                body = json.dumps(obj, ensure_ascii=False, separators=(",", ":"))
                plot_fp.write(_fmt_line(t_rel, "PLOT", body) + "\n")
                n_plot += 1

        if t0 is None:
            log_fp.write("# (empty or unreadable file)\n")
            plot_fp.write("# (empty or unreadable file)\n")

    video_ok = sink.close()
    if n_img and not video_ok and sink.cv2 is not None and sink.n == 0:
        print("[dump] no decodable JPEG frames; skip video", file=sys.stderr)

    return {
        "n_log": n_log,
        "n_plot": n_plot,
        "n_img": n_img,
        "video": video_ok,
        "out_dir": str(out),
    }


def dump_rlog_to_path(rlog_path, output=None, fps=10.0):
    """CLI helper. output=None → <stem>_dump/ next to the rlog.

    Returns exit code 0/1.
    """
    src = Path(rlog_path).expanduser().resolve()
    if not src.is_file():
        print(f"[dump] file not found: {src}", file=sys.stderr)
        return 1

    if output is None or output == "":
        out_dir = src.with_name(src.stem + "_dump")
    else:
        out_dir = Path(output).expanduser()

    try:
        info = dump_rlog(src, out_dir, fps=fps)
    except OSError as e:
        print(f"[dump] failed: {e}", file=sys.stderr)
        return 1

    vid = "images.mp4" if info["video"] else "(no video)"
    print(
        f"[dump] {info['out_dir']}  "
        f"log={info['n_log']} plot={info['n_plot']} img={info['n_img']} {vid}",
        file=sys.stderr,
    )
    return 0
