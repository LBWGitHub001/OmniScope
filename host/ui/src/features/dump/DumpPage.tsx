import { useEffect, useState } from "react";
import { getJson, postJson } from "../../shared/api";
import { useInstance } from "../../shared/instance";

type Job = {
  id: string;
  state: string;
  error?: string;
  output?: string;
  result?: Record<string, unknown>;
  progress?: number;
  phase?: string;
  fps?: number | null;
  logs?: string[];
};

const PHASE_LABEL: Record<string, string> = {
  scan: "扫描",
  write: "写出",
  done: "完成",
};

export function DumpPage() {
  const { base } = useInstance();
  const [path, setPath] = useState("");
  const [output, setOutput] = useState("");
  const [job, setJob] = useState<Job | null>(null);
  const [err, setErr] = useState("");

  useEffect(() => {
    if (!job || job.state === "done" || job.state === "error") return;
    const t = setInterval(async () => {
      try {
        const j = await getJson<Job>(`${base}/jobs/${job.id}`);
        setJob(j);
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
      const res = await postJson<{ ok: boolean; job_id?: string; error?: string }>(
        `${base}/run`,
        { path, output: output || undefined }
      );
      if (!res.ok || !res.job_id) throw new Error(res.error || "failed");
      setJob({ id: res.job_id, state: "running", progress: 0, phase: "scan", logs: [] });
    } catch (e) {
      setErr(String(e));
    }
  };

  const pct = Math.max(0, Math.min(100, Math.round(job?.progress ?? 0)));
  const phase = job?.phase ? (PHASE_LABEL[job.phase] || job.phase) : "";
  const logs = job?.logs || [];

  return (
    <div className="feature-page">
      <div className="feature-toolbar">
        <strong>Dump</strong>
      </div>
      <div className="feature-body">
        <div className="sheet">
          <h3>导出</h3>
          <div className="form-row">
            <label>.rlog</label>
            <input value={path} onChange={(e) => setPath(e.target.value)} placeholder="logs/run_xxx.rlog" />
          </div>
          <div className="form-row">
            <label>输出目录</label>
            <input value={output} onChange={(e) => setOutput(e.target.value)} placeholder="默认 <stem>_dump" />
            <button type="button" onClick={run} disabled={!path}>
              开始导出
            </button>
          </div>
          {err && <p className="err-text">{err}</p>}
          {job && (
            <div className="dump-status">
              <div className="dump-progress" role="progressbar" aria-valuenow={pct} aria-valuemin={0} aria-valuemax={100}>
                <div className="dump-progress-track">
                  <div
                    className={`dump-progress-fill${job.state === "error" ? " err" : job.state === "done" ? " ok" : ""}`}
                    style={{ width: `${pct}%` }}
                  />
                </div>
                <span className="dump-progress-label mono">
                  {pct}% {phase} {job.state}
                  {job.fps != null ? `  fps=${job.fps}` : ""}
                </span>
              </div>
              {job.output ? <p className="hint">output={job.output}</p> : null}
              {job.error ? <p className="err-text">{job.error}</p> : null}
              <pre className="pre mono dump-log">{logs.length ? logs.join("\n") : "等待日志…"}</pre>
            </div>
          )}
          <p className="hint">导出结果：log.txt / plot.txt / images.mp4；视频 fps 由图像时间戳自动检测。</p>
        </div>
      </div>
    </div>
  );
}
