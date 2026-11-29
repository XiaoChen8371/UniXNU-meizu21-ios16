#!/bin/bash
# D405: the Metal-to-Vulkan bridge of upstream AdrenoMetal over runtime v2 (UniXNU/metal2vulkan 87a869f).
set -eo pipefail
r=@MEIZU21_ROOT@
export CARGO_HOME=$r/toolchains/cargo RUSTUP_HOME=$r/toolchains/rustup PATH=$r/toolchains/cargo/bin:$PATH
export SDKROOT=$r/toolchains/theos/sdks/iPhoneOS16.5.sdk
export CC_aarch64_apple_ios=$r/native/meizu21/graphics/ios-cc CXX_aarch64_apple_ios=$r/native/meizu21/graphics/ios-cxx
export AR_aarch64_apple_ios=/usr/bin/llvm-ar-18 CARGO_TARGET_AARCH64_APPLE_IOS_LINKER=$r/native/meizu21/graphics/ios-cc
# D413: the SM8650 cores are ARMv9; the default iOS target uses load/store-exclusive atomics.
export RUSTFLAGS="-C target-feature=+lse,+lse2,+rcpc,+rcpc2,+dotprod,+rdm"
export CARGO_TARGET_DIR=$r/build/native-gpu/rust-target-v2 CARGO_INCREMENTAL=0 IPHONEOS_DEPLOYMENT_TARGET=16.0
V=$r/native/meizu21/graphics/bridge-v2; S=$r/native/graphics-runtime-v2; A=$r/build/native-gpu/air-v2; mkdir -p $A
# D408: an unchanged fixture keeps its file (and time stamp), so cargo does not rebuild and relink the bridge (3 minutes) for plugin-only changes.
as() { sed "s/captures(none)/nocapture/g" "$1" > $A/tmp.ll; /usr/lib/llvm-18/bin/llvm-as -o "$A/tmp.air" $A/tmp.ll; cmp -s "$A/tmp.air" "$2" || cp "$A/tmp.air" "$2"; }
as $S/crates/metal2vulkan-validation/fixtures/public/examples/runtime_examples.ll $A/runtime_examples.air
as $S/crates/metal2vulkan-validation/fixtures/public/kernel_function_constant_gate_fold.ll $A/function_constant.air
as $V/shaders/scanout_convert.ll $A/scanout_convert.air
as $V/shaders/ycbcr_convert.ll $A/ycbcr_convert.air
export NMB_COMPONENT_ID=$(cat $V/UPSTREAM) NMB_RUNTIME_ID=$( (echo 87a869f7fc4b73265d4812c40d8cccb6a83c7b17; cat $V/bridge/*.rs) | sha256sum | cut -c1-32)
export NMB_FIXTURE_AIR=$A/runtime_examples.air NMB_FC_AIR=$A/function_constant.air NMB_SCANOUT_AIR=$A/scanout_convert.air NMB_YCBCR_AIR=$A/ycbcr_convert.air
B=$r/native/meizu21/graphics/bridge-v2/build; mkdir -p $B
cat > $B/Cargo.toml <<T
[package]
name = "native-metal-bridge"
version = "0.1.0"
edition = "2024"
rust-version = "1.98"
[workspace]
[lib]
crate-type = ["staticlib"]
path = "$V/bridge/NativeMetalBridge.rs"
[dependencies]
metal2vulkan = { path = "$S/crates/metal2vulkan", features = ["ash"] }
metal2vulkan-runtime = { path = "$S/crates/metal2vulkan-runtime" }
libc = "0.2"
sha2 = { version = "0.10", features = ["asm"] }
[profile.release]
panic = "unwind"
debug = 1
lto = "fat"
codegen-units = 1
T
cd $B && cargo build --release --target aarch64-apple-ios --offline
ls -la $CARGO_TARGET_DIR/aarch64-apple-ios/release/libnative_metal_bridge.a
