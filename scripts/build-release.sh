#!/bin/bash
# Release boot image build (D447 state): kernel, DarwinBoot, graphics plugin, Turnip, audio plugin, payload and boot zip.
# Run from an assembled workspace (scripts/assemble.sh); outputs go to build/.
export MEIZU21_RELEASE=1
set -eo pipefail
cd @MEIZU21_ROOT@
L=build/native-gpu
for v in MEIZU21_UI_REGISTRY_PROBE MEIZU21_SYSTEM_LAUNCHD_PLIST MEIZU21_QEMU_HFS_DATA MEIZU21_QEMU_CPUS; do unset $v; done
python3 native/meizu21/apply-desktop-diagnostics.py > /dev/null 2>&1 || true
python3 native/meizu21/gen-haptic-data.py > /dev/null
T0=$SECONDS
kernel_side() {
bash native/meizu21/build-ath12k-module.sh > $L/d447-module.log 2>&1 || { echo MODULE_BUILD_FAILED >&2; exit 1; }
grep -aq "D214 find_bss" build/ath12k-kobj/ath12k_all.o || { echo MODULE_MARKER_MISSING >&2; exit 1; }
touch native/xnu-meizu21/iokit/Kernel/arm/Ath12kModule.c   # the kernel makefile does not track the prebuilt module object; without this the old module stays linked in
echo MODULE_OK
python3 native/meizu21/apply-ram.py > /dev/null
python3 native/meizu21/apply-darwinboot.py > /dev/null
python3 native/meizu21/build-darwinboot.py > $L/d447-darwinboot.log 2>&1 || { echo DARWINBOOT_BUILD_FAILED >&2; tail -20 build/native-migration/darwinboot-build.log >&2; exit 1; }
grep -aq "meizu_ram_bs=1" build/native-migration/DarwinBoot.efi || { echo DARWINBOOT_MARKER_MISSING >&2; exit 1; }
echo DARWINBOOT_OK
(time bash native/meizu21/build-kernel-linux.sh) > $L/d447-kernel.log 2>&1; grep -q "built kernel" $L/d447-kernel.log || { echo KERNEL_BUILD_FAILED >&2; grep -m3 "error:" $L/d447-kernel.log >&2; exit 1; }; echo "KERNEL: $(grep -c "built kernel" $L/d447-kernel.log) $(grep -c "error:" $L/d447-kernel.log) errors"
cp native/xnu-meizu21/BUILD/obj/DEVELOPMENT_ARM64_SWEET/kernel.development.sweet build/native-migration/meizu21-native-kernel.macho
for m in "D214 find_bss" "D217 device tree" "MEIZU CONTIG" "offset" "D223 bpf tap" "D224 slow a80211" "SMP CPU" "D225 mapping into the client" "D227 early retire in use" "MEIZU BENCH" "MEIZU TUNE" "MEIZU MEMMAP" "MEIZU TAP" "D242 gate" "MEIZU BT: D243 stage 1" "D244 RCG" "D246 stage 2 done" "D247 bridge started" "D247 boot start" "D247 gpu-submits" "MEIZU EXIT:" "D292 scanout pitch" "D284 UART at 3000000" "MEIZU21 IRQ top SPI" "MEIZU21 UKBT" "MEIZU GPR: no channel slot" "MEIZU21 GMUSTAT" "MEIZU BT AVDTP" "D258 accept gate" "MEIZU TIMELINE" "SWEET AKS: %s sel" "respring removed in D244" "MEIZU TUNE D245 prof" "BTFW.HAMILTON" "MEM BANK" "MEIZU OPEN request" "D232 a80211" "MEIZU ZC: D233" "MEIZU ZC POOL: D234" "D395 directed scan" "D398 rejoin" "D400 idle poll" "D400 joined hidden" "D400 sample" "D401 regd update" "D402 reserve" "D402 global SMMU" "D403: direct scanout on" "D404 swap wait eq 0" "D413 open refused" "ZC D419 not in pool" "ZC D419 summary" "ZC D421 swaps off" "ZC D421 swap mask" "ZC D417 no pool slot" "D418 no address" "D424 splash surface"; do grep -aq "$m" build/native-migration/meizu21-native-kernel.macho || { echo "KERNEL_MARKER_MISSING: $m" >&2; exit 1; }; done; grep -aq "no file mapping" build/native-migration/meizu21-native-kernel.macho || { echo KERNEL_MARKER_MISSING: crash_where >&2; exit 1; }
grep -aq "D428 limiter" build/native-migration/meizu21-native-kernel.macho || { echo D428_KERNEL_MARKER_MISSING >&2; exit 1; }
grep -aq "D429 amp bypass" build/native-migration/meizu21-native-kernel.macho || { echo D429_KERNEL_MARKER_MISSING >&2; exit 1; }
grep -aq "D430 cs35l43 errata" build/native-migration/meizu21-native-kernel.macho || { echo D430_KERNEL_MARKER_MISSING >&2; exit 1; }
grep -aq "MEIZU AUD31" build/native-migration/meizu21-native-kernel.macho && grep -aq "D432 syncing" build/native-migration/meizu21-native-kernel.macho && ! grep -aq "D431 test tone" build/native-migration/meizu21-native-kernel.macho || { echo D431_KERNEL_MARKER_MISSING >&2; exit 1; }
grep -aq "com.apple.weatherkit.authservice" build/native-migration/meizu21-native-kernel.macho || { echo D435_KERNEL_MARKER_MISSING >&2; exit 1; }
grep -aq "Support/syncdefaultsd" build/native-migration/meizu21-native-kernel.macho || { echo D437_KERNEL_MARKER_MISSING >&2; exit 1; }
grep -aq "MEIZU TOUCH D438" build/native-migration/meizu21-native-kernel.macho || { echo D438_KERNEL_MARKER_MISSING >&2; exit 1; }
grep -aq "meizu_release" build/native-migration/meizu21-native-kernel.macho && ! grep -aq "ARE U OK" build/native-migration/meizu21-native-kernel.macho || { echo D439_KERNEL_MARKER_MISSING >&2; exit 1; }
grep -aq "MEIZU POWER D442" build/native-migration/meizu21-native-kernel.macho && grep -aq "D442 display off sent" build/native-migration/meizu21-native-kernel.macho && grep -aq "D442 screen off, scan" build/native-migration/meizu21-native-kernel.macho && grep -aq "paneloff off" build/native-migration/meizu21-native-kernel.macho || { echo D442_KERNEL_MARKER_MISSING >&2; exit 1; }
grep -aq "D443 sleep out sent" build/native-migration/meizu21-native-kernel.macho && grep -aq "gpu: samples" build/native-migration/meizu21-native-kernel.macho || { echo D443_KERNEL_MARKER_MISSING >&2; exit 1; }
grep -aq "MEIZU GPU IFPC: D444 feature" build/native-migration/meizu21-native-kernel.macho || { echo D444_KERNEL_MARKER_MISSING >&2; exit 1; }
grep -aq "D445 on by default from 120 s" build/native-migration/meizu21-native-kernel.macho || { echo D445_KERNEL_MARKER_MISSING >&2; exit 1; }
echo KERNEL_MARKERS_OK
}
graphics_side() {
(time bash build/build-rust-bridge-v2.sh) > $L/d447-rust.log 2>&1 || { echo RUST_BUILD_FAILED >&2; tail -20 $L/d447-rust.log >&2; exit 1; }; echo RUST_OK
bash native/meizu21/graphics/build-plugin.sh > $L/d447-plugin.log 2>&1 || { echo PLUGIN_BUILD_FAILED >&2; tail -5 $L/d447-plugin.log >&2; exit 1; }
cp build/native-gpu/NativeAdrenoMetal build/native-gpu/NativeAdrenoMetal.bundle/NativeAdrenoMetal
grep -aq "PROF fit gpu-us" build/native-gpu/NativeAdrenoMetal && grep -aq "MEIZU ZC GUARD" build/native-gpu/NativeAdrenoMetal && grep -aq "D406 refusal" build/native-gpu/NativeAdrenoMetal && grep -aq "D408 tile refused" build/native-gpu/NativeAdrenoMetal && grep -aq "D409 stacks round" build/native-gpu/NativeAdrenoMetal && grep -aq "D410 surf" build/native-gpu/NativeAdrenoMetal && grep -aq "D411 problem" build/native-gpu/NativeAdrenoMetal && grep -aq "D412 attach" build/native-gpu/NativeAdrenoMetal || { echo PLUGIN_MARKER_MISSING >&2; exit 1; }
grep -aq "D414 pipe" build/native-gpu/NativeAdrenoMetal || { echo RUNTIME_MARKER_MISSING >&2; exit 1; }
grep -aq "D417 mem " build/native-gpu/NativeAdrenoMetal || { echo PLANES_MARKER_MISSING >&2; exit 1; }
grep -aq "D420 CA option" build/native-gpu/NativeAdrenoMetal || { echo CA_MARKER_MISSING >&2; exit 1; }
grep -aq "D424 throw" build/native-gpu/NativeAdrenoMetal && grep -aq "D424 XR10 offered" build/native-gpu/NativeAdrenoMetal || { echo D424_MARKER_MISSING >&2; exit 1; }
grep -aq "D425 extern names" build/native-gpu/NativeAdrenoMetal && grep -aq "D425 ci " build/native-gpu/NativeAdrenoMetal || { echo D425_MARKER_MISSING >&2; exit 1; }
g++ -std=c++17 -O1 -fsanitize=address,undefined -fno-sanitize-recover -I native/meizu21/graphics/metal native/meizu21/checks/air_reflection_test.cpp -o $L/airt && $L/airt build/air-test/portrait_filters.metallib build/air-test/default.metallib > /dev/null || { echo REFLECTION_TEST_FAILED >&2; exit 1; }
python3 native/meizu21/checks/au_process_test.py || { echo AUDIO_TEST_FAILED >&2; exit 1; }
grep -aq "D434 plugin in this process" build/native-gpu/NativeAdrenoMetal || { echo D434_MARKER_MISSING >&2; exit 1; }
grep -aq "D433 net watch" build/native-gpu/NativeAdrenoMetal || { echo D433_MARKER_MISSING >&2; exit 1; }
grep -aq "D431 missing" build/native-gpu/NativeAdrenoMetal || { echo D431_MARKER_MISSING >&2; exit 1; }
grep -aq "D430 no constants" build/native-gpu/NativeAdrenoMetal || { echo D430_MARKER_MISSING >&2; exit 1; }
grep -aq "D429 photos fault" build/native-gpu/NativeAdrenoMetal && grep -aq "D429 lookup" build/native-gpu/NativeAdrenoMetal || { echo D429_MARKER_MISSING >&2; exit 1; }
grep -aq "D428 ci kernel" build/native-gpu/NativeAdrenoMetal && grep -aq "D428 web " build/native-gpu/NativeAdrenoMetal || { echo D428_MARKER_MISSING >&2; exit 1; }
grep -aq "D426 stitch " build/native-gpu/NativeAdrenoMetal && grep -aq "D427 signature" build/native-gpu/NativeAdrenoMetal || { echo D427_MARKER_MISSING >&2; exit 1; }
echo PLUGIN_BUILT
PATH="$PWD/toolchains/mesa-python/bin:$PATH" ninja -C build/native-gpu/mesa src/freedreno/vulkan/libvulkan_freedreno.dylib > $L/d447-mesa.log 2>&1 || { echo TURNIP_BUILD_FAILED >&2; tail -20 $L/d447-mesa.log >&2; exit 1; }
grep -aq "PM4 vk-op" build/native-gpu/mesa/src/freedreno/vulkan/libvulkan_freedreno.dylib && grep -aq "PM4 blit origin" build/native-gpu/mesa/src/freedreno/vulkan/libvulkan_freedreno.dylib && grep -aq "PM4 blits by dest area" build/native-gpu/mesa/src/freedreno/vulkan/libvulkan_freedreno.dylib && grep -aq "kern.meizu_gpu_order" build/native-gpu/mesa/src/freedreno/vulkan/libvulkan_freedreno.dylib && grep -aq "D413 turnip open" build/native-gpu/mesa/src/freedreno/vulkan/libvulkan_freedreno.dylib || { echo TURNIP_MARKER_MISSING >&2; exit 1; }
cp build/native-gpu/mesa/src/freedreno/vulkan/libvulkan_freedreno.dylib build/native-gpu/NativeAdrenoMetal.bundle/libvulkan_freedreno.dylib
echo TURNIP_BUILT
bash native/meizu21/audio/build-audio-plugin.sh > $L/d447-audio.log 2>&1 || { echo AUDIO_BUILD_FAILED >&2; tail -5 $L/d447-audio.log >&2; exit 1; }; echo AUDIO_OK
cmp build/native-gpu/NativeAdrenoMetal build/native-gpu/NativeAdrenoMetal.bundle/NativeAdrenoMetal || { echo "plugin in the bundle differs from the built plugin" >&2; exit 1; }
echo PLUGIN_IN_BUNDLE_OK
}
kernel_side & KP=$!
graphics_side & GP=$!
KR=0; GR=0; wait $KP || KR=$?; wait $GP || GR=$?
[ $KR = 0 ] && [ $GR = 0 ] || { echo "SIDE_FAILED kernel=$KR graphics=$GR" >&2; exit 1; }
echo "SIDES_OK $((SECONDS-T0))s"
MEIZU21_SHADERS_ON_SYSTEM=1 python3 native/meizu21/graphics/prepare-desktop-volume.py > $L/d447-volume.log 2>&1; echo VOLUME_OK
grep -aq "MEIZU ZC GUARD" build/native-gpu/NativeAdrenoMetal.bundle/NativeAdrenoMetal || { echo GUARD_MARKER_MISSING >&2; exit 1; }
grep -aq "D231 open ready" build/native-gpu/desktop-boot/lib/libMeizuDesktopCompat.dylib || { echo DYLIB_OPEN_MARKER_MISSING >&2; exit 1; }
grep -aq "MEIZU D447 late threads started" build/native-gpu/desktop-boot/lib/libMeizuDesktopCompat.dylib || { echo D447_DYLIB_MARKER_MISSING >&2; exit 1; }
find build/native-gpu/desktop-boot/lib/libMeizuDesktopCompat.dylib -newer build/build-release.sh | grep -q . || { echo DYLIB_NOT_REBUILT >&2; exit 1; }
grep -aq "MEIZU D425 launch image" build/native-gpu/desktop-boot/lib/libMeizuDesktopCompat.dylib || { echo D425_DYLIB_MARKER_MISSING >&2; exit 1; }
grep -aq "MEIZU D436 string watch set" build/native-gpu/desktop-boot/lib/libMeizuDesktopCompat.dylib && grep -aq "asks for XPC service" build/native-gpu/desktop-boot/lib/libMeizuDesktopCompat.dylib || { echo D435_DYLIB_MARKER_MISSING >&2; exit 1; }
grep -aq "MEIZU D437 syncdefaultsd guard" build/native-gpu/desktop-boot/lib/libMeizuDesktopCompat.dylib && grep -aq "MEIZU D437 %s request" build/native-gpu/desktop-boot/lib/libMeizuDesktopCompat.dylib || { echo D437_DYLIB_MARKER_MISSING >&2; exit 1; }
echo DYLIB_OK
for v in "D447 d447 mzdata=1"; do
 set -- $v
 args=$(echo $3 | tr _ " ")
 MEIZU21_TEST_VERSION=22 MEIZU21_BUILD_LABEL=$1 MEIZU21_CPUS=8 MEIZU21_MEMORY_BYTES=0x100000000 \
 MEIZU21_NATIVE_GPU=1 MEIZU21_GMU_START=5 MEIZU21_ZAP_RESERVE=1 MEIZU21_ALL_RAM=1 MEIZU21_GPU_USERLAND=1 \
 MEIZU21_GPU_COHERENT=2 MEIZU21_BATTERY_PROBE=4 MEIZU21_FB_HZ=120 MEIZU21_FB_ARGS="meizu21_haptic=1 meizu_encode=1 fb-gpu=1 meizu21_bt=1 meizu21_ifpc=1 $args" MEIZU21_DVFS=1 MEIZU21_HARDWARE_DIAG=0 \
 bash native/meizu21/build-native-boot.sh > $L/$2-boot.log 2>&1 || { echo BOOT_FAILED >&2; tail -3 $L/$2-boot.log >&2; exit 1; }; echo "BOOT_OK $1"
 rm -f build/meizu21-native-desktop-gpu-$2-boot.zip
 python3 native/meizu21/package-gpu.py --name meizu21-native-desktop-gpu-$2-boot.zip --revision d447 --mode 5 > $L/$2-package.log 2>&1; echo "PACKAGE_OK $1"
