#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Linux cross-link of the pinned native Metal frontend. No phone operations.
set -euo pipefail
cd @MEIZU21_ROOT@
out="$PWD/build/native-gpu"
sdk="$PWD/toolchains/theos/sdks/iPhoneOS16.5.sdk"
common=(-target arm64-apple-ios16.5 -isysroot "$sdk" -O2 -march=armv8.4-a -fstack-protector-strong
 -DMEIZU21_KERNEL_IMPORT_COHERENCE=1 -DMEIZU21_TURNIP_RENDER_AUTOTUNE=0
 $( [ "${MEIZU21_PROFILE:-0}" = 1 ] && echo "-DMEIZU21_GPU_CPU_PROFILE=1 -DMEIZU21_GPU_CPU_PROFILE_LIVE=1" || true )
 -I "$PWD/sources/UniXNU-meizu21-research/graphics/include" -I "$PWD/sources/vulkan-headers-meizu/include")
for unit in NativeAdrenoMetalPlugin NativeBridgeMetalFrontend; do
 clang++-18 "${common[@]}" -fobjc-arc -std=c++17 -include native/meizu21/graphics/MeizuMetalSdkCompat.h \
   -c "native/meizu21/graphics/metal/$unit.mm" -o "$out/$unit.o"
done
clang-18 "${common[@]}" -c sources/UniXNU-meizu21-research/graphics/include/AdrenoPM4.c -o "$out/AdrenoPM4.o"
clang++-18 "${common[@]}" --ld-path="$PWD/sources/hakios-reference/xnu-deps/host/bin/ld64" \
 -bundle "$out/NativeAdrenoMetalPlugin.o" "$out/NativeBridgeMetalFrontend.o" "$out/AdrenoPM4.o" \
 "$out/rust-target-v2/aarch64-apple-ios/release/libnative_metal_bridge.a" -Wl,-dead_strip -lobjc \
 -framework Foundation -framework Metal -framework IOSurface -o "$out/NativeAdrenoMetal"
toolchains/theos/toolchain/linux/iphone/bin/ldid -S "$out/NativeAdrenoMetal"
