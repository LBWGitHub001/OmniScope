import { useEffect, useRef, useState } from "react";
import { getJson, postJson } from "../../shared/api";
import { useInstance } from "../../shared/instance";
import { useSSE } from "../../shared/useSSE";
import { SwdTopBar } from "./SwdTopBar";
import { SymbolPanel } from "./SymbolPanel";
import { ChartPanel, DEFAULT_HISTORY_S, DEFAULT_WINDOW_S } from "./ChartPanel";
import { loadPlotPrefs, savePlotPrefs, type PlotViewMode } from "./plotPrefs";
import { decodeArrayPayload } from "./swdUtils";
import type {
  ElfMatch,
  FieldMode,
  HistoryPoint,
  SerialPort,
  SwdSnapshot,
  SymbolRow,
  WatchArrayPayload,
  WatchEntry,
  WriteStatus,
} from "./types";
import "./swd.css";

const BAUD_RATES = [9600, 19200, 38400, 57600, 115200, 230400, 460800, 921600];

// #region agent log
function agentDbg(hypothesisId: string, location: string, message: string, data: Record<string, unknown>) {
  fetch("http://127.0.0.1:7571/ingest/e717f18b-6d21-4ee2-b692-4cc941a33e94", {
    method: "POST",
    headers: { "Content-Type": "application/json", "X-Debug-Session-Id": "b95436" },
    body: JSON.stringify({
      sessionId: "b95436",
      runId: "pre",
      hypothesisId,
      location,
      message,
      data,
      timestamp: Date.now(),
    }),
  }).catch(() => {});
}
// #endregion

