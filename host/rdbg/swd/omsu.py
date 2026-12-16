"""OMSU UART 帧：OMSU | type | n | ts_us | n × (id:u8, f32)。"""

from __future__ import annotations

import struct
from typing import List, Optional

OMSU_MAGIC = b"OMSU"
OMSU_TYPE_SAMPLES = 0x02
OMSU_MAX_CH = 16
OMSU_HEADER = 10  # magic4 + type + n + ts_us4


class OmsuDecoder:
    """从字节流切完整 OMSU 采样帧。"""

    def __init__(self) -> None:
        self._buf = bytearray()

    def reset(self) -> None:
        """丢掉未完成的半帧。"""
        self._buf.clear()

    def feed(self, data: bytes) -> List[dict]:
        """喂入串口字节，返回完整采样帧。

        @param data: 新收到的字节。
        @return: 每项含 ts_us 与 points [(id, ts_us, value), ...]。
        """
        self._buf.extend(data)
        out: List[dict] = []
        while True:
            frame = self._pop_frame()
            if frame is None:
                break
            out.append(frame)
        return out

    def _pop_frame(self) -> Optional[dict]:
        buf = self._buf
        idx = buf.find(OMSU_MAGIC)
        if idx < 0:
            if len(buf) >= 3:
                del buf[:-3]
            return None
        if idx > 0:
            del buf[:idx]
        if len(buf) < OMSU_HEADER:
            return None
        typ = buf[4]
        n = buf[5]
        if typ != OMSU_TYPE_SAMPLES or n > OMSU_MAX_CH:
            del buf[0]
            return None
        need = OMSU_HEADER + n * 5
        if len(buf) < need:
            return None
        ts_us = struct.unpack_from("<I", buf, 6)[0]
        points = []
        off = OMSU_HEADER
        for _ in range(n):
            ch = buf[off]
            val = struct.unpack_from("<f", buf, off + 1)[0]
            # 帧长仍按 n 切；id 越界的点丢掉，避免错帧把流切歪。
            if ch < OMSU_MAX_CH:
                points.append((ch, ts_us, val))
            off += 5
        del buf[:need]
        return {"ts_us": ts_us, "points": points}
