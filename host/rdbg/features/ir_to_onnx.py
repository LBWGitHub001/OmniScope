"""OpenVINO IR (.xml + .bin) → ONNX 的旧解析器。

直接解析 IR v11 的 XML 和权重 bin，不导入 openvino。会把 Swish 等拆成多个
ONNX 节点。Export 已改为 ``ov_to_onnx`` 的严格一一对应路径；本模块保留但不被
导出调用。
"""

from __future__ import annotations

import xml.etree.ElementTree as ET
from pathlib import Path

import numpy as np

_NP = {
    "f32": np.float32,
    "f16": np.float16,
    "f64": np.float64,
    "i8": np.int8,
    "u8": np.uint8,
    "i32": np.int32,
    "i64": np.int64,
    "boolean": np.bool_,
    "bool": np.bool_,
}
_PREC = {
    "FP32": "f32",
    "FP16": "f16",
    "FP64": "f64",
    "I8": "i8",
    "U8": "u8",
    "I32": "i32",
    "I64": "i64",
    "BOOL": "boolean",
}
_TYPE_ALIAS = {"Const": "Constant", "ReLU": "Relu", "SoftMax": "Softmax"}


class _Dim:
    def __init__(self, value):
        self._v = value

    @property
    def is_static(self):
        return self._v is not None

    def get_length(self):
        if self._v is None:
            raise RuntimeError("动态维度")
        return int(self._v)


class _Rank:
    def __init__(self, n):
        self.is_static = True
        self._n = n

    def get_length(self):
        return self._n


class _Shape:
    def __init__(self, dims):
        self._dims = [_Dim(d) for d in dims]
        self.rank = _Rank(len(dims))

    def __iter__(self):
        return iter(self._dims)


class _Out:
    def __init__(self, node, index):
        self._node = node
        self._index = index

    def get_node(self):
        return self._node

    def get_index(self):
        return self._index


class _In:
    def __init__(self, out):
        self._out = out

    def get_source_output(self):
        return self._out


class _Layer:
    def __init__(self, type_name, attrs, data, in_shapes, in_types, out_shapes, out_types, name):
        self.type_name = _TYPE_ALIAS.get(type_name, type_name)
        self.attrs = attrs
        self.data = data
        self.in_shapes = in_shapes
        self.in_types = in_types
        self.out_shapes = out_shapes
        self.out_types = out_types
        self.preferred_name = name
        self.inputs = []

    def get_type_name(self):
        return self.type_name

    def get_data(self):
        return self.data

    def get_attributes(self):
        return self.attrs

    def input(self, index):
        return self.inputs[index]

    def get_input_size(self):
        return len(self.inputs)

    def get_output_size(self):
        return len(self.out_shapes)

    def get_output_element_type(self, index):
        return self.out_types[index]

    def get_input_element_type(self, index):
        return self.in_types[index]

    def get_output_partial_shape(self, index):
        return self.out_shapes[index]

    def get_input_partial_shape(self, index):
        return self.in_shapes[index]

    def get_input_shape(self, index):
        return [d.get_length() for d in self.in_shapes[index]]


def _parse_attr(value: str):
    text = value.strip()
    if text in ("true", "false"):
        return text == "true"
    if text == "":
        return []
    parts = [p.strip() for p in text.split(",")]
    if len(parts) > 1:
        if all(_is_int(p) for p in parts if p):
            return [int(p) for p in parts if p]
        if all(_is_float(p) for p in parts if p):
            return [float(p) for p in parts if p]
        return text
    if _is_int(text):
        return int(text)
    if _is_float(text):
        return float(text)
    return text


def _is_int(text: str) -> bool:
    if text in ("", "+", "-"):
        return False
    body = text[1:] if text[0] in "+-" else text
    return body.isdigit()


def _is_float(text: str) -> bool:
    try:
        float(text)
        return True
    except ValueError:
        return False


