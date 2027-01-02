import {
  useCallback,
  useEffect,
  useMemo,
  useRef,
  useState,
  type MutableRefObject,
} from "react";
import { getJson, postJson } from "../api";
import type { PlotSample } from "./types";

type ParamType = "bool" | "int" | "float" | "string";

type ParamItem = {
  key: string;
  value: boolean | number | string;
  type: ParamType;
  comment?: string;
  custom?: boolean;
  live?: boolean;
};

type ParamsResp = {
  ok: boolean;
  robot?: string;
  source?: string;
  path?: string;
  params: Array<{
    key: string;
    value: boolean | number | string;
    type: ParamType;
    comment?: string;
  }>;
};

type TreeNode = {
  name: string;
  path: string;
  children: Map<string, TreeNode>;
  item?: ParamItem;
};

type Props = {
  instBase: string;
  selected: string;
  liveFields?: string[];
  seriesRef?: MutableRefObject<Record<string, PlotSample[]>>;
};

function inferType(val: boolean | number | string): ParamType {
  if (typeof val === "boolean") return "bool";
  if (typeof val === "number") return Number.isInteger(val) ? "int" : "float";
  return "string";
}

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

function parseScalar(raw: string): boolean | number | string {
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

function formatVal(val: boolean | number | string, type: ParamType): string {
  if (typeof val === "boolean") return val ? "true" : "false";
  if (typeof val === "number") {
    if (!Number.isFinite(val)) return String(val);
    if (type === "int") return String(Math.trunc(val));
    if (Math.abs(val) !== 0 && (Math.abs(val) < 1e-4 || Math.abs(val) >= 1e6)) {
      return val.toExponential(3);
    }
    return Number(val.toPrecision(6)).toString();
  }
  return val;
}

function typeLabel(t: ParamType): string {
  return t === "string" ? "str" : t;
}

function watchStorageKey(selected: string): string {
  return `omniscope:hottune:watch:${selected || "_"}`;
}

function loadCustomWatch(selected: string): ParamItem[] {
  try {
    const raw = localStorage.getItem(watchStorageKey(selected));
    if (!raw) return [];
    const parsed = JSON.parse(raw);
    if (!Array.isArray(parsed)) return [];
    return parsed
      .filter((x) => x && typeof x.key === "string" && x.key.trim())
      .map((x) => ({
        key: String(x.key).trim(),
        value: x.value ?? 0,
        type: (x.type as ParamType) || inferType(x.value ?? 0),
        custom: true,
      }));
  } catch {
    return [];
  }
}

function saveCustomWatch(selected: string, items: ParamItem[]) {
  try {
    const slim = items.map((i) => ({ key: i.key, value: i.value, type: i.type }));
    localStorage.setItem(watchStorageKey(selected), JSON.stringify(slim));
  } catch {
    /* ignore */
  }
}

function buildTree(items: ParamItem[]): TreeNode {
  const root: TreeNode = { name: "", path: "", children: new Map() };
  for (const item of items) {
    const parts = item.key.split(".").filter(Boolean);
    if (parts.length === 0) continue;
    let cur = root;
    let acc = "";
    for (let i = 0; i < parts.length; i++) {
      const part = parts[i];
      acc = acc ? `${acc}.${part}` : part;
      let next = cur.children.get(part);
      if (!next) {
        next = { name: part, path: acc, children: new Map() };
        cur.children.set(part, next);
      }
      cur = next;
    }
    cur.item = item;
  }
  return root;
}

function collectGroupPaths(node: TreeNode, out: Set<string>) {
  for (const child of node.children.values()) {
    if (child.children.size > 0) {
      out.add(child.path);
      collectGroupPaths(child, out);
    }
  }
}

function countLeaves(node: TreeNode): number {
  let n = node.item ? 1 : 0;
  for (const child of node.children.values()) n += countLeaves(child);
  return n;
}

export function HotTunePane({ instBase, selected, liveFields = [], seriesRef }: Props) {
  const [serverParams, setServerParams] = useState<ParamItem[]>([]);
  const [customWatch, setCustomWatch] = useState<ParamItem[]>(() => loadCustomWatch(selected));
  const [liveValues, setLiveValues] = useState<Record<string, number>>({});
  const [source, setSource] = useState<string>("none");
  const [filter, setFilter] = useState("");
  const [loading, setLoading] = useState(false);
  const [expanded, setExpanded] = useState<Set<string>>(() => new Set());
  const [editingKey, setEditingKey] = useState<string | null>(null);
  const [editDraft, setEditDraft] = useState("");
  const [flash, setFlash] = useState<Record<string, "ok" | "err">>({});
  const [addExpr, setAddExpr] = useState("");
  const [status, setStatus] = useState<{ ok: boolean; text: string } | null>(null);

  const editInputRef = useRef<HTMLInputElement | null>(null);
  const flashTimers = useRef<Record<string, number>>({});
  const statusTimer = useRef<number | null>(null);
  const initializedExpand = useRef(false);

  // Reload custom watch list when selected robot changes
  useEffect(() => {
    setCustomWatch(loadCustomWatch(selected));
    initializedExpand.current = false;
  }, [selected]);

  const showStatus = useCallback((ok: boolean, text: string) => {
    setStatus({ ok, text });
    if (statusTimer.current) window.clearTimeout(statusTimer.current);
    statusTimer.current = window.setTimeout(() => setStatus(null), 3500);
  }, []);

  const triggerFlash = useCallback((key: string, kind: "ok" | "err") => {
    setFlash((prev) => ({ ...prev, [key]: kind }));
    if (flashTimers.current[key]) window.clearTimeout(flashTimers.current[key]);
    flashTimers.current[key] = window.setTimeout(() => {
      setFlash((prev) => {
        if (!(key in prev)) return prev;
        const next = { ...prev };
        delete next[key];
        return next;
      });
    }, 650);
  }, []);

  useEffect(() => {
    return () => {
      Object.values(flashTimers.current).forEach((id) => window.clearTimeout(id));
      if (statusTimer.current) window.clearTimeout(statusTimer.current);
    };
  }, []);

  const load = useCallback(async () => {
    if (!selected) return;
    setLoading(true);
    try {
      const resp = await getJson<ParamsResp>(`${instBase}/params`);
      setSource(resp.source || "none");
      const list: ParamItem[] = (resp.params || []).map((p) => ({
        key: p.key,
        value: p.value,
        type: p.type,
        comment: p.comment,
        custom: false,
      }));
      setServerParams(list);
      if (!initializedExpand.current && list.length > 0) {
        const top = new Set<string>();
        for (const p of list) {
          const dot = p.key.indexOf(".");
          if (dot > 0) top.add(p.key.slice(0, dot));
        }
        if (top.size <= 3) setExpanded(top);
        initializedExpand.current = true;
      }
    } catch (e) {
      showStatus(false, `加载失败: ${String(e)}`);
    } finally {
      setLoading(false);
    }
  }, [instBase, selected, showStatus]);

  useEffect(() => {
    void load();
  }, [load]);

  // Sync live telemetry values for all plot keys every 250ms
  useEffect(() => {
    if (!seriesRef) return;
    const sync = () => {
      const s = seriesRef.current;
      if (!s) return;
      const next: Record<string, number> = {};
      for (const [k, pts] of Object.entries(s)) {
        if (pts && pts.length > 0) {
          next[k] = pts[pts.length - 1].y;
        }
      }
      setLiveValues((prev) => {
        const prevKeys = Object.keys(prev);
        const nextKeys = Object.keys(next);
        if (
          prevKeys.length === nextKeys.length &&
          nextKeys.every((k) => prev[k] === next[k])
        ) {
          return prev;
        }
        return next;
      });
    };
    sync();
    const id = window.setInterval(sync, 250);
    return () => window.clearInterval(id);
  }, [seriesRef]);

  // Auto focus & select when entering inline edit
  useEffect(() => {
    if (editingKey && editInputRef.current) {
      editInputRef.current.focus();
      editInputRef.current.select();
    }
  }, [editingKey]);

  const mergedItems = useMemo(() => {
    const map = new Map<string, ParamItem>();
    for (const p of serverParams) {
      map.set(p.key, { ...p, live: p.key in liveValues });
    }
    for (const cw of customWatch) {
      if (!map.has(cw.key)) {
        const hasLive = cw.key in liveValues;
        map.set(cw.key, {
          ...cw,
          value: hasLive ? liveValues[cw.key] : cw.value,
          live: hasLive,
        });
      }
    }
    for (const k of liveFields) {
      if (!map.has(k)) {
        map.set(k, {
          key: k,
          value: k in liveValues ? liveValues[k] : 0,
          type: "float",
          live: true,
          custom: false,
        });
      }
    }
    for (const [k, v] of Object.entries(liveValues)) {
      if (!map.has(k)) {
        map.set(k, {
          key: k,
          value: v,
          type: "float",
          live: true,
          custom: false,
        });
      }
    }
    return Array.from(map.values());
  }, [serverParams, customWatch, liveFields, liveValues]);

  const filteredItems = useMemo(() => {
    const q = filter.trim().toLowerCase();
    if (!q) return mergedItems;
    return mergedItems.filter(
      (p) =>
        p.key.toLowerCase().includes(q) ||
        (p.comment || "").toLowerCase().includes(q)
    );
  }, [mergedItems, filter]);

  const tree = useMemo(() => buildTree(filteredItems), [filteredItems]);
  const allGroupPaths = useMemo(() => {
    const s = new Set<string>();
    collectGroupPaths(tree, s);
    return s;
  }, [tree]);

  // Auto-expand all groups once when items first arrive
  useEffect(() => {
    if (!initializedExpand.current && allGroupPaths.size > 0) {
      setExpanded(new Set(allGroupPaths));
      initializedExpand.current = true;
    }
  }, [allGroupPaths]);

  const isFiltering = filter.trim().length > 0;

  const sendParam = useCallback(
    async (key: string, value: boolean | number | string) => {
      if (!selected) return;
      try {
        await postJson(`${instBase}/param`, { param: key, value });
        const nextType = inferType(value);
        setServerParams((prev) =>
          prev.map((p) => (p.key === key ? { ...p, value, type: p.type || nextType } : p))
        );
        setCustomWatch((prev) => {
          const idx = prev.findIndex((p) => p.key === key);
          if (idx === -1) return prev;
          const next = prev.slice();
          next[idx] = { ...next[idx], value, type: nextType };
          saveCustomWatch(selected, next);
          return next;
        });
        triggerFlash(key, "ok");
        showStatus(true, `${key} = ${String(value)}`);
      } catch (e) {
        triggerFlash(key, "err");
        showStatus(false, `${key}: ${String(e)}`);
      }
    },
    [instBase, selected, showStatus, triggerFlash]
  );

  const commitEdit = useCallback(
    (item: ParamItem, raw: string) => {
      setEditingKey(null);
      const trimmed = raw.trim();
      if (!trimmed && item.type !== "string") return;
      let nextVal: boolean | number | string;
      if (item.type === "string") {
        nextVal = raw;
      } else if (item.type === "int") {
        const n = parseInt(trimmed, 10);
        if (!Number.isFinite(n)) {
          showStatus(false, `${item.key}: 无效整数 "${raw}"`);
          triggerFlash(item.key, "err");
          return;
        }
        nextVal = n;
      } else if (item.type === "float") {
        const n = Number(trimmed);
        if (!Number.isFinite(n)) {
          showStatus(false, `${item.key}: 无效数值 "${raw}"`);
          triggerFlash(item.key, "err");
          return;
        }
        nextVal = n;
      } else {
        nextVal = parseScalar(trimmed);
      }
      if (nextVal !== item.value) {
        void sendParam(item.key, nextVal);
      }
    },
    [sendParam, showStatus, triggerFlash]
  );

  const stepItem = useCallback(
    (item: ParamItem, dir: 1 | -1, mult = 1) => {
      if (!selected || item.type === "bool" || item.type === "string") return;
      const step = inferStep(item) * mult;
      const cur = Number(item.value) || 0;
      const next =
        item.type === "int"
          ? Math.round(cur + dir * step)
          : Number((cur + dir * step).toPrecision(8));
      void sendParam(item.key, next);
    },
    [selected, sendParam]
  );

  const removeCustom = useCallback(
    (key: string) => {
      setCustomWatch((prev) => {
        const next = prev.filter((p) => p.key !== key);
        saveCustomWatch(selected, next);
        return next;
      });
    },
    [selected]
  );

  const handleAdd = useCallback(() => {
    const raw = addExpr.trim();
    if (!raw) return;
    const eq = raw.indexOf("=");
    const key = (eq >= 0 ? raw.slice(0, eq) : raw).trim();
    if (!key) return;
    const hasVal = eq >= 0;
    const val = hasVal ? parseScalar(raw.slice(eq + 1)) : 0;
    const type = hasVal
      ? inferType(val)
      : liveFields.includes(key)
        ? "float"
        : "float";

    const existsInServer = serverParams.some((p) => p.key === key);
    if (!existsInServer) {
      setCustomWatch((prev) => {
        const existing = prev.find((p) => p.key === key);
        const next = existing
          ? hasVal
            ? prev.map((p) => (p.key === key ? { ...p, value: val, type } : p))
            : prev
          : [...prev, { key, value: val, type, custom: true }];
        saveCustomWatch(selected, next);
        return next;
      });
    }
    if (hasVal && selected) {
      void sendParam(key, val);
    }
    setAddExpr("");
  }, [addExpr, liveFields, selected, sendParam, serverParams]);

  const toggleGroup = useCallback((path: string) => {
    setExpanded((prev) => {
      const next = new Set(prev);
      if (next.has(path)) next.delete(path);
      else next.add(path);
      return next;
    });
  }, []);

  const rows: Array<
    | { kind: "group"; node: TreeNode; depth: number; open: boolean; count: number }
    | { kind: "leaf"; node: TreeNode; item: ParamItem; depth: number }
  > = [];

  const walk = (node: TreeNode, depth: number) => {
    const entries = Array.from(node.children.values()).sort((a, b) => {
      const ag = a.children.size > 0 && !a.item ? 0 : 1;
      const bg = b.children.size > 0 && !b.item ? 0 : 1;
      if (ag !== bg) return ag - bg;
      return a.name.localeCompare(b.name);
    });
    for (const child of entries) {
      const isGroup = child.children.size > 0;
      if (isGroup && !child.item) {
        const open = isFiltering || expanded.has(child.path);
        rows.push({ kind: "group", node: child, depth, open, count: countLeaves(child) });
        if (open) walk(child, depth + 1);
      } else if (child.item && !isGroup) {
        rows.push({ kind: "leaf", node: child, item: child.item, depth });
      } else if (child.item && isGroup) {
        const open = isFiltering || expanded.has(child.path);
        rows.push({ kind: "leaf", node: child, item: child.item, depth });
        if (open) walk(child, depth + 1);
      }
    }
  };
  walk(tree, 0);

  const hasLive = liveFields.length > 0 || Object.keys(liveValues).length > 0;
  const sourceBadge =
    source === "stayon"
      ? "stayon"
      : source === "local"
        ? "local"
        : hasLive
          ? "live"
          : "watch";

  return (
    <div className="ht-root">
      <div className="ht-bar">
        <input
          className="ht-filter"
          value={filter}
          onChange={(e) => setFilter(e.target.value)}
          placeholder="过滤参数名 / 注释..."
          aria-label="过滤参数"
        />
        <button
          type="button"
          className="ghost ht-btn"
          title="展开全部"
          onClick={() => setExpanded(new Set(allGroupPaths))}
        >
          展开
        </button>
        <button
          type="button"
          className="ghost ht-btn"
          title="折叠全部"
          onClick={() => setExpanded(new Set())}
        >
          折叠
        </button>
        <button
          type="button"
          className="ghost ht-btn"
          disabled={!selected || loading}
          onClick={() => void load()}
        >
          刷新
        </button>
        <span className="pill ht-badge">{sourceBadge}</span>
        {!selected && <span className="pill error ht-badge">未选车辆</span>}
        {status && (
          <span
            className={`pill ht-status ${status.ok ? "ok" : "error"}`}
            title={status.text}
          >
            {status.text}
          </span>
        )}
      </div>

      <div className="ht-table-wrap">
        <div className="ht-head">
          <div className="ht-col-name">Name</div>
          <div className="ht-col-val">Value</div>
          <div className="ht-col-type">Type</div>
          <div className="ht-col-comment">Comment</div>
        </div>

        <div className="ht-body">
          {rows.map((row) => {
            if (row.kind === "group") {
              return (
                <div
                  key={`g:${row.node.path}`}
                  className="ht-row ht-group-row"
                  onClick={() => toggleGroup(row.node.path)}
                >
                  <div
                    className="ht-col-name"
                    style={{ paddingLeft: 8 + row.depth * 14 }}
                  >
                    <span className="ht-caret">{row.open ? "▾" : "▸"}</span>
                    <span className="mono ht-group-name">{row.node.name}</span>
                  </div>
                  <div className="ht-col-val mono ht-muted">{`{${row.count}}`}</div>
                  <div className="ht-col-type mono ht-type-struct">struct</div>
                  <div className="ht-col-comment" />
                </div>
              );
            }

            const { item, depth } = row;
            const isEditing = editingKey === item.key;
            const flashState = flash[item.key];
            const isNumeric = item.type === "int" || item.type === "float";

            return (
              <div
                key={`l:${item.key}`}
                className={`ht-row ht-leaf-row${flashState ? ` ht-flash-${flashState}` : ""}`}
                title={item.comment ? `${item.key} — ${item.comment}` : item.key}
              >
                <div
                  className="ht-col-name"
                  style={{ paddingLeft: 8 + depth * 14 + 14 }}
                >
                  {item.live && <span className="ht-live-dot" title="实时遥测值" />}
                  <span className="mono ht-leaf-name">{row.node.name}</span>
                  {item.custom && (
                    <button
                      type="button"
                      className="ghost ht-remove"
                      title="从 Watch 移除"
                      onClick={(e) => {
                        e.stopPropagation();
                        removeCustom(item.key);
                      }}
                    >
                      ×
                    </button>
                  )}
                </div>

                <div
                  className="ht-col-val mono"
                  onClick={() => {
                    if (!selected || isEditing) return;
                    if (item.type === "bool") {
                      void sendParam(item.key, !item.value);
                    } else {
                      setEditingKey(item.key);
                      setEditDraft(String(item.value));
                    }
                  }}
                >
                  {isEditing ? (
                    <input
                      ref={editInputRef}
                      className="ht-edit-input mono"
                      value={editDraft}
                      onChange={(e) => setEditDraft(e.target.value)}
                      onBlur={() => commitEdit(item, editDraft)}
                      onKeyDown={(e) => {
                        if (e.key === "Enter") {
                          e.preventDefault();
                          commitEdit(item, editDraft);
                        } else if (e.key === "Escape") {
                          e.preventDefault();
                          setEditingKey(null);
                        } else if (isNumeric && (e.key === "ArrowUp" || e.key === "ArrowDown")) {
                          e.preventDefault();
                          const dir = e.key === "ArrowUp" ? 1 : -1;
                          const mult = e.shiftKey ? 10 : 1;
                          const cur = Number(editDraft);
                          const base = Number.isFinite(cur) ? cur : Number(item.value) || 0;
                          const step = inferStep(item) * mult;
                          const next =
                            item.type === "int"
                              ? Math.round(base + dir * step)
                              : Number((base + dir * step).toPrecision(8));
                          setEditDraft(String(next));
                          void sendParam(item.key, next);
                        }
                      }}
                    />
                  ) : (
                    <>
                      <span
                        className={`ht-val-text${item.type === "bool" ? ` ht-bool-${item.value ? "true" : "false"}` : ""}`}
                      >
                        {formatVal(item.value, item.type)}
                      </span>
                      {isNumeric && selected && (
                        <span
                          className="ht-steppers"
                          onClick={(e) => e.stopPropagation()}
                        >
                          <button
                            type="button"
                            className="ghost ht-step"
                            title="减小"
                            onClick={() => stepItem(item, -1)}
                          >
                            −
                          </button>
                          <button
                            type="button"
                            className="ghost ht-step"
                            title="增大"
                            onClick={() => stepItem(item, 1)}
                          >
                            +
                          </button>
                        </span>
                      )}
                    </>
                  )}
                </div>

                <div className={`ht-col-type mono ht-type-${item.type}`}>
                  {typeLabel(item.type)}
                </div>
                <div className="ht-col-comment ht-muted">{item.comment || ""}</div>
              </div>
            );
          })}

          {!loading && mergedItems.length === 0 && !isFiltering && (
            <div className="ht-empty">
              未检测到参数或实时遥测数据。连接车辆后将自动显示全部变量，也可在下方输入参数名（如{" "}
              <code>freq</code> 或 <code>freq=1.5</code>）回车添加。
            </div>
          )}

          <div className="ht-row ht-add-row">
            <div className="ht-col-add">
              <span className="ht-add-plus">+</span>
              <input
                className="ht-add-input mono"
                list="ht-live-fields"
                value={addExpr}
                disabled={!selected}
                onChange={(e) => setAddExpr(e.target.value)}
                placeholder="<输入参数名回车添加，如 freq 或 freq=2.0>"
                onKeyDown={(e) => {
                  if (e.key === "Enter") {
                    e.preventDefault();
                    handleAdd();
                  }
                }}
              />
              <datalist id="ht-live-fields">
                {liveFields.map((f) => (
                  <option key={f} value={f} />
                ))}
              </datalist>
            </div>
          </div>
        </div>
      </div>
    </div>
  );
}
