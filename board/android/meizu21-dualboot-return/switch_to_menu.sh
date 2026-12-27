#!/system/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
MODDIR=${0%/*}
sh "$MODDIR/set_slot_b.sh" --force && exec /system/bin/reboot
