"""Export — ONNX 或 OpenVINO XML 转 TensorRT engine。"""

from __future__ import annotations

import os
import shutil
import subprocess
import tempfile
import threading
import time
import uuid
from pathlib import Path

from .base import Feature, json_body, send_json
from .ir_to_onnx import ir_to_onnx


def _converter():
    env = os.environ.get("OMNISCOPE_ENGINE", "")
    if env and Path(env).is_file():
        return env, "omniscope_engine"
    found = shutil.which("omniscope_engine")
    if found:
        return found, "omniscope_engine"
    for candidate in (
        shutil.which("trtexec"),
        "/usr/src/tensorrt/bin/trtexec",
        "/usr/local/tensorrt/bin/trtexec",
    ):
        if candidate and Path(candidate).is_file():
            return candidate, "trtexec"
    return "", ""


class ExportFeature(Feature):
    id = "export"
    title = "Export"
    description = "把 ONNX 或 OpenVINO XML 导出成 TensorRT engine"

    def __init__(self):
        super().__init__()
        self._jobs = {}
        self._jobs_lock = threading.Lock()

    def attach(self, shell):
        p = getattr(self, "api_prefix", "/api/export")
        shell.route(p + "/run", self._handle_run, methods=("POST",))
        shell.route(p + "/jobs/", self._handle_job, prefix=True)

    def on_start(self, config):
        pass

    def run(self, stop_event: threading.Event):
        while not stop_event.wait(0.5):
            pass

    def _handle_run(self, handler):
        body = json_body(handler)
        src = body.get("path") or body.get("onnx") or body.get("xml") or ""
        out = body.get("output") or body.get("engine") or ""
        precision = str(body.get("precision") or "").lower()
        if precision not in ("keep", "fp16", "fp32"):
            fp16 = body.get("fp16", None)
            if isinstance(fp16, str):
                fp16 = fp16.lower() not in ("0", "false", "fp32", "keep")
            if fp16 is None:
                precision = "keep"
            else:
                precision = "fp16" if fp16 else "fp32"
        if not src:
            send_json(handler, {"ok": False, "error": "path required"}, code=400)
            return
        src_path = Path(src).expanduser()
        if src_path.suffix.lower() not in (".onnx", ".xml"):
            send_json(handler, {"ok": False, "error": "只支持 .onnx 和 .xml"}, code=400)
            return
        if not out:
            out = str(src_path.with_suffix(".engine"))
        out_path = Path(out).expanduser()
        exe, kind = _converter()
        if not exe:
            send_json(
                handler,
                {"ok": False, "error": "未找到 TensorRT：需要本机 trtexec 或 omniscope_engine"},
                code=400,
            )
            return
        job_id = uuid.uuid4().hex[:12]
        started = time.time()
        with self._jobs_lock:
            self._jobs[job_id] = {
                "id": job_id,
                "state": "running",
                "path": str(src_path),
                "output": str(out_path),
                "error": "",
                "log": "",
                "elapsed_s": 0,
            }

        def _work():
            onnx_path = src_path
            tmp = None
            try:
                if src_path.suffix.lower() == ".xml":
                    tmp = Path(tempfile.mkdtemp(prefix="export-"))
                    onnx_path = tmp / f"{src_path.stem}.onnx"
                    with self._jobs_lock:
                        self._jobs[job_id]["log"] = f"正在把 {src_path.name} 转成 ONNX"
                    ir_to_onnx(src_path, onnx_path)
            except Exception as exc:
                with self._jobs_lock:
                    self._jobs[job_id]["state"] = "error"
                    self._jobs[job_id]["error"] = str(exc)
                    self._jobs[job_id]["elapsed_s"] = round(time.time() - started, 1)
                return
            if kind == "trtexec":
                cmd = [exe, f"--onnx={onnx_path}", f"--saveEngine={out_path}"]
                if precision == "fp16":
                    cmd.append("--fp16")
            else:
                cmd = [exe, str(onnx_path), "-o", str(out_path)]
                if precision == "fp16":
                    cmd.append("--fp16")
                elif precision == "fp32":
                    cmd.append("--fp32")
            try:
                proc = subprocess.Popen(
                    cmd,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.STDOUT,
                    text=True,
                )
                log = []
                for line in proc.stdout:
                    log.append(line.rstrip("\n"))
                    with self._jobs_lock:
                        self._jobs[job_id]["log"] = "\n".join(log[-400:])
                        self._jobs[job_id]["elapsed_s"] = round(time.time() - started, 1)
                code = proc.wait()
                with self._jobs_lock:
                    self._jobs[job_id]["elapsed_s"] = round(time.time() - started, 1)
                    if code == 0 and out_path.is_file():
                        self._jobs[job_id]["state"] = "done"
                    else:
                        self._jobs[job_id]["state"] = "error"
                        self._jobs[job_id]["error"] = f"转换失败，退出码 {code}"
            except Exception as exc:
                with self._jobs_lock:
                    self._jobs[job_id]["state"] = "error"
                    self._jobs[job_id]["error"] = str(exc)
                    self._jobs[job_id]["elapsed_s"] = round(time.time() - started, 1)

        threading.Thread(target=_work, name=f"export-rt-{job_id}", daemon=True).start()
        send_json(handler, {"ok": True, "job_id": job_id})

    def _handle_job(self, handler):
        parts = handler.route_path.strip("/").split("/")
        if len(parts) < 2 or parts[-2] != "jobs":
            handler.send_error(404)
            return
        job_id = parts[-1]
        with self._jobs_lock:
            job = dict(self._jobs.get(job_id) or {})
        if not job:
            send_json(handler, {"error": "unknown job"}, code=404)
            return
        send_json(handler, job)