def _port_dims(port):
    dims = []
    for dim in port.findall("dim"):
        text = (dim.text or "").strip()
        dims.append(int(text) if _is_int(text) and int(text) >= 0 else None)
    return dims


def _read_const(data_el, blob: bytes):
    et = data_el.get("element_type")
    if et not in _NP:
        raise RuntimeError(f"不认识的常量类型 {et}")
    shape = data_el.get("shape") or ""
    dims = [int(p) for p in shape.replace(" ", "").split(",") if p]
    off = int(data_el.get("offset", "0"))
    size = int(data_el.get("size", "0"))
    raw = blob[off : off + size]
    arr = np.frombuffer(raw, dtype=_NP[et]).copy()
    expect = 1
    for d in dims:
        expect *= d
    if not dims:
        expect = 1
    if arr.size != expect:
        raise RuntimeError(f"权重长度 {arr.size} 与 shape {dims} 不符")
    return arr.reshape(dims if dims else ())


def _read_ir(xml_path: Path, blob: bytes):
    root = ET.parse(xml_path).getroot()
    layer_els = list(root.find("layers"))
    by_id = {}
    order_index = {}
    out_ord = {}
    for i, el in enumerate(layer_els):
        lid = el.get("id")
        order_index[lid] = i
        data_el = el.find("data")
        attrs = {}
        const = None
        if data_el is not None:
            if el.get("type") == "Const":
                const = _read_const(data_el, blob)
            else:
                attrs = {k: _parse_attr(v) for k, v in data_el.attrib.items()}
        in_ports = list(el.find("input").findall("port")) if el.find("input") is not None else []
        out_ports = list(el.find("output").findall("port")) if el.find("output") is not None else []
        for n, port in enumerate(out_ports):
            out_ord[(lid, port.get("id"))] = n
        names = ""
        if out_ports:
            names = (out_ports[0].get("names") or "").split(",")[0].strip()
        by_id[lid] = _Layer(
            el.get("type"),
            attrs,
            const,
            [_Shape(_port_dims(p)) for p in in_ports],
            [_PREC.get(p.get("precision"), p.get("precision")) for p in in_ports],
            [_Shape(_port_dims(p)) for p in out_ports],
            [_PREC.get(p.get("precision"), p.get("precision")) for p in out_ports],
            names,
        )
        by_id[lid]._in_port_ids = [p.get("id") for p in in_ports]

    incoming = {}
    consumers = {lid: [] for lid in by_id}
    indeg = {lid: 0 for lid in by_id}
    for edge in root.find("edges"):
        src = edge.get("from-layer")
        dst = edge.get("to-layer")
        incoming[(dst, edge.get("to-port"))] = (src, edge.get("from-port"))
        consumers[src].append(dst)
        indeg[dst] += 1

    ready = sorted([lid for lid, n in indeg.items() if n == 0], key=lambda x: order_index[x])
    ordered_ids = []
    while ready:
        lid = ready.pop(0)
        ordered_ids.append(lid)
        for dst in consumers[lid]:
            indeg[dst] -= 1
            if indeg[dst] == 0:
                ready.append(dst)
                ready.sort(key=lambda x: order_index[x])
    if len(ordered_ids) != len(by_id):
        raise RuntimeError("IR 图有环，无法排序")

    for lid, layer in by_id.items():
        linked = []
        for port_id in layer._in_port_ids:
            src = incoming.get((lid, port_id))
            if src is None:
                raise RuntimeError(f"层 {lid} 的输入 {port_id} 没有连线")
            src_layer, src_port = src
            ordinal = out_ord.get((src_layer, src_port))
            if ordinal is None:
                raise RuntimeError(f"层 {src_layer} 没有输出端口 {src_port}")
            linked.append(_In(_Out(by_id[src_layer], ordinal)))
        layer.inputs = linked
    return [by_id[lid] for lid in ordered_ids]


