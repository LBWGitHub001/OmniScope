"""Dump 视频出口：ffmpeg libx264 或 OpenCV mp4v。选路在 ``open_video_sink``。"""

from __future__ import annotations

import os
import subprocess
import sys
from collections import deque
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

_DECODE_WORKERS_MAX = 8
_FFMPEG_STDERR_TAIL = 2000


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


class VideoSink:
    """约定 ``add`` / ``flush`` / ``close``，以及 ``failed`` 和已写帧数。"""

    n = 0
    cv2 = None
    _failed = False

    @property
    def failed(self):
        """编码器是否已放弃。"""
        return bool(self._failed)

    def add(self, jpeg):
        """写入一帧 JPEG。

        @param jpeg: JPEG 字节。
        @return: 已写入、失败或跳过。
        """
        raise NotImplementedError

    def flush(self):
        """写出缓冲。默认无缓冲。

        @return: 本轮额外计入的失败帧数。
        """
        return 0

    def close(self):
        """结束编码。

        @return: 输出文件可用。
        """
        raise NotImplementedError


class OpenCvSink(VideoSink):
    """逐帧解码写入 mp4v，不把整段 JPEG 留在内存。"""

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


class _PooledVideoSink(VideoSink):
    """并行 ``imdecode``，再按提交顺序交给 ``OpenCvSink``。"""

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
    def failed(self):
        return self._inner.failed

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


class FfmpegSink(VideoSink):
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


def open_video_sink(video_path, fps, n_img_total, on_log):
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
            sink = FfmpegSink(video_path, fps, exe, on_log=on_log)
            if sink.start():
                on_log("video=ffmpeg libx264")
                return sink
            reason = "ffmpeg start failed"
        else:
            reason = "no imageio-ffmpeg"
        on_log(f"video=opencv mp4v workers={workers} ({reason})")
    inner = OpenCvSink(video_path, fps, on_log=on_log)
    if workers <= 1:
        return inner
    return _PooledVideoSink(inner, workers)
