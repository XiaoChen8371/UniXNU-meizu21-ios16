// SPDX-License-Identifier: MIT
#pragma once
#include <cstdlib>
#include <cstring>
#include <sys/sysctl.h>

// Keep the established path unless a comparison build explicitly selects the
// policy used by AdrenoMetal 461a8421. Concurrent binning remains disabled.
#ifndef MEIZU21_TURNIP_RENDER_AUTOTUNE
#define MEIZU21_TURNIP_RENDER_AUTOTUNE 0
#endif
#if MEIZU21_TURNIP_RENDER_AUTOTUNE != 0 && MEIZU21_TURNIP_RENDER_AUTOTUNE != 1
#error MEIZU21_TURNIP_RENDER_AUTOTUNE must be zero or one
#endif

namespace meizu21_turnip {
inline const char *renderMode() {
    return MEIZU21_TURNIP_RENDER_AUTOTUNE ? "autotune" : "sysmem";
}
inline const char *defaultDebugFlags() {
    return MEIZU21_TURNIP_RENDER_AUTOTUNE ? "nocb" : "sysmem,nocb";
}
inline void configure() {
    // Preserve an explicit process environment, as the existing plugin does.
    // Boot argument meizu_tu=gmem renders every pass in tile memory (TU_DEBUG=gmem,nocb, the render mode of upstream AdrenoMetal 20be9f9);
    // meizu_tu=auto lets Turnip choose per pass (TU_DEBUG=nocb). Without it the established sysmem,nocb is kept. Read from kern.bootargs;
    // a process that may not read it keeps the default.
    const char *flags = defaultDebugFlags();
    char args[1024] = {0};
    size_t size = sizeof args - 1;
    int mode = 0; size_t msize = sizeof(mode);   // D243: kern.meizu_tu_mode (serial "tune tu N") wins over the boot argument
    if (!sysctlbyname("kern.meizu_tu_mode", &mode, &msize, nullptr, 0) && mode >= 1 && mode <= 6) {
        setenv("TU_DEBUG", mode == 1 ? "sysmem,nocb" : mode == 2 ? "gmem,nocb" : "nocb", 1);
        // D300: modes 4-6 use the Turnip autotuner with another algorithm (3 uses the default, a bandwidth estimate): 4 profiled_imm measures each pass in both
        // modes and, with tune_small, also the passes of five draws or fewer (the screen-sized load/store passes of one or two draws); 5 prefers sysmem; 6 is profiled.
        if (mode == 4) { setenv("TU_AUTOTUNE_ALGO", "profiled_imm", 1); setenv("TU_AUTOTUNE_FLAGS", "tune_small", 1); }
        else if (mode == 5) setenv("TU_AUTOTUNE_ALGO", "prefer_sysmem", 1);
        else if (mode == 6) { setenv("TU_AUTOTUNE_ALGO", "profiled", 1); setenv("TU_AUTOTUNE_FLAGS", "tune_small", 1); }
        return;
    }
    if (!sysctlbyname("kern.bootargs", args, &size, nullptr, 0)) {
        if (strstr(args, "meizu_tu=gmem")) flags = "gmem,nocb";
        else if (strstr(args, "meizu_tu=auto")) flags = "nocb";
        else if (strstr(args, "meizu_tu=cb")) flags = nullptr;   // D241, upstream AdrenoMetal 9ddfaf2: Turnip chooses each pass's rendering and concurrent binning is on
    }
    if (flags) setenv("TU_DEBUG", flags, 0);
    else setenv("tu_allow_concurrent_binning", "true", 0);
}
}
