"""OpenVINO IR → ONNX：用官方 ``read_model`` 读入，只做一一对应写出。

不编译、不 ``save_model``（那会默认压 FP16）。一个 OpenVINO 算子只写成一个
ONNX 算子；权重保持原 dtype。不能原样映射时失败，不写文件。
"""

from __future__ import annotations

from pathlib import Path

import numpy as np
import onnx
from onnx import TensorProto, helper, numpy_helper

_ONNX_OPSET = 21

_OV_DTYPE = {
    "f32": TensorProto.FLOAT,
    "f16": TensorProto.FLOAT16,
    "f64": TensorProto.DOUBLE,
    "bf16": TensorProto.BFLOAT16,
    "i8": TensorProto.INT8,
    "u8": TensorProto.UINT8,
    "i16": TensorProto.INT16,
    "u16": TensorProto.UINT16,
    "i32": TensorProto.INT32,
    "i64": TensorProto.INT64,
    "u32": TensorProto.UINT32,
    "u64": TensorProto.UINT64,
    "boolean": TensorProto.BOOL,
    "bool": TensorProto.BOOL,
}

_UNARY = {
    "Relu": "Relu",
    "Sigmoid": "Sigmoid",
    "Tanh": "Tanh",
    "Abs": "Abs",
    "Exp": "Exp",
    "Log": "Log",
    "Sqrt": "Sqrt",
    "Floor": "Floor",
    "Ceiling": "Ceil",
    "Negative": "Neg",
    "Erf": "Erf",
    "Sign": "Sign",
    "Reciprocal": "Reciprocal",
    "SoftPlus": "Softplus",
    "LogicalNot": "Not",
    "HSwish": "HardSwish",
    "Sin": "Sin",
    "Cos": "Cos",
    "Tan": "Tan",
    "Asin": "Asin",
    "Acos": "Acos",
    "Atan": "Atan",
    "Sinh": "Sinh",
    "Cosh": "Cosh",
    "Identity": "Identity",
}

_BINARY = {
    "Add": "Add",
    "Multiply": "Mul",
    "Subtract": "Sub",
    "Divide": "Div",
    "Power": "Pow",
    "Maximum": "Max",
    "Minimum": "Min",
    "Greater": "Greater",
    "Less": "Less",
    "GreaterEqual": "GreaterOrEqual",
    "LessEqual": "LessOrEqual",
    "Equal": "Equal",
    "LogicalAnd": "And",
    "LogicalOr": "Or",
    "LogicalXor": "Xor",
    "PReLU": "PRelu",
}

_REDUCE = {
    "ReduceMean": "ReduceMean",
    "ReduceSum": "ReduceSum",
    "ReduceMax": "ReduceMax",
    "ReduceMin": "ReduceMin",
    "ReduceProd": "ReduceProd",
    "ReduceL1": "ReduceL1",
    "ReduceL2": "ReduceL2",
}


def ov_to_onnx(xml_path: str | Path, onnx_path: str | Path) -> None:
    """把 OpenVINO IR 写成 ONNX。不能一一对应则抛错且不落盘。

    @param xml_path: ``.xml``，同目录必须有 ``.bin``。
    @param onnx_path: 输出 ``.onnx``。
    @raises RuntimeError: 缺 openvino、缺权重、或存在无法原样映射的算子。
    """
    try:
        import openvino as ov
    except ImportError as exc:
        raise RuntimeError("需要安装 openvino：pip install openvino") from exc

    xml_path = Path(xml_path)
    bin_path = xml_path.with_suffix(".bin")
    if not bin_path.is_file():
        raise RuntimeError(f"XML 需要同目录权重 {bin_path.name}")

    model = ov.Core().read_model(str(xml_path))
    writer = _Writer()
    writer.convert(model)
    onnx_model = writer.build()
    onnx.checker.check_model(onnx_model)
    Path(onnx_path).parent.mkdir(parents=True, exist_ok=True)
    onnx.save(onnx_model, str(onnx_path))