function OscilloscopeSettings({
  channels,
  plotted,
  onToggle,
  rateLimitInput,
  onRateLimitChange,
  onSaveSettings,
  projectInput,
  onProjectChange,
  hostInput,
  onHostChange,
  portInput,
  onPortChange,
  isPaused,
  onTogglePaused,
  plotSource,
  onPlotSourceChange,
  serialPorts,
  serialDevice,
  serialBaud,
  serialOpen,
  onSerialDeviceChange,
  onSerialBaudChange,
  onSerialToggle,
  onRefreshPorts,
}: {
  channels: Record<number, string>;
  plotted: Record<string, boolean>;
  onToggle: (index: number, name: string, enabled: boolean) => void;
  rateLimitInput: number;
  onRateLimitChange: (value: number) => void;
  onSaveSettings: () => void;
  projectInput: string;
  onProjectChange: (value: string) => void;
  hostInput: string;
  onHostChange: (value: string) => void;
  portInput: string;
  onPortChange: (value: string) => void;
  isPaused: boolean;
  onTogglePaused: () => void;
  plotSource: "swd" | "uart";
  onPlotSourceChange: (value: "swd" | "uart") => void;
  serialPorts: SerialPort[];
  serialDevice: string;
  serialBaud: number;
  serialOpen: boolean;
  onSerialDeviceChange: (value: string) => void;
  onSerialBaudChange: (value: number) => void;
  onSerialToggle: () => void;
  onRefreshPorts: () => void;
}) {
  const [expanded, setExpanded] = useState(true);
  const entries = Object.entries(channels).filter(([, name]) => name);
  // #region agent log
  useEffect(() => {
    agentDbg("A", "SwdPage.tsx:channels", "plot_channel_checks", {
      names: entries.map(([, name]) => name),
      checked: entries.map(([, name]) => plotted[name] === true),
    });
  }, [entries.map(([, name]) => name).join(","), JSON.stringify(plotted)]);
  // #endregion
  return (
    <aside className="swd-scope-settings">
      <div className="swd-settings-heading">
        <span>示波设置</span>
        <span className="mono swd-settings-count">{entries.length} 通道</span>
      </div>
      <button type="button" className="swd-settings-group" onClick={() => setExpanded((value) => !value)}>
        <span>{expanded ? "▾" : "▸"} {plotSource === "uart" ? "UART Plot" : "固件 Plot"}</span>
        <span className="mono">{entries.length}</span>
      </button>
      {expanded && (
        <div className="swd-settings-channel-list">
          {entries.length === 0 && <div className="swd-settings-empty">等待固件通道</div>}
          {entries.map(([index, name]) => (
            <label key={index} className="swd-settings-channel">
              <input
                type="checkbox"
                checked={plotted[name] === true}
                onChange={(event) => onToggle(Number(index), name, event.target.checked)}
              />
              <span>{name}</span>
            </label>
          ))}
        </div>
      )}
      <div className="swd-left-settings">
        <label className="swd-field-label">数据源</label>
        <select value={plotSource} onChange={(e) => onPlotSourceChange(e.target.value as "swd" | "uart")}>
          <option value="swd">SWD FIFO</option>
          <option value="uart">串口</option>
        </select>
        {plotSource === "uart" && (
          <>
            <label className="swd-field-label">串口</label>
            <div className="swd-left-settings-row">
              <select value={serialDevice} onChange={(e) => onSerialDeviceChange(e.target.value)}>
                <option value="">选择端口</option>
                {serialPorts.map((port) => (
                  <option key={port.device} value={port.device}>
                    {port.device}
                  </option>
                ))}
              </select>
              <button type="button" className="ghost" onClick={onRefreshPorts}>
                刷新
              </button>
            </div>
            <label className="swd-field-label">波特率</label>
            <select
              value={String(Number(serialBaud) || 921600)}
              onChange={(e) => onSerialBaudChange(Number(e.target.value))}
            >
              {BAUD_RATES.map((rate) => (
                <option key={rate} value={String(rate)}>
                  {rate}
                </option>
              ))}
            </select>
            <button type="button" className={serialOpen ? "ghost" : "primary"} onClick={onSerialToggle}>
              {serialOpen ? "断开串口" : "打开串口"}
            </button>
          </>
        )}
        <label className="swd-field-label">速率限制 (B/s)</label>
        <input
          type="number"
          min={512}
          max={1048576}
          value={rateLimitInput}
          onChange={(e) => onRateLimitChange(Number(e.target.value))}
        />
        <label className="swd-field-label">工程目录</label>
        <input value={projectInput} onChange={(e) => onProjectChange(e.target.value)} />
        <label className="swd-field-label">OpenOCD</label>
        <input value={hostInput} onChange={(e) => onHostChange(e.target.value)} />
        <input
          value={portInput}
          placeholder="telnet 端口"
          onChange={(e) => onPortChange(e.target.value)}
        />
        <button type="button" className="ghost" onClick={onTogglePaused}>
          {isPaused ? "恢复示波" : "暂停示波"}
        </button>
        <button type="button" className="primary swd-settings-save" onClick={onSaveSettings}>
          应用
        </button>
      </div>
    </aside>
  );
}