def ir_to_onnx(xml_path: str | Path, onnx_path: str | Path) -> None:
    import onnx
    from onnx import TensorProto, helper, numpy_helper

    xml_path = Path(xml_path)
    bin_path = xml_path.with_suffix(".bin")
    if not bin_path.is_file():
        raise RuntimeError(f"XML 需要同目录权重 {bin_path.name}")

    model = _read_ir(xml_path, bin_path.read_bytes())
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

    for op in model:
        kind = op.get_type_name()
        if kind == "Constant":
            const_name(op)
            continue
        if kind == "Parameter":
            name = op.preferred_name or fresh("input")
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
            # ONNX 的 shape 必须是 int64。IR 里经常是 i32。
            shape = src(op, 1)
            if dtype_proto(str(op.get_input_element_type(1))) != TensorProto.INT64:
                shape = fresh("reshape_i64")
                add_node("Cast", [src(op, 1)], [shape], to=TensorProto.INT64)
            add_node("Reshape", [src(op, 0), shape], [out])
        elif kind == "ShapeOf":
            # ONNX Shape 固定输出 int64。IR 的 output_type 常是 i32，下游 Mod/Div 要求类型一致。
            add_node("Shape", [src(op, 0)], [out])
            want = dtype_proto(str(op.get_output_element_type(0)))
            if want != TensorProto.INT64:
                casted = fresh("shape_cast")
                add_node("Cast", [out], [casted], to=want)
                bind(op, 0, casted)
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
            sizes = _split_sizes(add_node, fresh, src, op, initializers)
            add_node("Split", [src(op, 0), sizes], outs, axis=_const_int(op, 1))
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


def _split_sizes(add_node, fresh, src, op, initializers):
    """ONNX Split 不接受 IR 里表示「剩下的」的 -1。"""
    from onnx import TensorProto, numpy_helper

    producer = op.input(2).get_source_output().get_node()
    axis = _const_int(op, 1)
    shape = [int(v) for v in op.get_input_shape(0)]
    if axis < 0:
        axis += len(shape)
    dim = shape[axis]

    if producer.get_type_name() == "Constant":
        arr = np.array(producer.get_data()).reshape(-1).astype(np.int64).copy()
        neg = arr < 0
        if int(neg.sum()) > 1:
            raise RuntimeError("VariadicSplit 只支持一个 -1")
        if int(neg.sum()) == 1:
            arr[neg] = dim - int(arr[~neg].sum())
        name = fresh("split_len")
        initializers.append(numpy_helper.from_array(arr, name))
        return name

    sizes = src(op, 2)
    if str(op.get_input_element_type(2)) not in ("i64", "int64"):
        casted = fresh("split_i64")
        add_node("Cast", [sizes], [casted], to=TensorProto.INT64)
        sizes = casted
    dim_name, one_name, zero_name = fresh("split_dim"), fresh("split_one"), fresh("split_zero")
    initializers.append(numpy_helper.from_array(np.int64(dim), dim_name))
    initializers.append(numpy_helper.from_array(np.int64(1), one_name))
    initializers.append(numpy_helper.from_array(np.int64(0), zero_name))
    summed, diff, rest = fresh("split_sum"), fresh("split_diff"), fresh("split_rest")
    add_node("ReduceSum", [sizes], [summed], keepdims=0)
    add_node("Sub", [dim_name, summed], [diff])
    add_node("Sub", [diff, one_name], [rest])
    is_neg, fixed = fresh("split_neg"), fresh("split_fixed")
    add_node("Less", [sizes, zero_name], [is_neg])
    # sizes 里唯一的 -1 换成 axis 长度减去其余段。
    add_node("Where", [is_neg, rest, sizes], [fixed])
    return fixed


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


def _const_array(op, index: int):
    node = op.input(index).get_source_output().get_node()
    if node.get_type_name() != "Constant":
        raise RuntimeError("需要常量")
    return np.array(node.get_data())


