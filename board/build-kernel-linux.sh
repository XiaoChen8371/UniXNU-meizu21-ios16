#!/usr/bin/env bash
# Cross-build the prepared native Darwin22 tree; no phone operations.
set -euo pipefail
task_root=$(cd "$(dirname "$0")/../.." && pwd)
ref="$task_root/sources/hakios-reference"
export THEOS="$task_root/toolchains/theos"
export XNU_SRC="$task_root/native/xnu-meizu21"
export MACHINE=SWEET
export PATH="/usr/lib/llvm-18/bin:$PATH"
bash "$ref/xnu-build.sh" -j4 build PLATFORM=MacOSX SDKVERSION=13.3 \
 CC="$task_root/native/meizu21/xnu-clang" CXX="$task_root/native/meizu21/xnu-clang++" \
 XCRUN="$ref/xnu-deps/host/bin/xcrun" \
 MEMORY_SIZE=8589934592 SYSCTL_HW_PHYSICALCPU=4 SYSCTL_HW_LOGICALCPU=4 \
 PLUTIL="$task_root/native/meizu21/plutil" HOST_CODESIGN="$ref/xnu-deps/host/bin/codesign" \
 FAKEROOT_DIR="$task_root/build/native-migration/sdk" \
 MIG="$ref/xnu-deps/host/bin/mig" MIGCOM="$ref/xnu-deps/host/bin/migcom" "$@"
