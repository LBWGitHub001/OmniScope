#!/usr/bin/env bash
set -euo pipefail

# OmniScope system CLI installer (no sudo required, project-agnostic).
# Installs a thin launcher into ~/.local/bin/omniscope pointing to this host directory.

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
HOST_DIR="${SCRIPT_DIR}/host"
BIN_DIR="${HOME}/.local/bin"
LAUNCHER="${BIN_DIR}/omniscope"
BINDING_DIR="${HOME}/.config/omniscope"
BINDING_FILE="${BINDING_DIR}/binding.json"

TARGET_PATH=""
TEMPLATE_PATH=""
CHECKER_BIN=""
BACKUP_DIR=""
INSTALL_STAYON=1

while [[ $# -gt 0 ]]; do
  case "$1" in
    --target) TARGET_PATH="${2:-}"; shift 2 ;;
    --template) TEMPLATE_PATH="${2:-}"; shift 2 ;;
    --checker) CHECKER_BIN="${2:-}"; shift 2 ;;
    --backup-dir) BACKUP_DIR="${2:-}"; shift 2 ;;
    --no-stayon) INSTALL_STAYON=0; shift ;;
    -h|--help)
      echo "Usage: ./install.sh [--target <path>] [--template <path>] [--checker <bin>] [--backup-dir <dir>] [--no-stayon]"
      exit 0
      ;;
    *)
      echo "Unknown option: $1" >&2
      exit 2
      ;;
  esac
done

if [[ ! -d "${HOST_DIR}/rdbg" ]]; then
  echo "[install] Error: host directory not found at ${HOST_DIR}" >&2
  exit 1
fi

mkdir -p "${BIN_DIR}"
cat > "${LAUNCHER}" <<EOF
#!/usr/bin/env bash
set -euo pipefail
HOST_DIR="${HOST_DIR}"
. "\${HOST_DIR}/_env.sh"
exec "\${HOST_PY}" -m rdbg "\$@"
EOF
chmod +x "${LAUNCHER}"
echo "[install] Installed launcher: ${LAUNCHER} -> ${HOST_DIR}"

if [[ -n "${TARGET_PATH}" || -n "${TEMPLATE_PATH}" || -n "${CHECKER_BIN}" || -n "${BACKUP_DIR}" ]]; then
  mkdir -p "${BINDING_DIR}"
  python3 - "${BINDING_FILE}" "${TARGET_PATH}" "${TEMPLATE_PATH}" "${CHECKER_BIN}" "${BACKUP_DIR}" <<'PY'
import json, os, sys
path, target, template, checker, backup_dir = sys.argv[1:6]
data = {}
if os.path.exists(path):
    try:
        with open(path, "r", encoding="utf-8") as f:
            data = json.load(f)
    except Exception:
        data = {}
if target:
    data["robot_config_path"] = os.path.expanduser(target)
if template:
    data["template_path"] = os.path.expanduser(template)
if checker:
    data["param_check_bin"] = os.path.expanduser(checker)
if backup_dir:
    data["backup_dir"] = os.path.expanduser(backup_dir)
with open(path, "w", encoding="utf-8") as f:
    json.dump(data, f, indent=2, ensure_ascii=False)
print(f"[install] Updated binding: {path}")
PY
fi

case ":${PATH}:" in
  *":${BIN_DIR}:"*) ;;
  *)
    echo "[install] Note: ${BIN_DIR} is not in PATH. Add this to your shell rc:"
    echo "  export PATH=\"${BIN_DIR}:\$PATH\""
    ;;
esac

if [[ "${INSTALL_STAYON}" -eq 1 ]]; then
  IS_UBUNTU=0
  if [[ "$(uname -s)" == "Linux" && -f /etc/os-release ]]; then
    if grep -qE '^ID=("?)ubuntu\1$' /etc/os-release; then
      IS_UBUNTU=1
    fi
  fi

  if [[ "${IS_UBUNTU}" -eq 1 && -f "${SCRIPT_DIR}/stayon/CMakeLists.txt" ]]; then
    STAYON_SRC="${SCRIPT_DIR}/stayon"
    STAYON_BUILD="${STAYON_SRC}/build"
    echo "[install] Ubuntu detected; building and installing stayon-sliver..."
    cmake -S "${STAYON_SRC}" -B "${STAYON_BUILD}"
    cmake --build "${STAYON_BUILD}" -j"$(nproc)"
    if [[ ${EUID} -ne 0 ]]; then
      sudo cmake --install "${STAYON_BUILD}"
    else
      cmake --install "${STAYON_BUILD}"
    fi
    echo "[install] stayon-sliver installed."
  else
    echo "[install] Non-Ubuntu OS detected; skipping stayon installation."
  fi
fi
