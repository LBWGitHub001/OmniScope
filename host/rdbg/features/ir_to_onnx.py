"""OpenVINO IR (.xml + .bin) → ONNX，供 TensorRT 建 engine。"""

from __future__ import annotations

from pathlib import Path


def ir_to_onnx(xml_path: str | Path, onnx_path: str | Path) -> None:
    import numpy as np
    import onnx
    from onnx import TensorProto, helper, numpy_helper
    import openvino as ov

    xml_path = Path(xml_path)
    bin_path = xml_path.with_suffix(".bin")
    if not bin_path.is_file():
        raise RuntimeError(f"XML 需要同目录权重 {bin_path.name}")

    model = ov.Core().read_model(str(xml_path))
    initializers = []
    nodes = []
    inputs = []
    outputs = []
    produced = {}
    seq = 0

    def fresh(prefix: str) -> str:
        nonlocal seq
        seq += 1
        return f"{prefix}_{seq}"

    def tensor_of(output) -> str:
        key = (id(output.get_node()), output.get_index())
        if key not in produced:
            raise RuntimeError(f"缺少上游张量 {output.get_node().get_friendly_name()}")
        return produced[key]

    def bind(node, port: int, name: str) -> None:
        produced[(id(node), port)] = name

    def dtype_proto(etype) -> int:
        if hasattr(etype, "get_type_name"):
            name = etype.get_type_name()
        else:
            name = str(etype).lower()
        table = {
            "f32": TensorProto.FLOAT,
            "float32": TensorProto.FLOAT,
            "f16": TensorProto.FLOAT16,
            "f64": TensorProto.DOUBLE,
            "i32": TensorProto.INT32,
            "i64": TensorProto.INT64,
            "i8": TensorProto.INT8,
            "u8": TensorProto.UINT8,
            "boolean": TensorProto.BOOL,
            "bool": TensorProto.BOOL,
        }
        return table.get(name, TensorProto.FLOAT)

    def const_name(node) -> str:
        name = fresh("const")
        data = np.array(node.get_data())
        initializers.append(numpy_helper.from_array(data, name))
        bind(node, 0, name)
        return name

    def src(node, index: int) -> str:
        return tensor_of(node.input(index).get_source_output())

    def add_node(op_type: str, ins, outs, **attrs):
        nodes.append(helper.make_node(op_type, ins, outs, **attrs))

    for op in model.get_ordered_ops():
        kind = op.get_type_name()
        if kind == "Constant":
            const_name(op)
            continue
        if kind == "Parameter":
            name = fresh("input")
            et = dtype_proto(op.get_output_element_type(0))
            shape = [int(d) if str(d).lstrip("-").isdigit() else None for d in _dims(op)]
            inputs.append(helper.make_tensor_value_info(name, et, shape))
            bind(op, 0, name)
            continue
        if kind == "Result":
            outputs.append(
                helper.make_tensor_value_info(
                    src(op, 0),
                    dtype_proto(op.get_input_element_type(0)),
                    _static_dims(op.get_input_partial_shape(0)),
                )
            )
            continue

        out = fresh(kind.lower())
        bind(op, 0, out)
        attrs = op.get_attributes()

        if kind in ("Add", "Multiply", "Subtract", "Divide", "Greater"):
            table = {
                "Add": "Add",
                "Multiply": "Mul",
                "Subtract": "Sub",
                "Divide": "Div",
                "Greater": "Greater",
            }
            add_node(table[kind], [src(op, 0), src(op, 1)], [out])
        elif kind == "Mod":
            add_node("Mod", [src(op, 0), src(op, 1)], [out], fmod=0)
        elif kind == "Convert":
            dest = attrs.get("destination_type", "f32")
            dest_name = dest.get_type_name() if hasattr(dest, "get_type_name") else str(dest)
            add_node("Cast", [src(op, 0)], [out], to=dtype_proto(dest_name))
        elif kind == "Relu":
            add_node("Relu", [src(op, 0)], [out])
        elif kind == "Sigmoid":
            add_node("Sigmoid", [src(op, 0)], [out])
        elif kind == "Swish":
            sig = fresh("sigmoid")
            add_node("Sigmoid", [src(op, 0)], [sig])
            add_node("Mul", [src(op, 0), sig], [out])
        elif kind == "HSigmoid":
            # relu6(x + 3) / 6
            out = _hsigmoid(add_node, fresh, src(op, 0), out, initializers)
            bind(op, 0, out)
        elif kind == "HSwish":
            hsig = fresh("hsig")
            hsig = _hsigmoid(add_node, fresh, src(op, 0), hsig, initializers)
            add_node("Mul", [src(op, 0), hsig], [out])
        elif kind == "Softmax":
            add_node("Softmax", [src(op, 0)], [out], axis=int(attrs.get("axis", -1)))
        elif kind == "Concat":
            ins = [src(op, i) for i in range(op.get_input_size())]
            add_node("Concat", ins, [out], axis=int(attrs.get("axis", 0)))
        elif kind == "Transpose":
            perm = op.input(1).get_source_output().get_node()
            if perm.get_type_name() != "Constant":
                raise RuntimeError("Transpose 的顺序必须是常量")
            add_node("Transpose", [src(op, 0)], [out], perm=[int(v) for v in perm.get_data().reshape(-1)])
        elif kind == "Reshape":
            add_node("Reshape", [src(op, 0), src(op, 1)], [out])
        elif kind == "ShapeOf":
            add_node("Shape", [src(op, 0)], [out])
        elif kind == "Gather":
            add_node("Gather", [src(op, 0), src(op, 1)], [out], axis=_const_int(op, 2))
        elif kind == "ReduceMean":
            axes_node = op.input(1).get_source_output().get_node()
            if axes_node.get_type_name() != "Constant":
                raise RuntimeError("ReduceMean 的轴必须是常量")
            axes = [int(v) for v in axes_node.get_data().reshape(-1)]
            add_node(
                "ReduceMean",
                [src(op, 0)],
                [out],
                axes=axes,
                keepdims=1 if attrs.get("keep_dims", True) else 0,
            )
        elif kind == "Convolution":
            _conv(add_node, fresh, src, op, out, group=1, initializers=initializers)
        elif kind == "GroupConvolution":
            _group_conv(add_node, fresh, src, op, out, initializers)
        elif kind == "MaxPool":
            kernel = [int(k) for k in attrs["kernel"]]
            strides = [int(s) for s in attrs["strides"]]
            pb = [int(v) for v in attrs["pads_begin"]]
            pe = [int(v) for v in attrs["pads_end"]]
            add_node(
                "MaxPool",
                [src(op, 0)],
                [out],
                kernel_shape=kernel,
                strides=strides,
                pads=pb + pe,
            )
        elif kind == "MatMul":
            a = src(op, 0)
            b = src(op, 1)
            if attrs.get("transpose_a"):
                a = _transpose_last2(add_node, fresh, a, op, 0, initializers)
            if attrs.get("transpose_b"):
                b = _transpose_last2(add_node, fresh, b, op, 1, initializers)
            add_node("MatMul", [a, b], [out])
        elif kind == "FakeQuantize":
            _fake_quantize(add_node, fresh, src, op, out, initializers)
        elif kind == "VariadicSplit":
            nout = op.get_output_size()
            outs = []
            for i in range(nout):
                name = out if i == 0 else fresh("split")
                bind(op, i, name)
                outs.append(name)
            add_node("Split", [src(op, 0), src(op, 2)], outs, axis=_const_int(op, 1))
        elif kind == "Interpolate":
            _interpolate(add_node, fresh, src, op, out, initializers)
        elif kind in ("StridedSlice", "Slice"):
            _slice(add_node, fresh, src, op, out, kind, initializers)
        else:
            raise RuntimeError(f"暂不支持的 OpenVINO 算子: {kind}")

    graph = helper.make_graph(nodes, "ir", inputs, outputs, initializers)
    onnx_model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", 13)])
    onnx_model.ir_version = 8
    onnx.checker.check_model(onnx_model)
    Path(onnx_path).parent.mkdir(parents=True, exist_ok=True)
    onnx.save(onnx_model, str(onnx_path))