done
grep -aq "MEIZU WFD+: " build/native-apfs/bootstrap/sbin/init || { echo D433_INIT_MARKER_MISSING >&2; exit 1; }
grep -aq "MEIZU PERSIST: D432" build/native-apfs/bootstrap/sbin/init || { echo D432_INIT_MARKER_MISSING >&2; exit 1; }
grep -aq "MEIZU SPL: " build/native-apfs/bootstrap/sbin/init && grep -aq "MEIZU WFD: " build/native-apfs/bootstrap/sbin/init && grep -aq "passphrase" build/native-apfs/bootstrap/sbin/init || { echo D427_INIT_MARKER_MISSING >&2; exit 1; }
test -f build/native-apfs/bootstrap/LaunchDaemons/com.apple.syncdefaultsd.plist || { echo D437_JOB_MISSING >&2; exit 1; }
grep -aq "meizu_release=1" build/native-v22/payload.bin && ! grep -aq "meizu_quiet" build/native-v22/payload.bin build/native-migration/meizu21-native-kernel.macho || { echo D439_ARG_MISSING >&2; exit 1; }
python3 -c "import glob,plistlib,sys;sys.exit(1 if any(plistlib.load(open(p,'rb')).get('StandardErrorPath')!='/dev/console' for p in glob.glob('build/native-apfs/bootstrap/LaunchDaemons/com.apple.*.plist')) else 0)" || { echo D439_JOBS_NOT_QUIET >&2; exit 1; }
sync
echo "TOTAL $((SECONDS-T0))s"
