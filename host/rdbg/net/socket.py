"""UDP 套接字。只负责选项和收发，不解析任何协议。"""

import socket


class UdpSocket(socket.socket):
    """带复用选项的 IPv4 UDP 套接字。

    调用方继续使用 ``bind`` / ``send`` / ``recvfrom`` / ``close``。
    """

    def __init__(self, broadcast=False, reuse_port=False):
        """创建套接字并设置 ``SO_REUSEADDR``。

        @param broadcast: 是否允许广播。
        @param reuse_port: 是否尝试 ``SO_REUSEPORT``。系统不支持时忽略。
        """
        super().__init__(socket.AF_INET, socket.SOCK_DGRAM)
        self.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        if reuse_port and hasattr(socket, "SO_REUSEPORT"):
            try:
                self.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEPORT, 1)
            except OSError:
                pass
        if broadcast:
            self.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
