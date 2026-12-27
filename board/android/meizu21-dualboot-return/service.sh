#!/system/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
MODDIR=${0%/*}
i=0
while [ "$(getprop sys.boot_completed)" != "1" ] && [ "$i" -lt 60 ]; do
  sleep 2
  i=$((i + 1))
done
sh "$MODDIR/set_slot_b.sh"
