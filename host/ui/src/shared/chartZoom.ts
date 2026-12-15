import { Chart } from "chart.js";
import zoomPlugin from "chartjs-plugin-zoom";
import Hammer from "hammerjs";
import type { MutableRefObject } from "react";

let installed = false;

/**
 * 注册 chartjs-plugin-zoom，并把 Hammer 挂到 window。
 * pinch / pan 依赖全局 Hammer；Watch 绘图和 SWD 示波共用这一次注册。
 */
export function installChartZoom() {
  if (installed) return;
  Chart.register(zoomPlugin);
  (window as unknown as { Hammer: typeof Hammer }).Hammer = Hammer;
  installed = true;
}

/**
 * Watch「绘图」的 zoom 配置：靠左滚轮缩 Y，否则缩时间；拖平移 X；overScaleMode 缩纵轴。
 * @param mouseX 相对 canvas 左缘的指针 X
 * @param beginManualView 用户动手后停止跟随
 * @param dragCursor 拖回放光标时禁止 pan/zoom；示波器不传
 */
export function zoomPluginOptions({
  mouseX,
  beginManualView,
  dragCursor,
}: {
  mouseX: MutableRefObject<number>;
  beginManualView: () => void;
  dragCursor?: MutableRefObject<boolean>;
}) {
  const blocked = () => dragCursor?.current === true;
  return {
    pan: {
      enabled: true,
      mode: "x" as const,
      overScaleMode: "y" as const,
      onPanStart: () => {
        if (blocked()) return false;
        beginManualView();
      },
    },
    zoom: {
      wheel: { enabled: true },
      pinch: { enabled: true },
      mode: () => (mouseX.current < 50 ? "y" : "x"),
      overScaleMode: "y" as const,
      onZoomStart: () => {
        if (blocked()) return false;
        beginManualView();
      },
    },
    limits: { x: { min: 0 } },
  };
}
