/* SPDX-License-Identifier: MIT */
#ifndef MEIZU21_GPU_CLIENT_LAYOUT_H
#define MEIZU21_GPU_CLIENT_LAYOUT_H
#include "Meizu21GpuAddressLayout.h"
/* D418: every client shares one GPU address range, and the kernel places each mapping (BoMap with iova 0). All clients already
 * share one page table, so the former fixed windows isolated nothing; they only ran out (chronod) and capped the clients (Maps
 * was refused a connection). A client slot now only names a queue range. */
enum : unsigned {
    NativeAdrenoMaxClients=32
};
/* What a client may map: the former windows' union. [0x60000000,0x64000000) holds the retained firmware, ring and shared
 * mappings; [0x7C000000,0x80000000) was never given to a client. */
struct Meizu21GpuRange {uint64_t start,end;};
static const Meizu21GpuRange kSharedRanges[3]={
    {0x10000000ull,0x60000000ull},
    {0x64000000ull,0x7C000000ull},
    {MEIZU21_GPU_RENDER_START,MEIZU21_GPU_APERTURE}
};
#define MEIZU21_GPU_SHARED_START UINT64_C(0x10000000)
#define MEIZU21_GPU_SHARED_BYTES (MEIZU21_GPU_APERTURE-MEIZU21_GPU_SHARED_START)
/* The render server (slot 0) is placed from here first, and nobody else is placed in it. */
#define MEIZU21_GPU_RESERVE_BYTES UINT64_C(0x30000000)
/* The most one client other than the render server may have mapped. */
#define MEIZU21_GPU_CLIENT_LIMIT UINT64_C(0x60000000)
/* Where a mapping is looked for, in order. */
static const Meizu21GpuRange kRendererOrder[3]={
    {MEIZU21_GPU_RENDER_START,MEIZU21_GPU_APERTURE},
    {0x10000000ull,0x60000000ull},
    {0x64000000ull,0x7C000000ull}
};
static const Meizu21GpuRange kClientOrder[3]={
    {MEIZU21_GPU_RENDER_START+MEIZU21_GPU_RESERVE_BYTES,MEIZU21_GPU_APERTURE},
    {0x64000000ull,0x7C000000ull},
    {0x10000000ull,0x60000000ull}
};
/* Whether [start,end) is a mapping this client may name itself. */
static inline bool meizu21GpuMayMap(bool renderer,uint64_t start,uint64_t end){
    if(end<=start)return false;
    if(!renderer && start<MEIZU21_GPU_RENDER_START+MEIZU21_GPU_RESERVE_BYTES && end>MEIZU21_GPU_RENDER_START)return false;
    for(const auto &r:kSharedRanges)if(start>=r.start && end<=r.end)return true;
    return false;
}
static inline unsigned meizu21GpuClientSlot(bool renderer,const bool *used){
    if(renderer && !used[0])return 0;
    for(unsigned i=1;i<NativeAdrenoMaxClients;i++)if(!used[i])return i;
    return NativeAdrenoMaxClients;
}
#endif
