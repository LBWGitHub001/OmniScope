import { useEffect, useRef, type MutableRefObject } from "react";
import type {
  ElfMatch,
  FieldMode,
  HistoryPoint,
  SwdSnapshot,
  WatchArrayPayload,
  WatchEntry,
  WriteStatus,
} from "./types";
import { COLORS, fmtHex } from "./swdUtils";

function ArrayView({ payload }: { payload: WatchArrayPayload }) {
  const ref = useRef<HTMLCanvasElement | null>(null);

  useEffect(() => {
    const canvas = ref.current;
    if (!canvas) return;
    const ctx = canvas.getContext("2d");
    if (!ctx) return;
    const { rows, cols, values } = payload;
    const n = rows * cols;
    let lo = payload.min;
    let hi = payload.max;
    if (!(hi > lo)) {
      lo = Infinity;
      hi = -Infinity;
      for (let i = 0; i < n; i++) {
        const value = values[i] ?? 0;
        if (value < lo) lo = value;
        if (value > hi) hi = value;
      }
      if (!(hi > lo)) {
        lo = 0;
        hi = 1;
      }
    }

    if (rows > 1) {
      const cell = Math.max(2, Math.min(24, Math.floor(340 / cols)));
      canvas.width = cell * cols;
      canvas.height = cell * rows;
      for (let y = 0; y < rows; y++) {
        for (let x = 0; x < cols; x++) {
          const value = values[y * cols + x] ?? 0;
          const ratio = Math.max(0, Math.min(1, (value - lo) / (hi - lo)));
          ctx.fillStyle = `hsl(${Math.round((1 - ratio) * 240)}, 90%, ${28 + ratio * 32}%)`;
          ctx.fillRect(x * cell, y * cell, cell - 1, cell - 1);
        }
      }
    } else {
      const width = 340;
      const height = 90;
      canvas.width = width;
      canvas.height = height;
      ctx.fillStyle = getComputedStyle(canvas).getPropertyValue("--canvas").trim() || "#050609";
      ctx.fillRect(0, 0, width, height);
      const barWidth = Math.max(1, width / cols - 1);
      for (let i = 0; i < cols; i++) {
        const value = values[i] ?? 0;
        const ratio = Math.max(0, Math.min(1, (value - lo) / (hi - lo)));
        const barHeight = Math.max(1, ratio * (height - 6));
        ctx.fillStyle = `hsl(${Math.round((1 - ratio) * 240)}, 85%, 55%)`;
        ctx.fillRect(i * (width / cols), height - barHeight, barWidth, barHeight);
      }
    }
  }, [payload]);

  return (
    <div className="swd-array-view">
      <canvas ref={ref} className="swd-array-canvas" />
    </div>
  );
}

function MiniSparkline({ data, color }: { data: number[]; color: string }) {
  if (!data || data.length < 2) return <div className="swd-sparkline-empty" />;
  const min = Math.min(...data);
  const max = Math.max(...data);
  const range = max - min || 1;
  const width = 74;
  const height = 22;
  const points = data.map((value, index) => {
    const x = (index / (data.length - 1)) * width;
    const y = height - ((value - min) / range) * (height - 6) - 3;
    return `${x.toFixed(1)},${y.toFixed(1)}`;
  });
  return (
    <svg className="swd-sparkline" width={width} height={height}>
      <path
        d={`M ${points.join(" L ")}`}
        fill="none"
        stroke={color}
        strokeWidth="1.8"
        strokeLinecap="round"
        strokeLinejoin="round"
      />
    </svg>
  );
}

