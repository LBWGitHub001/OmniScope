import { useState } from "react";

type Props = {
  open: boolean;
  onClose: () => void;
  onAdd: (name: string, host: string, apiPort: number, wsPort: number) => Promise<void>;
};

export function AddMachineModal({ open, onClose, onAdd }: Props) {
  const [name, setName] = useState("");
  const [host, setHost] = useState("");
  const [apiPort, setApiPort] = useState("16080");
  const [wsPort, setWsPort] = useState("16081");
  const [err, setErr] = useState("");

  if (!open) return null;

  const submit = async () => {
    setErr("");
    if (!host.trim()) {
      setErr("请输入 IP 或主机名");
      return;
    }
    try {
      await onAdd(name.trim() || host.trim(), host.trim(), Number(apiPort) || 16080, Number(wsPort) || 16081);
      setName("");
      setHost("");
      onClose();
    } catch (e) {
      setErr(String(e));
    }
  };

  return (
    <div
      style={{
        position: "fixed",
        inset: 0,
        background: "rgba(0,0,0,0.55)",
        display: "flex",
        alignItems: "center",
        justifyContent: "center",
        zIndex: 1000,
      }}
      onClick={onClose}
    >
      <div
        style={{
          background: "#171b24",
          border: "1px solid #2c3545",
          borderRadius: 8,
          padding: 20,
          width: 360,
          display: "flex",
          flexDirection: "column",
          gap: 10,
        }}
        onClick={(e) => e.stopPropagation()}
      >
        <h3 style={{ margin: 0, fontSize: 16 }}>添加设备 IP</h3>
        <input placeholder="名称（如 nuc-sentry）" value={name} onChange={(e) => setName(e.target.value)} />
        <input placeholder="IP 地址（如 192.168.1.20）" value={host} onChange={(e) => setHost(e.target.value)} />
        <div style={{ display: "flex", gap: 8 }}>
          <input placeholder="API 端口" value={apiPort} onChange={(e) => setApiPort(e.target.value)} style={{ flex: 1 }} />
          <input placeholder="WS 端口" value={wsPort} onChange={(e) => setWsPort(e.target.value)} style={{ flex: 1 }} />
        </div>
        {err && <div className="err-text">{err}</div>}
        <div style={{ display: "flex", justifyContent: "flex-end", gap: 8, marginTop: 6 }}>
          <button type="button" className="ghost" onClick={onClose}>
            取消
          </button>
          <button type="button" onClick={submit}>
            保存
          </button>
        </div>
      </div>
    </div>
  );
}
