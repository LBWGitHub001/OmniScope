"""Dump feature — export .rlog to folder (async job)."""

from __future__ import annotations

import threading
import uuid

from ..log.dump import dump_rlog
from .base import Feature, json_body, send_json

_MAX_LOGS = 200


def _parse_fps(body):
    """请求体里的 fps：缺省或空表示自动检测。

    @param body: JSON 对象。
    @return: 显式帧率或 ``None``。
    """
    raw = body.get("fps") if isinstance(body, dict) else None
    if raw is None or raw == "":
        return None
    return float(raw)


class DumpFeature(Feature):
    id = "dump"
    title = "Dump"
    description = "把 .rlog 导出为 log.txt / plot.txt / images.mp4"

    def __init__(self):
        super().__init__()
        self._jobs = {}
        self._jobs_lock = threading.Lock()

    def attach(self, shell):
        p = getattr(self, "api_prefix", "/api/dump")
        shell.route(p + "/run", self._handle_run, methods=("POST",))
        shell.route(p + "/jobs/", self._handle_job, prefix=True)

    def on_start(self, config):
        pass

    def run(self, stop_event: threading.Event):
        while not stop_event.wait(0.5):
            pass

    def _apply_event(self, job_id, ev):
        """把 dump 回调写进 job，供页面轮询。"""
        with self._jobs_lock:
            job = self._jobs.get(job_id)
            if not job:
                return
            job["progress"] = int(ev.get("progress") or 0)
            job["phase"] = ev.get("phase") or job.get("phase") or ""
            if ev.get("fps") is not None:
                job["fps"] = ev["fps"]
            log = ev.get("log")
            if log:
                logs = job["logs"]
                logs.append(log)
                if len(logs) > _MAX_LOGS:
                    del logs[:-_MAX_LOGS]

    def _handle_run(self, handler):
        body = json_body(handler)
        path = body.get("path") or body.get("rlog") or ""
        out = body.get("output") or body.get("out_dir") or body.get("out") or None
        fps = _parse_fps(body)
        if not path:
            send_json(handler, {"ok": False, "error": "path required"}, code=400)
            return
        job_id = uuid.uuid4().hex[:12]
        with self._jobs_lock:
            self._jobs[job_id] = {
                "id": job_id,
                "state": "running",
                "path": path,
                "output": out,
                "error": "",
                "result": None,
                "progress": 0,
                "phase": "scan",
                "fps": None,
                "logs": [],
            }

        def _work():
            try:
                from pathlib import Path
                src = Path(path).expanduser()
                if out:
                    out_dir = Path(out).expanduser()
                else:
                    out_dir = src.with_name(src.stem + "_dump")
                info = dump_rlog(
                    src, out_dir, fps=fps, on_event=lambda ev: self._apply_event(job_id, ev)
                )
                with self._jobs_lock:
                    self._jobs[job_id]["state"] = "done"
                    self._jobs[job_id]["result"] = info
                    self._jobs[job_id]["output"] = str(out_dir)
                    self._jobs[job_id]["progress"] = 100
                    self._jobs[job_id]["phase"] = "done"
                    if info.get("fps") is not None:
                        self._jobs[job_id]["fps"] = info["fps"]
            except Exception as e:
                with self._jobs_lock:
                    self._jobs[job_id]["state"] = "error"
                    self._jobs[job_id]["error"] = str(e)
                    logs = self._jobs[job_id]["logs"]
                    logs.append(f"failed: {e}")
                    if len(logs) > _MAX_LOGS:
                        del logs[:-_MAX_LOGS]

        threading.Thread(target=_work, name=f"dump-{job_id}", daemon=True).start()
        # ensure feature marked running for status UI
        if self.status().get("state") != "running":
            self.start({})
        send_json(handler, {"ok": True, "job_id": job_id})

    def _handle_job(self, handler):
        parts = handler.route_path.strip("/").split("/")
        if len(parts) < 2 or parts[-2] != "jobs":
            handler.send_error(404)
            return
        job_id = parts[-1]
        with self._jobs_lock:
            job = self._jobs.get(job_id)
            if not job:
                job = None
            else:
                job = dict(job)
                job["logs"] = list(job.get("logs") or [])
        if not job:
            send_json(handler, {"error": "unknown job"}, code=404)
            return
        send_json(handler, job)
