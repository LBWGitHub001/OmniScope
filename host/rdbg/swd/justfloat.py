"""JustFloat：n × f32 后跟 00 00 80 7F。无名固件兼容。"""

from __future__ import annotations

import struct
from typing import List

JUSTFLOAT_TAIL = b"\x00\x00\x80\x7f"


class JustFloatDecoder:
    """从字节流切 JustFloat 帧。"""

    def __init__(self) -> None:
        self._buf = bytearray()

    def reset(self) -> None:
        """丢掉未完成的半帧。"""
        self._buf.clear()

    def feed(self, data: bytes, n: int) -> List[List[float]]:
        """喂入串口字节，按 n 路 float 切帧。

        @param data: 新收到的字节。
        @param n: 通道数，与固件 Vofa 打包一致。
        @return: 每帧 n 个 float。
        """
        self._buf.extend(data)
        payload = n * 4
        out: List[List[float]] = []
        while True:
            idx = self._buf.find(JUSTFLOAT_TAIL)
            if idx < 0:
                keep = payload + 3
                if len(self._buf) > keep:
                    del self._buf[:-keep]
                break
            if idx < payload:
                del self._buf[: idx + 4]
                continue
            start = idx - payload
            raw = bytes(self._buf[start:idx])
            out.append(list(struct.unpack(f"<{n}f", raw)))
            del self._buf[: idx + 4]
        return out
