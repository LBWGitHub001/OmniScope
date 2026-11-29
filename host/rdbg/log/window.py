"""按块加载 .rlog：索引全文件，只解码当前块并预取相邻块。"""

from .window_cache import ChunkedReplay
from .window_decode import chunk_at_time, decode_chunk, merge_decoded
from .window_index import CHUNK_BYTES, build_index

__all__ = [
    "CHUNK_BYTES",
    "ChunkedReplay",
    "build_index",
    "chunk_at_time",
    "decode_chunk",
    "merge_decoded",
]
