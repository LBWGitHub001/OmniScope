/** 浏览器记住上次串口和示波视窗。Host 进程重启后仍有效。 */
export const PLOT_PREFS_KEY = "omniscope.swd.plot";

export type PlotViewMode = "sliding" | "centered" | "paused";

export type PlotPrefs = {
  port: string;
  baud: number;
  viewMode: PlotViewMode;
  windowSec: number;
  historySec: number;
};

/**
 * 读出示波偏好。没有记录则返回 null。
 * @return 上次保存的端口/视窗，或 null
 */
export function loadPlotPrefs(): PlotPrefs | null {
  const raw = localStorage.getItem(PLOT_PREFS_KEY);
  if (!raw) return null;
  const prefs = JSON.parse(raw) as PlotPrefs;
  // 旧默认 115200 当未设置，示波口已改 921600。
  if (prefs.baud === 115200) prefs.baud = 921600;
  return prefs;
}

/**
 * 写下次进页要恢复的串口和视窗。
 * @param prefs 当前端口、波特率和滑动设置
 */
export function savePlotPrefs(prefs: PlotPrefs) {
  localStorage.setItem(PLOT_PREFS_KEY, JSON.stringify(prefs));
}
