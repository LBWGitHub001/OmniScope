"""ONNX → OpenVINO IR（``.xml`` + ``.bin``）。

默认不压缩 FP16，避免 ``save_model`` 把浮点权重压成半精度。
"""

from __future__ import annotations

from pathlib import Path


def onnx_to_ir(
    onnx_path: str | Path,
    xml_path: str | Path,
    compress_to_fp16: bool = False,
) -> None:
    """用官方 ``convert_model`` 把 ONNX 写成 IR。

    @param onnx_path: 输入 ``.onnx``。
    @param xml_path: 输出 ``.xml``，同名 ``.bin`` 一起写出。
    @param compress_to_fp16: 为真时才把浮点权重压成 FP16。
    @raises RuntimeError: 未安装 openvino，或转换失败。
    """
    try:
        import openvino as ov
    except ImportError as exc:
        raise RuntimeError("需要安装 openvino：pip install openvino") from exc

    onnx_path = Path(onnx_path)
    xml_path = Path(xml_path)
    if not onnx_path.is_file():
        raise RuntimeError(f"找不到 {onnx_path}")
    xml_path.parent.mkdir(parents=True, exist_ok=True)
    model = ov.convert_model(str(onnx_path))
    ov.save_model(model, str(xml_path), compress_to_fp16=compress_to_fp16)
