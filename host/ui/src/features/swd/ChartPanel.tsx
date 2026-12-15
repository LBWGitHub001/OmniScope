import { useEffect, useRef, type MutableRefObject, type ReactNode } from "react";
import { Chart, LineController, LineElement, PointElement, LinearScale, Legend } from "chart.js";
import type { HistoryPoint } from "./types";
import { COLORS } from "./swdUtils";

Chart.register(LineController, LineElement, PointElement, LinearScale, Legend);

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
  const plottedRef = useRef(plotPlotted);
  plottedRef.current = plotPlotted;
  const visibleRef = useRef(new Set<string>());
  visibleRef.current = new Set(Object.values(channels).filter(Boolean));

  useEffect(() => {
    if (!chartCanvasRef.current) return;
    const ctx = chartCanvasRef.current.getContext("2d");
    if (!ctx) return;

    const computed = getComputedStyle(chartCanvasRef.current);
    const tickColor = computed.getPropertyValue("--muted").trim() || "#8b929e";
    const gridColor = computed.getPropertyValue("--hairline").trim() || "#252a32";
    const legendColor = computed.getPropertyValue("--text-strong").trim() || "#e6e9ee";
    const monoFont = computed.getPropertyValue("--mono").trim() || "monospace";

    const chart = new Chart(ctx, {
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
        },
      },
    });

    let animationId = 0;
    const updateChart = () => {
      const visible = visibleRef.current;
      const plotted = plottedRef.current;
      const wanted: { label: string; borderColor: string; data: { x: number; y: number }[] }[] = [];
      Object.keys(plotHistoryRef.current).forEach((name, index) => {
        if (!visible.has(name) || plotted[name] === false) return;
        const history = plotHistoryRef.current[name] || [];
        if (history.length === 0) return;
        const start = history[0]?.t || 0;
        const color = COLORS[(index + 4) % COLORS.length];
        wanted.push({
          label: name,
          borderColor: color,
          data: history.map((point) => ({ x: point.t - start, y: point.v })),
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
      chart.destroy();
    };
  }, [plotHistoryRef]);

  return (
    <section className="swd-scope-panel" aria-label="实时示波器">
      <div className="swd-chart-toolbar">
        <div className="swd-chart-heading">
          <span className="swd-chart-title">示波</span>
          <span className="mono swd-chart-subtitle">Plot FIFO</span>
        </div>
        <div className="swd-chart-actions">
          <button type="button" className="ghost swd-chart-button" onClick={onTogglePaused}>
            {isPaused ? "恢复" : "暂停"}
          </button>
          <button type="button" className="ghost swd-chart-button" onClick={onClear}>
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
