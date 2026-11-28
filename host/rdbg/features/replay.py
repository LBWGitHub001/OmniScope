"""Replay feature — 按块加载 .rlog，后台预取相邻块。"""

from __future__ import annotations

import json
import threading

from ..http.sse import SSEQueue, write_sse
from ..log.window import CHUNK_BYTES, ChunkedReplay
from ..sources.replay import public_meta
from .base import Feature, json_body, send_json


class ReplayFeature(Feature):
    id = "replay"
    title = "Replay"
    description = "本地回放 .rlog：时间轴、曲线、图像、日志"

    def __init__(self):
        super().__init__()
        self.sse = SSEQueue()
        self._store = None

    def attach(self, shell):
        p = getattr(self, "api_prefix", "/api/replay")
        shell.route(p + "/events", self._handle_events)
        shell.route(p + "/meta", self._handle_meta)
        shell.route(p + "/session", self._handle_meta)
        shell.route(p + "/frame/", self._handle_frame, prefix=True)
        shell.route(p + "/load", self._handle_load, methods=("POST",))
        shell.route(p + "/cursor", self._handle_cursor, methods=("POST",))
        shell.route(p + "/window", self._handle_window)

    def on_start(self, config):
        path = config.get("path") or config.get("rlog") or ""
        if path:
            self._load(path, config.get("chunk_bytes"))

    def on_stop(self):
        self._store = None

    def run(self, stop_event: threading.Event):
        while not stop_event.wait(0.05):
            store = self._store
            if store is not None:
                store.maintain()

    def _load(self, path, chunk_bytes=None):
        size = int(chunk_bytes) if chunk_bytes else CHUNK_BYTES
        store = ChunkedReplay(str(path), chunk_bytes=max(1, size))
        store.bootstrap()
        self._store = store
        snap = store.snapshot()
        name = snap.get("file") or snap.get("sender") or "replay"
        self.sse.put(json.dumps({
            "type": "state",
            "active_sender": name,
            "senders": [name],
        }))
        self.sse.put(json.dumps({
            "type": "status",
            "connected": True,
            "sender": name,
        }))
        return snap

    def _handle_load(self, handler):
        body = json_body(handler)
        path = body.get("path") or body.get("rlog") or ""
        if not path:
            send_json(handler, {"ok": False, "error": "path required"}, code=400)
            return
        try:
            snap = self._load(path, body.get("chunk_bytes"))
            with self._lock:
                self._config["path"] = path
            send_json(handler, {"ok": True, "meta": public_meta(snap)})
        except Exception as e:
            send_json(handler, {"ok": False, "error": str(e)}, code=400)

    def _handle_cursor(self, handler):
        if not self._store:
            send_json(handler, {"ok": False, "error": "no session"}, code=409)
            return
        body = json_body(handler)
        try:
            t = float(body.get("t"))
        except (TypeError, ValueError):
            send_json(handler, {"ok": False, "error": "t required"}, code=400)
            return
        self._store.set_cursor(t)
        send_json(handler, {"ok": True})

    def _handle_window(self, handler):
        if not self._store:
            send_json(handler, {"error": "no session"}, code=409)
            return
        gen = 0
        if handler.query:
            raw = (handler.query.get("gen") or ["0"])[0]
            try:
                gen = int(raw)
            except ValueError:
                gen = 0
        snap = self._store.snapshot()
        cur = int(snap.get("gen") or 0)
        if cur == gen:
            send_json(handler, {"changed": False, "gen": cur})
            return
        meta = public_meta(snap)
        meta["changed"] = True
        send_json(handler, meta)

    def _handle_events(self, handler):
        write_sse(handler, self.sse)

    def _handle_meta(self, handler):
        if not self._store:
            send_json(handler, {"error": "no session"}, code=409)
            return
        body = json.dumps(public_meta(self._store), separators=(",", ":"))
        handler.send(200, body, "application/json; charset=utf-8")

    def _handle_frame(self, handler):
        if not self._store:
            handler.send_error(409)
            return
        try:
            idx = int(handler.route_path.rsplit("/", 1)[-1])
        except ValueError:
            handler.send_error(400)
            return
        jpeg = self._store.read_frame(idx)
        if not jpeg:
            handler.send_error(404)
            return
        handler.send(200, jpeg, "image/jpeg", cache="public, max-age=86400")
