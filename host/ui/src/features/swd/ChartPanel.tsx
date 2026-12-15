import { useEffect, useRef, useState, type MutableRefObject, type ReactNode } from "react";
import { Chart, LineController, LineElement, PointElement, LinearScale, Legend } from "chart.js";
import zoomPlugin from "chartjs-plugin-zoom";
import Hammer from "hammerjs";
import type { HistoryPoint } from "./types";
import { COLORS } from "./swdUtils";

Chart.register(LineController, LineElement, PointElement, LinearScale, Legend, zoomPlugin);
(window as unknown as { Hammer: typeof Hammer }).Hammer = Hammer;

type ZoomChart = Chart & { resetZoom: () => void };

/** 未锁定时 X 轴跟随的默认秒数。 */
const DEFAULT_WINDOW_S = 100;
/** 缓冲至少覆盖当前视窗。 */
const HISTORY_HOLD_S = 100;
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

type ChartPanelProps = {
  channels: Record<number, string>;
  plotPlotted: Record<string, boolean>;
  plotHistoryRef: MutableRefObject<Record<string, HistoryPoint[]>>;
  isPaused: boolean;
  onTogglePaused: () => void;
  onClear: () => void;
  children?: ReactNode;
};

export function ChartPanel({
  channels,
  plotPlotted,
  plotHistoryRef,
  isPaused,
  onTogglePaused,
  onClear,
  children,
}: ChartPanelProps) {
  const chartCanvasRef = useRef<HTMLCanvasElement | null>(null);
  const chartRef = useRef<ZoomChart | null>(null);
  const plottedRef = useRef(plotPlotted);
  plottedRef.current = plotPlotted;
  const visibleRef = useRef(new Set<string>());
  visibleRef.current = new Set(Object.values(channels).filter(Boolean));
  const mouseX = useRef(0);
  const t0Ref = useRef<number | null>(null);
  const manualRef = useRef(false);
  const [manual, setManual] = useState(false);
  const [windowSec, setWindowSec] = useState(DEFAULT_WINDOW_S);
  const windowRef = useRef(windowSec);
  windowRef.current = windowSec;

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

  useEffect(() => {
    if (!chartCanvasRef.current) return;
    const canvas = chartCanvasRef.current;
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
        responsive: true,
        maintainAspectRatio: false,
        animation: false,
        scales: {
          x: {
            type: "linear",
            display: true,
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
          zoom: {
            pan: {
              enabled: true,
              mode: "x",
              overScaleMode: "y",
              onPanStart: () => {
                beginManualView();
              },
            },
            zoom: {
              wheel: { enabled: true },
              pinch: { enabled: true },
              // 指针在 Y 轴附近滚轮缩纵轴，否则缩时间轴。与 Watch 时序图同一套。
              mode: () => {
                const axisLeft = chartRef.current?.chartArea?.left ?? 50;
                return mouseX.current < axisLeft + 8 ? "y" : "x";
              },
              overScaleMode: "y",
              onZoomStart: () => {
                beginManualView();
              },
            },
            limits: {},
          },
        },
      },
    }) as ZoomChart;
    chartRef.current = chart;

    const onMove = (event: MouseEvent) => {
      const rect = canvas.getBoundingClientRect();
      mouseX.current = event.clientX - rect.left;
    };
    const onDblClick = () => {
      resetView();
    };
    canvas.addEventListener("mousemove", onMove);
    canvas.addEventListener("dblclick", onDblClick);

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
      const holdBefore = Date.now() / 1000 - Math.max(HISTORY_HOLD_S, win);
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
      // 数据短于视窗时不要把轴拉满 100 s，否则曲线挤在左缘看起来像没波形。
      const follow = !manualRef.current;
      const xmin = follow ? (tmax < win ? 0 : tmax - win) : Number(chart.options.scales!.x!.min);
      const xmax = follow ? (tmax < win ? Math.max(tmax, 1e-3) : tmax) : Number(chart.options.scales!.x!.max);
      if (follow) {
        const xScale = chart.options.scales!.x!;
        xScale.min = xmin;
        xScale.max = xmax;
      }
      Object.keys(plotHistoryRef.current).forEach((name, index) => {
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
        const color = COLORS[(index + 4) % COLORS.length];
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
      animationId = requestAnimationFrame(updateChart);
    };

    animationId = requestAnimationFrame(updateChart);
    return () => {
      cancelAnimationFrame(animationId);
      canvas.removeEventListener("mousemove", onMove);
      canvas.removeEventListener("dblclick", onDblClick);
      chart.destroy();
      chartRef.current = null;
    };
  }, [plotHistoryRef]);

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
          <label className="swd-chart-window">
            视窗
            <input
              type="number"
              min={1}
              max={300}
              value={windowSec}
              onChange={(event) => setWindowSec(Number(event.target.value))}
            />
            秒
          </label>
          <button type="button" className="ghost swd-chart-button" onClick={onTogglePaused}>
            {isPaused ? "恢复" : "暂停"}
          </button>
          <button type="button" className="ghost swd-chart-button" onClick={resetView}>
            复位视窗
          </button>
          <button type="button" className="ghost swd-chart-button" onClick={clearAll}>
            清空波形
          </button>
        </div>
      </div>

      <div className="swd-chart-canvas-wrap">
        <canvas ref={chartCanvasRef} />
      </div>
      {children}
    </section>
  );
}