class _Writer:
    """按拓扑顺序把 ``ov.Model`` 写成 ONNX 图。"""

    def __init__(self):
        self._produced = {}
        self._initializers = []
        self._nodes = []
        self._inputs = []
        self._outputs = []
        self._used_names = set()
        self._const_data = {}
        self._seq = 0

    def convert(self, model) -> None:
        """按 ``get_ordered_ops`` 拓扑写出。遇到无法映射的算子立即失败。"""
        for node in model.get_ordered_ops():
            kind = node.get_type_name()
            if kind == "Constant":
                self._constant(node)
            elif kind == "Parameter":
                self._parameter(node)
            elif kind == "Result":
                self._result(node)
            else:
                self._op(node)

    def build(self):
        """组装 ONNX ModelProto，尚未落盘。"""
        graph = helper.make_graph(
            self._nodes, "ov", self._inputs, self._outputs, self._initializers
        )
        onnx_model = helper.make_model(
            graph, opset_imports=[helper.make_opsetid("", _ONNX_OPSET)]
        )
        onnx_model.ir_version = 10
        return onnx_model

    def _op(self, node) -> None:
        kind = node.get_type_name()
        if kind in _UNARY:
            self._simple(node, _UNARY[kind], list(range(node.get_input_size())))
            return
        if kind in _BINARY:
            self._check_broadcast(node)
            self._simple(node, _BINARY[kind], [0, 1])
            return
        if kind in _REDUCE:
            self._reduce(node, _REDUCE[kind])
            return
        handler = getattr(self, f"_h_{kind}", None)
        if handler is None:
            self._fail(node, "ONNX 没有可一一对应的算子")
        handler(node)

    def _h_Mod(self, node) -> None:
        self._check_broadcast(node)
        et = _type_name(node.get_input_element_type(0))
        fmod = 0 if et.startswith("i") or et.startswith("u") else 1
        self._emit("Mod", node, [self._src(node, 0), self._src(node, 1)], fmod=fmod)

    def _h_Convert(self, node) -> None:
        dest = node.get_attributes().get("destination_type", "f32")
        self._emit("Cast", node, [self._src(node, 0)], to=_dtype(dest))

    def _h_Clamp(self, node) -> None:
        # ONNX Clip-11 起 min/max 是输入。用 initializer 承接 IR 属性，不加计算节点。
        attrs = node.get_attributes()
        et = node.get_output_element_type(0)
        np_dtype = _numpy_dtype(et)
        lo = self._scalar_init("clip_min", np.array(attrs["min"], dtype=np_dtype))
        hi = self._scalar_init("clip_max", np.array(attrs["max"], dtype=np_dtype))
        self._emit("Clip", node, [self._src(node, 0), lo, hi])

    def _h_Elu(self, node) -> None:
        alpha = float(node.get_attributes().get("alpha", 1.0))
        self._emit("Elu", node, [self._src(node, 0)], alpha=alpha)

    def _h_LeakyRelu(self, node) -> None:
        attrs = node.get_attributes()
        alpha = float(attrs.get("alpha", attrs.get("negative_slope", 0.01)))
        self._emit("LeakyRelu", node, [self._src(node, 0)], alpha=alpha)

    def _h_HSigmoid(self, node) -> None:
        # relu6(x+3)/6 与 HardSigmoid(alpha=1/6, beta=1/2) 同一节点语义。
        self._emit(
            "HardSigmoid",
            node,
            [self._src(node, 0)],
            alpha=float(1.0 / 6.0),
            beta=0.5,
        )

    def _h_Gelu(self, node) -> None:
        mode = str(node.get_attributes().get("approximation_mode", "ERF")).upper()
        if mode == "ERF":
            approx = "none"
        elif mode == "TANH":
            approx = "tanh"
        else:
            self._fail(node, f"不认识的 approximation_mode={mode}")
        self._emit("Gelu", node, [self._src(node, 0)], approximate=approx)

    def _h_Softmax(self, node) -> None:
        axis = int(node.get_attributes().get("axis", -1))
        self._emit("Softmax", node, [self._src(node, 0)], axis=axis)

    def _h_LogSoftmax(self, node) -> None:
        axis = int(node.get_attributes().get("axis", -1))
        self._emit("LogSoftmax", node, [self._src(node, 0)], axis=axis)

    def _h_Round(self, node) -> None:
        mode = str(node.get_attributes().get("mode", "half_to_even")).lower()
        if mode not in ("half_to_even", "half_to_even_mode"):
            self._fail(node, f"ONNX Round 只对应 half_to_even，当前是 {mode}")
        self._emit("Round", node, [self._src(node, 0)])

    def _h_Concat(self, node) -> None:
        ins = [self._src(node, i) for i in range(node.get_input_size())]
        axis = int(node.get_attributes().get("axis", 0))
        self._emit("Concat", node, ins, axis=axis)

    def _h_Transpose(self, node) -> None:
        perm = self._const_ints(node, 1, "Transpose 的顺序")
        self._emit("Transpose", node, [self._src(node, 0)], perm=perm)

    def _h_Reshape(self, node) -> None:
        self._require_int64(node, 1, "Reshape 的 shape")
        allowzero = 1 if _attr(node.get_attributes(), "special_zero", default=False) else 0
        self._emit(
            "Reshape",
            node,
            [self._src(node, 0), self._src(node, 1)],
            allowzero=allowzero,
        )

    def _h_ShapeOf(self, node) -> None:
        out_et = _type_name(node.get_output_element_type(0))
        if out_et != "i64":
            self._fail(node, f"ONNX Shape 固定输出 int64，当前是 {out_et}")
        self._emit("Shape", node, [self._src(node, 0)])

    def _h_Squeeze(self, node) -> None:
        ins = [self._src(node, 0)]
        if node.get_input_size() >= 2:
            self._require_int64(node, 1, "Squeeze 的 axes")
            ins.append(self._src(node, 1))
        self._emit("Squeeze", node, ins)

    def _h_Unsqueeze(self, node) -> None:
        self._require_int64(node, 1, "Unsqueeze 的 axes")
        self._emit("Unsqueeze", node, [self._src(node, 0), self._src(node, 1)])

    def _h_Gather(self, node) -> None:
        batch = int(node.get_attributes().get("batch_dims", 0))
        if batch != 0:
            self._fail(node, f"ONNX Gather 没有 batch_dims={batch}")
        axis = self._const_ints(node, 2, "Gather 的 axis")
        if len(axis) != 1:
            self._fail(node, "axis 必须是标量")
        self._emit(
            "Gather", node, [self._src(node, 0), self._src(node, 1)], axis=int(axis[0])
        )

    def _h_Convolution(self, node) -> None:
        self._conv_like(node, group=1, weight=self._src(node, 1))

    def _h_GroupConvolution(self, node) -> None:
        # GOIHW 只在常量权重上重排成 ONNX 的 OIHW，不往图里加 Reshape。
        weight_node = node.input(1).get_source_output().get_node()
        if weight_node.get_type_name() != "Constant":
            self._fail(node, "权重不是常量，无法在不增加节点的情况下改 GOIHW 布局")
        data = self._const_data[weight_node.get_instance_id()]
        if data.ndim < 3:
            self._fail(node, f"权重秩 {data.ndim} 无法改成组卷积布局")
        groups = int(data.shape[0])
        oc_g = int(data.shape[1])
        reshaped = np.ascontiguousarray(
            data.reshape((groups * oc_g,) + tuple(data.shape[2:]))
        )
        wname = self._fresh("gconv_w")
        self._initializers.append(numpy_helper.from_array(reshaped, wname))
        self._conv_like(node, group=groups, weight=wname)

    def _h_MaxPool(self, node) -> None:
        used = _used_ports(node)
        if not used:
            used = [0]
        if used not in ([0], [0, 1]):
            self._fail(node, f"只用到输出 {used}，无法与 ONNX MaxPool 对应")
        attrs = self._pool_attrs(node)
        n_out = 2 if used == [0, 1] else 1
        if n_out == 2:
            idx_et = _type_name(node.get_output_element_type(1))
            if idx_et != "i64":
                self._fail(node, f"ONNX MaxPool 下标是 int64，当前是 {idx_et}")
        names = self._bind_ports(node, n_out)
        self._nodes.append(
            helper.make_node("MaxPool", [self._src(node, 0)], names, **attrs)
        )

    def _h_AvgPool(self, node) -> None:
        pool = self._pool_attrs(node, with_dilations=False)
        exclude = bool(_attr(node.get_attributes(), "exclude_pad", "exclude-pad", default=True))
        pool["count_include_pad"] = 0 if exclude else 1
        self._emit("AveragePool", node, [self._src(node, 0)], **pool)

    def _h_MatMul(self, node) -> None:
        attrs = node.get_attributes()
        if attrs.get("transpose_a") or attrs.get("transpose_b"):
            self._fail(node, "transpose_a/b 为真时必须加 Transpose 节点")
        self._emit("MatMul", node, [self._src(node, 0), self._src(node, 1)])

    def _h_Split(self, node) -> None:
        axis = self._const_ints(node, 1, "Split 的 axis")
        nout = node.get_output_size()
        names = self._bind_ports(node, nout)
        self._nodes.append(
            helper.make_node(
                "Split",
                [self._src(node, 0)],
                names,
                axis=int(axis[0]),
                num_outputs=int(nout),
            )
        )

    def _h_VariadicSplit(self, node) -> None:
        axis = self._const_ints(node, 1, "VariadicSplit 的 axis")
        self._require_int64(node, 2, "VariadicSplit 的 split_lengths")
        split_name = self._src(node, 2)
        split_node = node.input(2).get_source_output().get_node()
        if split_node.get_type_name() == "Constant":
            arr = np.array(split_node.get_data()).reshape(-1).astype(np.int64)
            if np.any(arr < 0):
                # -1 表示「剩下的」，只改常量值，不加节点。
                shape = node.get_input_shape(0)
                ax = int(axis[0])
                if ax < 0:
                    ax += len(shape)
                if any(d < 0 for d in shape):
                    self._fail(node, "动态维度上无法展开 split 里的 -1")
                if int((arr < 0).sum()) != 1:
                    self._fail(node, "split_lengths 只能有一个 -1")
                arr = arr.copy()
                arr[arr < 0] = int(shape[ax]) - int(arr[arr >= 0].sum())
                split_name = self._fresh("split_len")
                self._initializers.append(numpy_helper.from_array(arr, split_name))
        names = self._bind_ports(node, node.get_output_size())
        self._nodes.append(
            helper.make_node(
                "Split",
                [self._src(node, 0), split_name],
                names,
                axis=int(axis[0]),
            )
        )

    def _h_Slice(self, node) -> None:
        for idx, label in ((1, "start"), (2, "stop"), (3, "step")):
            if node.get_input_size() > idx:
                self._require_int64(node, idx, f"Slice 的 {label}")
        if node.get_input_size() >= 5:
            self._require_int64(node, 4, "Slice 的 axes")
            # IR: data,start,stop,step,axes；ONNX: data,starts,ends,axes,steps。
            ins = [
                self._src(node, 0),
                self._src(node, 1),
                self._src(node, 2),
                self._src(node, 4),
                self._src(node, 3),
            ]
        elif node.get_input_size() == 4:
            step = self._const_numpy(node, 3)
            if step is None or np.any(np.array(step).reshape(-1) != 1):
                self._fail(node, "缺少 axes 且 step 不是全 1，无法不加节点地对应 ONNX Slice")
            ins = [self._src(node, 0), self._src(node, 1), self._src(node, 2)]
        elif node.get_input_size() == 3:
            ins = [self._src(node, 0), self._src(node, 1), self._src(node, 2)]
        else:
            self._fail(node, f"输入个数 {node.get_input_size()} 对不上")
        self._emit("Slice", node, ins)

    def _h_StridedSlice(self, node) -> None:
        attrs = node.get_attributes()
        for key in ("new_axis_mask", "shrink_axis_mask", "ellipsis_mask"):
            if any(int(v) for v in _ints(attrs.get(key, []))):
                self._fail(node, f"带 {key} 时不再是 Slice")
        begin_mask = _ints(attrs.get("begin_mask", []))
        end_mask = _ints(attrs.get("end_mask", []))
        if any(begin_mask) or any(end_mask):
            self._fail(node, "begin_mask/end_mask 非 0 时必须改写下标，不再一一对应")
        self._require_int64(node, 1, "StridedSlice 的 begin")
        self._require_int64(node, 2, "StridedSlice 的 end")
        ins = [self._src(node, 0), self._src(node, 1), self._src(node, 2)]
        if node.get_input_size() >= 4:
            self._require_int64(node, 3, "StridedSlice 的 strides")
            # 没有 axes 输入时，ONNX 要先写 axes 才能写 steps。全轴时用 0..n-1 常量。
            begin = self._const_numpy(node, 1)
            if begin is None:
                self._fail(node, "有 strides 时 begin 必须是常量，才能写出 axes")
            axes = np.arange(np.array(begin).reshape(-1).size, dtype=np.int64)
            aname = self._fresh("slice_axes")
            self._initializers.append(numpy_helper.from_array(axes, aname))
            ins.extend([aname, self._src(node, 3)])
        self._emit("Slice", node, ins)

    def _h_Interpolate(self, node) -> None:
        attrs = node.get_attributes()
        pads = _ints(_attr(attrs, "pads_begin", default=[])) + _ints(
            _attr(attrs, "pads_end", default=[])
        )
        if any(pads):
            self._fail(node, "pads 非 0 时 ONNX Resize 无法原样表示")
        mode = str(_attr(attrs, "mode", default="nearest"))
        if mode == "linear_onnx":
            mode = "linear"
        if mode not in ("nearest", "linear", "cubic"):
            self._fail(node, f"mode={mode}")
        calc = str(_attr(attrs, "shape_calculation_mode", default="sizes"))
        data = self._src(node, 0)
        if calc == "scales":
            ins = [data, "", self._src(node, 1)]
        elif calc == "sizes":
            self._require_int64(node, 1, "Interpolate 的 sizes")
            ins = [data, "", "", self._src(node, 1)]
        else:
            self._fail(node, f"shape_calculation_mode={calc}")
        if node.get_input_size() >= 3:
            self._require_int64(node, 2, "Interpolate 的 axes")
            while len(ins) < 4:
                ins.append("")
            ins.append(self._src(node, 2))
        resize_attrs = {
            "mode": mode,
            "coordinate_transformation_mode": str(
                _attr(attrs, "coordinate_transformation_mode", default="half_pixel")
            ),
        }
        if mode == "nearest":
            resize_attrs["nearest_mode"] = str(
                _attr(attrs, "nearest_mode", default="round_prefer_floor")
            )
        if bool(_attr(attrs, "antialias", default=False)):
            resize_attrs["antialias"] = 1
        cube = _attr(attrs, "cube_coeff", default=-0.75)
        if cube is not None and float(cube) != -0.75:
            resize_attrs["cubic_coeff_a"] = float(cube)
        self._emit("Resize", node, ins, **resize_attrs)

    def _h_Pad(self, node) -> None:
        begin = self._const_numpy(node, 1)
        end = self._const_numpy(node, 2)
        if begin is None or end is None:
            self._fail(node, "pads_begin/pads_end 必须是常量，才能拼成 ONNX 的 pads")
        self._require_int64(node, 1, "Pad 的 pads_begin")
        self._require_int64(node, 2, "Pad 的 pads_end")
        pads = np.concatenate(
            [np.array(begin).reshape(-1), np.array(end).reshape(-1)]
        ).astype(np.int64)
        pname = self._fresh("pads")
        self._initializers.append(numpy_helper.from_array(pads, pname))
        ins = [self._src(node, 0), pname]
        if node.get_input_size() >= 4:
            ins.append(self._src(node, 3))
        mode = str(_attr(node.get_attributes(), "pad_mode", default="constant")).lower()
        if mode not in ("constant", "reflect", "edge", "wrap"):
            self._fail(node, f"pad_mode={mode}")
        self._emit("Pad", node, ins, mode=mode)

    def _h_Broadcast(self, node) -> None:
        attrs = node.get_attributes()
        mode = str(attrs.get("mode", attrs.get("broadcast_spec", "numpy"))).lower()
        if mode not in ("numpy", "numpy_broadcast", ""):
            self._fail(node, f"mode={mode} 不是 numpy Expand")
        if node.get_input_size() != 2:
            self._fail(node, "带 axes_mapping 的 Broadcast 无法对应 Expand")
        self._require_int64(node, 1, "Broadcast 的 target_shape")
        self._emit("Expand", node, [self._src(node, 0), self._src(node, 1)])

    def _h_Select(self, node) -> None:
        self._check_broadcast(node)
        self._emit(
            "Where",
            node,
            [self._src(node, 0), self._src(node, 1), self._src(node, 2)],
        )

    def _h_Tile(self, node) -> None:
        self._require_int64(node, 1, "Tile 的 repeats")
        self._emit("Tile", node, [self._src(node, 0), self._src(node, 1)])

    def _h_Flatten(self, node) -> None:
        axis = int(node.get_attributes().get("axis", 1))
        self._emit("Flatten", node, [self._src(node, 0)], axis=axis)

    def _conv_like(self, node, group: int, weight: str) -> None:
        attrs = node.get_attributes()
        conv_attrs = {
            "strides": _ints(_attr(attrs, "strides", default=[])),
            "dilations": _ints(_attr(attrs, "dilations", default=[])),
            "group": int(group),
        }
        auto = _auto_pad(attrs)
        if auto:
            conv_attrs["auto_pad"] = auto
        else:
            pb = _ints(_attr(attrs, "pads_begin", default=[]))
            pe = _ints(_attr(attrs, "pads_end", default=[]))
            conv_attrs["pads"] = pb + pe
        ins = [self._src(node, 0), weight]
        if node.get_input_size() >= 3:
            ins.append(self._src(node, 2))
        self._emit("Conv", node, ins, **conv_attrs)

    def _pool_attrs(self, node, with_dilations: bool = True) -> dict:
        attrs = node.get_attributes()
        rounding = str(_attr(attrs, "rounding_type", default="floor")).lower()
        if rounding not in ("floor", "ceil"):
            self._fail(node, f"rounding_type={rounding}")
        kernel = _attr(attrs, "kernel", "kernel_shape", default=[])
        out = {
            "kernel_shape": _ints(kernel),
            "strides": _ints(_attr(attrs, "strides", default=[])),
            "ceil_mode": 0 if rounding == "floor" else 1,
        }
        dilations = _attr(attrs, "dilations", default=None)
        if with_dilations and dilations is not None:
            out["dilations"] = _ints(dilations)
        auto = _auto_pad(attrs)
        if auto:
            out["auto_pad"] = auto
        else:
            pb = _ints(_attr(attrs, "pads_begin", default=[]))
            pe = _ints(_attr(attrs, "pads_end", default=[]))
            out["pads"] = pb + pe
        return out

    def _reduce(self, node, op_type: str) -> None:
        self._require_int64(node, 1, f"{node.get_type_name()} 的 axes")
        keep = 1 if _attr(node.get_attributes(), "keep_dims", default=False) else 0
        self._emit(
            op_type,
            node,
            [self._src(node, 0), self._src(node, 1)],
            keepdims=keep,
        )

    def _simple(self, node, op_type: str, indices) -> None:
        self._emit(op_type, node, [self._src(node, i) for i in indices])

    def _emit(self, op_type: str, node, inputs, **attrs) -> None:
        names = self._bind_ports(node, 1)
        cleaned = {k: v for k, v in attrs.items() if v is not None and v != []}
        self._nodes.append(helper.make_node(op_type, inputs, names, **cleaned))

    def _parameter(self, node) -> None:
        name = self._port_name(node, 0)
        self._produced[(node.get_instance_id(), 0)] = name
        self._inputs.append(
            helper.make_tensor_value_info(
                name,
                _dtype(node.get_output_element_type(0)),
                _dims(node.get_output_partial_shape(0)),
            )
        )

    def _constant(self, node) -> None:
        name = self._port_name(node, 0)
        data = np.array(node.get_data())
        self._const_data[node.get_instance_id()] = data
        self._initializers.append(numpy_helper.from_array(data, name))
        self._produced[(node.get_instance_id(), 0)] = name

    def _result(self, node) -> None:
        src = self._src(node, 0)
        self._outputs.append(
            helper.make_tensor_value_info(
                src,
                _dtype(node.get_input_element_type(0)),
                _dims(node.get_input_partial_shape(0)),
            )
        )

    def _bind_ports(self, node, n_out: int):
        names = []
        for i in range(n_out):
            name = self._port_name(node, i)
            self._produced[(node.get_instance_id(), i)] = name
            names.append(name)
        return names

    def _port_name(self, node, index: int) -> str:
        names = [nm for nm in node.output(index).names if nm]
        base = names[0] if names else f"{node.get_friendly_name()}:{index}"
        return self._unique(base)

    def _unique(self, base: str) -> str:
        if base not in self._used_names:
            self._used_names.add(base)
            return base
        seq = 1
        while f"{base}_{seq}" in self._used_names:
            seq += 1
        name = f"{base}_{seq}"
        self._used_names.add(name)
        return name

    def _fresh(self, prefix: str) -> str:
        self._seq += 1
        return self._unique(f"{prefix}_{self._seq}")

    def _src(self, node, index: int) -> str:
        src = node.input(index).get_source_output()
        key = (src.get_node().get_instance_id(), src.get_index())
        if key not in self._produced:
            self._fail(node, f"缺少上游张量 {src.get_node().get_friendly_name()}")
        return self._produced[key]

    def _const_numpy(self, node, index: int):
        src = node.input(index).get_source_output().get_node()
        if src.get_type_name() != "Constant":
            return None
        return np.array(src.get_data())

    def _const_ints(self, node, index: int, what: str):
        arr = self._const_numpy(node, index)
        if arr is None:
            self._fail(node, f"{what} 必须是常量（ONNX 用属性表示）")
        return [int(v) for v in np.array(arr).reshape(-1)]

    def _require_int64(self, node, index: int, what: str) -> None:
        et = _type_name(node.get_input_element_type(index))
        if et != "i64":
            self._fail(node, f"{what} 的 dtype 是 {et}，ONNX 要求 int64，补 Cast 会改变结构")

    def _check_broadcast(self, node) -> None:
        attrs = node.get_attributes()
        mode = attrs.get("auto_broadcast", attrs.get("auto_broadcast_spec"))
        if mode is None:
            return
        text = str(mode).lower()
        if text not in ("numpy", "numpy_broadcast", "none", ""):
            self._fail(node, f"auto_broadcast={mode}")

    def _scalar_init(self, prefix: str, value: np.ndarray) -> str:
        name = self._fresh(prefix)
        self._initializers.append(numpy_helper.from_array(value, name))
        return name

    def _fail(self, node, reason: str):
        raise RuntimeError(
            f"OpenVINO 算子 {node.get_type_name()}（{node.get_friendly_name()}）"
            f"无法与 ONNX 一一对应：{reason}"
        )


