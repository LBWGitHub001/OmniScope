import { FitAddon } from "@xterm/addon-fit";
import { Terminal } from "@xterm/xterm";
import "@xterm/xterm/css/xterm.css";
import { useCallback, useEffect, useRef, useState } from "react";
import type { NodeInfo } from "./NodeSidebar";

type SessionRow = { id: string; cwd: string; alive: boolean; exit_code: number };

export function RemoteTerminalPage({ node }: { node: NodeInfo }) {
  const containerRef = useRef<HTMLDivElement | null>(null);
  const termRef = useRef<Terminal | null>(null);
  const wsRef = useRef<WebSocket | null>(null);
  const fitRef = useRef<FitAddon | null>(null);
  const [sessions, setSessions] = useState<SessionRow[]>([]);
  const [activeId, setActiveId] = useState("");
  const [status, setStatus] = useState("未连接");

  const loadSessions = useCallback(async () => {
    try {
      const resp = await fetch(`/api/nodes/${encodeURIComponent(node.id)}/pty`);
      if (!resp.ok) {
        setSessions([]);
        setStatus(`不可用 (${resp.status})`);
        return;
      }
      const data = await resp.json();
      const rows: SessionRow[] = data.sessions || [];
      setSessions(rows);
      if (rows.length && !rows.some((r) => r.id === activeId)) {
        setActiveId(rows[0].id);
      }
    } catch {
      setStatus("无法连接终端服务");
    }
  }, [node.id, activeId]);

  useEffect(() => {
    setActiveId("");
    setSessions([]);
    setStatus("未连接");
  }, [node.id]);

  useEffect(() => {
    loadSessions();
  }, [loadSessions]);

  const readError = async (resp: Response) => {
    try {
      const data = await resp.json();
      if (data?.error) return `: ${data.error}`;
    } catch {
      // ignore
    }
    return "";
  };

  const createSession = async () => {
    const resp = await fetch(`/api/nodes/${encodeURIComponent(node.id)}/pty`, {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ cols: 120, rows: 36 }),
    });
    if (resp.ok) {
      const data = await resp.json();
      setActiveId(data.id);
      await loadSessions();
    } else {
      setStatus(`创建失败 (${resp.status})${await readError(resp)}`);
    }
  };

  const deleteSession = async (sid: string) => {
    await fetch(`/api/nodes/${encodeURIComponent(node.id)}/pty/${encodeURIComponent(sid)}`, { method: "DELETE" });
    if (sid === activeId) setActiveId("");
    await loadSessions();
  };

  useEffect(() => {
    if (!activeId || !containerRef.current) return;
    const term = new Terminal({
      cursorBlink: true,
      fontSize: 13,
      theme: { background: "#0d1117", foreground: "#e8eef8" },
    });
    const fit = new FitAddon();
    term.loadAddon(fit);
    term.open(containerRef.current);
    fit.fit();
    termRef.current = term;
    fitRef.current = fit;

    const proto = window.location.protocol === "https:" ? "wss:" : "ws:";
    let closed = false;
    let reconnectTimer: number | undefined;

    const connect = () => {
      if (closed) return;
      const url = `${proto}//${window.location.host}/ws/nodes/${encodeURIComponent(node.id)}/pty/${encodeURIComponent(activeId)}/ws`;
      const ws = new WebSocket(url);
      ws.binaryType = "arraybuffer";
      wsRef.current = ws;

      ws.onopen = () => {
        setStatus(`已连接 · ${activeId}`);
        ws.send(JSON.stringify({ type: "resize", cols: term.cols, rows: term.rows }));
      };
      ws.onmessage = (ev) => {
        if (ev.data instanceof ArrayBuffer) {
          term.write(new Uint8Array(ev.data));
        } else if (typeof ev.data === "string") {
          try {
            const msg = JSON.parse(ev.data);
            if (msg.type === "exit") {
              term.writeln(`\r\n[进程已退出，代码 ${msg.code}]`);
              setStatus(`已退出 (${msg.code})`);
            }
          } catch {
            term.write(ev.data);
          }
        }
      };
      ws.onclose = () => {
        if (!closed) {
          setStatus("连接断开，重连中...");
          reconnectTimer = window.setTimeout(connect, 1500);
        }
      };
    };

    connect();

    const dataSub = term.onData((d) => {
      if (wsRef.current && wsRef.current.readyState === WebSocket.OPEN) {
        wsRef.current.send(new TextEncoder().encode(d));
      }
    });
    const onResize = () => {
      try {
        fit.fit();
      } catch {
        return;
      }
      if (wsRef.current && wsRef.current.readyState === WebSocket.OPEN) {
        wsRef.current.send(JSON.stringify({ type: "resize", cols: term.cols, rows: term.rows }));
      }
    };
    window.addEventListener("resize", onResize);
    const ro = new ResizeObserver(() => onResize());
    if (containerRef.current) ro.observe(containerRef.current);

    return () => {
      closed = true;
      if (reconnectTimer) window.clearTimeout(reconnectTimer);
      window.removeEventListener("resize", onResize);
      ro.disconnect();
      dataSub.dispose();
      wsRef.current?.close();
      term.dispose();
    };
  }, [node.id, activeId]);

  return (
    <div style={{ display: "flex", flexDirection: "column", flex: 1, minHeight: 0, padding: 10, gap: 8, overflow: "hidden" }}>
      <div style={{ display: "flex", alignItems: "center", gap: 6, flexWrap: "wrap", flexShrink: 0 }}>
        <span style={{ fontSize: 12, color: "#8c96ab", fontWeight: 600, marginRight: 4 }}>远程终端</span>
        <button type="button" onClick={createSession} style={{ fontSize: 12, padding: "4px 10px" }}>
          + 新建
        </button>
        {sessions.map((s) => (
          <div key={s.id} style={{ display: "flex", alignItems: "center", gap: 2 }}>
            <button
              type="button"
              className={s.id === activeId ? "" : "ghost"}
              onClick={() => setActiveId(s.id)}
              style={{ fontSize: 12, padding: "3px 8px" }}
            >
              {s.id} {s.alive ? "" : `(exit ${s.exit_code})`}
            </button>
            <button type="button" className="ghost danger" style={{ fontSize: 11, padding: "2px 5px" }} onClick={() => deleteSession(s.id)}>
              ×
            </button>
          </div>
        ))}
        <span style={{ marginLeft: "auto", fontSize: 12, color: "#8c96ab" }}>{status}</span>
      </div>
      <div
        ref={containerRef}
        style={{
          flex: 1,
          minHeight: 0,
          borderRadius: 6,
          overflow: "hidden",
          border: "1px solid #2c3545",
          background: "#0d1117",
        }}
      />
    </div>
  );
}
