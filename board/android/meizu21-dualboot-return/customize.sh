#!/system/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
[ -d "$MODPATH" ] || exit 0
for f in set_slot_b.sh service.sh action.sh switch_to_menu.sh; do
  [ -f "$MODPATH/$f" ] && chmod 0755 "$MODPATH/$f"
done
ui_print "- Configuring Android 16 AIDL IBootControl for Dual-Boot Menu..."
if sh "$MODPATH/set_slot_b.sh"; then
  ui_print "- Next boot slot successfully set to _b (Dual-Boot Menu)."
else
  ui_print "- Note: will retry automatically on boot via service.sh."
fi
true