def _dims(op):
    return _static_dims(op.get_output_partial_shape(0))


def _static_dims(shape):
    dims = []
    for d in shape:
        dims.append(int(d.get_length()) if d.is_static else None)
    return dims


def _const_int(op, index: int) -> int:
    node = op.input(index).get_source_output().get_node()
    if node.get_type_name() != "Constant":
        raise RuntimeError("需要常量轴")
    return int(node.get_data().reshape(-1)[0])


def _hsigmoid(add_node, fresh, x, out, initializers):
    import numpy as np
    from onnx import numpy_helper

    three = fresh("three")
    six = fresh("six")
    initializers.append(numpy_helper.from_array(np.array(3.0, np.float32), three))
    initializers.append(numpy_helper.from_array(np.array(6.0, np.float32), six))
    zero = fresh("zero")
    initializers.append(numpy_helper.from_array(np.array(0.0, np.float32), zero))
    added = fresh("add3")
    add_node("Add", [x, three], [added])
    clipped = fresh("clip")
    add_node("Clip", [added, zero, six], [clipped])
    add_node("Div", [clipped, six], [out])
    return out


def _transpose_last2(add_node, fresh, tensor, op, index, initializers):
    import numpy as np
    from onnx import numpy_helper

    rank = op.get_input_partial_shape(index).rank
    if not rank.is_static:
        raise RuntimeError("MatMul 转置需要静态秩")
    r = rank.get_length()
    perm = list(range(r))
    perm[-1], perm[-2] = perm[-2], perm[-1]
    out = fresh("t")
    add_node("Transpose", [tensor], [out], perm=perm)
    return out


