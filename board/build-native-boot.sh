#!/usr/bin/env bash
set -euo pipefail
r=$(cd "$(dirname "$0")/../.." && pwd)
cd "$r"
export MEIZU21_TEST_VERSION=${MEIZU21_TEST_VERSION:-20}
export PATH="/usr/lib/llvm-18/bin:$PATH"
o="$r/build/native-v$MEIZU21_TEST_VERSION"
export MEIZU21_CPUS=${MEIZU21_CPUS:-8}
python3 prepare-stock-io.py
python3 native/meizu21/prepare-native-payload.py
flags=(-DMEIZU21_NATIVE_DARWINBOOT=1 -DMEIZU21_BRINGUP=1 -DMEIZU21_SYSTEM_ROOT=1 -DMEIZU21_HIGHMEM=1
 -DMEIZU21_UFS_WAKE=1 -DMEIZU21_STORAGE_CLOCK_POLICY=1 -DMEIZU21_CLOCK_TRACE=1 -DMEIZU21_CLOCK_BSP=1
 -DMEIZU21_CLOCK_MAP=1 -DMEIZU21_NPA_ULOG=1 -DMEIZU21_XBL_DT=1 -DMEIZU21_SCM_CHIPINFO=1
 -DMEIZU21_XBL_HANDOFF=1 -DMEIZU21_SHM_BRIDGE=1)
cmdline="cpus=$MEIZU21_CPUS meizu21_smp=1 meizu21_smp_probe=1 meizu_gpu_tables=1 -v debug=0x100 rd=md0 serial=0 meizu_goodix=1 meizu_keys=1 meizu21_touch_probe=1 sweetfb_hz=${MEIZU21_FB_HZ:-60} sweetfb_noconsole=1 unentitled_ios_sim_launch=1"
if [[ "$MEIZU21_TEST_VERSION" == 21 ]]; then
 flags+=(-DMEIZU21_NATIVE_UFS_ROOT=1)
 cmdline+=' rootrw=1 meizu21_native_root=1 meizu_hfs_debug_mount=1'
elif [[ "$MEIZU21_TEST_VERSION" == 22 ]]; then
 flags+=(-DMEIZU21_NATIVE_APFS_ROOT=1)
 cmdline+=' meizu_ui_compat=1 rootrw=0 meizu21_native_root=1 meizu_native_apfs=1 apfs_cheap=0'
fi
if [[ "${MEIZU21_HARDWARE_DIAG:-0}" == 1 ]]; then
 flags+=(-DMEIZU21_HARDWARE_DIAG=1)
 cmdline="cpus=$MEIZU21_CPUS meizu21_smp=1 meizu_hardware_diag=1 meizu_gpu_tables=1 -v debug=0x100 rd=md0 serial=0 meizu_goodix=0 meizu_keys=1 sweetfb_hz=60 sweetfb_noconsole=0"
fi
cmdline+=" meizu21_epoch=$(date +%s)"
if [[ "${MEIZU21_RELEASE:-0}" == 1 ]]; then cmdline+=' meizu_release=1'; fi
if [ -n "${MEIZU21_GPU_BOOT_LEVEL:-}" ]; then cmdline+=" meizu_gpu_boot_level=${MEIZU21_GPU_BOOT_LEVEL}"; fi
if [ -n "${MEIZU21_GPU_COHERENT:-}" ]; then cmdline+=" meizu_gpu_coherent=${MEIZU21_GPU_COHERENT}"; fi
if [ -n "${MEIZU21_BATTERY_PROBE:-}" ]; then cmdline+=" meizu21_battery_probe=${MEIZU21_BATTERY_PROBE}"; fi
if [ "${MEIZU21_DVFS:-0}" != 0 ]; then cmdline+=" meizu21_dvfs=${MEIZU21_DVFS}"; fi
[[ "${MEIZU21_RELEASE:-0}" == 1 ]] || cmdline+=" meizu_build=${MEIZU21_BUILD_LABEL:-native}"
if [[ "${MEIZU21_ALL_RAM:-0}" == 1 ]]; then cmdline+=' meizu_all_ram=1'; fi
if [[ "${MEIZU21_RAM_BS:-0}" == 1 ]]; then cmdline+=' meizu_ram_bs=1'; fi
if [[ "${MEIZU21_RAM_HI:-0}" == 1 ]]; then cmdline+=' meizu_ram_hi=1'; fi
if [[ "${MEIZU21_ZAP_RESERVE:-0}" == 1 ]]; then cmdline+=' meizu_zap_reserve=1'; fi
if [[ "${MEIZU21_NATIVE_GPU:-0}" == 1 ]]; then
 cmdline+=' meizu_gpu_prepare=1 meizu21_fb_gpu_sync=1 meizu21_fb_gpu_cache=1'
 cmdline+=" ${MEIZU21_FB_ARGS:-}"
 if [[ "${MEIZU21_GMU_START:-0}" =~ ^[12345]$ ]]; then cmdline+=" meizu_gmu_start=${MEIZU21_GMU_START}"; fi
 if [[ "${MEIZU21_GMU_START:-0}" == 5 ]]; then cmdline+=' sweetscan=-'; fi
if (( ${#cmdline} > 600 )); then echo "command line too long: ${#cmdline} chars (limit 607, safe 600)" >&2; exit 1; fi
fi
clang-18 --target=aarch64-unknown-windows "${flags[@]}" \
 -ffreestanding -fno-builtin -fno-stack-protector -fshort-wchar -mgeneral-regs-only -O1 \
 -Wall -Wextra -Wno-unused-parameter -I "$r/sources/hakios-reference/xnuloader" -I "$r" -I "$o" \
 -I "$r/native/meizu21/components" -c "$o/board-bootstrap.c" -o "$o/loader.obj" 2> "$o/bootstrap-build.log"
lld-link /subsystem:efi_application /entry:efi_main /nodefaultlib /opt:ref /base:0xA8000000 \
 "/out:$o/Meizu21XnuLoader.efi" "$o/loader.obj"
cp "$r/build/native-migration/meizu21-native-kernel.macho" "$o/meizu21-kernel.macho"
python3 sources/hakios-reference/xnuloader/mkpayload.py --kernel-version UniXNU-native-Darwin22.6.0 \
 -o "$o/payload.bin" "kernel=$o/meizu21-kernel.macho" \
 "native.loader=$r/build/native-migration/DarwinBoot.efi" "native.adt=$o/phone.adt" "ramdisk=$o/root.packed" \
 --cmdline "$cmdline"
cp "$o/Meizu21XnuLoader.efi" sources/uefi-meizu21-native/Platforms/Meizu/meizu21Pkg/Binaries/Meizu21XnuLoader.efi
MEIZU21_XNU_BRINGUP=1 python3 build-menu-firmware.py
python3 package-xnu-test.py
