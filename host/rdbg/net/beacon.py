"""Beacon JSON 解析。不保存车队，也不发 who。"""


class Beacon:
    """一条 beacon 的字段。``name`` / ``ip`` 可以为空，由调用方决定是否接受。"""

    def __init__(self, name, ip, control, app):
        self.name = name
        self.ip = ip
        self.control = control
        self.app = app

    @classmethod
    def from_json(cls, msg):
        """从已解码的 JSON 对象取出 beacon。

        @param msg: ``json.loads`` 的结果。
        @return: ``Beacon``；不是 ``type=beacon`` 的对象，或 ``control`` 不是整数时为 ``None``。
        """
        if not isinstance(msg, dict) or msg.get("type") != "beacon":
            return None
        name = (msg.get("name") or "").strip()
        ip = (msg.get("ip") or "").strip()
        try:
            control = int(msg.get("control") or 15000)
        except (TypeError, ValueError):
            return None
        app = (msg.get("app") or "normal")
        app = app.strip().lower() if isinstance(app, str) else "normal"
        app = app or "normal"
        return cls(name, ip, control, app)
