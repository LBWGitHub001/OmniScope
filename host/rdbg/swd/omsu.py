"""OMSU UART 帧：OMSU | type | n | n × (id:u8, f32) | crc16。"""

from __future__ import annotations

import struct
from typing import List, Optional

OMSU_MAGIC = b"OMSU"
OMSU_TYPE_SAMPLES = 0x02
OMSU_MAX_CH = 16
OMSU_HEADER = 6  # magic4 + type + n
OMSU_CRC_SIZE = 2
OMSU_CRC_POLY = 0x1021
OMSU_CRC_INIT = 0xFFFF


def crc16_ccitt(data: bytes) -> int:
    """CCITT CRC16，与固件 plot_uart.c 同一条多项式。

    @param data: type 到最后一个 f32，不含魔数和 crc。
    @return: 16 位 crc。
    """
    crc = OMSU_CRC_INIT
    for byte in data:
        crc ^= byte << 8
        for _ in range(8):
            if crc & 0x8000:
                crc = ((crc << 1) ^ OMSU_CRC_POLY) & 0xFFFF
            else:
                crc = (crc << 1) & 0xFFFF
    return crc


class OmsuDecoder:
    """从字节流切完整 OMSU 采样帧；CRC 错或非采样帧当干扰丢掉。"""

    def __init__(self) -> None:
        self._buf = bytearray()

    def reset(self) -> None:
        """丢掉未完成的半帧。"""
        self._buf.clear()

    def feed(self, data: bytes) -> List[dict]:
        """喂入串口字节，返回 CRC 通过的采样帧。

        @param data: 新收到的字节。
        @return: 每项含 points [(id, 0, value), ...]。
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
        if typ != OMSU_TYPE_SAMPLES or n == 0 or n > OMSU_MAX_CH:
            del buf[0]
            return None
        need = OMSU_HEADER + n * 5 + OMSU_CRC_SIZE
        if len(buf) < need:
            return None
        payload = bytes(buf[4 : need - OMSU_CRC_SIZE])
        got = struct.unpack_from("<H", buf, need - OMSU_CRC_SIZE)[0]
        if crc16_ccitt(payload) != got:
            del buf[0]
            return None
        points = []
        off = OMSU_HEADER
        for _ in range(n):
            ch = buf[off]
            val = struct.unpack_from("<f", buf, off + 1)[0]
            if ch < OMSU_MAX_CH:
                points.append((ch, 0, val))
            off += 5
        del buf[:need]
        return {"points": points}
