"""回放块缓存：当前块加预取相邻块。"""

from __future__ import annotations

import threading

from .rlog import read_bytes
from .window_decode import chunk_at_time, decode_chunk, merge_decoded
from .window_index import CHUNK_BYTES, build_index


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


