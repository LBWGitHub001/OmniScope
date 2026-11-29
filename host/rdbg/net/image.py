"""图像 UDP 头。只解析，不组帧。布局见 host/PROTOCOL.md。"""

import json
import struct

IMG_MARKER = 0xFF
IMG_FRAG_MARKER = 0xFE


class LegacyImage:
    """旧的整包 ``0xFF`` 图像。"""

    @staticmethod
    def sender(data):
        """读 meta 里的 ``_from``。解析失败返回空串。

        @param data: UDP 载荷。
        @return: 发送方名称。
        """
        if not data or data[0] != IMG_MARKER or len(data) < 17:
            return ""
        meta_len = struct.unpack_from("<I", data, 9)[0]
        meta_off = 13
        if len(data) < meta_off + meta_len:
            return ""
        try:
            meta = json.loads(data[meta_off:meta_off + meta_len].decode("utf-8"))
        except Exception:
            return ""
        if isinstance(meta, dict):
            frm = meta.get("_from")
            return frm if isinstance(frm, str) else ""
        return ""


class ImageFrag:
    """``0xFE`` 分片的公共头。"""

    @staticmethod
    def sender(data):
        """按严格 UTF-8 读 ``from``。失败返回空串。

        @param data: UDP 载荷。
        @return: 发送方名称。
        """
        if not data or data[0] != IMG_FRAG_MARKER or len(data) < 16:
            return ""
        from_len = data[15]
        if len(data) < 16 + from_len:
            return ""
        try:
            return data[16:16 + from_len].decode("utf-8")
        except Exception:
            return ""

    @staticmethod
    def header(data):
        """读组帧需要的公共头。``from`` 用替换解码，与原先组装器一致。

        @param data: UDP 载荷。
        @return: 含 ``ts`` / ``frame_seq`` / ``frag_idx`` / ``frag_cnt`` / ``sender`` / ``rest`` 的 dict；头不完整时为 ``None``。
        """
        if not data or data[0] != IMG_FRAG_MARKER or len(data) < 16:
            return None
        ts = struct.unpack_from("<Q", data, 1)[0]
        frame_seq, frag_idx, frag_cnt = struct.unpack_from("<HHH", data, 9)
        from_len = data[15]
        off = 16
        if from_len == 0 or len(data) < off + from_len:
            return None
        sender = data[off:off + from_len].decode("utf-8", errors="replace")
        off += from_len
        return {
            "ts": ts,
            "frame_seq": frame_seq,
            "frag_idx": frag_idx,
            "frag_cnt": frag_cnt,
            "sender": sender,
            "rest": data[off:],
        }