def _type_name(value) -> str:
    if hasattr(value, "get_type_name"):
        return value.get_type_name()
    text = str(value).strip().lower()
    alias = {
        "float32": "f32",
        "float16": "f16",
        "float64": "f64",
        "fp32": "f32",
        "fp16": "f16",
        "int64": "i64",
        "int32": "i32",
        "int8": "i8",
        "uint8": "u8",
        "bool": "boolean",
    }
    return alias.get(text, text)


def _dtype(value) -> int:
    name = _type_name(value)
    if name not in _OV_DTYPE:
        raise RuntimeError(f"不支持的 dtype {name}")
    return _OV_DTYPE[name]


def _numpy_dtype(value):
    table = {
        "f32": np.float32,
        "f16": np.float16,
        "f64": np.float64,
        "i8": np.int8,
        "i32": np.int32,
        "i64": np.int64,
        "u8": np.uint8,
    }
    name = _type_name(value)
    if name not in table:
        raise RuntimeError(f"Clip 边界不支持 dtype {name}")
    return table[name]


def _dims(partial_shape):
    if not partial_shape.rank.is_static:
        raise RuntimeError("动态秩无法写入 ONNX 形状")
    dims = []
    for dim in partial_shape:
        dims.append(int(dim.get_length()) if dim.is_static else None)
    return dims


def _ints(value):
    if value is None or value == "":
        return []
    if isinstance(value, (int, np.integer)):
        return [int(value)]
    return [int(v) for v in value]


def _attr(attrs, *keys, default=None):
    """读 IR 属性。OpenVINO 有的键带下划线，有的带连字符。"""
    for key in keys:
        if key in attrs:
            return attrs[key]
        alt = key.replace("_", "-")
        if alt in attrs:
            return attrs[alt]
        alt = key.replace("-", "_")
        if alt in attrs:
            return attrs[alt]
    return default


def _auto_pad(attrs):
    raw = str(_attr(attrs, "auto_pad", default="explicit")).upper().replace("-", "_")
    if raw in ("EXPLICIT", "NOTSET", "NOT_SET"):
        return None
    if raw in ("SAME_UPPER", "SAME_LOWER", "VALID"):
        return raw
    raise RuntimeError(f"不认识的 auto_pad {raw}")


def _used_ports(node):
    used = []
    for i in range(node.get_output_size()):
        if node.output(i).get_target_inputs():
            used.append(i)
    return used
