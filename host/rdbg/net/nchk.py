"""Netcheck 探测包。魔数 ``NCHK``，头为小端 ``magic, seq, t_ns``。"""

import struct


class NchkPacket:
    """无状态的 NCHK 打包和拆包。不含 echo 循环或 RTT 统计。"""

    MAGIC = b"NCHK"
    _HDR = struct.Struct("<4sIQ")
    SIZE = _HDR.size

    @classmethod
    def pack(cls, seq, t_ns, payload=b""):
        """拼出一帧探测包。

        @param seq: 序号。
        @param t_ns: 发送时刻，纳秒。
        @param payload: 头后面的填充字节。
        @return: 完整 UDP 载荷。
        """
        return cls._HDR.pack(cls.MAGIC, int(seq), int(t_ns)) + (payload or b"")

    @classmethod
    def unpack(cls, data):
        """拆包。长度不够或魔数不对时返回 ``None``。

        @param data: UDP 载荷。
        @return: ``(seq, t_ns, payload)`` 或 ``None``。
        """
        if data is None or len(data) < cls.SIZE or data[:4] != cls.MAGIC:
            return None
        _magic, seq, t_ns = cls._HDR.unpack_from(data)
        return seq, t_ns, data[cls.SIZE:]
