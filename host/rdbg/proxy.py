"""HTTP REST and WebSocket proxy for /api/nodes/* and /ws/nodes/*."""

from __future__ import annotations

import fcntl
import http.client
import json
import os
import select
import socket
import time
from urllib.parse import quote, unquote

from .nodes import DEFAULT_API_PORT, DEFAULT_WS_PORT, NodeRegistry


def acquire_file_lock(target_path: str, timeout_s: float = 2.0):
    lock_path = target_path + ".lock"
    os.makedirs(os.path.dirname(lock_path) or ".", exist_ok=True)
    fd = os.open(lock_path, os.O_CREAT | os.O_RDWR, 0o644)
    deadline = time.monotonic() + timeout_s
    while True:
        try:
            fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
            return fd
        except BlockingIOError:
            if time.monotonic() >= deadline:
                os.close(fd)
                raise TimeoutError(f"Timed out acquiring lock: {lock_path}")
            time.sleep(0.025)


def release_file_lock(fd: int | None) -> None:
    if fd is not None:
        try:
            fcntl.flock(fd, fcntl.LOCK_UN)
        finally:
            os.close(fd)


def _send_json(handler, status: int, obj: dict) -> None:
    raw = json.dumps(obj, ensure_ascii=False).encode("utf-8")
    handler.send(status, raw, "application/json; charset=utf-8")


def _forward_http(host: str, port: int, method: str, target_path: str, body: bytes, timeout: float = 12.0):
    conn = http.client.HTTPConnection(host, port, timeout=timeout)
    try:
        headers = {"Content-Type": "application/json"} if body else {}
        conn.request(method, target_path, body=body or None, headers=headers)
        resp = conn.getresponse()
        data = resp.read()
        ctype = resp.getheader("Content-Type") or "application/json"
        return resp.status, data, ctype
    finally:
        conn.close()


def _probe_local_stayon(port: int = DEFAULT_API_PORT) -> bool:
    try:
        status, _, _ = _forward_http("127.0.0.1", port, "GET", "/v1/info", b"", timeout=0.4)
        return status == 200
    except OSError:
        return False


def _binding_path() -> str:
    return os.path.expanduser("~/.config/omniscope/binding.json")


def _local_params_fallback():
    bp = _binding_path()
    if not os.path.exists(bp):
        return 200, {"configured": False, "reason": "未找到 ~/.config/omniscope/binding.json"}
    try:
        with open(bp, "r", encoding="utf-8") as f:
            b = json.load(f)
        target = os.path.expanduser(b.get("robot_config_path", ""))
        if not target or not os.path.exists(target):
            return 200, {"configured": False, "reason": "参数文件不存在"}
        with open(target, "r", encoding="utf-8") as f:
            return 200, {"configured": True, "path": target, "content": f.read()}
    except Exception as e:
        return 500, {"ok": False, "error": str(e)}


