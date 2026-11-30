"""Export — ONNX 与 OpenVINO 互转，或导出 TensorRT engine。"""

from __future__ import annotations

import os
import shutil
import subprocess
import tempfile
import threading
import time
import uuid
from pathlib import Path

from .base import json_body, send_json
from .idle import IdleFeature
from .jobs import JobBoard
from .onnx_to_ir import onnx_to_ir
from .ov_to_onnx import ov_to_onnx

_TARGETS = ("engine", "openvino", "onnx")
_SUFFIX = {".onnx": "onnx", ".xml": "openvino", ".engine": "engine"}
_OUT_EXT = {"engine": ".engine", "openvino": ".xml", "onnx": ".onnx"}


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


def _precision(body) -> str:
    precision = str(body.get("precision") or "").lower()
    if precision in ("keep", "fp16", "fp32"):
        return precision
    fp16 = body.get("fp16", None)
    if isinstance(fp16, str):
        fp16 = fp16.lower() not in ("0", "false", "fp32", "keep")
    if fp16 is None:
        return "keep"
    return "fp16" if fp16 else "fp32"


class ExportFeature(IdleFeature):
    id = "export"
    title = "Export"
    description = "ONNX 与 OpenVINO 互转，或导出 TensorRT engine"

    def __init__(self):
        super().__init__()
        self._jobs = JobBoard()

    def attach(self, shell):
        p = getattr(self, "api_prefix", "/api/export")
        shell.route(p + "/run", self._handle_run, methods=("POST",))
        shell.route(p + "/jobs/", self._handle_job, prefix=True)

    def _handle_run(self, handler):
        body = json_body(handler)
        src = body.get("path") or body.get("onnx") or body.get("xml") or ""
        out = body.get("output") or body.get("engine") or ""
        target = str(body.get("target") or "engine").lower()
        precision = _precision(body)
        if not src:
            send_json(handler, {"ok": False, "error": "path required"}, code=400)
            return
        if target not in _TARGETS:
            send_json(handler, {"ok": False, "error": "target 只支持 engine / openvino / onnx"}, code=400)
            return
        src_path = Path(src).expanduser()
        src_kind = _SUFFIX.get(src_path.suffix.lower())
        if src_kind == "engine":
            send_json(
                handler,
                {"ok": False, "error": "TensorRT engine 无法转回 ONNX 或 OpenVINO"},
                code=400,
            )
            return
        if src_kind is None:
            send_json(handler, {"ok": False, "error": "只支持 .onnx 和 .xml"}, code=400)
            return
        if src_kind == target:
            send_json(handler, {"ok": False, "error": "源格式和目标格式相同"}, code=400)
            return
        if not out:
            out = str(src_path.with_suffix(_OUT_EXT[target]))
        out_path = Path(out).expanduser()
        exe, kind = "", ""
        if target == "engine":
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
        self._jobs.create(job_id, {
            "id": job_id,
            "state": "running",
            "path": str(src_path),
            "output": str(out_path),
            "target": target,
            "error": "",
            "log": "",
            "elapsed_s": 0,
        })
        threading.Thread(
            target=self._work,
            args=(job_id, src_path, out_path, target, precision, exe, kind, started),
            name=f"export-{job_id}",
            daemon=True,
        ).start()
        send_json(handler, {"ok": True, "job_id": job_id})

    def _work(self, job_id, src_path, out_path, target, precision, exe, kind, started):
        tmp = None
        try:
            out_path.parent.mkdir(parents=True, exist_ok=True)
            if target == "onnx":
                self._jobs.update(job_id, log=f"正在把 {src_path.name} 转成 ONNX")
                ov_to_onnx(src_path, out_path)
                self._finish_ok(job_id, started)
                return
            if target == "openvino":
                self._jobs.update(job_id, log=f"正在把 {src_path.name} 转成 OpenVINO IR")
                onnx_to_ir(
                    src_path,
                    out_path,
                    compress_to_fp16=(precision == "fp16"),
                )
                self._finish_ok(job_id, started)
                return
            onnx_path = src_path
            if src_path.suffix.lower() == ".xml":
                tmp = Path(tempfile.mkdtemp(prefix="export-"))
                onnx_path = tmp / f"{src_path.stem}.onnx"
                self._jobs.update(job_id, log=f"正在把 {src_path.name} 转成 ONNX")
                ov_to_onnx(src_path, onnx_path)
            self._run_engine(job_id, exe, kind, onnx_path, out_path, precision, started)
        except Exception as exc:
            self._jobs.update(
                job_id,
                state="error",
                error=str(exc),
                elapsed_s=round(time.time() - started, 1),
            )
        finally:
            if tmp is not None:
                shutil.rmtree(tmp, ignore_errors=True)

    def _run_engine(self, job_id, exe, kind, onnx_path, out_path, precision, started):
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
        proc = subprocess.Popen(
            cmd,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
        )
        log = []
        for line in proc.stdout:
            log.append(line.rstrip("\n"))
            self._jobs.update(
                job_id,
                log="\n".join(log[-400:]),
                elapsed_s=round(time.time() - started, 1),
            )
        code = proc.wait()
        elapsed = round(time.time() - started, 1)
        if code == 0 and out_path.is_file():
            self._jobs.update(job_id, elapsed_s=elapsed, state="done")
        else:
            self._jobs.update(
                job_id,
                elapsed_s=elapsed,
                state="error",
                error=f"转换失败，退出码 {code}",
            )

    def _finish_ok(self, job_id, started):
        job = self._jobs.get(job_id) or {}
        log = (job.get("log") or "").rstrip()
        if log:
            log = log + "\n完成"
        else:
            log = "完成"
        self._jobs.update(
            job_id,
            log=log,
            elapsed_s=round(time.time() - started, 1),
            state="done",
        )

    def _handle_job(self, handler):
        parts = handler.route_path.strip("/").split("/")
        if len(parts) < 2 or parts[-2] != "jobs":
            handler.send_error(404)
            return
        job_id = parts[-1]
        job = self._jobs.get(job_id) or {}
        if not job:
            send_json(handler, {"error": "unknown job"}, code=404)
            return
        send_json(handler, job)
