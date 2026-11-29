#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Cross-build the audio plug-in (Actuator device) for iOS 16.5 arm64; no phone operations.
set -euo pipefail
cd @MEIZU21_ROOT@
out=build/native-gpu/desktop-hal;sdk="$PWD/toolchains/theos/sdks/iPhoneOS16.5.sdk"
rm -rf "$out";mkdir -p "$out/MeizuAudio.driver"
clang-18 -target arm64-apple-ios16.5 -isysroot "$sdk" -O2 -Wall -Wno-unused-function --ld-path="$PWD/sources/hakios-reference/xnu-deps/host/bin/ld64" \
 -bundle -framework CoreFoundation -o "$out/MeizuAudio.driver/MeizuAudio" native/meizu21/audio/MeizuAudio.c
cp native/meizu21/audio/Info.plist "$out/MeizuAudio.driver/Info.plist"
toolchains/theos/toolchain/linux/iphone/bin/ldid -S "$out/MeizuAudio.driver/MeizuAudio"
ls -l "$out/MeizuAudio.driver"
