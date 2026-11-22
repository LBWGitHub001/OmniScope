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

export function ExportPage() {
  const { base } = useInstance();
  const [path, setPath] = useState("");
  const [output, setOutput] = useState("");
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

  const run = async () => {
    setErr("");
    setJob(null);
    try {
      const res = await postJson<{ ok: boolean; job_id?: string; error?: string }>(`${base}/run`, {
        path,
        output: output || undefined,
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
          <h3>ONNX / XML → TensorRT</h3>
          <div className="form-row">
            <label>模型</label>
            <input
              value={path}
              onChange={(e) => setPath(e.target.value)}
              placeholder="assets/yolo11.onnx 或 assets/yolo11.xml"
            />
          </div>
          <div className="form-row">
            <label>Engine</label>
            <input
              value={output}
              onChange={(e) => setOutput(e.target.value)}
              placeholder="默认同名 .engine"
            />
          </div>
          <div className="form-row">
            <label>精度</label>
            <select value={precision} onChange={(e) => setPrecision(e.target.value)}>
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
                {job.log || "等待 TensorRT 日志…"}
              </pre>
            </div>
          )}
          <p className="hint">支持 .onnx，以及带同名 .bin 的 OpenVINO .xml。必须在 NX 本机转换。</p>
        </div>
      </div>
    </div>
  );
}
