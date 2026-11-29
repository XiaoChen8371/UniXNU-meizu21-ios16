#!/bin/bash
set -euo pipefail
cd @MEIZU21_ROOT@
export PATH="$PWD/toolchains/mesa-python/bin:$PATH"
meson setup --wipe build/native-gpu/mesa native/mesa-meizu --cross-file native/meizu21/graphics/ios-cross.ini -Dbuildtype=release -Dplatforms=[] -Dgallium-drivers=[] -Dvulkan-drivers=freedreno -Dfreedreno-kmds=darwin -Dtu-darwin-abi-dir="$PWD/sources/UniXNU-meizu21-research/graphics/include" -Dllvm=disabled -Dglx=disabled -Degl=disabled -Dgbm=disabled -Dgles1=disabled -Dgles2=disabled -Dopengl=false -Dvideo-codecs=[] -Dxmlconfig=disabled -Dzstd=disabled -Dbuild-tests=false
