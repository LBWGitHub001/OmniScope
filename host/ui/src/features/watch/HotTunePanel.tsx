import { useCallback, useEffect, useMemo, useState } from "react";
import { getJson, postJson } from "../../shared/api";

type ParamItem = {
  key: string;
  value: boolean | number | string;
  type: "bool" | "int" | "float" | "string";
  comment?: string;
};

type ParamsResp = {
  ok: boolean;
  robot?: string;
  source?: string;
  path?: string;
  params: ParamItem[];
};

type Props = {
  instBase: string;
  selected: string;
  onClose: () => void;
};

function inferStep(item: ParamItem): number {
  if (item.type === "int") return 1;
  const v = Math.abs(Number(item.value) || 0);
  if (v === 0) return 0.1;
  if (v < 0.001) return 1e-4;
  if (v < 0.01) return 0.001;
  if (v < 0.1) return 0.01;
  if (v < 10) return 0.1;
  return 1;
}

function parseManualValue(raw: string): boolean | number | string {
  const s = raw.trim();
  if (s === "true" || s === "True" || s === "TRUE") return true;
  if (s === "false" || s === "False" || s === "FALSE") return false;
  if (/^[+-]?\d+$/.test(s)) return parseInt(s, 10);
  if (/^[+-]?(?:\d+\.\d*|\.\d+|\d+[eE][+-]?\d+|\d+\.\d*[eE][+-]?\d+)$/.test(s)) {
    const n = Number(s);
    if (Number.isFinite(n)) return n;
  }
  return s;
}