type SymbolPanelProps = {
  snap: SwdSnapshot | null;
  pickerOpen: boolean;
  search: string;
  matches: ElfMatch[];
  searching: boolean;
  searchErr: string;
  watchEntries: WatchEntry[];
  watchValues: Record<string, { value: number; t: number }>;
  watchArrays: Record<string, WatchArrayPayload>;
  arrayExpanded: Record<string, boolean>;
  historyRef: MutableRefObject<Record<string, HistoryPoint[]>>;
  sparklines: Record<string, number[]>;
  plotted: Record<string, boolean>;
  fieldMode: Record<string, FieldMode>;
  paramDraft: Record<string, number>;
  paramStatus: Record<string, WriteStatus>;
  editingSymbol: string | null;
  editVal: string;
  writeStatus: Record<string, WriteStatus>;
  onTogglePicker: () => void;
  onSearchChange: (value: string) => void;
  onAddSymbol: (name: string) => void;
  onRemoveSymbol: (name: string) => void;
  onToggleArray: (name: string, expanded: boolean) => void;
  onTogglePlot: (name: string, plotted: boolean) => void;
  onModeChange: (name: string, mode: FieldMode) => void;
  onStartEdit: (name: string, value: string) => void;
  onEditValueChange: (value: string) => void;
  onCancelEdit: () => void;
  onWriteSymbol: (name: string, value: string, mode: FieldMode) => void;
  onParamDraft: (name: string, value: number) => void;
  onParamWrite: (entry: WatchEntry, value: number) => void;
};

function formatWatchValue(value: number | undefined) {
  if (value === undefined) return "---";
  return Number.isInteger(value) ? String(value) : Number(value).toFixed(4);
}

