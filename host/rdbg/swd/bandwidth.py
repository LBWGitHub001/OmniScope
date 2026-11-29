"""SWD 读写的 1 秒滑动带宽计数。"""

from __future__ import annotations

import time


class BandwidthMeter:
    """滚动 1 秒窗口内的 payload 字节数。"""

    def __init__(self):
        self._samples = []

    def add(self, nbytes):
        """记一笔流量。

        @param nbytes: 本轮 payload 字节。
        """
        now = time.monotonic()
        self._samples.append((now, int(nbytes)))
        cutoff = now - 1.0
        self._samples = [(t, n) for (t, n) in self._samples if t >= cutoff]

    def bps(self):
        """最近 1 秒的字节速率。

        @return: 字节/秒。
        """
        now = time.monotonic()
        return float(sum(n for (t, n) in self._samples if t >= now - 1.0))

    def budget_ok(self, nbytes, limit):
        """再读 ``nbytes`` 是否仍不超过上限。

        @param nbytes: 即将读取的字节。
        @param limit: 每秒上限。
        @return: 未超限为真。
        """
        return self.bps() + nbytes <= limit