export function SwdPage() {
  const { base } = useInstance();
  const [snap, setSnap] = useState<SwdSnapshot | null>(null);
  const [pickerOpen, setPickerOpen] = useState(false);
  const [search, setSearch] = useState("");
  const [matches, setMatches] = useState<ElfMatch[]>([]);
  const [searching, setSearching] = useState(false);
  const [searchErr, setSearchErr] = useState("");
  const [editingSymbol, setEditingSymbol] = useState<string | null>(null);
  const [editVal, setEditVal] = useState("");
  const [writeStatus, setWriteStatus] = useState<Record<string, WriteStatus>>({});
  const [watchEntries, setWatchEntries] = useState<WatchEntry[]>([]);
  const [watchValues, setWatchValues] = useState<Record<string, { value: number; t: number }>>({});
  const [watchArrays, setWatchArrays] = useState<Record<string, WatchArrayPayload>>({});
  const [arrayExpanded, setArrayExpanded] = useState<Record<string, boolean>>({});
  const [paramDraft, setParamDraft] = useState<Record<string, number>>({});
  const [paramStatus, setParamStatus] = useState<Record<string, WriteStatus>>({});
  const [plotChNames, setPlotChNames] = useState<Record<number, string>>({});
  const [plotDropped, setPlotDropped] = useState(0);
  const [plotPlotted, setPlotPlotted] = useState<Record<string, boolean>>({});
  const plotHistoryRef = useRef<Record<string, HistoryPoint[]>>({});
  const [rateLimitInput, setRateLimitInput] = useState(8192);
  const [projectInput, setProjectInput] = useState("");
  const [hzInput, setHzInput] = useState(20);
  const [hostInput, setHostInput] = useState("127.0.0.1");
  const [portInput, setPortInput] = useState("");
  const [fieldMode, setFieldMode] = useState<Record<string, FieldMode>>({});
  const historyRef = useRef<Record<string, HistoryPoint[]>>({});
  const [sparklines, setSparklines] = useState<Record<string, number[]>>({});
  const [isPaused, setIsPaused] = useState(false);
  const [plotSource, setPlotSource] = useState<"swd" | "uart">("uart");
  const [serialPorts, setSerialPorts] = useState<SerialPort[]>([]);
  const [serialDevice, setSerialDevice] = useState(() => loadPlotPrefs()?.port || "");
  const [serialBaud, setSerialBaud] = useState(() => loadPlotPrefs()?.baud || 921600);
  const [serialOpen, setSerialOpen] = useState(false);
  const [viewMode, setViewMode] = useState<PlotViewMode>(() => loadPlotPrefs()?.viewMode || "sliding");
  const [windowSec, setWindowSec] = useState(() => loadPlotPrefs()?.windowSec || DEFAULT_WINDOW_S);
  const [historySec, setHistorySec] = useState(() => loadPlotPrefs()?.historySec || DEFAULT_HISTORY_S);
  const userPickedSource = useRef(false);
  const autoOpenTried = useRef(false);

  const fetchSerialPorts = async () => {
    const res = await getJson<{
      ports: SerialPort[];
      open?: boolean;
      port?: string;
      baud?: number;
    }>(`${base}/serial/ports`);
    setSerialPorts(res.ports || []);
    if (typeof res.open === "boolean") setSerialOpen(res.open);
    if (res.port) setSerialDevice(res.port);
    else if (res.ports?.length) {
      setSerialDevice((prev) => prev || res.ports[0].device);
    }
    if (res.baud) setSerialBaud(res.baud);
  };

  useEffect(() => {
    if (viewMode === "paused") setIsPaused(true);
    getJson<SwdSnapshot>(`${base}/snapshot`).then((st) => {
      setSnap(st);
      setProjectInput(st.project || "");
      setHzInput(st.hz || 30);
      setHostInput(st.host || "127.0.0.1");
      setPortInput(st.telnet_port ? String(st.telnet_port) : "");
      if (st.rate_limit_bps) setRateLimitInput(st.rate_limit_bps);
      if (!userPickedSource.current) {
        setPlotSource("uart");
        if (st.plot_source !== "uart") {
          postJson<SwdSnapshot>(`${base}/settings`, { plot_source: "uart" }).then(setSnap);
        }
      } else if (st.plot_source) {
        setPlotSource(st.plot_source);
      }
      if (st.serial) {
        setSerialOpen(Boolean(st.serial.open));
        if (st.serial.port) setSerialDevice(st.serial.port);
        if (st.serial.baud) setSerialBaud(st.serial.baud);
      }
      if (st.omniscope?.plot_channels) {
        const names: Record<number, string> = {};
        st.omniscope.plot_channels.forEach((channel) => {
          if (channel.name) names[channel.index] = channel.name;
        });
        setPlotChNames(names);
      }
    });

    getJson<{ entries?: WatchEntry[]; values?: Record<string, { value: number; t: number }> }>(
      `${base}/watch/table`
    ).then((res) => {
      if (res.entries) setWatchEntries(res.entries);
      if (res.values) setWatchValues(res.values);
    });
    fetchSerialPorts();
  }, [base]);

  useEffect(() => {
    if (autoOpenTried.current || serialOpen || !serialDevice || serialPorts.length === 0) return;
    const prefs = loadPlotPrefs();
    if (!prefs?.port) return;
    if (!serialPorts.some((port) => port.device === prefs.port)) return;
    autoOpenTried.current = true;
    postJson<{ open: boolean; port?: string; baud?: number; error?: string }>(
      `${base}/serial/open`,
      { port: prefs.port, baud: prefs.baud || serialBaud }
    ).then((res) => {
      if (res.error) throw new Error(res.error);
      setSerialOpen(Boolean(res.open));
      if (res.port) setSerialDevice(res.port);
      if (res.baud) setSerialBaud(res.baud);
    });
  }, [base, serialPorts, serialDevice, serialOpen, serialBaud]);

  useEffect(() => {
    savePlotPrefs({
      port: serialDevice,
      baud: serialBaud,
      viewMode,
      windowSec,
      historySec,
    });
  }, [serialDevice, serialBaud, viewMode, windowSec, historySec]);

  useEffect(() => {
    if (!pickerOpen) return;
    const timer = setTimeout(async () => {
      setSearching(true);
      setSearchErr("");
      try {
        const q = search.trim();
        const res = await getJson<{ elf?: string; symbols: ElfMatch[]; error?: string }>(
          `${base}/symbols${q ? `?q=${encodeURIComponent(q)}` : ""}`
        );
        if (res.error) setSearchErr(res.error);
        else setMatches(res.symbols || []);
      } catch (error) {
        setSearchErr(String(error));
      } finally {
        setSearching(false);
      }
    }, 200);
    return () => clearTimeout(timer);
  }, [search, base, pickerOpen]);


  useSSE(`${base}/events`, (ev) => {
    const type = ev.type as string;
    if (type === "state") {
      const state = ev as unknown as SwdSnapshot;
      setSnap(state);
      if (state.omniscope?.plot_channels) {
        const names: Record<number, string> = {};
        state.omniscope.plot_channels.forEach((channel) => {
          if (channel.name) names[channel.index] = channel.name;
        });
        setPlotChNames(names);
      }
      if (typeof state.omniscope?.plot_dropped === "number") setPlotDropped(state.omniscope.plot_dropped);
      if (state.plot_source) {
        if (userPickedSource.current) setPlotSource(state.plot_source);
        else setPlotSource("uart");
      }
      if (state.serial) {
        setSerialOpen(Boolean(state.serial.open));
        if (state.serial.port) setSerialDevice(state.serial.port);
        if (state.serial.baud) setSerialBaud(state.serial.baud);
      }
    } else if (type === "serial") {
      if (ev.dir === "status") {
        setSerialOpen(Boolean(ev.open));
        if (ev.port) setSerialDevice(String(ev.port));
        if (ev.baud) setSerialBaud(Number(ev.baud));
      }
    } else if (type === "swd_plot") {
      const plot = ev as { channels: Record<string, string>; points: [number, number, number][]; dropped?: number };
      const swdNames: Record<number, string> = {};
      snap?.omniscope?.plot_channels?.forEach((channel) => {
        if (channel.name) swdNames[channel.index] = channel.name;
      });
      Object.entries(plotChNames).forEach(([key, value]) => {
        if (value) swdNames[Number(key)] = value;
      });
      /* 事件自带的 id→名字是 Host 解 OMSU 时用的表，优先于本页快照。 */
      Object.entries(plot.channels || {}).forEach(([key, value]) => {
        if (value) swdNames[Number(key)] = value;
      });
      if (typeof plot.dropped === "number") setPlotDropped(plot.dropped);
      if (!isPaused && Array.isArray(plot.points)) {
        const now = Date.now() / 1000;
        plot.points.forEach(([channel, timestamp, value]) => {
          const name = swdNames[channel];
          if (!name || !Number.isFinite(value)) return;
          if (!plotHistoryRef.current[name]) plotHistoryRef.current[name] = [];
          const history = plotHistoryRef.current[name];
          const t = timestamp ? timestamp / 1e6 : now;
          history.push({ t, v: value });
        });
      }
    } else if (type === "watch_table") {
      const table = ev as { entries?: WatchEntry[] };
      setWatchEntries(table.entries || []);
    } else if (type === "watch_sample") {
      const sample = ev as { name: string; value: number; kind?: number; t?: number };
      const now = sample.t || Date.now() / 1000;
      setWatchValues((prev) => ({ ...prev, [sample.name]: { value: sample.value, t: now } }));
      if (Number.isFinite(sample.value)) {
        const key = `watch:${sample.name}`;
        if (!historyRef.current[key]) historyRef.current[key] = [];
        const history = historyRef.current[key];
        history.push({ t: now, v: sample.value });
        if (history.length > 300) history.shift();
      }
    } else if (type === "watch_array") {
      const array = ev as {
        name: string;
        rows: number;
        cols: number;
        elem_type: number;
        min: number;
        max: number;
        b64: string;
        t?: number;
      };
      const values = decodeArrayPayload(array.elem_type, array.b64);
      setWatchArrays((prev) => ({
        ...prev,
        [array.name]: {
          rows: array.rows,
          cols: array.cols,
          elemType: array.elem_type,
          min: array.min,
          max: array.max,
          values,
          t: array.t || Date.now() / 1000,
        },
      }));
    } else if (type === "sample") {
      const sample = ev as unknown as SymbolRow;
      setSnap((prev) => {
        if (!prev) return prev;
        const nextSymbols = prev.symbols.map((item) => (item.name === sample.name ? { ...item, ...sample } : item));
        return { ...prev, symbols: nextSymbols };
      });
      if (!isPaused && sample.t) {
        const name = sample.name;
        const mode = fieldMode[name] || (sample.f32 !== null && sample.f32 !== undefined ? "f32" : "u32");
        let value: number | null = null;
        if (mode === "f32" && typeof sample.f32 === "number") value = sample.f32;
        else if (mode === "i32" && typeof sample.i32 === "number") value = sample.i32;
        else if (typeof sample.u32 === "number") value = sample.u32;
        if (value !== null && Number.isFinite(value)) {
          if (!historyRef.current[name]) historyRef.current[name] = [];
          const history = historyRef.current[name];
          history.push({ t: sample.t, v: value });
          if (history.length > 300) history.shift();
          setSparklines((prev) => {
            const current = prev[name] || [];
            return { ...prev, [name]: [...current.slice(-24), value as number] };
          });
        }
      }
    }
  });

  const writeSymbol = async (name: string, value: string, format: string) => {
    const res = await postJson<{ ok: boolean; error?: string }>(`${base}/symbols/write`, {
      name,
      value,
      fmt: format,
    });
    if (!res.ok) throw new Error(res.error || "写入失败");
    setWriteStatus((prev) => ({ ...prev, [name]: "ok" }));
    setEditingSymbol(null);
  };

  const addSymbol = async (name: string) => {
    const res = await postJson<SwdSnapshot>(`${base}/symbols/add`, { name });
    setSnap(res);
  };

  const removeSymbol = async (name: string) => {
    const res = await postJson<SwdSnapshot>(`${base}/symbols/remove`, { name });
    setSnap(res);
    delete historyRef.current[name];
  };

  const saveSettings = async (extra: Record<string, unknown> = {}) => {
    const res = await postJson<SwdSnapshot>(`${base}/settings`, {
      project: projectInput.trim(),
      hz: hzInput,
      host: hostInput.trim(),
      telnet_port: portInput.trim() ? Number(portInput.trim()) : null,
      rate_limit_bps: rateLimitInput,
      plot_source: plotSource,
      ...extra,
    });
    setSnap(res);
  };

  const toggleSerial = async () => {
    if (serialOpen) {
      setSerialOpen(false);
      const res = await postJson<{ open: boolean }>(`${base}/serial/close`, {});
      setSerialOpen(Boolean(res.open));
      return;
    }
    const res = await postJson<{ open: boolean; port?: string; baud?: number; error?: string }>(
      `${base}/serial/open`,
      { port: serialDevice, baud: serialBaud }
    );
    if (res.error) throw new Error(res.error);
    setSerialOpen(Boolean(res.open));
    if (res.open) {
      Object.entries(plotChNames).forEach(([index, name]) => {
        if (name && plotPlotted[name]) {
          postJson(`${base}/plot/uart_en`, { channel: Number(index), name, enable: true });
        }
      });
    }
  };

  const writeParam = async (entry: WatchEntry, rawValue: number) => {
    // #region agent log
    fetch("http://127.0.0.1:7571/ingest/e717f18b-6d21-4ee2-b692-4cc941a33e94", {
      method: "POST",
      headers: { "Content-Type": "application/json", "X-Debug-Session-Id": "b95436" },
      body: JSON.stringify({
        sessionId: "b95436",
        runId: "pre",
        hypothesisId: "B",
        location: "SwdPage.tsx:writeParam",
        message: "watch_write_request",
        data: { name: entry.name, rawValue },
        timestamp: Date.now(),
      }),
    }).catch(() => {});
    // #endregion
    const res = await postJson<{ ok: boolean; value?: number; error?: string }>(`${base}/watch/write`, {
      name: entry.name,
      value: rawValue,
    });
    // #region agent log
    fetch("http://127.0.0.1:7571/ingest/e717f18b-6d21-4ee2-b692-4cc941a33e94", {
      method: "POST",
      headers: { "Content-Type": "application/json", "X-Debug-Session-Id": "b95436" },
      body: JSON.stringify({
        sessionId: "b95436",
        runId: "pre",
        hypothesisId: "B",
        location: "SwdPage.tsx:writeParam",
        message: "watch_write_response",
        data: { name: entry.name, rawValue, ok: res.ok, value: res.value, error: res.error },
        timestamp: Date.now(),
      }),
    }).catch(() => {});
    // #endregion
    if (!res.ok) throw new Error(res.error || "写入失败");
    setParamStatus((prev) => ({ ...prev, [entry.name]: "ok" }));
    if (typeof res.value === "number") {
      setParamDraft((prev) => ({ ...prev, [entry.name]: res.value as number }));
      setWatchValues((prev) => ({
        ...prev,
        [entry.name]: { value: res.value as number, t: Date.now() / 1000 },
      }));
    }
  };

  const displayNames: Record<number, string> = { ...plotChNames };
  snap?.omniscope?.plot_channels?.forEach((channel) => {
    if (channel.name) displayNames[channel.index] = channel.name;
  });
  const allowedNames = Object.values(displayNames).filter(Boolean);
  if (allowedNames.length > 0) {
    const allowed = new Set(allowedNames);
    Object.keys(plotHistoryRef.current).forEach((name) => {
      if (!allowed.has(name)) delete plotHistoryRef.current[name];
    });
  }

  return (
    <div className="feature-page swd-page">
      <SwdTopBar snap={snap} plotDropped={plotDropped} />
      <div className="swd-workspace">
        <OscilloscopeSettings
          channels={displayNames}
          plotted={plotPlotted}
          onToggle={(index, name, enabled) => {
            setPlotPlotted((prev) => ({ ...prev, [name]: enabled }));
            if (plotSource !== "uart") return;
            // #region agent log
            agentDbg("D", "SwdPage.tsx:onToggle", "uart_en", { index, name, enabled });
            // #endregion
            postJson<{ ok: boolean; error?: string }>(`${base}/plot/uart_en`, {
              channel: index,
              name,
              enable: enabled,
            }).then((res) => {
              // #region agent log
              agentDbg("D", "SwdPage.tsx:onToggle", "uart_en_res", {
                index, name, enabled, ok: res.ok, error: res.error,
              });
              // #endregion
            });
          }}
          rateLimitInput={rateLimitInput}
          onRateLimitChange={setRateLimitInput}
          onSaveSettings={saveSettings}
          projectInput={projectInput}
          onProjectChange={setProjectInput}
          hostInput={hostInput}
          onHostChange={setHostInput}
          portInput={portInput}
          onPortChange={setPortInput}
          isPaused={isPaused}
          onTogglePaused={() => setIsPaused((value) => !value)}
          plotSource={plotSource}
          onPlotSourceChange={(value) => {
            userPickedSource.current = true;
            plotHistoryRef.current = {};
            setPlotSource(value);
            saveSettings({ plot_source: value });
            if (value !== "uart") {
              postJson(`${base}/plot/uart_en`, { clear: true });
            } else {
              Object.entries(displayNames).forEach(([index, name]) => {
                if (name && plotPlotted[name]) {
                  postJson(`${base}/plot/uart_en`, {
                    channel: Number(index),
                    name,
                    enable: true,
                  });
                }
              });
            }
          }}
          serialPorts={serialPorts}
          serialDevice={serialDevice}
          serialBaud={serialBaud}
          serialOpen={serialOpen}
          onSerialDeviceChange={setSerialDevice}
          onSerialBaudChange={setSerialBaud}
          onSerialToggle={toggleSerial}
          onRefreshPorts={fetchSerialPorts}
        />
        <ChartPanel
          channels={displayNames}
          plotPlotted={plotPlotted}
          plotHistoryRef={plotHistoryRef}
          isPaused={isPaused}
          onTogglePaused={() => setIsPaused((value) => !value)}
          onClear={() => {
            historyRef.current = {};
            plotHistoryRef.current = {};
            setSparklines({});
          }}
          plotSource={plotSource}
          serialOpen={serialOpen}
          viewMode={viewMode}
          windowSec={windowSec}
          historySec={historySec}
          onViewModeChange={setViewMode}
          onWindowSecChange={setWindowSec}
          onHistorySecChange={setHistorySec}
        />
        <SymbolPanel
          snap={snap}
          pickerOpen={pickerOpen}
          search={search}
          matches={matches}
          searching={searching}
          searchErr={searchErr}
          watchEntries={watchEntries}
          watchValues={watchValues}
          watchArrays={watchArrays}
          arrayExpanded={arrayExpanded}
          historyRef={historyRef}
          sparklines={sparklines}
          fieldMode={fieldMode}
          paramDraft={paramDraft}
          paramStatus={paramStatus}
          editingSymbol={editingSymbol}
          editVal={editVal}
          writeStatus={writeStatus}
          onTogglePicker={() => setPickerOpen((value) => !value)}
          onSearchChange={setSearch}
          onAddSymbol={addSymbol}
          onRemoveSymbol={removeSymbol}
          onToggleArray={(name, expanded) => setArrayExpanded((prev) => ({ ...prev, [name]: expanded }))}
          onModeChange={(name, mode) => setFieldMode((prev) => ({ ...prev, [name]: mode }))}
          onStartEdit={(name, value) => {
            setEditingSymbol(name);
            setEditVal(value);
          }}
          onEditValueChange={setEditVal}
          onCancelEdit={() => setEditingSymbol(null)}
          onWriteSymbol={writeSymbol}
          onParamDraft={(name, value) => setParamDraft((prev) => ({ ...prev, [name]: value }))}
          onParamWrite={writeParam}
        />
      </div>
    </div>
  );
}
