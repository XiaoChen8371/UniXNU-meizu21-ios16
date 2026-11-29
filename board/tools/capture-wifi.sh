#!/usr/bin/env bash
# Log one existing-kernel Wi-Fi trial; no flashing. Run as sudo on hosts without dialout.
set -euo pipefail
root=$(cd -- "$(dirname -- "$0")/../../.." && pwd)
command_text=${1:-wifi}
port=${2:-/dev/ttyACM0}
seconds=${3:-45}
case "$command_text" in wifi|'wifi '*) ;; *) echo 'Only a wifi trial command is accepted.' >&2; exit 2;; esac
mkdir -p "$root/evidence/wifi"
log="$root/evidence/wifi/trial-$(date +%Y%m%d-%H%M%S).log"
printf 'Command: %s\nPort: %s\nLog: %s\n' "$command_text" "$port" "$log"
# Keep the port open after sending: EOF would otherwise drop the log immediately.
set +e
{ sleep 2; printf '%s\r\n' "$command_text"; sleep "$seconds"; } |
 timeout "$((seconds+4))" socat - "$port",b115200,raw,echo=0 > "$log" 2>&1
rc=$?
set -e
if [[ -n ${SUDO_UID:-} ]]; then chown "$SUDO_UID:${SUDO_GID}" "$log"; fi
rg -a 'WIFI:.*(sleep clock|PMU |QMI DONE|no ready|wlan_mode|cmnos_thread|STOPPED|DONE:|SMMU FAULT|firmware family)' "$log" || true
if [[ $rc != 0 && $rc != 124 ]]; then exit "$rc"; fi
