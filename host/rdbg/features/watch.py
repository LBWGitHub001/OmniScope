"""Watch feature — one thread per page, one UDP port per robot."""

from __future__ import annotations

import json
import math
import re

from ..nodes import DEFAULT_API_PORT
from ..proxy import _forward_http, _local_params_fallback
from .base import json_body, send_json
from .fleet_bound import FleetBoundFeature

_BOOL_RE = re.compile(r"^(?:true|false|True|False|TRUE|FALSE)$")
_INT_RE = re.compile(r"^[+-]?\d+$")
_FLOAT_RE = re.compile(r"^[+-]?(?:\d+\.\d*|\.\d+|\d+[eE][+-]?\d+|\d+\.\d*[eE][+-]?\d+)$")


def _split_inline_comment(text: str) -> tuple[str, str]:
    """Split a YAML scalar value from an unquoted trailing '# comment'."""
    in_single = False
    in_double = False
    for i, ch in enumerate(text):
        if ch == "'" and not in_double:
            in_single = not in_single
        elif ch == '"' and not in_single and (i == 0 or text[i - 1] != "\\"):
            in_double = not in_double
        elif ch == "#" and not in_single and not in_double:
            if i == 0 or text[i - 1].isspace():
                return text[:i].strip(), text[i + 1:].strip()
    return text.strip(), ""


def _parse_scalar(raw: str):
    """Parse a YAML scalar into (value, type_name). Returns None for arrays/maps/null."""
    if not raw or raw in ("null", "~") or raw.startswith("[") or raw.startswith("{"):
        return None
    if (raw.startswith('"') and raw.endswith('"')) or (
        raw.startswith("'") and raw.endswith("'")
    ):
        return raw[1:-1], "string"
    if _BOOL_RE.match(raw):
        return raw.lower() == "true", "bool"
    if _INT_RE.match(raw):
        return int(raw), "int"
    if _FLOAT_RE.match(raw):
        val = float(raw)
        if math.isfinite(val):
            return val, "float"
        return None
    return raw, "string"


def _parse_yaml_scalars(yaml_text: str) -> list[dict]:
    """Lightweight stdlib-only YAML scalar extractor preserving dot-keys & comments."""
    out: list[dict] = []
    stack: list[tuple[int, str]] = []
    for line in yaml_text.splitlines():
        stripped = line.lstrip(" ")
        if not stripped or stripped.startswith("#") or stripped.startswith("-"):
            continue
        indent = len(line) - len(stripped)
        colon = stripped.find(":")
        if colon <= 0:
            continue
        after_colon = stripped[colon + 1:]
        if after_colon and not after_colon[0].isspace():
            continue
        key = stripped[:colon].strip()
        if not key:
            continue
        while stack and stack[-1][0] >= indent:
            stack.pop()
        val_raw, comment = _split_inline_comment(after_colon)
        full_key = ".".join([k for _, k in stack] + [key])
        if not val_raw:
            stack.append((indent, key))
            continue
        parsed = _parse_scalar(val_raw)
        if parsed is None:
            continue
        val, type_name = parsed
        out.append({
            "key": full_key,
            "value": val,
            "type": type_name,
            "comment": comment,
        })
    return out


class WatchFeature(FleetBoundFeature):
    id = "watch"
    title = "Watch"
    description = "实时接收车上 RemoteLogger：曲线、日志、图像、热调参"

    allow_rebind = False
    use_source_push_state = True

    def attach(self, shell):
        self.attach_fleet_routes(shell, select=True, img_subscribe=True)
        p = getattr(self, "api_prefix", f"/api/{self.id}")
        shell.route(p + "/params", self._handle_list_params, methods=("GET",))
        shell.route(p + "/param", self._handle_set_param, methods=("POST",))

    def _handle_list_params(self, handler):
        name, info = self._robot_info()
        if not name or not info:
            send_json(handler, {"ok": True, "source": "none", "params": []})
            return
        ip = str(info.get("ip", "")).strip()
        yaml_text = ""
        cfg_path = ""
        source = "none"
        if ip:
            try:
                status, raw, _ = _forward_http(
                    ip, DEFAULT_API_PORT, "GET", "/v1/params", b"", timeout=2.0
                )
                if status == 200:
                    data = json.loads(raw.decode("utf-8"))
                    if data.get("configured") and data.get("content"):
                        yaml_text = str(data["content"])
                        cfg_path = str(data.get("path", ""))
                        source = "stayon"
            except Exception:
                pass
        if not yaml_text and ip in ("127.0.0.1", "localhost", "::1"):
            try:
                status, data = _local_params_fallback()
                if status == 200 and data.get("configured") and data.get("content"):
                    yaml_text = str(data["content"])
                    cfg_path = str(data.get("path", ""))
                    source = "local"
            except Exception:
                pass
        params = _parse_yaml_scalars(yaml_text) if yaml_text else []
        send_json(
            handler,
            {
                "ok": True,
                "robot": name,
                "source": source,
                "path": cfg_path,
                "params": params,
            },
        )

    def _handle_set_param(self, handler):
        body = json_body(handler)
        key = str(body.get("param", "")).strip()
        if not key:
            send_json(handler, {"ok": False, "error": "param key is required"}, code=400)
            return
        if "value" not in body:
            send_json(handler, {"ok": False, "error": "value is required"}, code=400)
            return
        val = body["value"]
        if isinstance(val, bool):
            pass
        elif isinstance(val, int):
            pass
        elif isinstance(val, float):
            if not math.isfinite(val):
                send_json(handler, {"ok": False, "error": "value must be finite"}, code=400)
                return
        elif isinstance(val, str):
            pass
        else:
            send_json(
                handler,
                {"ok": False, "error": "value must be a scalar (bool/int/float/string)"},
                code=400,
            )
            return

        name, info = self._robot_info()
        if not name or not info or not self._source:
            send_json(handler, {"ok": False, "error": "no robot selected"}, code=404)
            return
        ip = info.get("ip")
        ctrl = info.get("control")
        if not ip or not ctrl:
            send_json(handler, {"ok": False, "error": "robot control endpoint missing"}, code=409)
            return

        self._source.client.send_json(ip, ctrl, {"param": key, "value": val})
        send_json(handler, {"ok": True, "robot": name, "param": key, "value": val})
