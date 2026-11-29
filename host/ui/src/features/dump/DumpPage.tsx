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

type QueueItem = {
  id: string;
  path: string;
  name: string;
  status: "queued" | "running" | "done" | "error";
  error?: string;
};

type FileWithPath = File & { path?: string };

function newItem(path: string): QueueItem {
  const trimmed = path.trim();
  const name = trimmed.split(/[/\\]/).pop() || trimmed;
  return { id: `${Date.now().toString(36)}-${Math.random().toString(36).slice(2, 8)}`, path: trimmed, name, status: "queued" };
}

function isRlogPath(p: string) {
  return p.toLowerCase().endsWith(".rlog");
}

function pathsFromUriList(text: string) {
  const out: string[] = [];
  for (const line of text.split(/\r?\n/)) {
    const s = line.trim();
    if (!s || s.startsWith("#")) continue;
    let path = s;
    if (s.startsWith("file:")) {
      try {
        path = decodeURIComponent(new URL(s).pathname);
      } catch {
        continue;
      }
    }
    if (isRlogPath(path) && (path.startsWith("/") || /^[A-Za-z]:[\\/]/.test(path))) {
      out.push(path);
    }
  }
  return out;
}

function fileLocalPath(file: FileWithPath) {
  const p = file.path;
  return typeof p === "string" && p ? p : "";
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
  const [queue, setQueue] = useState<QueueItem[]>([]);
  const [job, setJob] = useState<Job | null>(null);
  const [err, setErr] = useState("");
  const [previewUrl, setPreviewUrl] = useState("");
  const [dragOver, setDragOver] = useState(false);
  const dragFrom = useRef<number | null>(null);
  const batchRef = useRef({ active: false });
  const [batching, setBatching] = useState(false);
  const queueRef = useRef<QueueItem[]>([]);
  queueRef.current = queue;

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

  const addPaths = (paths: string[]) => {
    const uniq = paths.map((p) => p.trim()).filter((p) => p && isRlogPath(p));
    if (!uniq.length) return;
    const have = new Set(queueRef.current.map((q) => q.path));
    const extra = uniq.filter((p) => !have.has(p)).map(newItem);
    if (!extra.length) return;
    queueRef.current = [...queueRef.current, ...extra];
    setQueue(queueRef.current);
  };

  const addPathInput = () => {
    if (!path.trim()) return;
    addPaths([path]);
    setPath("");
  };

  const uploadFile = async (file: File) => {
    const r = await fetch(`${base}/upload?name=${encodeURIComponent(file.name)}`, {
      method: "POST",
      headers: { "Content-Type": "application/octet-stream" },
      body: file,
    });
    const j = (await r.json()) as { ok?: boolean; path?: string; error?: string };
    if (!j.ok || !j.path) throw new Error(j.error || "upload failed");
    addPaths([j.path]);
  };

  const ingestDrop = async (dt: DataTransfer) => {
    const fromList = pathsFromUriList(`${dt.getData("text/uri-list")}\n${dt.getData("text/plain")}`);
    if (fromList.length) {
      addPaths(fromList);
      return;
    }
    const files = [...(dt.files || [])].filter((f) => isRlogPath(f.name));
    for (const f of files) {
      const local = fileLocalPath(f);
      if (local) addPaths([local]);
      else await uploadFile(f);
    }
  };

  const moveItem = (from: number, to: number) => {
    if (from === to || from < 0 || to < 0) return;
    setQueue((prev) => {
      if (from >= prev.length || to >= prev.length) return prev;
      if (prev[from].status === "running" || prev[to].status === "running") return prev;
      const next = [...prev];
      const [item] = next.splice(from, 1);
      next.splice(to, 0, item);
      return next;
    });
  };

  const startOne = async (item: QueueItem) => {
    const res = await postJson<{ ok: boolean; job_id?: string; error?: string }>(`${base}/run`, {
      path: item.path,
      output: output || undefined,
    });
    if (!res.ok || !res.job_id) throw new Error(res.error || "failed");
    queueRef.current = queueRef.current.map((q) =>
      q.id === item.id ? { ...q, status: "running" as const } : q
    );
    setQueue(queueRef.current);
    setPreviewUrl("");
    setJob({ id: res.job_id, state: "running", progress: 0, phase: "scan", logs: [] });
  };

  const startNext = async () => {
    const next = queueRef.current.find((q) => q.status === "queued");
    if (!next) {
      batchRef.current.active = false;
      setBatching(false);
      return;
    }
    try {
      await startOne(next);
    } catch (e) {
      setQueue((prev) =>
        prev.map((q) => (q.id === next.id ? { ...q, status: "error" as const, error: String(e) } : q))
      );
      setErr(String(e));
      await startNext();
    }
  };

  const finishedJob = useRef("");
  useEffect(() => {
    if (!batchRef.current.active || !job) return;
    if (job.state !== "done" && job.state !== "error") return;
    if (finishedJob.current === job.id) return;
    finishedJob.current = job.id;
    const running = queueRef.current.find((q) => q.status === "running");
    if (running) {
      const nextStatus = job.state === "error" ? "error" : "done";
      queueRef.current = queueRef.current.map((q) =>
        q.id === running.id ? { ...q, status: nextStatus, error: job.error } : q
      );
      setQueue(queueRef.current);
    }
    const t = window.setTimeout(() => {
      void startNext();
    }, 0);
    return () => window.clearTimeout(t);
  }, [job?.state, job?.id]);

  const run = async () => {
    setErr("");
    const extra = path.trim();
    if (extra) {
      if (!queueRef.current.some((q) => q.path === extra)) {
        const item = newItem(extra);
        queueRef.current = [...queueRef.current, item];
        setQueue(queueRef.current);
      }
      setPath("");
    }
    if (!queueRef.current.some((q) => q.status === "queued")) {
      setErr("请先拖入或添加 .rlog");
      return;
    }
    if (batchRef.current.active) return;
    batchRef.current.active = true;
    setBatching(true);
    await startNext();
  };

  const pct = Math.max(0, Math.min(100, Math.round(job?.progress ?? 0)));
  const doneN = queue.filter((q) => q.status === "done" || q.status === "error").length;
  const overall =
    queue.length > 1
      ? Math.round(((doneN + (job?.state === "running" ? pct / 100 : 0)) / queue.length) * 100)
      : job
        ? pct
        : 0;
  const barPct = queue.length > 1 ? overall : pct;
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
        <section
          className={`dump-card${dragOver ? " dump-drop-on" : ""}`}
          onDragOver={(e) => {
            if (e.dataTransfer.types.includes("Files") || e.dataTransfer.types.includes("text/uri-list")) {
              e.preventDefault();
              setDragOver(true);
            }
          }}
          onDragLeave={() => setDragOver(false)}
          onDrop={async (e) => {
            if (e.dataTransfer.getData("text/plain").startsWith("idx:")) return;
            e.preventDefault();
            setDragOver(false);
            try {
              await ingestDrop(e.dataTransfer);
            } catch (ex) {
              setErr(String(ex));
            }
          }}
        >
          <div className="dump-task-head">
            <div>
              <h3>导出任务</h3>
              <p className="dump-card-sub">拖入多个 .rlog，或填写路径后添加；队列可拖动排序</p>
            </div>
            <span className="dump-fps-badge mono">
              FPS
              <strong>{avgFps != null ? Number(avgFps).toFixed(2) : "—"}</strong>
            </span>
          </div>
          <div className="form-row">
            <label>.rlog</label>
            <input
              value={path}
              onChange={(e) => setPath(e.target.value)}
              onKeyDown={(e) => {
                if (e.key === "Enter") {
                  e.preventDefault();
                  addPathInput();
                }
              }}
              placeholder="拖入文件，或输入路径后回车"
            />
            <button type="button" className="ghost" onClick={addPathInput} disabled={!path.trim()}>
              添加
            </button>
          </div>
          <div className="form-row">
            <label>输出目录</label>
            <input value={output} onChange={(e) => setOutput(e.target.value)} placeholder="默认各文件旁 <stem>_dump" />
            <button
              type="button"
              onClick={run}
              disabled={batching || job?.state === "running"}
            >
              {queue.length > 1 ? `批量导出 (${queue.filter((q) => q.status === "queued").length || queue.length})` : "开始导出"}
            </button>
          </div>
          {queue.length > 0 && (
            <ul className="dump-queue">
              {queue.map((item, i) => (
                <li
                  key={item.id}
                  className={`dump-queue-item ${item.status}${dragFrom.current === i ? " dragging" : ""}`}
                  draggable={item.status !== "running"}
                  onDragStart={(e) => {
                    dragFrom.current = i;
                    e.dataTransfer.setData("text/plain", `idx:${i}`);
                    e.dataTransfer.effectAllowed = "move";
                  }}
                  onDragOver={(e) => {
                    e.preventDefault();
                    e.dataTransfer.dropEffect = "move";
                  }}
                  onDrop={(e) => {
                    e.preventDefault();
                    e.stopPropagation();
                    const raw = e.dataTransfer.getData("text/plain");
                    const from = raw.startsWith("idx:") ? Number(raw.slice(4)) : Number(raw);
                    if (Number.isFinite(from)) moveItem(from, i);
                    dragFrom.current = null;
                  }}
                  onDragEnd={() => {
                    dragFrom.current = null;
                  }}
                >
                  <span className="dump-queue-handle" title="拖动排序">⋮⋮</span>
                  <span className="dump-queue-name mono" title={item.path}>{item.name}</span>
                  <span className={`dump-queue-st ${item.status}`}>
                    {item.status === "queued" ? "排队" : item.status === "running" ? "导出中" : item.status === "done" ? "完成" : "失败"}
                  </span>
                  {item.status === "queued" && (
                    <button
                      type="button"
                      className="ghost dump-queue-rm"
                      onClick={() => {
                        queueRef.current = queueRef.current.filter((q) => q.id !== item.id);
                        setQueue(queueRef.current);
                      }}
                    >
                      移除
                    </button>
                  )}
                </li>
              ))}
            </ul>
          )}
          {err && <p className="err-text">{err}</p>}
          {job?.error ? <p className="err-text">{job.error}</p> : null}
          <div className="dump-progress" role="progressbar" aria-valuenow={barPct} aria-valuemin={0} aria-valuemax={100}>
            <div className="dump-progress-track">
              <div className={`dump-progress-fill${fillClass}`} style={{ width: `${job || queue.length ? barPct : 0}%` }} />
            </div>
            <div className="dump-progress-meta mono">
              <span>
                {job
                  ? `${pct}% · ${phase}${queue.length > 1 ? ` · ${doneN + (job.state === "running" ? 1 : 0)}/${queue.length}` : ""}`
                  : "未开始"}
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
