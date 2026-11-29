"""Export .rlog into a folder: log.txt, plot.txt, and images.mp4."""

from __future__ import annotations

import json
import os
import struct
import subprocess
import sys
import time
from collections import deque
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from .rlog import MAGIC_V1, MAGIC_V2, iter_record_locs, iter_records

# 与记录端 kImgSaveFps 一致；扫描不到有效间隔时用它。
_DEFAULT_FPS = 30.0
_FPS_MIN = 1.0
_FPS_MAX = 120.0
_PROGRESS_INTERVAL_S = 0.2
_BAR_WIDTH = 24
_FPS_SERIES_MAX = 200
_FILE_NAMES = ("log.txt", "plot.txt", "images.mp4")
_DECODE_WORKERS_MAX = 8
_FFMPEG_STDERR_TAIL = 2000


def _rel_t(ts, t0):
    return (ts - t0) / 1e9


def _is_log(obj):
    return isinstance(obj.get("level"), str) and "msg" in obj


def _fmt_line(t_rel, typ, body):
    return f"[{t_rel:.6f}][{typ}]-----{body}"


def _median(values):
    """返回已排序副本的中位数。

    @param values: 非空数值序列。
    @return: 中位值；偶数长度取偏右那个，避免浮点平均抹掉真实间隔。
    """
    ordered = sorted(values)
    return ordered[len(ordered) // 2]


def fps_from_image_ts(img_ts):
    """用相邻图像时间戳估算合成视频帧率。

    只取正间隔的中位数，停录造成的大空洞不会把帧率拉低。

    @param img_ts: 按文件顺序的图像 ``ts``（纳秒）。
    @return: ``(fps, median_dt_ns)``；无法估计时 ``(None, None)``。
    """
    dts = []
    for prev, cur in zip(img_ts, img_ts[1:]):
        dt = int(cur) - int(prev)
        if dt > 0:
            dts.append(dt)
    if not dts:
        return None, None
    median_dt = _median(dts)
    if median_dt <= 0:
        return None, None
    fps = 1e9 / median_dt
    fps = max(_FPS_MIN, min(_FPS_MAX, fps))
    return round(fps, 2), median_dt


def inspect_rlog(path):
    """扫描 .rlog 结构，不读 JPEG 正文。

    @param path: `.rlog` 路径。
    @return: 含 format / 计数 / 估 fps 的 dict。
    @raises FileNotFoundError: 文件不存在。
    @raises ValueError: 过短或魔数错误。
    """
    p = Path(path).expanduser()
    if not p.is_file():
        raise FileNotFoundError(str(p))
    size = int(p.stat().st_size)
    with p.open("rb") as fp:
        hdr = fp.read(4)
    if len(hdr) < 4:
        raise ValueError("too short")
    magic = struct.unpack("<I", hdr)[0]
    if magic == MAGIC_V1:
        version, fmt = "v1", "RLOG"
    elif magic == MAGIC_V2:
        version, fmt = "v2", "RLG2"
    else:
        raise ValueError(f"bad magic 0x{magic:08x}")

    n_json = n_img = 0
    img_ts = []
    sender = ""
    for loc in iter_record_locs(p):
        if loc.get("kind") == "img":
            n_img += 1
            img_ts.append(int(loc.get("ts") or 0))
            if not sender:
                frm = (loc.get("meta") or {}).get("_from")
                if isinstance(frm, str) and frm:
                    sender = frm
        else:
            n_json += 1
    fps, median_dt = fps_from_image_ts(img_ts)
    median_dt_ms = (median_dt / 1e6) if median_dt else None
    return {
        "ok": True,
        "path": str(p.resolve()),
        "name": p.name,
        "size": size,
        "magic": magic,
        "version": version,
        "format": fmt,
        "n_json": n_json,
        "n_img": n_img,
        "n_total": n_json + n_img,
        "sender": sender,
        "fps": fps,
        "median_dt_ms": median_dt_ms,
    }


def fps_series_from_image_ts(img_ts):
    """把相邻图像间隔折成 ``{t, fps}`` 序列，过长则均匀下采样。

    @param img_ts: 按文件顺序的图像 ``ts``（纳秒）。
    @return: 最多 ``_FPS_SERIES_MAX`` 个点；不足两帧则为空列表。
    """
    if len(img_ts) < 2:
        return []
    t0 = int(img_ts[0])
    points = []
    for prev, cur in zip(img_ts, img_ts[1:]):
        dt = int(cur) - int(prev)
        if dt <= 0:
            continue
        fps = 1e9 / dt
        fps = max(_FPS_MIN, min(_FPS_MAX, fps))
        points.append({
            "t": round((int(cur) - t0) / 1e9, 4),
            "fps": round(fps, 2),
        })
    if len(points) <= _FPS_SERIES_MAX:
        return points
    step = (len(points) - 1) / float(_FPS_SERIES_MAX - 1)
    picked = []
    for i in range(_FPS_SERIES_MAX):
        picked.append(points[int(round(i * step))])
    return picked


def _file_bytes(path):
    try:
        if path.is_file():
            return int(path.stat().st_size)
    except OSError:
        pass
    return 0


def files_snapshot(out_dir, phase, video_ok=None, n_img_total=0, sink_failed=False):
    """三个输出文件的等待/生成中/完成/跳过状态。

    @param out_dir: 输出目录。
    @param phase: ``scan`` / ``write`` / ``done``。
    @param video_ok: 写出结束后视频是否成功；进行中为 ``None``。
    @param n_img_total: 扫描到的图像条数。
    @param sink_failed: VideoWriter / OpenCV 已失败。
    @return: 文件名到 ``{state, bytes}``。
    """
    out = Path(out_dir)
    result = {}
    for name in _FILE_NAMES:
        path = out / name
        nbytes = _file_bytes(path)
        if phase == "scan":
            state = "waiting"
        elif name == "images.mp4":
            if video_ok is False or sink_failed or (phase == "done" and nbytes == 0):
                state = "skipped"
            elif video_ok is True or (phase == "done" and nbytes > 0):
                state = "ready"
            elif n_img_total <= 0:
                state = "waiting"
            else:
                state = "writing"
        elif phase == "done":
            state = "ready" if nbytes > 0 else "skipped"
        else:
            state = "writing"
        result[name] = {"state": state, "bytes": nbytes}
    return result


class _Progress:
    """把扫描/写出进度节流后交给 ``on_event``。"""

    def __init__(self, on_event=None):
        self.on_event = on_event
        self.phase = "scan"
        self.progress = 0
        self.n_done = 0
        self.n_total = 0
        self.n_log = 0
        self.n_plot = 0
        self.n_img = 0
        self.n_img_total = 0
        self.n_err = 0
        self.fps = None
        self.median_dt_ms = None
        self.fps_series = []
        self.frame_i = 0
        self.t_rel = 0.0
        self.files = {}
        self.jpeg = None
        self._last = 0.0

    def log(self, msg):
        """立刻发出一条里程碑日志，并带上当前进度快照。"""
        self._send(log=msg, force=True, with_jpeg=False)

    def set_preview(self, jpeg, frame_i, t_rel):
        """记下最近一帧 JPEG，随下一次节流进度发出。"""
        if jpeg:
            self.jpeg = jpeg
        self.frame_i = int(frame_i)
        self.t_rel = float(t_rel)

    def update(self, *, phase=None, progress=None, n_done=None, n_total=None,
               fps=None, n_log=None, n_plot=None, n_img=None, n_img_total=None,
               n_err=None, median_dt_ms=None, fps_series=None, files=None,
               force=False):
        if phase is not None:
            self.phase = phase
        if progress is not None:
            self.progress = max(0, min(100, int(progress)))
        if n_done is not None:
            self.n_done = n_done
        if n_total is not None:
            self.n_total = n_total
        if fps is not None:
            self.fps = fps
        if n_log is not None:
            self.n_log = n_log
        if n_plot is not None:
            self.n_plot = n_plot
        if n_img is not None:
            self.n_img = n_img
        if n_img_total is not None:
            self.n_img_total = n_img_total
        if n_err is not None:
            self.n_err = n_err
        if median_dt_ms is not None:
            self.median_dt_ms = median_dt_ms
        if fps_series is not None:
            self.fps_series = fps_series
        if files is not None:
            self.files = files
        self._send(force=force)

    def snapshot(self, log=None, with_jpeg=False):
        ev = {
            "phase": self.phase,
            "progress": self.progress,
            "n_done": self.n_done,
            "n_total": self.n_total,
            "n_log": self.n_log,
            "n_plot": self.n_plot,
            "n_img": self.n_img,
            "n_img_total": self.n_img_total,
            "n_err": self.n_err,
            "fps": self.fps,
            "median_dt_ms": self.median_dt_ms,
            "fps_series": self.fps_series,
            "frame_i": self.frame_i,
            "t_rel": self.t_rel,
            "files": self.files,
        }
        if log is not None:
            ev["log"] = log
        if with_jpeg and self.jpeg:
            ev["jpeg"] = self.jpeg
        return ev

    def _send(self, log=None, force=False, with_jpeg=True):
        now = time.monotonic()
        if not force and now - self._last < _PROGRESS_INTERVAL_S:
            return
        self._last = now
        if self.on_event is not None:
            self.on_event(self.snapshot(log, with_jpeg=with_jpeg))


class _CliReporter:
    """命令行：stderr 画 ``\\r`` 进度条，日志单独成行。"""

    def __init__(self):
        self._bar_open = False

    def __call__(self, ev):
        log = ev.get("log")
        if log:
            self._end_bar()
            print(f"[dump] {log}", file=sys.stderr)
        phase = ev.get("phase") or ""
        if phase == "done":
            self._end_bar()
            return
        self._draw(ev)

    def _draw(self, ev):
        pct = int(ev.get("progress") or 0)
        filled = max(0, min(_BAR_WIDTH, int(round(_BAR_WIDTH * pct / 100.0))))
        bar = "#" * filled + "-" * (_BAR_WIDTH - filled)
        phase = ev.get("phase") or ""
        line = f"[dump] [{bar}] {pct:3d}% {phase}"
        if sys.stderr.isatty():
            sys.stderr.write("\r" + line)
            sys.stderr.flush()
            self._bar_open = True
        else:
            # 管道里没有回车刷新，约每 10% 打一行以免刷屏。
            if pct % 10 == 0 or phase in ("scan", "write") and pct == 0:
                print(line, file=sys.stderr)

    def _end_bar(self):
        if self._bar_open:
            sys.stderr.write("\n")
            sys.stderr.flush()
            self._bar_open = False


def _ffmpeg_exe():
    """返回 venv 里 imageio-ffmpeg 自带的 ffmpeg 路径，不用系统 PATH。

    @return: 可执行文件路径；包未装或文件不存在则为 ``None``。
    """
    try:
        import imageio_ffmpeg
    except ImportError:
        return None
    try:
        exe = imageio_ffmpeg.get_ffmpeg_exe()
    except Exception:
        return None
    if exe and Path(exe).is_file():
        return str(exe)
    return None


def _decode_jpeg(jpeg):
    """在工作线程里解码一帧 JPEG。OpenCV 会释放 GIL。

    @param jpeg: JPEG 字节。
    @return: BGR 图；空输入或解码失败为 ``None``。
    """
    if not jpeg:
        return None
    import cv2
    import numpy as np
    arr = np.frombuffer(jpeg, dtype=np.uint8)
    img = cv2.imdecode(arr, cv2.IMREAD_COLOR)
    return img


def _decode_workers():
    """OpenCV 兼容路径的解码线程数。"""
    return max(1, min(os.cpu_count() or 2, _DECODE_WORKERS_MAX))


class _VideoSink:
    """逐帧解码写入 mp4，不把整段 JPEG 留在内存。"""

    def __init__(self, out_path, fps, on_log=None):
        self.out_path = Path(out_path)
        self.fps = float(fps)
        self.on_log = on_log
        self.writer = None
        self.cv2 = None
        self.np = None
        self.w0 = 0
        self.h0 = 0
        self.n = 0
        self._failed = False

    def _log(self, msg):
        if self.on_log is not None:
            self.on_log(msg)
        else:
            print(f"[dump] {msg}", file=sys.stderr)

    def add(self, jpeg):
        """解码并写入一帧。

        @param jpeg: JPEG 字节。
        @return: ``True`` 已写入；``False`` 解码失败；``None`` 跳过。
        """
        if self._failed or not jpeg:
            return None
        img = _decode_jpeg(jpeg)
        if img is None:
            return False
        return self.write_frame(img)

    def write_frame(self, img):
        """把已解码的 BGR 帧写入 VideoWriter。

        @param img: OpenCV 图像。
        @return: ``True`` 已写入；``None`` 跳过。
        """
        if self._failed or img is None:
            return None
        if self.cv2 is None:
            try:
                import cv2
                import numpy as np
            except ImportError:
                self._log(
                    "opencv not installed; skip video "
                    "(use host/.venv via dump.sh, or pip install "
                    "opencv-python-headless)"
                )
                self._failed = True
                return None
            self.cv2 = cv2
            self.np = np

        if self.writer is None:
            h0, w0 = img.shape[:2]
            w0 += w0 % 2
            h0 += h0 % 2
            fourcc = self.cv2.VideoWriter_fourcc(*"mp4v")
            writer = self.cv2.VideoWriter(
                str(self.out_path), fourcc, self.fps, (w0, h0)
            )
            if not writer.isOpened():
                self._log(f"VideoWriter failed: {self.out_path}")
                self._failed = True
                return None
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
        return True

    def flush(self):
        """无缓冲；线程池包装器会覆盖。"""
        return 0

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


class _PooledVideoSink:
    """并行 ``imdecode``，再按提交顺序交给 ``_VideoSink``。"""

    def __init__(self, inner, workers):
        self._inner = inner
        self._workers = max(1, int(workers))
        self._bound = self._workers * 2
        self._ex = ThreadPoolExecutor(max_workers=self._workers)
        self._pending = deque()

    @property
    def cv2(self):
        return self._inner.cv2

    @property
    def n(self):
        return self._inner.n

    @property
    def _failed(self):
        return self._inner._failed

    def add(self, jpeg):
        """提交解码；积压超过上限时按序写出一帧。

        @param jpeg: JPEG 字节。
        @return: 被写出那帧的结果；尚未写出则为 ``True``。
        """
        if self._inner._failed or not jpeg:
            return None
        self._pending.append(self._ex.submit(_decode_jpeg, jpeg))
        if len(self._pending) > self._bound:
            return self._drain_one()
        return True

    def _drain_one(self):
        fut = self._pending.popleft()
        img = fut.result()
        if img is None:
            return False
        return self._inner.write_frame(img)

    def flush(self):
        """写出剩余已提交帧，返回解码失败条数。

        @return: ``imdecode`` 失败次数。
        """
        n_err = 0
        while self._pending:
            if self._drain_one() is False:
                n_err += 1
        return n_err

    def close(self):
        try:
            self.flush()
        finally:
            self._ex.shutdown(wait=True)
        return self._inner.close()


class _FfmpegSink:
    """把 JPEG 喂进 venv 内 ffmpeg stdin，多线程编 h264。"""

    def __init__(self, out_path, fps, exe, on_log=None):
        self.out_path = Path(out_path)
        self.fps = float(fps)
        self.exe = exe
        self.on_log = on_log
        self.proc = None
        self.n = 0
        self.cv2 = None
        self._failed = False
        self._stderr = b""

    def _log(self, msg):
        if self.on_log is not None:
            self.on_log(msg)
        else:
            print(f"[dump] {msg}", file=sys.stderr)

    def start(self):
        """启动 ffmpeg。成功才允许 ``add``。

        @return: 进程已起来。
        """
        cmd = [
            self.exe, "-y", "-nostdin", "-hide_banner", "-loglevel", "error",
            "-f", "mjpeg", "-framerate", str(self.fps), "-i", "pipe:0",
            "-c:v", "libx264", "-preset", "ultrafast", "-crf", "18",
            "-pix_fmt", "yuv420p", "-threads", "0", "-an",
            "-movflags", "+faststart",
            str(self.out_path),
        ]
        try:
            self.proc = subprocess.Popen(
                cmd,
                stdin=subprocess.PIPE,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.PIPE,
            )
        except OSError as e:
            self._log(f"ffmpeg start failed: {e}")
            self._failed = True
            self.proc = None
            return False
        if self.proc.stdin is None:
            self._failed = True
            self.proc = None
            return False
        return True

    def add(self, jpeg):
        """把一帧 JPEG 写入 ffmpeg stdin，不解码。

        @param jpeg: JPEG 字节。
        @return: ``True`` 已写入；``None`` 跳过或已失败。
        """
        if self._failed or self.proc is None or not jpeg:
            return None
        try:
            self.proc.stdin.write(jpeg)
        except (BrokenPipeError, OSError) as e:
            self._log(f"ffmpeg stdin: {e}")
            self._failed = True
            return None
        self.n += 1
        return True

    def flush(self):
        return 0

    def close(self):
        """关闭 stdin 并等待 ffmpeg 退出。

        @return: 输出文件可用。
        """
        if self.proc is None:
            return False
        try:
            _out, err = self.proc.communicate(timeout=120)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            _out, err = self.proc.communicate()
        except ValueError:
            # stdin 已关掉时 communicate 会 flush 失败，改 wait。
            try:
                self.proc.wait(timeout=120)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait()
            err = b""
            if self.proc.stderr is not None:
                err = self.proc.stderr.read() or b""
        self._stderr = err or b""
        code = self.proc.returncode
        self.proc = None
        if code not in (0, None):
            self._failed = True
            tail = (self._stderr or b"").decode("utf-8", errors="replace")
            tail = tail.strip()[-_FFMPEG_STDERR_TAIL:]
            if tail:
                self._log(f"ffmpeg exit {code}: {tail}")
            else:
                self._log(f"ffmpeg exit {code}")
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


def _open_video_sink(video_path, fps, n_img_total, on_log):
    """优先 ffmpeg，否则 OpenCV 线程池。整份 dump 只走一条路。

    @param video_path: ``images.mp4``。
    @param fps: 视频帧率。
    @param n_img_total: 扫描到的图像数；0 仍返回 OpenCV sink（无帧则 close 删空文件）。
    @param on_log: 进度日志。
    @return: sink 对象。
    """
    workers = _decode_workers()
    if n_img_total > 0:
        exe = _ffmpeg_exe()
        if exe:
            sink = _FfmpegSink(video_path, fps, exe, on_log=on_log)
            if sink.start():
                on_log("video=ffmpeg libx264")
                return sink
            reason = "ffmpeg start failed"
        else:
            reason = "no imageio-ffmpeg"
        on_log(f"video=opencv mp4v workers={workers} ({reason})")
    inner = _VideoSink(video_path, fps, on_log=on_log)
    if workers <= 1:
        return inner
    return _PooledVideoSink(inner, workers)


def _scan_rlog(path, prog):
    """扫描记录位置：计数、收集图像时间戳，不读 JPEG 正文。

    @param path: `.rlog` 路径。
    @param prog: 进度发射器。
    @return: ``(n_total, img_ts)``。
    """
    p = Path(path)
    try:
        size = p.stat().st_size
    except OSError:
        size = 0
    n_total = 0
    img_ts = []
    prog.update(phase="scan", progress=0, n_done=0, n_total=0, force=True)
    prog.log(f"scan {p.name}")
    for loc in iter_record_locs(p):
        n_total += 1
        if loc.get("kind") == "img":
            img_ts.append(int(loc.get("ts") or 0))
        off = int(loc.get("rec_off") or 0)
        pct = int(off * 100 / size) if size else 0
        prog.update(phase="scan", progress=pct, n_done=n_total, n_total=n_total)
    prog.update(
        phase="scan", progress=100, n_done=n_total, n_total=n_total, force=True
    )
    return n_total, img_ts


def dump_rlog(path, out_dir, fps=None, on_event=None):
    """把 `.rlog` 写出为 log.txt / plot.txt / images.mp4。

    先扫描记录位置估算视频帧率，再流式写出：日志/曲线立刻落盘。
    图像优先喂给 venv 内 ffmpeg 编 h264；否则线程池解码后按序写
    OpenCV mp4v。``fps`` 为 ``None`` 时按图像时间戳中位间隔自动检测；
    检测失败回落到 30。

    @param path: `.rlog` 路径。
    @param out_dir: 输出目录。
    @param fps: 视频帧率；``None`` 表示自动检测。
    @param on_event: 可选回调，收到含 ``phase`` / ``progress`` / ``log`` 的 dict。
    @return: 含计数与所用 fps 的 dict。
    """
    p = Path(path)
    out = Path(out_dir)
    out.mkdir(parents=True, exist_ok=True)
    prog = _Progress(on_event)

    n_total, img_ts = _scan_rlog(p, prog)
    n_img_total = len(img_ts)
    series = fps_series_from_image_ts(img_ts)
    prog.log(f"records={n_total} images={n_img_total}")

    override = fps is not None
    detected, median_dt = fps_from_image_ts(img_ts)
    median_dt_ms = None
    if override:
        used_fps = float(fps)
        prog.log(f"fps={used_fps:g} (override)")
        if median_dt:
            median_dt_ms = median_dt / 1e6
    elif detected is not None:
        used_fps = detected
        median_dt_ms = median_dt / 1e6
        prog.log(f"fps={used_fps:g} (median interval {median_dt_ms:.3f} ms)")
    else:
        used_fps = _DEFAULT_FPS
        prog.log(f"fps={used_fps:g} (fallback; not enough image intervals)")
    prog.update(
        fps=used_fps,
        n_total=n_total,
        n_img_total=n_img_total,
        median_dt_ms=median_dt_ms,
        fps_series=series,
        files=files_snapshot(out, "scan", n_img_total=n_img_total),
        force=True,
    )

    log_path = out / "log.txt"
    plot_path = out / "plot.txt"
    video_path = out / "images.mp4"
    sink = _open_video_sink(video_path, used_fps, n_img_total, prog.log)

    t0 = None
    n_log = n_plot = n_img = n_err = 0
    n_done = 0

    prog.update(
        phase="write",
        progress=0,
        n_done=0,
        n_total=n_total,
        files=files_snapshot(out, "write", n_img_total=n_img_total),
        force=True,
    )
    prog.log("write log.txt / plot.txt / images.mp4")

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
                jpeg = rec.get("jpeg") or b""
                wrote = sink.add(jpeg)
                if wrote is False:
                    n_err += 1
                if jpeg:
                    prog.set_preview(jpeg, n_img, t_rel)
            else:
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

            n_done += 1
            pct = int(n_done * 100 / n_total) if n_total else 100
            prog.update(
                phase="write",
                progress=pct,
                n_done=n_done,
                n_total=n_total,
                n_log=n_log,
                n_plot=n_plot,
                n_img=n_img,
                n_err=n_err,
                files=files_snapshot(
                    out, "write",
                    n_img_total=n_img_total,
                    sink_failed=sink._failed,
                ),
            )

        if t0 is None:
            log_fp.write("# (empty or unreadable file)\n")
            plot_fp.write("# (empty or unreadable file)\n")

    n_err += int(sink.flush() or 0)
    video_ok = sink.close()
    if n_img and not video_ok and sink.cv2 is not None and sink.n == 0:
        prog.log("no decodable JPEG frames; skip video")

    files = files_snapshot(
        out, "done", video_ok=video_ok, n_img_total=n_img_total,
        sink_failed=sink._failed,
    )
    info = {
        "n_log": n_log,
        "n_plot": n_plot,
        "n_img": n_img,
        "n_err": n_err,
        "n_total": n_total,
        "video": video_ok,
        "out_dir": str(out),
        "fps": used_fps,
        "median_dt_ms": median_dt_ms,
        "fps_series": series,
        "files": files,
    }
    vid = "images.mp4" if video_ok else "(no video)"
    prog.update(
        phase="done",
        progress=100,
        n_done=n_done,
        n_total=n_total,
        n_log=n_log,
        n_plot=n_plot,
        n_img=n_img,
        n_err=n_err,
        fps=used_fps,
        files=files,
        force=True,
    )
    prog.log(
        f"{out}  log={n_log} plot={n_plot} img={n_img} {vid} fps={used_fps:g}"
    )
    return info


def dump_rlog_to_path(rlog_path, output=None, fps=None):
    """命令行入口。``output=None`` 时写到 rlog 旁的 ``<stem>_dump/``。

    @param rlog_path: `.rlog` 路径。
    @param output: 输出目录；空则用默认旁路目录。
    @param fps: 显式帧率；``None`` 表示自动检测。
    @return: 退出码 0/1。
    """
    src = Path(rlog_path).expanduser().resolve()
    if not src.is_file():
        print(f"[dump] file not found: {src}", file=sys.stderr)
        return 1

    if output is None or output == "":
        out_dir = src.with_name(src.stem + "_dump")
    else:
        out_dir = Path(output).expanduser()

    reporter = _CliReporter()
    try:
        dump_rlog(src, out_dir, fps=fps, on_event=reporter)
    except OSError as e:
        reporter._end_bar()
        print(f"[dump] failed: {e}", file=sys.stderr)
        return 1
    return 0
