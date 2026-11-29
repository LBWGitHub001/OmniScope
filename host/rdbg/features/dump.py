"""Dump feature — export .rlog to folder (async job)."""

from __future__ import annotations

import tempfile
import threading
import uuid
from pathlib import Path

from ..log.dump import dump_rlog, inspect_rlog
from .base import Feature, json_body, send_json

_MAX_LOGS = 200
_JOB_COPY_SKIP = ("_preview",)


def _parse_fps(body):
    """请求体里的 fps：缺省或空表示自动检测。

    @param body: JSON 对象。
    @return: 显式帧率或 ``None``。
    """
    raw = body.get("fps") if isinstance(body, dict) else None
    if raw is None or raw == "":
        return None
    return float(raw)


def _public_job(job):
    """拷贝 job，去掉预览 JPEG 等不宜进 JSON 的字段。"""
    out = {k: v for k, v in job.items() if k not in _JOB_COPY_SKIP}
    out["logs"] = list(job.get("logs") or [])
    series = job.get("fps_series")
    out["fps_series"] = list(series) if series else []
    files = job.get("files")
    out["files"] = dict(files) if files else {}
    return out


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
        shell.route(p + "/upload", self._handle_upload, methods=("POST",))
        shell.route(p + "/inspect", self._handle_inspect)
        shell.route(p + "/jobs/", self._handle_job, prefix=True)

    def on_start(self, config):
        pass

    def run(self, stop_event: threading.Event):
        while not stop_event.wait(0.5):
            pass

    def _apply_event(self, job_id, ev):
        """把 dump 回调写进 job，JPEG 单独存供 preview 接口。"""
        with self._jobs_lock:
            job = self._jobs.get(job_id)
            if not job:
                return
            job["progress"] = int(ev.get("progress") or 0)
            job["phase"] = ev.get("phase") or job.get("phase") or ""
            for key in (
                "fps", "n_done", "n_total", "n_log", "n_plot", "n_img",
                "n_img_total", "n_err", "median_dt_ms", "frame_i", "t_rel",
            ):
                if key in ev and ev[key] is not None:
                    job[key] = ev[key]
            if ev.get("fps_series") is not None:
                job["fps_series"] = ev["fps_series"]
            if ev.get("files") is not None:
                job["files"] = ev["files"]
            jpeg = ev.get("jpeg")
            if jpeg:
                job["_preview"] = jpeg
                job["preview_seq"] = int(job.get("preview_seq") or 0) + 1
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
                "n_done": 0,
                "n_total": 0,
                "n_log": 0,
                "n_plot": 0,
                "n_img": 0,
                "n_img_total": 0,
                "n_err": 0,
                "median_dt_ms": None,
                "fps_series": [],
                "frame_i": 0,
                "t_rel": 0.0,
                "files": {},
                "preview_seq": 0,
            }

        def _work():
            try:
                src = Path(path).expanduser()
                if out:
                    out_dir = Path(out).expanduser()
                else:
                    out_dir = src.with_name(src.stem + "_dump")
                info = dump_rlog(
                    src, out_dir, fps=fps,
                    on_event=lambda ev: self._apply_event(job_id, ev),
                )
                with self._jobs_lock:
                    job = self._jobs[job_id]
                    job["state"] = "done"
                    job["result"] = info
                    job["output"] = str(out_dir)
                    job["progress"] = 100
                    job["phase"] = "done"
                    for key in (
                        "fps", "n_log", "n_plot", "n_img", "n_err", "n_total",
                        "median_dt_ms", "fps_series", "files",
                    ):
                        if info.get(key) is not None:
                            job[key] = info[key]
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

    def _handle_upload(self, handler):
        """把拖入的 .rlog 落到临时目录，返回本机路径供 dump 使用。"""
        qname = (handler.query.get("name") or ["upload.rlog"])[0]
        name = Path(str(qname)).name or "upload.rlog"
        if not name.lower().endswith(".rlog"):
            name += ".rlog"
        raw = getattr(handler, "body", b"") or b""
        if not raw:
            send_json(handler, {"ok": False, "error": "empty upload"}, code=400)
            return
        dest_dir = Path(tempfile.gettempdir()) / "omniscope-dump-upload"
        dest_dir.mkdir(parents=True, exist_ok=True)
        dest = dest_dir / f"{uuid.uuid4().hex[:8]}_{name}"
        dest.write_bytes(raw)
        send_json(handler, {"ok": True, "path": str(dest)})

    def _handle_inspect(self, handler):
        """扫描 rlog 结构供导入阶段识别卡使用，不读 JPEG。"""
        raw = (handler.query.get("path") or [""])[0]
        if not raw:
            send_json(handler, {"ok": False, "error": "path required"}, code=400)
            return
        try:
            info = inspect_rlog(raw)
        except FileNotFoundError as e:
            send_json(handler, {"ok": False, "error": f"not found: {e}"}, code=404)
            return
        except ValueError as e:
            send_json(handler, {"ok": False, "error": str(e)}, code=400)
            return
        except OSError as e:
            send_json(handler, {"ok": False, "error": str(e)}, code=400)
            return
        send_json(handler, info)

    def _handle_job(self, handler):
        parts = handler.route_path.strip("/").split("/")
        if len(parts) >= 3 and parts[-1] == "preview" and parts[-3] == "jobs":
            self._handle_preview(handler, parts[-2])
            return
        if len(parts) < 2 or parts[-2] != "jobs":
            handler.send_error(404)
            return
        job_id = parts[-1]
        with self._jobs_lock:
            job = self._jobs.get(job_id)
            public = _public_job(job) if job else None
        if not public:
            send_json(handler, {"error": "unknown job"}, code=404)
            return
        send_json(handler, public)

    def _handle_preview(self, handler, job_id):
        """返回最近一帧原始 JPEG。"""
        with self._jobs_lock:
            job = self._jobs.get(job_id)
            jpeg = job.get("_preview") if job else None
        if not jpeg:
            handler.send_error(404)
            return
        handler.send(200, jpeg, "image/jpeg", cache="no-store")
