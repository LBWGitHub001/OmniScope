"""Shared calibrate control-plane helpers (hub feature + legacy standalone app)."""

from __future__ import annotations

import threading
import time

ALLOWED_CMDS = {
    "add",
    "calibrate",
    "drop",
    "drop_idx",
    "drop_outliers",
    "reset",
    "save",
    "undistort",
    "set_model",
    "set_pattern",
    "quit",
    "done",
    "set_exposure",
}

ALLOWED_MODELS = {"plumb_bob", "rational_polynomial", "fisheye", "equidistant"}
ALLOWED_PATTERNS = {"chessboard", "circles", "acircles"}


def parse_calib_request(handler, json_body_fn):
    """Return (cmd, body_dict) from POST JSON or ?cmd= / query params."""
    body = {}
    if getattr(handler, "command", "").upper() == "POST":
        body = json_body_fn(handler) or {}
        if not isinstance(body, dict):
            body = {}
    else:
        body = {}
    cmd = (body.get("cmd") or "").strip()
    if not cmd:
        cmd = (handler.query.get("cmd") or [""])[0].strip()
    return cmd, body


def parse_calib_cmd(handler, json_body_fn):
    """Read cmd from POST JSON body or ?cmd= query. Empty if missing."""
    cmd, _ = parse_calib_request(handler, json_body_fn)
    return cmd


def _copy_model_opts(payload, body):
    model = body.get("model")
    if isinstance(model, str):
        m = model.strip().lower()
        if m in ALLOWED_MODELS:
            payload["model"] = "fisheye" if m == "equidistant" else m
    if "fix_k3" in body:
        payload["fix_k3"] = bool(body["fix_k3"])
    if "release_object" in body:
        payload["release_object"] = bool(body["release_object"])


def calib_payload(cmd, body=None):
    """Build application JSON for RobotClient.send_json."""
    body = body or {}
    payload = {"cmd": cmd}
    if cmd == "calibrate":
        payload["host_time"] = time.strftime("%Y-%m-%d %H:%M:%S")
        _copy_model_opts(payload, body)
    elif cmd == "set_model":
        _copy_model_opts(payload, body)
    elif cmd == "undistort":
        if "enable" in body:
            payload["enable"] = bool(body["enable"])
    elif cmd == "drop_idx":
        try:
            payload["index"] = int(body.get("index", -1))
        except (TypeError, ValueError):
            payload["index"] = -1
    elif cmd == "set_pattern":
        pat = body.get("pattern")
        if isinstance(pat, str):
            p = pat.strip().lower()
            if p in ALLOWED_PATTERNS:
                payload["pattern"] = p
        for key in ("cols", "rows"):
            if key in body:
                try:
                    payload[key] = max(2, int(body[key]))
                except (TypeError, ValueError):
                    pass
        if "square_size_mm" in body:
            try:
                payload["square_size_mm"] = max(0.1, float(body["square_size_mm"]))
            except (TypeError, ValueError):
                pass
    elif cmd == "set_exposure":
        us = body.get("exposure_us")
        if us is None:
            us = body.get("exposure_ms")  # 标定约定：数值为微秒
        try:
            payload["exposure_us"] = float(us)
            payload["exposure_ms"] = float(us)  # 兼容车上旧解析，同为微秒
        except (TypeError, ValueError):
            payload["exposure_us"] = 10.0
            payload["exposure_ms"] = 10.0
    return payload


def quit_robot_burst(client, ip, control, times=4, gap_s=0.03):
    """Fire-and-forget UDP quit bursts (daemon thread)."""

    def _burst():
        for _ in range(times):
            try:
                client.send_json(ip, control, {"cmd": "quit"})
            except Exception:
                pass
            time.sleep(gap_s)

    threading.Thread(target=_burst, name="calib-quit", daemon=True).start()
