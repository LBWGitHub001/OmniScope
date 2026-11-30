import { useEffect, useState } from "react";
import { getJson, postJson } from "../../shared/api";
import { useInstance } from "../../shared/instance";

type Job = {
  id: string;
  state: string;
  error?: string;
  output?: string;
  log?: string;
  elapsed_s?: number;
  path?: string;
};

type Target = "engine" | "openvino" | "onnx";

const TARGETS: { id: Target; label: string; ext: string }[] = [
  { id: "engine", label: "TensorRT engine", ext: ".engine" },
  { id: "openvino", label: "OpenVINO IR", ext: ".xml" },
  { id: "onnx", label: "ONNX", ext: ".onnx" },
];

export function ExportPage() {
  const { base } = useInstance();
  const [path, setPath] = useState("");
  const [output, setOutput] = useState("");
  const [target, setTarget] = useState<Target>("engine");
  const [precision, setPrecision] = useState("keep");
  const [job, setJob] = useState<Job | null>(null);
  const [err, setErr] = useState("");

  useEffect(() => {
    if (!job || job.state === "done" || job.state === "error") return;
    const t = setInterval(async () => {
      try {
        const next = await getJson<Job>(`${base}/jobs/${job.id}`);
        setJob(next);
      } catch (e) {
        setErr(String(e));
      }
    }, 500);
    return () => clearInterval(t);
  }, [job?.id, job?.state, base]);

  const ext = TARGETS.find((item) => item.id === target)?.ext ?? ".engine";

  const run = async () => {
    setErr("");
    setJob(null);
    try {
      const res = await postJson<{ ok: boolean; job_id?: string; error?: string }>(`${base}/run`, {
        path,
        output: output || undefined,
        target,
        precision,
      });
      if (!res.ok || !res.job_id) throw new Error(res.error || "failed");
      setJob({ id: res.job_id, state: "running", elapsed_s: 0 });
    } catch (e) {
      setErr(String(e));
    }
  };

  const stateLabel =
    job?.state === "running" ? "构建中" : job?.state === "done" ? "完成" : job?.state === "error" ? "失败" : "";

  return (
    <div className="feature-page">
      <div className="feature-toolbar">
        <strong>Export</strong>
      </div>
      <div className="feature-body">
        <div className="sheet">
          <h3>模型格式转换</h3>
          <div className="form-row">
            <label>模型</label>
            <input
              value={path}
              onChange={(e) => setPath(e.target.value)}
              placeholder="assets/yolo11.onnx 或 assets/yolo11.xml"
            />
          </div>
          <div className="form-row">
            <label>目标</label>
            <select value={target} onChange={(e) => setTarget(e.target.value as Target)}>
              {TARGETS.map((item) => (
                <option key={item.id} value={item.id}>
                  {item.label}
                </option>
              ))}
            </select>
          </div>
          <div className="form-row">
            <label>输出</label>
            <input
              value={output}
              onChange={(e) => setOutput(e.target.value)}
              placeholder={`默认同名 ${ext}`}
            />
          </div>
          <div className="form-row">
            <label>精度</label>
            <select
              value={precision}
              onChange={(e) => setPrecision(e.target.value)}
              disabled={target === "onnx"}
            >
              <option value="keep">保持与原先一致</option>
              <option value="fp16">FP16</option>
              <option value="fp32">FP32</option>
            </select>
            <button type="button" onClick={run} disabled={!path || job?.state === "running"}>
              开始转换
            </button>
          </div>
          {err && <p className="err-text">{err}</p>}
          {job && (
            <div>
              <p>
                状态 {stateLabel} · {job.elapsed_s ?? 0}s
                {job.output ? ` · ${job.output}` : ""}
              </p>
              {job.error && <p className="err-text">{job.error}</p>}
              <pre className="pre mono" style={{ maxHeight: 360, overflow: "auto" }}>
                {job.log || "等待日志…"}
              </pre>
            </div>
          )}
          <p className="hint">
            OpenVINO → ONNX 只接受与 ONNX 一一对应的算子；不能原样映射时会失败，不会拆层。
            ONNX → OpenVINO 需要本机 openvino 包，默认不压缩 FP16。
            导出 engine 必须在目标 GPU 上编。TensorRT engine 无法转回 ONNX 或 OpenVINO。
          </p>
        </div>
      </div>
    </div>
  );
}
