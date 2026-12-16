import { useEffect, useRef, useState, type MutableRefObject } from "react";
import { Chart, LineController, LineElement, PointElement, LinearScale, Legend } from "chart.js";
import { installChartZoom, zoomPluginOptions } from "../../shared/chartZoom";
import type { HistoryPoint } from "./types";
import { COLORS } from "./swdUtils";
import type { PlotViewMode } from "./plotPrefs";

Chart.register(LineController, LineElement, PointElement, LinearScale, Legend);
installChartZoom();

type ZoomChart = Chart & { resetZoom: () => void };

/** 未锁定时 X 轴跟随的默认秒数。 */
export const DEFAULT_WINDOW_S = 100;
/** 缓冲默认盖住 100s 窗口。 */
export const DEFAULT_HISTORY_S = 120;
export const HISTORY_OPTIONS_S = [30, 60, 120, 300];
/** 每路送进 Chart.js 的上限，1 kHz × 100 s 全画会把页面卡死。 */
const MAX_DRAW_POINTS = 8000;

/**
 * 把视窗内点数压到 Chart.js 能流畅画的规模。
 * 1 kHz × 100 s 全量送进 canvas 会卡死，所以按等距抽稀，末点始终保留。
 * @param points 已按 x 排序的视窗内采样
 * @param maxPoints 每路送进图表的上限
 * @return 抽稀后的点列
 */
function stridePoints(points: { x: number; y: number }[], maxPoints: number) {
  if (points.length <= maxPoints) return points;
  const step = points.length / maxPoints;
  const out: { x: number; y: number }[] = [];
  for (let i = 0; i < maxPoints; i++) {
    out.push(points[Math.floor(i * step)]);
  }
  out.push(points[points.length - 1]);
  return out;
}

type HudRow = { name: string; color: string; value: string };

type Hud = {
  lineX: number;
  lineTop: number;
  lineH: number;
  hudLeft: number;
  hudTop: number;
  tLabel: string;
  rows: HudRow[];
};

/**
 * 有序 history 里最接近 tAbs 的采样。空序列返回 undefined。
 * 1 kHz 下最近点与线性插值几乎无差别，读数窗用这个就够。
 * @param history 按 t 递增
 * @param tAbs 指针时刻（与点的 t 同一套钟）
 * @return 最近采样；没有点时 undefined
 */
function nearestSample(history: HistoryPoint[], tAbs: number): HistoryPoint | undefined {
  const n = history.length;
  if (n === 0) return undefined;
  let lo = 0;
  let hi = n - 1;
  while (lo < hi) {
    const mid = (lo + hi) >> 1;
    if (history[mid].t < tAbs) lo = mid + 1;
    else hi = mid;
  }
  if (lo === 0) return history[0];
  const prev = history[lo - 1];
  const cur = history[lo];
  return tAbs - prev.t <= cur.t - tAbs ? prev : cur;
}

type ChartPanelProps = {
  channels: Record<number, string>;
  plotPlotted: Record<string, boolean>;
  plotHistoryRef: MutableRefObject<Record<string, HistoryPoint[]>>;
  isPaused: boolean;
  onTogglePaused: () => void;
  onClear: () => void;
  plotSource: "swd" | "uart";
  serialOpen: boolean;
  viewMode: PlotViewMode;
  windowSec: number;
  historySec: number;
  onViewModeChange: (mode: PlotViewMode) => void;
  onWindowSecChange: (value: number) => void;
  onHistorySecChange: (value: number) => void;
};