def attach_nodes_proxy(shell, registry: NodeRegistry) -> None:
    def _list_nodes(handler):
        _send_json(handler, 200, {"nodes": registry.list_nodes()})

    def _add_saved(handler):
        try:
            req = json.loads(handler.body.decode("utf-8") or "{}")
        except Exception:
            _send_json(handler, 400, {"ok": False, "error": "Invalid JSON"})
            return
        host = str(req.get("host", "")).strip()
        if not host:
            _send_json(handler, 400, {"ok": False, "error": "host is required"})
            return
        entry = registry.add_saved(
            str(req.get("name", host)),
            host,
            int(req.get("api_port") or DEFAULT_API_PORT),
            int(req.get("ws_port") or DEFAULT_WS_PORT),
        )
        _send_json(handler, 200, {"ok": True, "node": entry})

    def _del_saved(handler):
        sid = unquote(handler.route_path[len("/api/nodes/saved/"):].strip("/"))
        if not registry.delete_saved(sid):
            _send_json(handler, 404, {"ok": False, "error": "saved node not found"})
            return
        _send_json(handler, 200, {"ok": True})

    def _proxy_rest(handler):
        rest = handler.route_path[len("/api/nodes/"):]
        parts = rest.split("/", 1)
        node_id = unquote(parts[0])
        subpath = "/" + parts[1] if len(parts) > 1 else "/info"
        if node_id == "saved":
            _send_json(handler, 404, {"ok": False, "error": "not found"})
            return
        node = registry.resolve(node_id)
        if not node:
            _send_json(handler, 404, {"ok": False, "error": f"unknown node: {node_id}"})
            return

        target_path = "/v1" + subpath
        if node["id"] == "local":
            if _probe_local_stayon(node["api_port"]):
                try:
                    st, data, ctype = _forward_http("127.0.0.1", node["api_port"], handler.command, target_path, handler.body)
                    handler.send(st, data, ctype)
                except OSError as e:
                    _send_json(handler, 502, {"ok": False, "error": str(e)})
                return
            if handler.command == "GET" and subpath == "/info":
                st, params = _local_params_fallback()
                _send_json(handler, st, {
                    "ok": True,
                    "machine": node["name"],
                    "platform": node.get("platform", ""),
                    "stayon_running": False,
                    "param_configured": bool(params.get("configured")),
                    "active_pty_count": 0,
                })
                return
            if handler.command == "GET" and subpath == "/params":
                st, data = _local_params_fallback()
                _send_json(handler, st, data)
                return
            _send_json(handler, 503, {"ok": False, "error": "本机未运行 stayon-sliver"})
            return

        try:
            st, data, ctype = _forward_http(node["host"], node["api_port"], handler.command, target_path, handler.body)
            handler.send(st, data, ctype)
        except OSError as e:
            _send_json(handler, 502, {"ok": False, "error": f"连接节点失败: {e}"})

    def _proxy_ws(handler):
        # /ws/nodes/{node_id}/pty/{session_id}/ws
        rest = handler.route_path[len("/ws/nodes/"):]
        parts = rest.split("/")
        if len(parts) < 4 or parts[1] != "pty" or parts[3] != "ws":
            handler.send_error(404)
            return
        node_id, sid = unquote(parts[0]), unquote(parts[2])
        node = registry.resolve(node_id)
        if not node:
            handler.send_error(404)
            return
        host = "127.0.0.1" if node["id"] == "local" else node["host"]
        ws_port = int(node.get("ws_port") or DEFAULT_WS_PORT)
        try:
            upstream = socket.create_connection((host, ws_port), timeout=5.0)
        except OSError:
            handler.send_error(502)
            return

        ws_key = handler.headers.get("Sec-WebSocket-Key", "")
        ws_ver = handler.headers.get("Sec-WebSocket-Version", "13")
        req = (
            f"GET /v1/pty/{quote(sid)}/ws HTTP/1.1\r\n"
            f"Host: {host}:{ws_port}\r\n"
            f"Upgrade: websocket\r\n"
            f"Connection: Upgrade\r\n"
            f"Sec-WebSocket-Key: {ws_key}\r\n"
            f"Sec-WebSocket-Version: {ws_ver}\r\n\r\n"
        ).encode("utf-8")
        try:
            upstream.sendall(req)
            buf = b""
            while b"\r\n\r\n" not in buf and len(buf) < 16384:
                chunk = upstream.recv(4096)
                if not chunk:
                    break
                buf += chunk
            if b"\r\n\r\n" not in buf:
                upstream.close()
                handler.send_error(502)
                return
            sep = buf.index(b"\r\n\r\n") + 4
            client_sock = handler.connection
            client_sock.sendall(buf[:sep])
            if buf[sep:]:
                client_sock.sendall(buf[sep:])

            sockets = [client_sock, upstream]
            while True:
                readable, _, _ = select.select(sockets, [], [], 30.0)
                if not readable:
                    continue
                for s in readable:
                    data = s.recv(16384)
                    if not data:
                        return
                    dst = upstream if s is client_sock else client_sock
                    dst.sendall(data)
        except OSError:
            pass
        finally:
            upstream.close()

    shell.route("/api/nodes", _list_nodes, methods=("GET",))
    shell.route("/api/nodes/saved", _add_saved, methods=("POST",))
    shell.route("/api/nodes/saved/", _del_saved, methods=("DELETE",), prefix=True)
    shell.route("/api/nodes/", _proxy_rest, methods=("GET", "POST", "PUT", "DELETE"), prefix=True)
    shell.ws_route("/ws/nodes/", _proxy_ws)
