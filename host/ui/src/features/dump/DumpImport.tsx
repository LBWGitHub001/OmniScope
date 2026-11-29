import { useRef } from "react";

export type InspectInfo = {
  ok?: boolean;
  format?: string;
  version?: string;
  size?: number;
  n_json?: number;
  n_img?: number;
  n_total?: number;
  sender?: string;
  fps?: number | null;
  median_dt_ms?: number | null;
  error?: string;
};

export type QueueItem = {
  id: string;
  path: string;
  name: string;
  status: "queued" | "running" | "done" | "error";
  error?: string;
  inspect?: InspectInfo;
  inspectError?: string;
};

type Recent = { path: string; name: string };

type Props = {
  queue: QueueItem[];
  path: string;
  setPath: (v: string) => void;
  dragOver: boolean;
  setDragOver: (v: boolean) => void;
  err: string;
  recent: Recent[];
  onAddPath: () => void;
  onDrop: (dt: DataTransfer) => Promise<void>;
  onFiles: (files: File[]) => Promise<void>;
  onMove: (from: number, to: number) => void;
  onRemove: (id: string) => void;
  onRecent: (path: string) => void;
  onEnter: () => void;
};

function fmtBytes(n: number) {
  if (!n) return "0 B";
  if (n < 1024) return `${n} B`;
  if (n < 1024 * 1024) return `${(n / 1024).toFixed(1)} KB`;
  return `${(n / (1024 * 1024)).toFixed(1)} MB`;
}

