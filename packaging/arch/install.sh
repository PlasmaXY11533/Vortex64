#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

if [[ "${EUID}" -ne 0 ]]; then
    echo "Installing Vortex64 to /usr/local/bin (sudo required)..."
    exec sudo bash "$0" "$@"
fi

install -Dm755 "${SCRIPT_DIR}/vortex64" /usr/local/bin/vortex64
install -Dm755 "${SCRIPT_DIR}/vortex64-cli" /usr/local/bin/vortex64-cli
install -Dm644 "${SCRIPT_DIR}/vortex64.desktop" /usr/share/applications/vortex64.desktop

echo "[OK] Vortex64 installed. Launch 'vortex64' from terminal or your application menu."