def _conv(add_node, fresh, src, op, out, group, initializers):
    attrs = op.get_attributes()
    pb = [int(v) for v in attrs["pads_begin"]]
    pe = [int(v) for v in attrs["pads_end"]]
    add_node(
        "Conv",
        [src(op, 0), src(op, 1)],
        [out],
        strides=[int(v) for v in attrs["strides"]],
        dilations=[int(v) for v in attrs["dilations"]],
        pads=pb + pe,
        group=int(group),
    )


def _group_conv(add_node, fresh, src, op, out, initializers):
    import numpy as np
    from onnx import numpy_helper

    weight = src(op, 1)
    shape = op.get_input_shape(1)
    groups, oc_g, ic_g, kh, kw = [int(v) for v in shape]
    target = fresh("wshape")
    initializers.append(
        numpy_helper.from_array(np.array([groups * oc_g, ic_g, kh, kw], np.int64), target)
    )
    flat = fresh("w")
    add_node("Reshape", [weight, target], [flat])
    attrs = op.get_attributes()
    pb = [int(v) for v in attrs["pads_begin"]]
    pe = [int(v) for v in attrs["pads_end"]]
    add_node(
        "Conv",
        [src(op, 0), flat],
        [out],
        strides=[int(v) for v in attrs["strides"]],
        dilations=[int(v) for v in attrs["dilations"]],
        pads=pb + pe,
        group=groups,
    )


def _fake_quantize(add_node, fresh, src, op, out, initializers):
    import numpy as np
    from onnx import numpy_helper

    levels = int(op.get_attributes().get("levels", 256))
    span = fresh("levels")
    initializers.append(numpy_helper.from_array(np.array(float(levels - 1), np.float32), span))
    x, il, ih, ol, oh = [src(op, i) for i in range(5)]
    clipped = fresh("clipx")
    add_node("Max", [x, il], [clipped])
    clipped2 = fresh("clipx2")
    add_node("Min", [clipped, ih], [clipped2])
    shifted = fresh("sub")
    add_node("Sub", [clipped2, il], [shifted])
    width = fresh("width")
    add_node("Sub", [ih, il], [width])
    norm = fresh("norm")
    add_node("Div", [shifted, width], [norm])
    scaled = fresh("scaled")
    add_node("Mul", [norm, span], [scaled])
    rounded = fresh("round")
    add_node("Round", [scaled], [rounded])
    unit = fresh("unit")
    add_node("Div", [rounded, span], [unit])
    owidth = fresh("owidth")
    add_node("Sub", [oh, ol], [owidth])
    scaled_out = fresh("sout")
    add_node("Mul", [unit, owidth], [scaled_out])
    add_node("Add", [scaled_out, ol], [out])


def _interpolate(add_node, fresh, src, op, out, initializers):
    import numpy as np
    from onnx import numpy_helper

    roi = fresh("roi")
    initializers.append(numpy_helper.from_array(np.array([], np.float32), roi))
    mode = str(op.get_attributes().get("mode", "nearest"))
    onnx_mode = "linear" if mode == "linear_onnx" else mode
    # OV: data, scales_or_sizes, axes. 把 2 维 scale 补成 4 维，避免和 N/C 对不齐。
    scales = src(op, 1)
    ones = fresh("ones")
    initializers.append(numpy_helper.from_array(np.array([1.0, 1.0], np.float32), ones))
    full = fresh("scales")
    add_node("Concat", [ones, scales], [full], axis=0)
    add_node(
        "Resize",
        [src(op, 0), roi, full],
        [out],
        mode=onnx_mode,
        coordinate_transformation_mode="asymmetric",
        nearest_mode="floor",
    )


def _slice(add_node, fresh, src, op, out, kind, initializers):
    if kind == "Slice" and op.get_input_size() >= 5:
        add_node(
            "Slice",
            [src(op, i) for i in range(5)],
            [out],
        )
        return
    add_node("Slice", [src(op, 0), src(op, 1), src(op, 2), src(op, 3)], [out])
