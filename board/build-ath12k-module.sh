#!/bin/bash
# Compile the Ath12kWifi module for the Meizu 21 kernel: 125 objects, globals renamed nwk_*, one relocatable ath12k_all.o.
set -euo pipefail
R=$(cd "$(dirname "$0")/../.." && pwd); O=$R/build/ath12k-kobj
python3 "$R/native/meizu21/build-ath12k-objects.py" "$R/sources/Ath12kWifi" "$O"
L=/usr/lib/llvm-18/bin; keep="_nw_wifi_start _nw_wifi_step _nw_wifi_stop _nw_wifi_stats _nw_wifi_set_events _nw_wifi_scan _nw_wifi_bss_count _nw_wifi_bss_get _nw_wifi_connect _nw_wifi_disconnect _nw_wifi_tx _nw_wifi_status_get _nw_wifi_where _nw_wifi_power _nw_wifi_tx_packet _nw_wifi_link_state _nw_wifi_tx_reasons _nw_wifi_buffer_stats_get _nw_wifi_buffer_pool_configure _nw_wifi_buffer_pool_trim _nw_wifi_irq_mode _nw_wifi_irq_pending _nw_wifi_wait_ms _nw_wifi_poll _nw_wifi_control_transport_set _nw_wifi_control_attach _nw_wifi_control_detach _nw_wifi_control_receive _nw_wifi_control_writable _nw_wifi_control_stats_get _nw_wifi_set_platform _nw_control_begin _nw_control_put _nw_control_put_u32 _nw_control_decode _nw_control_get _nw_control_get_u32 _nw_wifi_control_publish _nw_wifi_control_poll _nw_wifi_control_pending"
for o in $(cat "$O/objects.txt"); do $L/llvm-nm -g --defined-only "$o" | awk "NF==3{print \$3}"; done | sort -u > "$O/defined.txt"
for k in $keep; do echo $k; done | sort > "$O/keep.txt"
comm -23 "$O/defined.txt" "$O/keep.txt" | awk "{print \$1\" _nwk\"\$1}" > "$O/rename.txt"
rm -rf "$O/ren"; mkdir "$O/ren"
for o in $(cat "$O/objects.txt"); do $L/llvm-objcopy --redefine-syms="$O/rename.txt" "$o" "$O/ren/$(basename "$o")"; done
"$R/sources/hakios-reference/xnu-deps/host/bin/ld64" -r -arch arm64 -o "$O/ath12k_all.o" "$O"/ren/*.o 2>&1 | grep -v "directory not found" || true
echo "ath12k_all.o: $(stat -c %s "$O/ath12k_all.o") bytes; undefined: $($L/llvm-nm -g --undefined-only "$O/ath12k_all.o" | awk "{print \$NF}" | tr "\n" " ")"
