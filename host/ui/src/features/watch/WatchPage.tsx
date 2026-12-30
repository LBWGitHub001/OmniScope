import { useCallback, useEffect, useRef, useState } from "react";
import { useSearchParams } from "react-router-dom";
import { featureStatus, getJson, postJson, startFeature, stopFeature } from "../../shared/api";
import { useSSE } from "../../shared/useSSE";
import { useInstance } from "../../shared/instance";
import { DebugWorkbench } from "../../shared/workbench/DebugWorkbench";
import type { DataBus } from "../../shared/workbench/types";
import { HotTunePanel } from "./HotTunePanel";

/// 通用 XY 曲线约定：plot 消息中值为对象且含 x/y 等长数值数组 → 一条 XY 曲线，键名即通道名
/// 频域发布为典型用法（x=频率Hz, y=幅度, meta={xlabel,kind,fs}）
function isXyCurve(v: unknown): v is { x: number[]; y: number[]; meta?: Record<string, unknown> } {
  if (!v || typeof v !== "object" || Array.isArray(v)) return false;
  const o = v as Record<string, unknown>;
  return (
    Array.isArray(o.x) &&
    Array.isArray(o.y) &&
    o.x.length > 0 &&
    o.x.length === o.y.length &&
    typeof o.x[0] === "number" &&
    typeof o.y[0] === "number"
  );
}

function handleEvent(bus: DataBus | null, msg: Record<string, unknown>) {
  if (!bus) return;
  const type = msg.type as string | undefined;
  if (type === "marker" && msg.marker && typeof msg.marker === "object") {
    bus.addMarker?.(msg.marker as any);
    return;
  }
  if (type === "markers" && Array.isArray(msg.markers)) {
    bus.addMarkers?.(msg.markers as any[]);
    return;
  }
  if (type === "tf" && msg.tf && typeof msg.tf === "object") {
    bus.addTf?.(msg.tf as any);
    return;
  }
  if (type === "tfs" && Array.isArray(msg.tfs)) {
    bus.addTfs?.(msg.tfs as any[]);
    return;
  }
  if (type === "plot" || (!type && msg.data && typeof msg.data === "object")) {
    const data = (msg.data || msg) as Record<string, unknown>;
    if (data.marker && typeof data.marker === "object") {
      bus.addMarker?.(data.marker as any);
    }
    if (data.markers && Array.isArray(data.markers)) {
      bus.addMarkers?.(data.markers as any[]);
    }
    if (data.tf && typeof data.tf === "object") {
      bus.addTf?.(data.tf as any);
    }
    if (data.tfs && Array.isArray(data.tfs)) {
      bus.addTfs?.(data.tfs as any[]);
    }
    const pubNs = Number(msg.ts || data.ts || 0);
    const markRaw = data.t_mark ?? msg.t_mark;
    const markNs = Number(markRaw ?? pubNs);
    for (const [k, v] of Object.entries(data)) {
      if (k === "ts" || k === "t_mark" || k === "_from" || k === "type" || k === "hb" || k === "marker" || k === "markers" || k === "tf" || k === "tfs") continue;
      if (typeof v === "number") {
        bus.addPoint(k, pubNs, Number.isFinite(markNs) ? markNs : pubNs, v);
        continue;
      }
      if (isXyCurve(v)) bus.setCurve(k, { x: v.x, y: v.y, meta: v.meta });
    }
    return;
  }
  if (type === "log") {
    bus.addLog(String(msg.level || "INFO"), String(msg.msg || ""), Number(msg.ts) || undefined);
    return;
  }
  if (type === "img_streams") {
    const list = (msg.streams as string[]) || [];
    bus.setStreams(list.filter((s) => typeof s === "string"));
    return;
  }
  if (type === "image") {
    const meta = (msg.meta || {}) as Record<string, unknown>;
    const name = String(meta.name || "image");
    const b64 = String(msg.jpg_b64 || "");
    if (!b64) return;
    const bin = atob(b64);
    const arr = new Uint8Array(bin.length);
    for (let i = 0; i < bin.length; i++) arr[i] = bin.charCodeAt(i);
    const url = URL.createObjectURL(new Blob([arr], { type: "image/jpeg" }));
    bus.setImage(name, url);
  }
}

