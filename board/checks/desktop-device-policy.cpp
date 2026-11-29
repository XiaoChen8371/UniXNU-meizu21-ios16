// SPDX-License-Identifier: MIT
#include <cassert>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include "../components/MeizuGpuClientLayout.h"
#include "../graphics/metal/NativeDevicePolicy.h"
#include "../graphics/metal/NativeTurnipPolicy.h"

int main(){
    bool used[NativeAdrenoMaxClients]={true};
    for(unsigned i=1;i<NativeAdrenoMaxClients;i++){assert(meizu21GpuClientSlot(false,used)==i);used[i]=true;}
    assert(meizu21GpuClientSlot(false,used)==NativeAdrenoMaxClients);
    used[0]=false;assert(meizu21GpuClientSlot(true,used)==0);assert(meizu21GpuClientSlot(false,used)==NativeAdrenoMaxClients);
    for(unsigned i=0;i<3;i++){
        auto w=kSharedRanges[i];
        assert(w.start<w.end && !((w.start|w.end)&4095) && w.end<=MEIZU21_GPU_APERTURE);
        // Persistent shader/shared/ring/firmware mappings must remain excluded.
        assert(w.end<=0x61000000 || w.start>=0x64000000);
        for(unsigned j=0;j<i;j++)assert(w.end<=kSharedRanges[j].start || kSharedRanges[j].end<=w.start);
    }
    for(auto r:kClientOrder){assert(meizu21GpuMayMap(false,r.start,r.start+4096));assert(meizu21GpuMayMap(true,r.start,r.start+4096));}
    assert(meizu21GpuMayMap(true,MEIZU21_GPU_RENDER_START,MEIZU21_GPU_RENDER_START+4096));
    assert(!meizu21GpuMayMap(false,MEIZU21_GPU_RENDER_START,MEIZU21_GPU_RENDER_START+4096));
    assert(!meizu21GpuMayMap(true,0x61000000,0x61001000) && !meizu21GpuMayMap(true,0x5ffff000,0x60001000));
    unsigned runtimeCalls=0;
    auto runtime=[&](const char *name,uint64_t &answer){
        ++runtimeCalls;
        if(!strcmp(name,"maxThreadgroupMemoryLength")){answer=32768;return true;}
        if(!strcmp(name,"supportsNativeHardwareFP16")){answer=1;return true;}
        return false;
    };
    uint64_t value=99;
    assert(nativeFrontendDeviceAnswer("supportsComputeCompressedTextureWrite",value,runtime) && value==0);
    assert(nativeFrontendDeviceAnswer("supportsConditionalLoadStore",value,runtime) && value==0);
    assert(runtimeCalls==0);
    assert(nativeFrontendDeviceAnswer("maxComputeThreadgroupMemory",value,runtime) && value==32768);
    assert(nativeFrontendDeviceAnswer("supportsNativeHardwareFP16",value,runtime) && value==1);
    assert(!nativeFrontendDeviceAnswer("unknownFeature",value,runtime));
    unsetenv("TU_DEBUG");meizu21_turnip::configure();
    assert(!strcmp(getenv("TU_DEBUG"),"sysmem,nocb"));
    setenv("TU_DEBUG","explicit-policy",1);meizu21_turnip::configure();
    assert(!strcmp(getenv("TU_DEBUG"),"explicit-policy"));
    puts("PASS: resident-client exhaustion, reserved slots, VA disjointness, capability answers and Turnip policy");
}