export function ChartPanel({
  channels,
  plotPlotted,
  plotHistoryRef,
  isPaused,
  onTogglePaused,
  onClear,
  plotSource,
  serialOpen,
  viewMode,
  windowSec,
  historySec,
  onViewModeChange,
  onWindowSecChange,
  onHistorySecChange,
}: ChartPanelProps) {
  const hostRef = useRef<HTMLDivElement | null>(null);
  const chartCanvasRef = useRef<HTMLCanvasElement | null>(null);
  const chartRef = useRef<ZoomChart | null>(null);
  const plottedRef = useRef(plotPlotted);
  plottedRef.current = plotPlotted;
  const visibleRef = useRef(new Set<string>());
  visibleRef.current = new Set(Object.values(channels).filter(Boolean));
  const channelsRef = useRef(channels);
  channelsRef.current = channels;
  const mouseX = useRef(0);
  const mouseY = useRef(0);
  const hoverRef = useRef(false);
  const [hud, setHud] = useState<Hud | null>(null);
  const t0Ref = useRef<number | null>(null);
  const manualRef = useRef(false);
  const [manual, setManual] = useState(false);
  const viewModeRef = useRef(viewMode);
  viewModeRef.current = viewMode;
  const windowRef = useRef(windowSec);
  windowRef.current = windowSec;
  const historyRef = useRef(historySec);
  historyRef.current = historySec;
  const pausedRef = useRef(isPaused);
  pausedRef.current = isPaused;
  const plotSourceRef = useRef(plotSource);
  plotSourceRef.current = plotSource;
  const serialOpenRef = useRef(serialOpen);
  serialOpenRef.current = serialOpen;
  const [emptyText, setEmptyText] = useState("");

  const beginManualView = () => {
    if (manualRef.current) return;
    manualRef.current = true;
    setManual(true);
  };

  const resetView = () => {
    manualRef.current = false;
    setManual(false);
    chartRef.current?.resetZoom();
  };

  const clearAll = () => {
    t0Ref.current = null;
    resetView();
    onClear();
  };

  const pickMode = (mode: PlotViewMode) => {
    onViewModeChange(mode);
    if (mode === "paused") {
      if (!isPaused) onTogglePaused();
      return;
    }
    if (isPaused) onTogglePaused();
  };

  useEffect(() => {
    if (!chartCanvasRef.current || !hostRef.current) return;
    const canvas = chartCanvasRef.current;
    const host = hostRef.current;
    const ctx = canvas.getContext("2d");
    if (!ctx) return;

    const computed = getComputedStyle(canvas);
    const tickColor = computed.getPropertyValue("--muted").trim() || "#8b929e";
    const gridColor = computed.getPropertyValue("--hairline").trim() || "#252a32";
    const legendColor = computed.getPropertyValue("--text-strong").trim() || "#e6e9ee";
    const monoFont = computed.getPropertyValue("--mono").trim() || "monospace";

    const chart = new Chart(canvas, {
      type: "line",
      data: { datasets: [] },
      options: {
        responsive: false,
        maintainAspectRatio: false,
        animation: false,
        interaction: { mode: "nearest", intersect: false },
        plugins: {
          legend: {
            display: true,
            labels: {
              color: legendColor,
              font: { family: "Inter, sans-serif", size: 11, weight: 600 },
              boxWidth: 10,
              boxHeight: 10,
              usePointStyle: true,
              pointStyle: "circle",
            },
          },
          tooltip: { enabled: false },
          zoom: zoomPluginOptions({ mouseX, beginManualView }),
        },
        scales: {
          x: {
            type: "linear",
            min: 0,
            max: DEFAULT_WINDOW_S,
            ticks: {
              color: tickColor,
              font: { family: monoFont, size: 10 },
              callback: (value) => `${Number(value).toFixed(1)}s`,
            },
            grid: { color: gridColor },
          },
          y: {
            display: true,
            ticks: {
              color: tickColor,
              font: { family: monoFont, size: 10 },
            },
            grid: { color: gridColor },
          },
        },
      },
    }) as ZoomChart;
    chartRef.current = chart;

    const onMove = (event: MouseEvent) => {
      const rect = canvas.getBoundingClientRect();
      mouseX.current = event.clientX - rect.left;
      mouseY.current = event.clientY - rect.top;
      hoverRef.current = true;
    };
    const onLeave = () => {
      hoverRef.current = false;
    };
    const onDblClick = () => {
      resetView();
    };
    canvas.addEventListener("mousemove", onMove);
    canvas.addEventListener("mouseleave", onLeave);
    canvas.addEventListener("dblclick", onDblClick);

    let lastWidth = 0;
    let lastHeight = 0;
    const fit = () => {
      const width = Math.floor(host.clientWidth);
      const height = Math.floor(host.clientHeight);
      if (width < 2 || height < 2) return;
      if (Math.abs(width - lastWidth) <= 1 && Math.abs(height - lastHeight) <= 1) return;
      lastWidth = width;
      lastHeight = height;
      chart.resize(width, height);
    };
    let resizeFrame = 0;
    const observer = new ResizeObserver(() => {
      if (resizeFrame) return;
      resizeFrame = requestAnimationFrame(() => {
        resizeFrame = 0;
        fit();
      });
    });
    observer.observe(host);
    fit();

    let animationId = 0;
    const updateChart = () => {
      const visible = visibleRef.current;
      const plotted = plottedRef.current;
      const wanted: { label: string; borderColor: string; data: { x: number; y: number }[] }[] = [];
      if (t0Ref.current == null) {
        for (const name of Object.keys(plotHistoryRef.current)) {
          const first = plotHistoryRef.current[name]?.[0];
          if (!first) continue;
          t0Ref.current =
            t0Ref.current == null ? first.t : Math.min(t0Ref.current, first.t);
        }
      }
      const t0 = t0Ref.current || 0;
      const win = windowRef.current;
      const hold = Math.max(historyRef.current, win);
      let tmaxAbs = 0;
      Object.keys(plotHistoryRef.current).forEach((name) => {
        const history = plotHistoryRef.current[name] || [];
        if (history.length > 0) {
          tmaxAbs = Math.max(tmaxAbs, history[history.length - 1].t);
        }
      });
      const holdBefore = tmaxAbs - hold;
      let tmax = 0;
      Object.keys(plotHistoryRef.current).forEach((name) => {
        const history = plotHistoryRef.current[name] || [];
        const cut = history.findIndex((point) => point.t >= holdBefore);
        if (cut < 0) history.length = 0;
        else if (cut > 0) history.splice(0, cut);
        if (history.length > 0) {
          tmax = Math.max(tmax, history[history.length - 1].t - t0);
        }
      });
      // 跟随轴与绘图 sliding/centered 同语义；数据短于窗口时铺满，避免 100s 空轴。
      const mode = viewModeRef.current;
      const paused = pausedRef.current || mode === "paused";
      const follow = !manualRef.current && !paused;
      let xmin = chart.scales.x?.min ?? 0;
      let xmax = chart.scales.x?.max ?? win;
      if (follow) {
        if (mode === "centered") {
          xmin = tmax - win / 2;
          xmax = tmax + win / 2;
        } else if (tmax < win) {
          xmin = 0;
          xmax = Math.max(tmax, 1e-3);
        } else {
          xmin = tmax - win;
          xmax = tmax;
        }
        chart.options.scales!.x!.min = xmin;
        chart.options.scales!.x!.max = xmax;
      } else {
        xmin = chart.scales.x.min;
        xmax = chart.scales.x.max;
      }
      const idByName: Record<string, number> = {};
      Object.entries(channelsRef.current).forEach(([id, name]) => {
        if (name) idByName[name] = Number(id);
      });
      Object.keys(plotHistoryRef.current).forEach((name) => {
        if (!visible.has(name) || plotted[name] === false) return;
        const history = plotHistoryRef.current[name] || [];
        if (history.length === 0) return;
        const inView: { x: number; y: number }[] = [];
        for (const point of history) {
          const x = point.t - t0;
          if (x < xmin) continue;
          if (x > xmax) break;
          inView.push({ x, y: point.v });
        }
        if (inView.length === 0) return;
        const color = COLORS[(idByName[name] ?? 0) % COLORS.length];
        wanted.push({
          label: name,
          borderColor: color,
          data: stridePoints(inView, MAX_DRAW_POINTS),
        });
      });

      // 按 label 复用 dataset，否则每帧 new 对象，图例会叠出残影。
      const prevByLabel = new Map(chart.data.datasets.map((dataset) => [dataset.label, dataset]));
      chart.data.datasets = wanted.map((item) => {
        const prev = prevByLabel.get(item.label);
        if (prev) {
          prev.data = item.data;
          prev.borderColor = item.borderColor;
          return prev;
        }
        return {
          label: item.label,
          borderColor: item.borderColor,
          backgroundColor: "transparent",
          borderWidth: 1.6,
          pointRadius: 0,
          fill: false,
          tension: 0,
          data: item.data,
        };
      });
      chart.update("none");
      let n = 0;
      Object.values(plotHistoryRef.current).forEach((history) => {
        n += history.length;
      });
      const source = plotSourceRef.current;
      const open = serialOpenRef.current;
      let text = "";
      if (pausedRef.current && n === 0) text = "已暂停";
      else if (source === "uart" && !open) text = "未打开串口";
      else if (n === 0) text = source === "uart" ? "等待串口数据" : "等待固件通道";
      setEmptyText((prev) => (prev === text ? prev : text));

      // 轴更新后再换算指针时刻，竖线对齐当前 X；窗跟右下，贴边翻到左/上。
      if (!hoverRef.current) {
        setHud((prev) => (prev === null ? prev : null));
      } else {
        const xScale = chart.scales.x;
        const area = chart.chartArea;
        const tRel = xScale.getValueForPixel(mouseX.current);
        const rows: HudRow[] = [];
        Object.entries(channelsRef.current).forEach(([id, name]) => {
          if (!name || !visible.has(name) || plotted[name] === false) return;
          const history = plotHistoryRef.current[name] || [];
          const sample = nearestSample(history, t0 + tRel);
          rows.push({
            name,
            color: COLORS[Number(id) % COLORS.length],
            value: sample === undefined ? "—" : sample.v.toFixed(4),
          });
        });
        if (rows.length === 0) {
          setHud((prev) => (prev === null ? prev : null));
        } else {
          const hudW = 168;
          const hudH = 28 + rows.length * 18;
          const hostW = host.clientWidth;
          const hostH = host.clientHeight;
          let hudLeft = mouseX.current + 12;
          let hudTop = mouseY.current + 12;
          if (hudLeft + hudW > hostW - 4) hudLeft = mouseX.current - 12 - hudW;
          if (hudTop + hudH > hostH - 4) hudTop = mouseY.current - 12 - hudH;
          if (hudLeft < 4) hudLeft = 4;
          if (hudTop < 4) hudTop = 4;
          setHud({
            lineX: mouseX.current,
            lineTop: area.top,
            lineH: area.bottom - area.top,
            hudLeft,
            hudTop,
            tLabel: `${tRel.toFixed(3)} s`,
            rows,
          });
        }
      }
      animationId = requestAnimationFrame(updateChart);
    };

    animationId = requestAnimationFrame(updateChart);
    return () => {
      cancelAnimationFrame(animationId);
      if (resizeFrame) cancelAnimationFrame(resizeFrame);
      observer.disconnect();
      canvas.removeEventListener("mousemove", onMove);
      canvas.removeEventListener("mouseleave", onLeave);
      canvas.removeEventListener("dblclick", onDblClick);
      chart.destroy();
      chartRef.current = null;
    };
  }, [plotHistoryRef]);

  const modeShown: PlotViewMode = isPaused ? "paused" : viewMode === "paused" ? "sliding" : viewMode;

  return (
    <section className="swd-scope-panel" aria-label="实时示波器">
      <div className="swd-chart-toolbar">
        <div className="swd-chart-heading">
          <span className="swd-chart-title">示波</span>
          <span className="mono swd-chart-subtitle">
            {manual ? "视窗已锁定" : "滚轮缩放 · 拖动平移 · 双击复位"}
          </span>
        </div>
        <div className="swd-chart-actions">
          <div className="swd-chart-modes" role="radiogroup" aria-label="显示模式">
            {(["sliding", "centered", "paused"] as PlotViewMode[]).map((mode) => (
              <label key={mode} className="swd-chart-mode">
                <input
                  type="radio"
                  name="swd-plot-view-mode"
                  checked={modeShown === mode}
                  onChange={() => pickMode(mode)}
                />
                {mode === "sliding" ? "滑动" : mode === "centered" ? "居中" : "暂停"}
              </label>
            ))}
          </div>
          <label className="swd-chart-window">
            窗口
            <input
              type="number"
              min={1}
              max={300}
              value={windowSec}
              onChange={(event) => {
                const next = Number(event.target.value);
                onWindowSecChange(next);
                if (next > historySec) {
                  const bumped = HISTORY_OPTIONS_S.find((item) => item >= next) ?? 300;
                  onHistorySecChange(bumped);
                }
              }}
            />
            秒
          </label>
          <label className="swd-chart-window">
            历史
            <select
              value={String(historySec)}
              onChange={(event) => onHistorySecChange(Number(event.target.value))}
            >
              {HISTORY_OPTIONS_S.map((item) => (
                <option key={item} value={String(item)}>
                  {item} 秒
                </option>
              ))}
            </select>
          </label>
          <button type="button" className="ghost swd-chart-button" onClick={resetView}>
            复位视窗
          </button>
          <button type="button" className="ghost swd-chart-button" onClick={clearAll}>
            清空波形
          </button>
        </div>
      </div>

      <div className="swd-chart-canvas-wrap">
        <div className="swd-chart-canvas-host" ref={hostRef}>
          <canvas ref={chartCanvasRef} />
          {hud && (
            <div className="swd-chart-readout" aria-hidden="true">
              <div
                className="swd-chart-cursor"
                style={{ left: hud.lineX, top: hud.lineTop, height: hud.lineH }}
              />
              <div className="swd-chart-hud" style={{ left: hud.hudLeft, top: hud.hudTop }}>
                <div className="swd-chart-hud-t">t = {hud.tLabel}</div>
                {hud.rows.map((row) => (
                  <div key={row.name} className="swd-chart-hud-row">
                    <span className="swd-chart-hud-dot" style={{ background: row.color }} />
                    <span className="swd-chart-hud-name">{row.name}</span>
                    <span className="swd-chart-hud-val">{row.value}</span>
                  </div>
                ))}
              </div>
            </div>
          )}
        </div>
        {emptyText && <div className="swd-chart-empty">{emptyText}</div>}
      </div>
    </section>
  );
}