export function DumpImport({
  queue,
  path,
  setPath,
  dragOver,
  setDragOver,
  err,
  recent,
  onAddPath,
  onDrop,
  onFiles,
  onMove,
  onRemove,
  onRecent,
  onEnter,
}: Props) {
  const dragFrom = useRef<number | null>(null);

  const infos = queue.map((q) => q.inspect).filter(Boolean) as InspectInfo[];
  const loading = queue.some((q) => !q.inspect && !q.inspectError);
  const fatal = queue.some((q) => q.inspectError);
  const formats = [...new Set(infos.map((i) => i.format).filter(Boolean))];
  const nJson = infos.reduce((s, i) => s + (i.n_json || 0), 0);
  const nImg = infos.reduce((s, i) => s + (i.n_img || 0), 0);
  const okN = queue.filter((q) => q.inspect && !q.inspectError).length;
  const fpsHint = infos.find((i) => i.fps != null)?.fps;

  return (
    <div className="feature-page">
      <div className="feature-toolbar">
        <strong>Dump</strong>
        <span className="dump-stage-tag">导入</span>
      </div>
      <div
        className="feature-body fill dump-import"
        onDragOver={(e) => {
          if ((e.target as HTMLElement).classList?.contains("dump-dropzone-file")) return;
          e.preventDefault();
          e.dataTransfer.dropEffect = "copy";
        }}
        onDrop={async (e) => {
          if ((e.target as HTMLElement).classList?.contains("dump-dropzone-file")) return;
          e.preventDefault();
          setDragOver(false);
          const text = e.dataTransfer.getData("text/plain") || "";
          if (text.startsWith("idx:")) return;
          await onDrop(e.dataTransfer);
        }}
      >
        <header className="dump-import-hero">
          <h1>Data Import</h1>
          <p>导入你的 RLOG 数据，开始转换工作流</p>
        </header>

        <div
          className={`dump-dropzone${dragOver ? " on" : ""}`}
          onDragEnter={() => setDragOver(true)}
          onDragLeave={(e) => {
            const next = e.relatedTarget as Node | null;
            if (next && e.currentTarget.contains(next)) return;
            setDragOver(false);
          }}
        >
          <div className="dump-dropzone-icon" aria-hidden>↑</div>
          <strong>拖拽 RLOG 文件到这里</strong>
          <span>小文件可拖入；大 .rlog 请填下方绝对路径，不要再复制一份</span>
          <em>DROP FILE HERE</em>
          <input
            className="dump-dropzone-file"
            type="file"
            accept=".rlog,.RLOG"
            multiple
            onDragEnter={() => setDragOver(true)}
            onDragLeave={() => setDragOver(false)}
            onDrop={() => setDragOver(false)}
            onChange={async (e) => {
              const list = [...(e.target.files || [])];
              e.target.value = "";
              if (list.length) await onFiles(list);
            }}
          />
        </div>

        <div className="form-row dump-import-path">
          <input
            value={path}
            onChange={(e) => setPath(e.target.value)}
            onKeyDown={(e) => {
              if (e.key === "Enter") {
                e.preventDefault();
                onAddPath();
              }
            }}
            placeholder="或填写本机绝对路径后回车"
          />
          <button type="button" className="ghost" onClick={onAddPath} disabled={!path.trim()}>
            添加
          </button>
        </div>

        {queue.length > 0 && (
          <ul className="dump-queue">
            {queue.map((item, i) => (
              <li
                key={item.id}
                className={`dump-queue-item ${item.inspectError ? "error" : item.status}`}
                draggable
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
                  const from = raw.startsWith("idx:") ? Number(raw.slice(4)) : Number.NaN;
                  if (Number.isFinite(from)) onMove(from, i);
                  dragFrom.current = null;
                }}
                onDragEnd={() => {
                  dragFrom.current = null;
                }}
              >
                <span className="dump-queue-handle" title="拖动排序">⋮⋮</span>
                <span className="dump-queue-name mono" title={item.path}>{item.name}</span>
                <span className="dump-queue-st">
                  {item.inspectError
                    ? item.inspectError
                    : item.inspect
                      ? `${item.inspect.format} · ${item.inspect.n_img ?? 0} img`
                      : "识别中"}
                </span>
                <button type="button" className="ghost dump-queue-rm" onClick={() => onRemove(item.id)}>
                  移除
                </button>
              </li>
            ))}
          </ul>
        )}

        {err && <p className="err-text">{err}</p>}

        <h3 className="dump-import-sec">导入后自动识别</h3>
        <div className="dump-recog">
          <article className={`dump-recog-card${fatal ? " bad" : ""}`}>
            <h4>格式识别</h4>
            <p>
              {queue.length === 0
                ? "识别 RLOG 文件结构"
                : fatal
                  ? "存在无法识别的文件"
                  : loading
                    ? "正在读取魔数…"
                    : `${formats.join(" / ") || "—"} · ${fmtBytes(infos.reduce((s, i) => s + (i.size || 0), 0))}`}
            </p>
          </article>
          <article className="dump-recog-card">
            <h4>数据解析</h4>
            <p>
              {queue.length === 0
                ? "检测记录与数据通道"
                : loading
                  ? "正在扫描记录…"
                  : `JSON ${nJson.toLocaleString()} · Images ${nImg.toLocaleString()}`}
            </p>
          </article>
          <article className="dump-recog-card">
            <h4>文件匹配</h4>
            <p>
              {queue.length === 0
                ? "检查关联数据与对应关系"
                : `${okN}/${queue.length} 个文件可导出`}
            </p>
          </article>
          <article className="dump-recog-card">
            <h4>转换方案</h4>
            <p>
              {queue.length === 0
                ? "匹配可用的导出流程"
                : `log.txt / plot.txt / images.mp4${fpsHint != null ? ` · fps≈${fpsHint}` : " · fps 自动检测"}`}
            </p>
          </article>
        </div>

        <div className="dump-recent-head">
          <h3 className="dump-import-sec">最近处理</h3>
        </div>
        {recent.length === 0 ? (
          <p className="dump-card-sub">尚无历史记录</p>
        ) : (
          <ul className="dump-recent">
            {recent.map((r) => (
              <li key={r.path}>
                <button type="button" className="ghost dump-recent-item" onClick={() => onRecent(r.path)}>
                  <span className="mono">{r.name}</span>
                  <span className="dump-card-sub">{r.path}</span>
                </button>
              </li>
            ))}
          </ul>
        )}

        <div className="dump-import-actions">
          <button
            type="button"
            onClick={onEnter}
            disabled={!queue.length || loading || fatal}
          >
            进入导出
          </button>
        </div>
      </div>
    </div>
  );
}