def _interpolate(add_node, fresh, src, op, out, initializers):
    from onnx import numpy_helper

    attrs = op.get_attributes()
    if str(attrs.get("shape_calculation_mode", "scales")) != "scales":
        raise RuntimeError("Interpolate 只支持按 scales 缩放")
    mode = str(attrs.get("mode", "nearest"))
    onnx_mode = "linear" if mode == "linear_onnx" else mode
    rank = len(op.get_input_shape(0))
    scales = _const_array(op, 1).astype(np.float32).reshape(-1)
    if scales.size == rank:
        full = scales
    elif op.get_input_size() >= 3:
        axes = _const_array(op, 2).astype(np.int64).reshape(-1)
        full = np.ones(rank, np.float32)
        for axis, scale in zip(axes, scales):
            full[int(axis)] = scale
    else:
        raise RuntimeError(f"Interpolate 的 scale 长度 {scales.size} 对不上秩 {rank}")
    roi = fresh("roi")
    scales_name = fresh("scales")
    initializers.append(numpy_helper.from_array(np.array([], np.float32), roi))
    initializers.append(numpy_helper.from_array(full.copy(), scales_name))
    resize_attrs = {
        "mode": onnx_mode,
        "coordinate_transformation_mode": str(attrs.get("coordinate_transformation_mode", "asymmetric")),
    }
    if onnx_mode == "nearest":
        resize_attrs["nearest_mode"] = str(attrs.get("nearest_mode", "floor"))
    add_node("Resize", [src(op, 0), roi, scales_name], [out], **resize_attrs)


def _mask(attrs, key, n):
    value = attrs.get(key, [])
    if value is None or value == "":
        return [0] * n
    if isinstance(value, int):
        return [value]
    return [int(v) for v in value]


def _slice(add_node, fresh, src, op, out, kind, initializers):
    from onnx import TensorProto, numpy_helper

    if kind == "Slice" and op.get_input_size() >= 5:
        # IR 顺序是 data, start, stop, step, axes；ONNX 是 data, starts, ends, axes, steps。
        # 下标统一成 int64，避免和 Shape 的 int64 混用。
        idxs = []
        for index in (1, 2, 4, 3):
            tensor = src(op, index)
            if str(op.get_input_element_type(index)) not in ("i64", "int64"):
                tensor = fresh("slice_i64")
                add_node("Cast", [src(op, index)], [tensor], to=TensorProto.INT64)
            idxs.append(tensor)
        add_node("Slice", [src(op, 0), *idxs], [out])
        return
    if kind == "StridedSlice":
        attrs = op.get_attributes()
        for key in ("new_axis_mask", "shrink_axis_mask", "ellipsis_mask"):
            if any(_mask(attrs, key, 0)):
                raise RuntimeError(f"StridedSlice 暂不支持 {key}")
        begin = _const_array(op, 1).astype(np.int64).reshape(-1).copy()
        end = _const_array(op, 2).astype(np.int64).reshape(-1).copy()
        shape = op.get_input_shape(0)
        for i, bit in enumerate(_mask(attrs, "begin_mask", len(begin))):
            if bit:
                begin[i] = 0
        for i, bit in enumerate(_mask(attrs, "end_mask", len(end))):
            if bit:
                end[i] = shape[i]
        steps = _const_array(op, 3).astype(np.int64).reshape(-1).copy()
        axes = np.arange(begin.shape[0], dtype=np.int64)
        bname, ename, aname, sname = fresh("begin"), fresh("end"), fresh("axes"), fresh("steps")
        initializers.append(numpy_helper.from_array(begin, bname))
        initializers.append(numpy_helper.from_array(end, ename))
        initializers.append(numpy_helper.from_array(axes, aname))
        initializers.append(numpy_helper.from_array(steps, sname))
        # ONNX Slice 的第 4 个输入是 axes，步长在第 5 个。
        add_node("Slice", [src(op, 0), bname, ename, aname, sname], [out])
        return
    add_node("Slice", [src(op, 0), src(op, 1), src(op, 2), src(op, 3)], [out])
