"""序列化的 OpenOCD telnet 读写，并计入带宽。"""

from __future__ import annotations

import threading
from contextlib import contextmanager

from .client import mdw_watch, mem_write, mww_write, read_block


class SwdLink:
    """一次只允许一条 telnet 命令。HTTP 与采样循环共用。"""

    def __init__(self, meter):
        self._lock = threading.Lock()
        self._client = None
        self.meter = meter

    def attach(self, client):
        """采样循环连上后挂上客户端。

        @param client: ``OpenOcdTelnet``。
        """
        with self._lock:
            self._client = client

    def detach(self):
        """断开后丢掉客户端引用。"""
        with self._lock:
            self._client = None

    @property
    def client(self):
        """当前 telnet 客户端；未连接为 ``None``。"""
        with self._lock:
            return self._client

    @contextmanager
    def exclusive(self):
        """占用 telnet，供连续两条命令不被采样循环插入。

        @return: 当前 ``OpenOcdTelnet``。
        """
        with self._lock:
            yield self._client

    def connected(self):
        """套接字是否仍可用。

        @return: 已连接为真。
        """
        client = self.client
        return client is not None and client.sock is not None

    def read(self, addr, nbytes):
        """按块 ``mdw``，并计入带宽。

        @param addr: 目标地址。
        @param nbytes: 字节数。
        @return: 读到的字节。
        """
        with self._lock:
            return read_block(self._client, addr, nbytes, on_bytes=self.meter.add)

    def watch(self, addr, size, name):
        """读一段并记流量，给 nm 符号监视用。

        @param addr: 目标地址。
        @param size: 字节数。
        @param name: 符号名。
        @return: ``mdw_watch`` 的样本。
        """
        with self._lock:
            sample = mdw_watch(self._client, addr, size, name)
        self.meter.add(size)
        return sample

    def mww(self, addr, val, fmt="u32"):
        """写一个字，并计入 4 字节。

        @param addr: 目标地址。
        @param val: 写入值。
        @param fmt: ``mww_write`` 的格式名。
        @return: 实际写入的 u32。
        """
        with self._lock:
            result = mww_write(self._client, addr, val, fmt)
        self.meter.add(4)
        return result

    def write(self, addr, data):
        """按 1/2/4 字节宽度写，走 ``mwb``/``mwh``/``mww``。

        @param addr: 目标地址。
        @param data: 小端载荷。
        """
        with self._lock:
            mem_write(self._client, addr, data)
        self.meter.add(len(data))
