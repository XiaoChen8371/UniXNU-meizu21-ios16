#!/system/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
MODDIR=${0%/*}
echo "Switching next boot active slot to _b (Dual-Boot Menu)..."
if sh "$MODDIR/set_slot_b.sh" --force; then
  echo "Done! Next reboot will open the Graphical Dual-Boot Menu."
  cat /data/local/tmp/meizu21-dualboot-return.log 2>/dev/null
  exit 0
else
  echo "Failed to switch slot via AIDL IBootControl."
  cat /data/local/tmp/meizu21-dualboot-return.log 2>/dev/null
  exit 1
fi
