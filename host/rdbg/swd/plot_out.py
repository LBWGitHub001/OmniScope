"""Plot 统一出口。SWD FIFO 和 UART 都发 type=swd_plot。"""

from __future__ import annotations

from typing import Callable, Mapping, Sequence


def emit_swd_plot(
    publish: Callable[[dict], None],
    channels: Mapping[int, str],
    points: Sequence[Sequence],
    dropped: int = 0,
) -> None:
    """把一批点推给前端。

    @param publish: Feature.publish。
    @param channels: 通道 id → 名字。
    @param points: [id, ts, value] 列表。
    @param dropped: 丢点数。
    """
    publish({
        "type": "swd_plot",
        "channels": dict(channels),
        "points": [list(item) for item in points],
        "dropped": dropped,
    })
