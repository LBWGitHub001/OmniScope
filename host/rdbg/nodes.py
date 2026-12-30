"""Node registry: local node + UDP 16999 stayon.hello discovery + saved machines.json."""

from __future__ import annotations

import json
import os
import platform
import socket
import threading
import time
import uuid

DEFAULT_HELLO_PORT = 16999
DEFAULT_API_PORT = 16080
DEFAULT_WS_PORT = 16081
OFFLINE_AFTER_S = 8.0


def machines_path() -> str:
    return os.path.expanduser("~/.config/omniscope/machines.json")


def _load_saved(path: str | None = None) -> list[dict]:
    p = path or machines_path()
    if not os.path.exists(p):
        return []
    try:
        with open(p, "r", encoding="utf-8") as f:
            data = json.load(f)
        saved = data.get("saved", [])
        return saved if isinstance(saved, list) else []
    except Exception:
        return []


def _save_saved(items: list[dict], path: str | None = None) -> None:
    p = path or machines_path()
    os.makedirs(os.path.dirname(p), exist_ok=True)
    tmp = p + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump({"saved": items}, f, indent=2, ensure_ascii=False)
    os.replace(tmp, p)


class NodeRegistry:
    def __init__(self, hello_port: int = DEFAULT_HELLO_PORT, machines_file: str | None = None):
        self.hello_port = hello_port
        self.machines_file = machines_file or machines_path()
        self._lock = threading.Lock()
        self._discovered: dict[str, dict] = {}
        self._stop = threading.Event()
        self._thread: threading.Thread | None = None

    def start(self) -> None:
        if self._thread and self._thread.is_alive():
            return
        self._stop.clear()
        self._thread = threading.Thread(target=self._listen_loop, daemon=True)
        self._thread.start()

    def stop(self) -> None:
        self._stop.set()

    def _listen_loop(self) -> None:
        sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        if hasattr(socket, "SO_REUSEPORT"):
            try:
                sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEPORT, 1)
            except OSError:
                pass
        try:
            sock.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
        except OSError:
            pass
        try:
            sock.bind(("0.0.0.0", self.hello_port))
        except OSError:
            sock.close()
            return
        sock.settimeout(0.5)
        who_payload = json.dumps({"kind": "stayon.who"}).encode("utf-8")
        last_who = 0.0
        try:
            while not self._stop.is_set():
                now = time.monotonic()
                if now - last_who >= 5.0:
                    last_who = now
                    for dest in ("255.255.255.255", "127.0.0.1"):
                        try:
                            sock.sendto(who_payload, (dest, self.hello_port))
                        except OSError:
                            pass
                try:
                    raw, addr = sock.recvfrom(4096)
                except socket.timeout:
                    continue
                except OSError:
                    break
                try:
                    msg = json.loads(raw.decode("utf-8"))
                except Exception:
                    continue
                if msg.get("kind") != "stayon.hello":
                    continue
                src_ip = addr[0] if addr and addr[0] not in ("127.0.0.1", "0.0.0.0", "") else ""
                ip = str(src_ip or msg.get("ip") or "")
                if not ip or ip == "127.0.0.1":
                    continue
                api_port = int(msg.get("api") or DEFAULT_API_PORT)
                ws_port = int(msg.get("ws") or DEFAULT_WS_PORT)
                name = str(msg.get("machine") or ip)
                key = f"{ip}:{api_port}"
                with self._lock:
                    self._discovered[key] = {
                        "id": key,
                        "name": name,
                        "host": ip,
                        "api_port": api_port,
                        "ws_port": ws_port,
                        "online": True,
                        "source": "discovered",
                        "last_seen": time.time(),
                    }
        finally:
            sock.close()

    def list_nodes(self) -> list[dict]:
        now = time.time()
        local_node = {
            "id": "local",
            "name": platform.node() or "本机",
            "host": "127.0.0.1",
            "api_port": DEFAULT_API_PORT,
            "ws_port": DEFAULT_WS_PORT,
            "online": True,
            "source": "local",
            "platform": platform.system().lower(),
        }
        merged: dict[str, dict] = {}
        for item in _load_saved(self.machines_file):
            host = str(item.get("host", "")).strip()
            if not host:
                continue
            api_port = int(item.get("api_port") or DEFAULT_API_PORT)
            ws_port = int(item.get("ws_port") or DEFAULT_WS_PORT)
            nid = str(item.get("id") or f"{host}:{api_port}")
            key = f"{host}:{api_port}"
            merged[key] = {
                "id": nid,
                "name": str(item.get("name") or host),
                "host": host,
                "api_port": api_port,
                "ws_port": ws_port,
                "online": False,
                "source": "saved",
                "saved_id": nid,
            }

        with self._lock:
            for key, disc in list(self._discovered.items()):
                if now - disc["last_seen"] > OFFLINE_AFTER_S:
                    del self._discovered[key]
                    continue
                if key in merged:
                    merged[key]["online"] = True
                    merged[key]["ws_port"] = disc["ws_port"]
                    merged[key]["source"] = "saved+discovered"
                else:
                    merged[key] = {
                        "id": disc["id"],
                        "name": disc["name"],
                        "host": disc["host"],
                        "api_port": disc["api_port"],
                        "ws_port": disc["ws_port"],
                        "online": True,
                        "source": "discovered",
                    }
        return [local_node] + list(merged.values())

    def resolve(self, node_id: str) -> dict | None:
        from urllib.parse import unquote
        decoded = unquote(node_id)
        for n in self.list_nodes():
            if n["id"] in (node_id, decoded) or n.get("saved_id") in (node_id, decoded):
                return n
        return None

    def add_saved(self, name: str, host: str, api_port: int = DEFAULT_API_PORT, ws_port: int = DEFAULT_WS_PORT) -> dict:
        host = host.strip()
        name = (name or host).strip()
        items = _load_saved(self.machines_file)
        entry = {
            "id": uuid.uuid4().hex[:8],
            "name": name,
            "host": host,
            "api_port": int(api_port),
            "ws_port": int(ws_port),
        }
        items.append(entry)
        _save_saved(items, self.machines_file)
        return entry

    def delete_saved(self, saved_id: str) -> bool:
        items = _load_saved(self.machines_file)
        new_items = [x for x in items if str(x.get("id")) != saved_id]
        if len(new_items) == len(items):
            return False
        _save_saved(new_items, self.machines_file)
        return True
