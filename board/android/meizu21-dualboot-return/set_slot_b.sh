#!/system/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
export PATH=/system/bin:/vendor/bin:/system/xbin:$PATH
LOG=/data/local/tmp/meizu21-dualboot-return.log
SVC="android.hardware.boot.IBootControl/default"

log() {
  echo "$*" >> "$LOG"
  chmod 0644 "$LOG" 2>/dev/null || true
}

SLOT="$(getprop ro.boot.slot_suffix)"
echo "[$(date)] slot=$SLOT boot_completed=$(getprop sys.boot_completed)" > "$LOG"
chmod 0644 "$LOG" 2>/dev/null || true

if [ "$1" != "--force" ] && [ "$SLOT" != "_a" ]; then
  log "Not on slot _a ($SLOT); skipping."
  exit 0
fi

# Wait up to 30s for AIDL IBootControl/default service registration
i=0
while [ "$i" -lt 30 ]; do
  if service check "$SVC" 2>/dev/null | grep -q "found"; then
    break
  fi
  sleep 1
  i=$((i + 1))
done

CHK="$(service check "$SVC" 2>&1)"
log "service check: $CHK"
if ! echo "$CHK" | grep -q "found"; then
  log "ERROR: AIDL $SVC not found."
  exit 1
fi

NUM_OUT="$(service call "$SVC" 3 2>&1)"
log "getNumberSlots(3): $NUM_OUT"

BOOTABLE_OUT="$(service call "$SVC" 6 i32 1 2>&1)"
log "isSlotBootable(6, 1): $BOOTABLE_OUT"
if ! echo "$BOOTABLE_OUT" | grep -Eq '00000000[[:space:]]+00000001'; then
  log "ERROR: Slot 1 (_b) not marked bootable; leaving active slot untouched."
  exit 1
fi

SET_OUT="$(service call "$SVC" 9 i32 1 2>&1)"
log "setActiveBootSlot(9, 1): $SET_OUT"
if ! echo "$SET_OUT" | grep -q '00000000'; then
  log "ERROR: setActiveBootSlot(1) failed."
  exit 1
fi

ACT_OUT="$(service call "$SVC" 1 2>&1)"
log "getActiveBootSlot(1): $ACT_OUT"
if echo "$ACT_OUT" | grep -Eq '00000000[[:space:]]+00000001'; then
  log "SUCCESS: Next boot active slot verified as 1 (_b)."
  exit 0
fi

log "WARNING: Unexpected getActiveBootSlot response after setActiveBootSlot(1)."
exit 1