export function HotTunePanel({ instBase, selected, onClose }: Props) {
  const [params, setParams] = useState<ParamItem[]>([]);
  const [drafts, setDrafts] = useState<Record<string, string>>({});
  const [source, setSource] = useState<string>("none");
  const [filter, setFilter] = useState("");
  const [loading, setLoading] = useState(false);
  const [manualKey, setManualKey] = useState("");
  const [manualVal, setManualVal] = useState("");
  const [status, setStatus] = useState<{ ok: boolean; text: string } | null>(null);

  const load = useCallback(async () => {
    if (!selected) return;
    setLoading(true);
    try {
      const resp = await getJson<ParamsResp>(`${instBase}/params`);
      setSource(resp.source || "none");
      const list = resp.params || [];
      setParams(list);
      const nextDrafts: Record<string, string> = {};
      for (const item of list) {
        nextDrafts[item.key] = String(item.value);
      }
      setDrafts(nextDrafts);
    } catch (e) {
      setStatus({ ok: false, text: `加载参数失败: ${String(e)}` });
    } finally {
      setLoading(false);
    }
  }, [instBase, selected]);

  useEffect(() => {
    load();
  }, [load]);

  const sendParam = useCallback(
    async (key: string, value: boolean | number | string) => {
      setStatus(null);
      try {
        await postJson(`${instBase}/param`, { param: key, value });
        setParams((prev) =>
          prev.map((p) => (p.key === key ? { ...p, value } : p))
        );
        setDrafts((prev) => ({ ...prev, [key]: String(value) }));
        setStatus({ ok: true, text: `已下发 ${key} = ${String(value)}` });
      } catch (e) {
        setStatus({ ok: false, text: `下发失败 (${key}): ${String(e)}` });
      }
    },
    [instBase]
  );

  const filtered = useMemo(() => {
    const q = filter.trim().toLowerCase();
    if (!q) return params;
    return params.filter(
      (p) =>
        p.key.toLowerCase().includes(q) ||
        (p.comment || "").toLowerCase().includes(q)
    );
  }, [params, filter]);

  const sendNumericDraft = (item: ParamItem, raw: string) => {
    const num = item.type === "int" ? parseInt(raw, 10) : Number(raw);
    if (!Number.isFinite(num)) {
      setStatus({ ok: false, text: `${item.key}: 无效数值 "${raw}"` });
      return;
    }
    void sendParam(item.key, num);
  };

  return (
    <aside
      style={{
        width: 340,
        borderLeft: "1px solid #262c3a",
        background: "#12151d",
        display: "flex",
        flexDirection: "column",
        flexShrink: 0,
        minHeight: 0,
        overflow: "hidden",
      }}
    >
      <div
        style={{
          padding: "8px 10px",
          borderBottom: "1px solid #262c3a",
          display: "flex",
          alignItems: "center",
          gap: 6,
          flexShrink: 0,
        }}
      >
        <strong style={{ fontSize: 13, flex: 1 }}>热调参</strong>
        <span style={{ fontSize: 11, color: "#8c96ab" }}>
          {source === "stayon" ? "stayon" : source === "local" ? "local" : "手动"}
        </span>
        <button type="button" className="ghost" style={{ padding: "2px 6px", fontSize: 11 }} onClick={load}>
          刷新
        </button>
        <button type="button" className="ghost" style={{ padding: "2px 6px", fontSize: 11 }} onClick={onClose}>
          关闭
        </button>
      </div>

      <div style={{ padding: "6px 10px", borderBottom: "1px solid #1e2432", fontSize: 11, color: "#8c96ab", flexShrink: 0 }}>
        车端内存即时生效，500ms 后自动防抖持久化写回。
      </div>

      <div style={{ padding: "8px 10px", borderBottom: "1px solid #262c3a", display: "flex", flexDirection: "column", gap: 6, flexShrink: 0 }}>
        <div style={{ fontSize: 11, color: "#8c96ab" }}>手动下发（无需 stayon）</div>
        <div style={{ display: "flex", gap: 6 }}>
          <input
            value={manualKey}
            onChange={(e) => setManualKey(e.target.value)}
            placeholder="key (如 ekf.q_yaw_acc_var)"
            style={{ flex: 1, minWidth: 0, fontSize: 12 }}
          />
          <input
            value={manualVal}
            onChange={(e) => setManualVal(e.target.value)}
            placeholder="值"
            style={{ width: 76, fontSize: 12 }}
            onKeyDown={(e) => {
              if (e.key === "Enter" && manualKey.trim()) {
                void sendParam(manualKey.trim(), parseManualValue(manualVal));
              }
            }}
          />
          <button
            type="button"
            disabled={!manualKey.trim()}
            style={{ padding: "2px 8px", fontSize: 12 }}
            onClick={() => void sendParam(manualKey.trim(), parseManualValue(manualVal))}
          >
            发
          </button>
        </div>
      </div>

      {status && (
        <div
          style={{
            padding: "6px 10px",
            fontSize: 11,
            color: status.ok ? "#22c55e" : "#f87171",
            borderBottom: "1px solid #1e2432",
            wordBreak: "break-all",
            flexShrink: 0,
          }}
        >
          {status.text}
        </div>
      )}

      <div style={{ padding: "6px 10px", borderBottom: "1px solid #1e2432", flexShrink: 0 }}>
        <input
          value={filter}
          onChange={(e) => setFilter(e.target.value)}
          placeholder="搜索参数名或注释..."
          style={{ width: "100%", fontSize: 12, boxSizing: "border-box" }}
        />
      </div>

      <div style={{ flex: 1, minHeight: 0, overflowY: "auto", padding: "6px 10px", display: "flex", flexDirection: "column", gap: 8 }}>
        {loading && <div style={{ fontSize: 12, color: "#8c96ab" }}>加载中...</div>}
        {!loading && params.length === 0 && (
          <div style={{ fontSize: 12, color: "#8c96ab", lineHeight: 1.5 }}>
            未从 stayon 读取到参数文件，可直接使用上方「手动下发」。
          </div>
        )}
        {filtered.map((item) => {
          const draft = drafts[item.key] ?? String(item.value);
          const step = inferStep(item);
          return (
            <div
              key={item.key}
              style={{
                background: "#161b24",
                border: "1px solid #242b38",
                borderRadius: 6,
                padding: "6px 8px",
                display: "flex",
                flexDirection: "column",
                gap: 4,
              }}
            >
              <div style={{ display: "flex", justifyContent: "space-between", alignItems: "center", gap: 6 }}>
                <span className="mono" style={{ fontSize: 11, color: "#dbe6f7", wordBreak: "break-all" }}>
                  {item.key}
                </span>
                <span style={{ fontSize: 10, color: "#64748b", flexShrink: 0 }}>{item.type}</span>
              </div>
              {item.comment && (
                <div style={{ fontSize: 10, color: "#8c96ab" }}>{item.comment}</div>
              )}
              {item.type === "bool" ? (
                <div>
                  <button
                    type="button"
                    className={item.value ? "" : "ghost"}
                    style={{ fontSize: 11, padding: "2px 10px" }}
                    onClick={() => void sendParam(item.key, !item.value)}
                  >
                    {item.value ? "true (点击关)" : "false (点击开)"}
                  </button>
                </div>
              ) : item.type === "string" ? (
                <div style={{ display: "flex", gap: 4 }}>
                  <input
                    value={draft}
                    onChange={(e) =>
                      setDrafts((prev) => ({ ...prev, [item.key]: e.target.value }))
                    }
                    onKeyDown={(e) => {
                      if (e.key === "Enter") void sendParam(item.key, draft);
                    }}
                    style={{ flex: 1, minWidth: 0, fontSize: 12 }}
                  />
                  <button
                    type="button"
                    className="ghost"
                    style={{ fontSize: 11, padding: "2px 8px" }}
                    onClick={() => void sendParam(item.key, draft)}
                  >
                    发
                  </button>
                </div>
              ) : (
                <div style={{ display: "flex", gap: 4, alignItems: "center" }}>
                  <button
                    type="button"
                    className="ghost"
                    style={{ fontSize: 12, padding: "2px 7px" }}
                    onClick={() => {
                      const cur = Number(draft);
                      const next = Number.isFinite(cur)
                        ? item.type === "int"
                          ? Math.round(cur - step)
                          : Number((cur - step).toPrecision(8))
                        : Number(item.value) - step;
                      void sendParam(item.key, next);
                    }}
                  >
                    -
                  </button>
                  <input
                    value={draft}
                    onChange={(e) =>
                      setDrafts((prev) => ({ ...prev, [item.key]: e.target.value }))
                    }
                    onKeyDown={(e) => {
                      if (e.key === "Enter") sendNumericDraft(item, draft);
                    }}
                    style={{ flex: 1, minWidth: 0, fontSize: 12 }}
                  />
                  <button
                    type="button"
                    className="ghost"
                    style={{ fontSize: 12, padding: "2px 7px" }}
                    onClick={() => {
                      const cur = Number(draft);
                      const next = Number.isFinite(cur)
                        ? item.type === "int"
                          ? Math.round(cur + step)
                          : Number((cur + step).toPrecision(8))
                        : Number(item.value) + step;
                      void sendParam(item.key, next);
                    }}
                  >
                    +
                  </button>
                  <button
                    type="button"
                    className="ghost"
                    style={{ fontSize: 11, padding: "2px 8px" }}
                    onClick={() => sendNumericDraft(item, draft)}
                  >
                    发
                  </button>
                </div>
              )}
            </div>
          );
        })}
      </div>
    </aside>
  );
}