export function WatchPage() {
  const inst = useInstance();
  const [searchParams] = useSearchParams();
  const initialSender = searchParams.get("sender") || searchParams.get("robot") || "";
  const [state, setState] = useState(initialSender ? "running" : "idle");
  const [err, setErr] = useState("");
  const [selected, setSelected] = useState(initialSender);
  const [port, setPort] = useState(0);
  const [robots, setRobots] = useState<{ name: string; ip: string; data_port: number }[]>([]);
  const [manual, setManual] = useState("");
  const [hotTuneOpen, setHotTuneOpen] = useState(false);
  const busRef = useRef<DataBus | null>(null);
  const [running, setRunning] = useState(!!initialSender);

  const refresh = useCallback(async () => {
    try {
      const st = await featureStatus(inst.id);
      setState(st.state);
      setErr(st.error || "");
      setRunning(st.state === "running" && !!st.sender);
      setSelected(st.sender || "");
      setPort(st.data_port || 0);
    } catch (e) {
      setErr(String(e));
    }
  }, [inst.id]);

  useEffect(() => {
    refresh();
    const t = setInterval(refresh, 2000);
    return () => clearInterval(t);
  }, [inst.id]);

  const onBus = useCallback((b: DataBus) => {
    busRef.current = b;
  }, []);

  const imageSubscribe = useCallback((names: string[]) => {
    const q = names.map(encodeURIComponent).join(",");
    fetch(`${inst.base}/img_subscribe?streams=${q}`).catch(() => {});
  }, [inst.base]);

  useSSE(
    running ? `${inst.base}/events` : null,
    (msg) => {
      if (msg.type === "state") {
        if (msg.active_sender) {
          const next = String(msg.active_sender);
          setSelected((prev) => (prev === next ? prev : next));
        }
        return;
      }
      handleEvent(busRef.current, msg);
    },
    running
  );

  useEffect(() => {
    if (selected) return;
    let dead = false;
    const tick = async () => {
      try {
        const r = await getJson<{ robots: { name: string; ip: string; data_port: number }[] }>("/api/robots");
        if (!dead) setRobots(r.robots || []);
      } catch {
        /* ignore */
      }
    };
    tick();
    const t = setInterval(tick, 1000);
    return () => {
      dead = true;
      clearInterval(t);
    };
  }, [selected]);

  const bind = async (name: string) => {
    setErr("");
    try {
      await postJson(`${inst.base}/bind`, { sender: name });
      await refresh();
    } catch (e) {
      setErr(String(e));
    }
  };

  return (
    <div className="feature-page">
      <div className="feature-toolbar">
        <strong>Watch</strong>
        <span className="mono">{selected || "未选择车辆"}{port ? ` · UDP ${port}` : ""} · {state}</span>
        {err && <span className="err-text">{err}</span>}
        <button
          type="button"
          className={hotTuneOpen ? "" : "ghost"}
          disabled={!selected}
          onClick={() => setHotTuneOpen((v) => !v)}
        >
          热调参
        </button>
        <button
          type="button"
          className="ghost"
          onClick={() => busRef.current?.clear()}
        >
          清除
        </button>
        <button type="button" className="ghost" onClick={() => busRef.current?.resetView()}>
          重置
        </button>
        <button
          type="button"
          className="ghost"
          onClick={async () => {
            await stopFeature(inst.id);
            await refresh();
          }}
        >
          停止
        </button>
        <button
          type="button"
          onClick={async () => {
            await startFeature(inst.id, { sender: selected });
            await refresh();
          }}
        >
          启动
        </button>
      </div>
      <div className="feature-body fill" style={{ display: "flex", minHeight: 0 }}>
        {!selected && (
          <div className="pick-pane">
            <div className="sec-label">选择车辆</div>
            <p className="sub">选中后才会占用一个空闲 UDP 口，并只接收这辆车的数据。</p>
            {robots.length > 0 && (
              <div className="robot-list">
                {robots.map((r) => (
                  <button key={r.name} type="button" className="robot" onClick={() => bind(r.name)}>
                    <span className="robot-name">{r.name}</span>
                    <span className="robot-meta mono">
                      {r.ip}
                      {r.data_port ? ` · 已在 UDP ${r.data_port}` : " · 将分配新端口"}
                    </span>
                  </button>
                ))}
              </div>
            )}
            {robots.length === 0 && <p className="empty">还没有发现车辆。</p>}
            <div className="form-row">
              <input value={manual} placeholder="车名 sender_name" onChange={(e) => setManual(e.target.value)} />
              <button type="button" disabled={!manual.trim()} onClick={() => bind(manual.trim())}>
                查看这辆车
              </button>
            </div>
          </div>
        )}
        <DebugWorkbench busOut={onBus} imageSubscribe={imageSubscribe} />
        {hotTuneOpen && selected && (
          <HotTunePanel
            instBase={inst.base}
            selected={selected}
            onClose={() => setHotTuneOpen(false)}
          />
        )}
      </div>
    </div>
  );
}
