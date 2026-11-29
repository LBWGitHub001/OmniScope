import { useEffect, useMemo, useRef, useState } from "react";
import { Chart, Legend, LineController, LineElement, LinearScale, PointElement } from "chart.js";
import { getJson, postJson } from "../../shared/api";
import { useInstance } from "../../shared/instance";
import "./dump.css";

Chart.register(LineController, LineElement, PointElement, LinearScale, Legend);

type FileInfo = { state?: string; bytes?: number };
type FpsPt = { t: number; fps: number };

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
  n_total?: number;
  n_img?: number;
  n_img_total?: number;
  n_err?: number;
  median_dt_ms?: number | null;
  fps_series?: FpsPt[];
  frame_i?: number;
  t_rel?: number;
  files?: Record<string, FileInfo>;
  preview_seq?: number;
};

const PHASE_LABEL: Record<string, string> = {
  scan: "扫描",
  write: "正在导出",
  done: "完成",
};

const FILE_STATE: Record<string, string> = {
  waiting: "等待生成",
  writing: "生成中",
  ready: "完成",
  skipped: "跳过",
};

const numFmt = new Intl.NumberFormat("en-US");

function fmtTime(t: number) {
  const s = Math.max(0, Number(t) || 0);
  const h = Math.floor(s / 3600);
  const m = Math.floor((s % 3600) / 60);
  const sec = s % 60;
  const body = `${String(m).padStart(2, "0")}:${sec.toFixed(2).padStart(5, "0")}`;
  return h ? `${String(h).padStart(2, "0")}:${body}` : `00:${body}`;
}

function fmtBytes(n: number) {
  if (!n) return "";
  if (n < 1024) return `${n} B`;
  if (n < 1024 * 1024) return `${(n / 1024).toFixed(1)} KB`;
  return `${(n / (1024 * 1024)).toFixed(1)} MB`;
}

function DumpFpsChart({ series, avg }: { series: FpsPt[]; avg: number | null }) {
  const canvasRef = useRef<HTMLCanvasElement | null>(null);
  const chartRef = useRef<Chart | null>(null);

  useEffect(() => {
    const canvas = canvasRef.current;
    if (!canvas) return;
    const ctx = canvas.getContext("2d");
    if (!ctx) return;
    const cs = getComputedStyle(canvas);
    const tick = cs.getPropertyValue("--muted").trim() || "#8b929e";
    const grid = cs.getPropertyValue("--hairline").trim() || "#252a32";
    const accent = cs.getPropertyValue("--accent").trim() || "#5e6ad2";
    const warn = cs.getPropertyValue("--warn").trim() || "#e0b15a";
    const mono = cs.getPropertyValue("--mono").trim() || "monospace";
    const chart = new Chart(ctx, {
      type: "line",
      data: { datasets: [] },
      options: {
        responsive: true,
        maintainAspectRatio: false,
        animation: false,
        plugins: { legend: { display: false } },
        scales: {
          x: {
            type: "linear",
            ticks: {
              color: tick,
              font: { family: mono, size: 10 },
              callback: (v) => fmtTime(Number(v)).slice(0, 8),
              maxTicksLimit: 6,
            },
            grid: { color: grid },
            title: { display: false },
          },
          y: {
            ticks: { color: tick, font: { family: mono, size: 10 }, maxTicksLimit: 5 },
            grid: { color: grid },
            title: { display: true, text: "FPS", color: tick, font: { size: 10 } },
          },
        },
        elements: { point: { radius: 0 }, line: { borderWidth: 2, tension: 0.15 } },
      },
    });
    chartRef.current = chart;
    return () => {
      chart.destroy();
      chartRef.current = null;
    };
  }, []);

  useEffect(() => {
    const chart = chartRef.current;
    if (!chart) return;
    const cs = getComputedStyle(chart.canvas);
    const accent = cs.getPropertyValue("--accent").trim() || "#5e6ad2";
    const warn = cs.getPropertyValue("--warn").trim() || "#e0b15a";
    const pts = series.map((p) => ({ x: p.t, y: p.fps }));
    const datasets: Array<Record<string, unknown>> = [
      { data: pts, borderColor: accent, backgroundColor: "transparent", label: "fps" },
    ];
    if (avg != null && pts.length >= 2) {
      datasets.push({
        data: [
          { x: pts[0].x, y: avg },
          { x: pts[pts.length - 1].x, y: avg },
        ],
        borderColor: warn,
        borderDash: [6, 4],
        backgroundColor: "transparent",
        label: "avg",
      });
    }
    chart.data.datasets = datasets as never;
    chart.update("none");
  }, [series, avg]);

  return (
    <div className="dump-chart-canvas">
      <canvas ref={canvasRef} />
    </div>
  );
}

