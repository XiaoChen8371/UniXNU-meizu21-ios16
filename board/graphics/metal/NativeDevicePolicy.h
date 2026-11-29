// SPDX-License-Identifier: MIT
#pragma once
#include <cstdint>
#include <cstring>

// These answers describe this frontend's explicit resource contract. They
// are not inferred from an Apple GPU family or a donor device profile.
template<class RuntimeAnswer>
inline bool nativeFrontendDeviceAnswer(const char *name, uint64_t &value, RuntimeAnswer runtime) {
    // Native textures are linear/Vulkan textures, with no Apple lossless
    // framebuffer-compression layout or conditional load/store API.
    if(!strcmp(name,"supportsComputeCompressedTextureWrite") ||
       !strcmp(name,"supportsConditionalLoadStore")) {value=0;return true;}
    // D410: runtime v2 answers 512 for every linear/IOSurface row alignment; the display's surfaces have 4352-byte rows, and the
    // old runtime answered 16, which a texture over a buffer takes (whole texels apart).
    if(strstr(name,"inearTextureAlignmentBytes") || strstr(name,"inearReadOnlyTextureAlignmentBytes") ||
       !strcmp(name,"iosurfaceTextureAlignmentBytes") || !strcmp(name,"iosurfaceReadOnlyTextureAlignmentBytes")) {value=16;return true;}
    // D410: tile pipelines are implemented (D408); the table sizes as the old runtime gave them.
    if(!strcmp(name,"maxTileBuffers")) {value=31;return true;}
    if(!strcmp(name,"maxTileTextures")) {value=128;return true;}
    if(!strcmp(name,"maxTileSamplers")) {value=16;return true;}
    // The private spelling and the public property refer to the same pool.
    if(!strcmp(name,"maxComputeThreadgroupMemory"))
        return runtime("maxThreadgroupMemoryLength",value);
    return runtime(name,value);
}
