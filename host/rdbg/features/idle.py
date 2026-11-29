"""空转功能线程。Dump / Export / Netcheck 继承它。"""

from __future__ import annotations

import threading

from .base import Feature


class IdleFeature(Feature):
    """页面线程只等停止，不在 ``run`` 里做业务。"""

    def run(self, stop_event: threading.Event):
        """半秒醒一次，直到 ``stop_event`` 被置位。

        @param stop_event: 功能停止事件。
        """
        while not stop_event.wait(0.5):
            pass
