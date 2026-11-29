/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Meizu performance payload for the native gen7 host-ring protocol.
 * Produces host words only; the caller must acquire the live GMU/HFI owner.
 */
#ifndef MEIZU_GPU_HFI_PROFILE_H
#define MEIZU_GPU_HFI_PROFILE_H
#include "MeizuGpuCmdDb.h"
#include "MeizuGpuProfileData.h"
struct MeizuGpuHfiProfile {
 uint32_t perf[58];unsigned gpu_levels,gmu_levels,boot_index;
 uint32_t gfx_address,cx_address,mx_address;
};
static inline int meizuGpuHfiProfile(const void *db,size_t bytes,unsigned bin,struct MeizuGpuHfiProfile *out){
 if(!out || bin>1)return 0;
 struct MeizuArcResource gfx,cx,mx;
 if(!meizuArcResource(db,bytes,"gfx.lvl",&gfx) || !meizuArcResource(db,bytes,"cx.lvl",&cx) || !meizuArcResource(db,bytes,"mx.lvl",&mx))return 0;
 const struct MeizuGpuOpp *opps=bin?meizuGpuBin1:meizuGpuBin0;
 unsigned count=bin?sizeof(meizuGpuBin1)/sizeof(*opps):sizeof(meizuGpuBin0)/sizeof(*opps);
 for(unsigned i=0;i<58;i++)out->perf[i]=0;
 out->gpu_levels=count+1;out->gmu_levels=3;out->boot_index=0;
 out->perf[0]=count+1;out->perf[1]=3;out->perf[3]=0xffffffffu;
 for(unsigned i=0;i<count;i++){
  unsigned at=2+(i+1)*3;
  if(!meizuArcVote(&gfx,&mx,opps[i].level,&out->perf[at]))return 0;
  out->perf[at+1]=0xffffffffu;out->perf[at+2]=opps[i].khz;
  if(opps[i].khz==500000)out->boot_index=i+1;
 }
 for(unsigned i=0;i<2;i++){
  unsigned at=50+(i+1)*2;
  if(!meizuArcVote(&cx,&mx,meizuGmuOpps[i].level,&out->perf[at]))return 0;
  out->perf[at+1]=meizuGmuOpps[i].khz;
 }
 out->gfx_address=gfx.address;out->cx_address=cx.address;out->mx_address=mx.address;
 return out->boot_index!=0;
}
/* Use the intersection until this phone's fuse/SKU selects one saved bin.
 * Equal frequencies use the greater voltage/bandwidth requirement. */
static inline int meizuGpuCommonProfile(const void *db,size_t bytes,struct MeizuGpuHfiProfile *out){
 if(!meizuGpuHfiProfile(db,bytes,0,out))return 0;
 struct MeizuArcResource gfx,mx;
 if(!meizuArcResource(db,bytes,"gfx.lvl",&gfx) || !meizuArcResource(db,bytes,"mx.lvl",&mx))return 0;
 for(unsigned i=2;i<50;i++)out->perf[i]=0;
 out->perf[3]=0xffffffffu;unsigned count=0;out->boot_index=0;
 for(unsigned i=0;i<sizeof(meizuGpuBin0)/sizeof(*meizuGpuBin0);i++){
  for(unsigned j=0;j<sizeof(meizuGpuBin1)/sizeof(*meizuGpuBin1);j++){
   if(meizuGpuBin0[i].khz!=meizuGpuBin1[j].khz)continue;
   unsigned level=meizuGpuBin0[i].level>meizuGpuBin1[j].level?meizuGpuBin0[i].level:meizuGpuBin1[j].level;
   unsigned at=2+(++count)*3;if(!meizuArcVote(&gfx,&mx,level,&out->perf[at]))return 0;
   out->perf[at+1]=0xffffffffu;out->perf[at+2]=meizuGpuBin0[i].khz;
   if(meizuGpuBin0[i].khz==500000)out->boot_index=count;
  }
 }
 out->gpu_levels=count+1;out->perf[0]=out->gpu_levels;return out->boot_index!=0;
}
static inline unsigned meizuGpuCommonBwIndex(unsigned level){
 unsigned common=0;
 for(unsigned i=0;i<sizeof(meizuGpuBin0)/sizeof(*meizuGpuBin0);i++)for(unsigned j=0;j<sizeof(meizuGpuBin1)/sizeof(*meizuGpuBin1);j++){
  if(meizuGpuBin0[i].khz==meizuGpuBin1[j].khz && ++common==level)return meizuGpuBin0[i].bw>meizuGpuBin1[j].bw?meizuGpuBin0[i].bw:meizuGpuBin1[j].bw;
 }
 return 0;
}
/* Gen7-9-1 ACV mode: bit2, first DDR table entry >= 2736 MHz * 4.
 * These are GPU-core protocol facts from Qualcomm's published gen7 table;
 * resource addresses, widths, units and VCD groups come from live Meizu DB. */
static inline uint32_t meizuBcmWord(unsigned commit,unsigned valid,uint64_t x,uint64_t y){
 if(x>0x3fff)x=0x3fff;
 if(y>0x3fff)y=0x3fff;
 return (commit<<30)|(valid<<29)|((uint32_t)x<<14)|(uint32_t)y;
}
static inline uint64_t meizuBcmScale(uint32_t kbps,const struct MeizuBcmResource *r,unsigned buswidth){
 uint64_t v=(uint64_t)kbps*r->width/buswidth*1000/r->unit;return kbps && !v?1:v;
}
static inline int meizuGpuBandwidthProfile(const void *db,size_t bytes,uint32_t out[159]){
 if(!out)return 0;
 struct MeizuBcmResource r[4];const char *names[]={"SH0","MC0","ACV","CN0"};
 for(unsigned i=0;i<4;i++)if(!meizuBcmResource(db,bytes,names[i],&r[i]))return 0;
 for(unsigned i=0;i<4;i++)if(i!=2 && (!r[i].unit || !r[i].width))return 0;
 for(unsigned i=0;i<159;i++)out[i]=0;
 unsigned count=sizeof(meizuDdrBw)/sizeof(*meizuDdrBw);
 if(count>16 || sizeof(meizuCnocBw)/sizeof(*meizuCnocBw)!=2)return 0;
 out[0]=count;out[1]=1;out[2]=3;out[3]=1;out[5]=r[3].address;
 for(unsigned i=0;i<2;i++){
  uint64_t v=meizuBcmScale(meizuCnocBw[i],&r[3],4);out[11+i*6]=meizuBcmWord(1,v!=0,v,v);
 }
 for(unsigned i=0;i<3;i++){out[23+i]=r[i].address;if(i==2 || r[i].vcd!=r[i+1].vcd)out[4]|=1u<<i;}
 unsigned perfmode=count-1;for(unsigned i=0;i<count;i++)if(meizuDdrBw[i]>=10944000u){perfmode=i;break;}
 for(unsigned i=0;i<count;i++)for(unsigned j=0;j<3;j++){
  unsigned commit=(out[4]>>j)&1;uint32_t level=meizuDdrBw[i];
  if(j==2)out[31+i*8+j]=meizuBcmWord(commit,level!=0,0,i>=perfmode?4:0);
  else {uint64_t v=meizuBcmScale(level,&r[j],j==0?16:4);out[31+i*8+j]=meizuBcmWord(commit,v!=0,v,v);}
 }
 return 1;
}
#endif