export function SymbolPanel({
  snap,
  pickerOpen,
  search,
  matches,
  searching,
  searchErr,
  watchEntries,
  watchValues,
  watchArrays,
  arrayExpanded,
  historyRef,
  sparklines,
  plotted,
  fieldMode,
  paramDraft,
  paramStatus,
  editingSymbol,
  editVal,
  writeStatus,
  onTogglePicker,
  onSearchChange,
  onAddSymbol,
  onRemoveSymbol,
  onToggleArray,
  onTogglePlot,
  onModeChange,
  onStartEdit,
  onEditValueChange,
  onCancelEdit,
  onWriteSymbol,
  onParamDraft,
  onParamWrite,
}: SymbolPanelProps) {
  const taggedAddrs = new Set(watchEntries.map((entry) => entry.ptr));
  const needle = search.trim().toLowerCase();
  const visibleMatches = matches.filter((match) => {
    if (taggedAddrs.has(match.addr)) return false;
    if (!needle) return true;
    return (
      match.name.toLowerCase().includes(needle) ||
      (match.file || "").toLowerCase().includes(needle)
    );
  });

  return (
    <aside className="swd-symbol-panel" aria-label="Watch">
      <div className="swd-watch-header">
        <span>Watch</span>
        <button type="button" className="swd-watch-plus" onClick={onTogglePicker} title="从目录加入轮询">
          +
        </button>
      </div>

      {pickerOpen && (
        <div className="swd-symbol-search">
          <input
            className="swd-search-input"
            aria-label="搜索业务全局量"
            placeholder="搜索业务全局量…"
            value={search}
            onChange={(e) => onSearchChange(e.target.value)}
            autoFocus
          />
          {searching && <span className="swd-searching">检索中…</span>}
          {searchErr && <p className="swd-search-error">{searchErr}</p>}
          {visibleMatches.length > 0 && (
            <div className="swd-match-list">
              {visibleMatches.map((match) => {
                const checked = (snap?.symbols || []).some((row) => row.name === match.name);
                return (
                  <label key={`${match.name}-${match.addr}`} className="swd-match-row">
                    <input
                      type="checkbox"
                      checked={checked}
                      onChange={() => {
                        if (checked) onRemoveSymbol(match.name);
                        else onAddSymbol(match.name);
                      }}
                    />
                    <div className="swd-match-copy">
                      <div className="mono swd-match-name">{match.name}</div>
                      <div className="mono swd-match-meta">
                        0x{match.addr.toString(16).toUpperCase()} · {match.size}B
                        {match.file ? ` · ${match.file}` : ""}
                      </div>
                    </div>
                  </label>
                );
              })}
            </div>
          )}
          {search.trim() && !searching && !searchErr && visibleMatches.length === 0 && (
            <div className="swd-no-matches">未找到匹配符号</div>
          )}
        </div>
      )}

      <div className="swd-firmware-watch">
        <div className="swd-section-heading">
          <span>置顶 · OmniScope</span>
          <span className={snap?.omniscope?.watch_ok ? "swd-text-ok" : "swd-text-warn"}>
            {snap?.omniscope?.watch_ok ? "轮询中" : "探测中"}
          </span>
        </div>
        {watchEntries.map((entry) => {
          const value = watchValues[entry.name]?.value;
          const isParam = entry.kind === 1 && !entry.is_array;
          if (isParam) {
            const current = value ?? 0;
            const draft = paramDraft[entry.name] ?? current;
            const hasRange = entry.max > entry.min;
            const status = paramStatus[entry.name];
            return (
              <div key={entry.name} className={`swd-watch-card swd-param-card ${status ? `swd-param-card--${status}` : ""}`}>
                <div className="swd-card-heading">
                  <span className="mono swd-watch-name">{entry.name}</span>
                  <span className="swd-readonly-tag">可写</span>
                </div>
                <div className="swd-param-controls">
                  {hasRange && (
                    <input
                      type="range"
                      className="swd-param-range"
                      min={entry.min}
                      max={entry.max}
                      step={entry.step > 0 ? entry.step : (entry.max - entry.min) / 100}
                      value={draft}
                      onChange={(event) => onParamDraft(entry.name, Number(event.target.value))}
                      onPointerUp={() => onParamWrite(entry, paramDraft[entry.name] ?? current)}
                    />
                  )}
                  <input
                    type="number"
                    className="mono swd-param-input"
                    min={hasRange ? entry.min : undefined}
                    max={hasRange ? entry.max : undefined}
                    step={entry.step > 0 ? entry.step : undefined}
                    value={draft}
                    onChange={(event) => onParamDraft(entry.name, Number(event.target.value))}
                    onBlur={() => onParamWrite(entry, paramDraft[entry.name] ?? current)}
                    onKeyDown={(event) => {
                      if (event.key === "Enter") onParamWrite(entry, paramDraft[entry.name] ?? current);
                    }}
                  />
                  <span className="mono swd-param-echo">回显 {Number(current).toFixed(3)}</span>
                </div>
                <div className="mono swd-watch-address">
                  {entry.elem_name} · {fmtHex(entry.ptr)}
                </div>
              </div>
            );
          }

          const isArray = entry.is_array;
          const arrayPayload = watchArrays[entry.name];
          const expanded = arrayExpanded[entry.name] ?? isArray;
          return (
            <div key={entry.name} className="swd-watch-card">
              <div className="swd-card-heading">
                <span className="mono swd-watch-name">{entry.name}</span>
                <span className="swd-readonly-tag">只读</span>
              </div>
              <div className="swd-watch-value-row">
                {isArray ? (
                  <>
                    <span className="mono swd-array-meta">
                      {entry.elem_name}[{entry.rows}×{entry.cols}] · {entry.nbytes}B
                    </span>
                    <button
                      type="button"
                      className="ghost swd-array-toggle"
                      onClick={() => onToggleArray(entry.name, !expanded)}
                    >
                      {expanded ? "收起" : "热图"}
                    </button>
                  </>
                ) : (
                  <>
                    <span className="mono swd-watch-value">{formatWatchValue(value)}</span>
                    <MiniSparkline
                      data={(historyRef.current[`watch:${entry.name}`] || []).slice(-25).map((point) => point.v)}
                      color="var(--accent)"
                    />
                  </>
                )}
              </div>
              <div className="mono swd-watch-address">
                {entry.elem_name} · {fmtHex(entry.ptr)}
              </div>
              {isArray && expanded && arrayPayload && <ArrayView payload={arrayPayload} />}
            </div>
          );
        })}
      </div>

      <div className="swd-symbol-list">
        <div className="swd-section-heading">
          <span>轮询 · 已勾选 ({snap?.symbols?.length || 0})</span>
        </div>
        {(!snap?.symbols || snap.symbols.length === 0) && (
          <div className="swd-symbol-empty">
            <div className="swd-symbol-empty-title">没有额外轮询变量</div>
            <div className="swd-symbol-empty-copy">点右上角 + 搜索业务全局量并勾选</div>
          </div>
        )}
        {snap?.symbols?.map((row, index) => {
          const color = COLORS[index % COLORS.length];
          const mode = fieldMode[row.name] || (row.f32 !== null && row.f32 !== undefined ? "f32" : "u32");
          const status = writeStatus[row.name];
          let valueDisplay = "---";
          if (row.error) valueDisplay = `Err: ${row.error}`;
          else if (mode === "f32" && typeof row.f32 === "number") valueDisplay = row.f32.toFixed(4);
          else if (mode === "i32" && typeof row.i32 === "number") valueDisplay = String(row.i32);
          else if (mode === "hex" && row.words?.length) valueDisplay = `0x${row.words[0]}`;
          else if (typeof row.u32 === "number") valueDisplay = String(row.u32);
          return (
            <div
              key={row.name}
              className="swd-symbol-card"
              style={{ borderColor: plotted[row.name] !== false ? `${color}55` : "var(--border)" }}
            >
              <div className="swd-card-heading">
                <div className="swd-symbol-heading">
                  <input
                    type="checkbox"
                    checked={plotted[row.name] !== false}
                    onChange={(e) => onTogglePlot(row.name, e.target.checked)}
                    title="在示波器绘制"
                  />
                  <span className="mono swd-symbol-name" style={{ color }}>{row.name}</span>
                </div>
                <button
                  type="button"
                  className="ghost swd-icon-button swd-remove-symbol"
                  onClick={() => onRemoveSymbol(row.name)}
                >
                  ×
                </button>
              </div>
              <div className="swd-symbol-value-row">
                {editingSymbol === row.name ? (
                  <div className="swd-symbol-editor">
                    <input
                      type="text"
                      className="mono swd-symbol-edit-input"
                      value={editVal}
                      autoFocus
                      onChange={(e) => onEditValueChange(e.target.value)}
                      onKeyDown={(e) => {
                        if (e.key === "Enter") onWriteSymbol(row.name, editVal, mode);
                        if (e.key === "Escape") onCancelEdit();
                      }}
                    />
                    <button type="button" className="swd-symbol-write" onClick={() => onWriteSymbol(row.name, editVal, mode)}>
                      写入
                    </button>
                  </div>
                ) : (
                  <div
                    className="swd-symbol-current"
                    onClick={() => onStartEdit(row.name, valueDisplay.startsWith("Err") ? "0" : valueDisplay)}
                  >
                    <span className={`mono swd-symbol-value ${status ? `swd-symbol-value--${status}` : ""}`}>
                      {valueDisplay}
                    </span>
                  </div>
                )}
                <div className="swd-symbol-tools">
                  <MiniSparkline data={sparklines[row.name] || []} color={color} />
                  <select
                    className="swd-field-mode"
                    value={mode}
                    onChange={(e) => onModeChange(row.name, e.target.value as FieldMode)}
                  >
                    <option value="f32">f32</option>
                    <option value="i32">i32</option>
                    <option value="u32">u32</option>
                    <option value="hex">hex</option>
                  </select>
                </div>
              </div>
              <div className="mono swd-symbol-metadata">
                {row.addr && <span>{row.addr}</span>}
                {row.size && <span>{row.size}B</span>}
              </div>
            </div>
          );
        })}
      </div>
    </aside>
  );
}