export function DumpPage() {
  const { base } = useInstance();
  const [path, setPath] = useState("");
  const [output, setOutput] = useState("");
  const [job, setJob] = useState<Job | null>(null);
  const [err, setErr] = useState("");
  const [previewUrl, setPreviewUrl] = useState("");

  useEffect(() => {
    if (!job || job.state === "done" || job.state === "error") return;
    const t = setInterval(async () => {
      try {
        const j = await getJson<Job>(`${base}/jobs/${job.id}`);
        setJob(j);
      } catch (e) {
        setErr(String(e));
      }
    }, 400);
    return () => clearInterval(t);
  }, [job?.id, job?.state, base]);

  useEffect(() => {
    if (!job?.id || !job.preview_seq) return;
    const url = `${base}/jobs/${job.id}/preview?s=${job.preview_seq}`;
    let cancelled = false;
    fetch(url)
      .then((r) => (r.ok ? r.blob() : null))
      .then((blob) => {
        if (cancelled || !blob) return;
        const obj = URL.createObjectURL(blob);
        setPreviewUrl((prev) => {
          if (prev) URL.revokeObjectURL(prev);
          return obj;
        });
      })
      .catch(() => {
        /* 无预览时保持占位 */
      });
    return () => {
      cancelled = true;
    };
  }, [job?.id, job?.preview_seq, base]);

  useEffect(
    () => () => {
      if (previewUrl) URL.revokeObjectURL(previewUrl);
    },
    [previewUrl]
  );

  const run = async () => {
    setErr("");
    setJob(null);
    setPreviewUrl("");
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
  const phase = job?.phase ? PHASE_LABEL[job.phase] || job.phase : "等待开始";
  const lastLog = (job?.logs && job.logs.length) ? job.logs[job.logs.length - 1] : "";
  const series = job?.fps_series || [];
  const avgFps = job?.fps ?? null;
  const files = useMemo(() => {
    const src = job?.files || {};
    return ["log.txt", "plot.txt", "images.mp4"].map((name) => ({
      name,
      state: src[name]?.state || "waiting",
      bytes: src[name]?.bytes || 0,
    }));
  }, [job?.files]);

  const fillClass =
    job?.state === "error" ? " err" : job?.state === "done" ? " ok" : "";

  return (
    <div className="feature-page">
      <div className="feature-toolbar">
        <strong>Dump</strong>
      </div>
      <div className="feature-body fill dump-dash">
        <section className="dump-card">
          <div className="dump-task-head">
            <div>
              <h3>导出任务</h3>
              <p className="dump-card-sub">RLOG 文件与输出目录</p>
            </div>
            <span className="dump-fps-badge mono">
              FPS
              <strong>{avgFps != null ? Number(avgFps).toFixed(2) : "—"}</strong>
            </span>
          </div>
          <div className="form-row">
            <label>.rlog</label>
            <input value={path} onChange={(e) => setPath(e.target.value)} placeholder="logs/run_xxx.rlog" />
          </div>
          <div className="form-row">
            <label>输出目录</label>
            <input value={output} onChange={(e) => setOutput(e.target.value)} placeholder="默认 <stem>_dump" />
            <button type="button" onClick={run} disabled={!path || job?.state === "running"}>
              开始导出
            </button>
          </div>
          {err && <p className="err-text">{err}</p>}
          {job?.error ? <p className="err-text">{job.error}</p> : null}
          <div className="dump-progress" role="progressbar" aria-valuenow={pct} aria-valuemin={0} aria-valuemax={100}>
            <div className="dump-progress-track">
              <div className={`dump-progress-fill${fillClass}`} style={{ width: `${job ? pct : 0}%` }} />
            </div>
            <div className="dump-progress-meta mono">
              <span>
                {job ? `${pct}% · ${phase}` : "未开始"}
              </span>
              <span>{job?.output || ""}</span>
            </div>
          </div>
          {lastLog ? <p className="dump-last-log mono" title={lastLog}>{lastLog}</p> : null}
        </section>

        <div className="dump-mid">
          <section className="dump-card dump-preview">
            <h3>实时图像预览</h3>
            <div className="dump-preview-stage">
              {previewUrl ? (
                <img src={previewUrl} alt="当前解码帧" />
              ) : (
                <div className="dump-preview-empty">当前解码帧</div>
              )}
            </div>
            <div className="dump-preview-meta mono">
              <span>Frame {job?.frame_i ? numFmt.format(job.frame_i) : "—"}</span>
              <span>{job?.frame_i ? fmtTime(job.t_rel || 0) : "00:00:00.00"}</span>
            </div>
          </section>
          <section className="dump-card dump-stats">
            <h3>数据统计</h3>
            <div className="dump-stat-list">
              <div className="dump-stat">
                <span className="dump-stat-k">Records</span>
                <span className="dump-stat-v mono">{numFmt.format(job?.n_total || 0)}</span>
              </div>
              <div className="dump-stat">
                <span className="dump-stat-k">Images</span>
                <span className="dump-stat-v mono">{numFmt.format(job?.n_img_total || job?.n_img || 0)}</span>
              </div>
              <div className="dump-stat">
                <span className="dump-stat-k">Average FPS</span>
                <span className="dump-stat-v mono">{avgFps != null ? Number(avgFps).toFixed(2) : "—"}</span>
              </div>
              <div className="dump-stat">
                <span className="dump-stat-k">Median Δt</span>
                <span className="dump-stat-v mono">
                  {job?.median_dt_ms != null ? `${Number(job.median_dt_ms).toFixed(2)} ms` : "—"}
                </span>
              </div>
              <div className="dump-stat">
                <span className="dump-stat-k">Errors</span>
                <span className="dump-stat-v mono">{numFmt.format(job?.n_err || 0)}</span>
              </div>
            </div>
          </section>
        </div>

        <section className="dump-card dump-chart">
          <h3>FPS 时间变化</h3>
          <DumpFpsChart series={series} avg={avgFps} />
        </section>

        <section className="dump-card">
          <h3>输出文件</h3>
          <div className="dump-files">
            {files.map((f) => (
              <div className="dump-file" key={f.name}>
                <span className="dump-file-name">{f.name}</span>
                <span className={`dump-file-st ${f.state}`}>
                  {FILE_STATE[f.state] || f.state}
                  {f.state === "ready" && f.bytes ? ` · ${fmtBytes(f.bytes)}` : ""}
                </span>
              </div>
            ))}
          </div>
        </section>
      </div>
    </div>
  );
}
