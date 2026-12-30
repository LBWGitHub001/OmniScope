import { useCallback, useEffect, useState } from "react";
import type { NodeInfo } from "./NodeSidebar";

type ParamsResp = {
  configured: boolean;
  path?: string;
  content?: string;
  reason?: string;
};

type Props = {
  node: NodeInfo;
  onGuideConnect: () => void;
};

export function ParamManagerPage({ node, onGuideConnect }: Props) {
  const [loading, setLoading] = useState(true);
  const [configured, setConfigured] = useState(false);
  const [path, setPath] = useState("");
  const [content, setContent] = useState("");
  const [msg, setMsg] = useState("");
  const [err, setErr] = useState("");

  const load = useCallback(async () => {
    setLoading(true);
    setErr("");
    setMsg("");
    try {
      const resp = await fetch(`/api/nodes/${encodeURIComponent(node.id)}/params`);
      const data = (await resp.json()) as ParamsResp;
      setConfigured(Boolean(data.configured));
      setPath(data.path || "");
      setContent(data.content || "");
      if (!resp.ok && data.reason) setErr(data.reason);
    } catch (e) {
      setConfigured(false);
      setErr(String(e));
    } finally {
      setLoading(false);
    }
  }, [node.id]);

  useEffect(() => {
    load();
  }, [load]);

  const validate = async () => {
    setErr("");
    setMsg("");
    const resp = await fetch(`/api/nodes/${encodeURIComponent(node.id)}/params/validate`, {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ content }),
    });
    const text = await resp.text();
    if (resp.ok) setMsg("校验通过");
    else setErr(`校验失败 (${resp.status}): ${text.slice(0, 300)}`);
  };

  const save = async () => {
    setErr("");
    setMsg("");
    const resp = await fetch(`/api/nodes/${encodeURIComponent(node.id)}/params`, {
      method: "PUT",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ content }),
    });
    const text = await resp.text();
    if (resp.ok) setMsg("已校验、备份并保存");
    else setErr(`保存失败 (${resp.status}): ${text.slice(0, 300)}`);
  };

  const createParams = async () => {
    setErr("");
    setMsg("");
    if (node.id === "local" && node.platform === "darwin") {
      onGuideConnect();
      return;
    }
    const resp = await fetch(`/api/nodes/${encodeURIComponent(node.id)}/params/init`, { method: "POST" });
    if (resp.ok) {
      await load();
      setMsg("已初始化参数文件");
    } else {
      const text = await resp.text();
      if (node.id === "local") onGuideConnect();
      else setErr(`初始化失败 (${resp.status}): ${text.slice(0, 240)}`);
    }
  };

  if (loading) {
    return <div style={{ padding: 20, color: "#8c96ab" }}>加载参数中...</div>;
  }

  if (!configured) {
    return (
      <div style={{ padding: 24, display: "flex", flexDirection: "column", alignItems: "center", justifyContent: "center", gap: 12, flex: 1, minHeight: 0 }}>
        <div style={{ fontSize: 15, fontWeight: 600 }}>无参数（当前设备不是已配置机器人）</div>
        {err && <div className="err-text">{err}</div>}
        <button type="button" onClick={createParams}>
          《创建机器人参数》
        </button>
      </div>
    );
  }

  return (
    <div style={{ padding: 12, display: "flex", flexDirection: "column", gap: 8, flex: 1, minHeight: 0, overflow: "hidden" }}>
      <div style={{ display: "flex", alignItems: "center", gap: 8, flexShrink: 0 }}>
        <span style={{ fontSize: 12, color: "#8c96ab", flex: 1, overflow: "hidden", textOverflow: "ellipsis", whiteSpace: "nowrap" }}>
          {path}
        </span>
        <button type="button" className="ghost" onClick={load}>
          重新加载
        </button>
        <button type="button" className="ghost" onClick={validate}>
          校验
        </button>
        <button type="button" onClick={save}>
          校验并保存
        </button>
      </div>
      {msg && <div style={{ color: "#22c55e", fontSize: 12, flexShrink: 0 }}>{msg}</div>}
      {err && <div className="err-text" style={{ fontSize: 12, flexShrink: 0 }}>{err}</div>}
      <textarea
        value={content}
        onChange={(e) => setContent(e.target.value)}
        spellCheck={false}
        style={{
          flex: 1,
          minHeight: 0,
          overflow: "auto",
          background: "#161b24",
          color: "#e8eef8",
          border: "1px solid #2c3545",
          borderRadius: 6,
          padding: 10,
          fontFamily: "monospace",
          fontSize: 12,
          lineHeight: 1.45,
          resize: "none",
        }}
      />
    </div>
  );
}
