export type NodeInfo = {
  id: string;
  name: string;
  host: string;
  api_port: number;
  ws_port: number;
  online: boolean;
  source: string;
  platform?: string;
  saved_id?: string;
};

type Props = {
  nodes: NodeInfo[];
  selectedId: string;
  onSelect: (id: string) => void;
  onOpenAdd: () => void;
  onDeleteSaved: (savedId: string) => void;
};

export function NodeSidebar({ nodes, selectedId, onSelect, onOpenAdd, onDeleteSaved }: Props) {
  return (
    <aside
      style={{
        width: 210,
        borderRight: "1px solid #262c3a",
        padding: 12,
        display: "flex",
        flexDirection: "column",
        gap: 8,
        background: "#12151d",
        flexShrink: 0,
        overflowY: "auto",
      }}
    >
      <div style={{ display: "flex", alignItems: "center", justifyContent: "space-between", marginBottom: 4 }}>
        <span style={{ fontSize: 12, color: "#8c96ab", fontWeight: 600 }}>设备列表</span>
        <button type="button" className="ghost" onClick={onOpenAdd} style={{ fontSize: 12, padding: "2px 8px" }}>
          + 添加 IP
        </button>
      </div>
      {nodes.map((n) => {
        const active = n.id === selectedId;
        return (
          <div
            key={n.id}
            onClick={() => onSelect(n.id)}
            style={{
              padding: "8px 10px",
              borderRadius: 6,
              cursor: "pointer",
              background: active ? "#1d2a44" : "transparent",
              border: active ? "1px solid #3b6ef6" : "1px solid transparent",
              display: "flex",
              alignItems: "center",
              justifyContent: "space-between",
              gap: 6,
            }}
          >
            <div style={{ minWidth: 0 }}>
              <div style={{ fontSize: 13, fontWeight: 600, color: "#e8eef8", display: "flex", alignItems: "center", gap: 6 }}>
                <span
                  style={{
                    width: 7,
                    height: 7,
                    borderRadius: "50%",
                    background: n.online ? "#22c55e" : "#64748b",
                    display: "inline-block",
                    flexShrink: 0,
                  }}
                />
                <span style={{ overflow: "hidden", textOverflow: "ellipsis", whiteSpace: "nowrap" }}>
                  {n.id === "local" ? `${n.name} (本机)` : n.name}
                </span>
              </div>
              <div style={{ fontSize: 11, color: "#8c96ab", marginTop: 2 }}>{n.host}</div>
            </div>
            {n.saved_id && (
              <button
                type="button"
                className="ghost danger"
                style={{ fontSize: 11, padding: "2px 6px" }}
                onClick={(e) => {
                  e.stopPropagation();
                  onDeleteSaved(n.saved_id!);
                }}
              >
                删
              </button>
            )}
          </div>
        );
      })}
    </aside>
  );
}
