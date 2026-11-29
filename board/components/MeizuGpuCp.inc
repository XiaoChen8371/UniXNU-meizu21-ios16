/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Meizu-owned CP initialization and two independent device writebacks.
 * No userspace publication or arbitrary command interface. All BOs retained.
 */
#include "GpuHostRing.h"
#include "MeizuZapLoad.h"
#include "GpuFirstContext.h"
#define HGKI_PROGRESS 1
#include "GpuKnownImage2d.h"
namespace MeizuCp {
static hhr_result ring;
static FhrGpuLiveBinding binding;
static hpp_result caps;
static mzl_result zap;
static ggs_state apertureState;
static unsigned prepared,enabled,published,closed,copied,modeIdle,imageDone,runtimeActive;
static hfc_result context;static hgki_result image;
static uint8_t readback[HGKI_BYTES];
static int guard(void*){
 if(MeizuGmu::ownerStage!=FHR_PRE_CP_BOUNDARY || !MeizuGmu::recordPublished || MeizuGmu::guard(nullptr,FHR_PRE_CP_BOUNDARY))return 1;
 uint32_t value;uint64_t root;
 if(MeizuGmu::rd64(nullptr,0x3dc0020,&root) || (root&UINT64_C(0x0000fffffffff000))!=gMeizuGpu.gpu.root_physical)return 1;
 if(MeizuGmu::rd32(nullptr,0x3d00804,&value) || (value&~(runtimeActive?((1u<<0)|(1u<<17)|(1u<<18)|(1u<<20)):0u)) || MeizuGmu::rd32(nullptr,0x3d02084,&value) || value)return 1;
 return 0;
}
static int read(void*,uint32_t a,uint32_t *v){return guard(nullptr)?1:MeizuGmu::rd32(nullptr,a,v);}
static int write(void*,uint32_t a,uint32_t v){
 if(guard(nullptr) || !prepared)return 1;
 const uint32_t addresses[]={0x3d02000,0x3d02004,0x3d02008,0x3d02010,0x3d02014,0x3d02a60,0x3d02a64};
 const uint32_t values[]={HHR_RING,0,0x20c,HHR_SCRATCH+0x100,0,HHR_SCRATCH+0x108,0};bool allowed=false;
 for(unsigned i=0;i<7;i++)if(ring.phase==2 && !enabled && a==addresses[i] && v==values[i])allowed=true;
 if(a==0x3d02020 && v==1 && ring.phase==3 && published==1 && !enabled){allowed=true;enabled=1;}
 if(a==0x3d0201c && enabled && v==ring.wptr && v<=51)allowed=true;
 return allowed?MeizuGmu::wr32(nullptr,a,v):1;
}
static volatile uint32_t *cpu(){return (volatile uint32_t*)((uintptr_t)gMeizuGpuMemory.entry(12).backing.cpu+0xc0000);}
static int prepare(void*){
 if(prepared || guard(nullptr) || !MeizuZap::ready || !gMeizuGpuMemory.entry(12).nc)return 1;
 auto p=cpu();for(unsigned i=0;i<0x40000/4;i++)if(p[i])return 1;
 const uint32_t a[]={0x3d0f114,0x3d00058,0x3d02800,0x3d3e00c,0x3d3e000,0x3d3e004,0x3d3e008};
 for(unsigned i=0;i<7;i++){uint32_t v;if(MeizuGmu::wr32(nullptr,a[i],0) || read(nullptr,a[i],&v) || v)return 1;}
 auto imageCpu=(volatile uint8_t*)((uintptr_t)gMeizuGpuMemory.entry(12).backing.cpu+HGKI_CLASS_CURSOR);
 for(unsigned i=0;i<HGKI_BYTES;i++)imageCpu[i]=hgki_initial_byte(i);MeizuGmu::barrier(nullptr);
 prepared=1;return 0;
}
static int capGuard(void*){return !guard(nullptr) && !enabled?1:0;}
static int scm(void*,ggs_regs *r){if(guard(nullptr))return 1;return ggs_aarch64_call(nullptr,r);}
static int scmDelay(void*,unsigned ms){if(ms!=GGS_BUSY_DELAY_MS || guard(nullptr))return 1;IOSleep(ms);return guard(nullptr);}
static int aperture(void*){
 if(!prepared || enabled || guard(nullptr))return 1;
 apertureState.convention_verified=MeizuGmu::secure.convention_verified;apertureState.init_succeeded=MeizuGmu::secure.init_succeeded;
 const ggs_ops ops={nullptr,scm,scmDelay,nullptr};
 if(ggs_exchange(&ops,&apertureState,0x42000601,0x02000c1b) || !apertureState.last_output.x[1])return 1;
 const ggs_regs request={{0x42000c1b,4,0xffff0000u,0xffffffffu,0xffffffffu,0xffffffffu,0,0}};
 if(ggs_exchange_frame(&ops,&apertureState,&request) || apertureState.last_output.x[0])return 1;
 const hpp_io probe={nullptr,capGuard,scm,scmDelay};
 unsigned code=hpp_run(&probe,&MeizuGmu::secure,&caps);
 IOLog("MEIZU CP: PAS capabilities code=%u mask=%x supported=%u\n",code,caps.available_mask,caps.supported);
 return code || !mzl_capabilities(&MeizuGmu::secure,&caps);
}
static int publish(void*,unsigned offset,const uint32_t *words,unsigned count){
 if(!words || guard(nullptr))return 1;
 if(!((ring.phase==2 && offset==0 && count==10 && published==0) ||
      (ring.phase==5 && offset==41 && count==5 && published==1 && modeIdle) ||
      (ring.phase==6 && offset==46 && count==5 && published==2 && modeIdle)))return 1;
 auto p=cpu();for(unsigned i=0;i<count;i++)if(p[offset+i])return 1;
 for(unsigned i=0;i<count;i++)p[offset+i]=words[i];MeizuGmu::barrier(nullptr);
 for(unsigned i=0;i<count;i++)if(p[offset+i]!=words[i])return 1;++published;return 0;
}
static int peek(void*,unsigned i,uint32_t *v){if(i>1 || !v || guard(nullptr))return 1;MeizuGmu::barrier(nullptr);*v=cpu()[HHR_WORDS+i];return 0;}
static int delay(void*,unsigned us){if((us!=10 && us!=100) || guard(nullptr))return 1;IODelay(us);return 0;}
static int checkpoint(void*){return !prepared || enabled || published!=1 || guard(nullptr);}
static void snapshot(void*,unsigned stage){IOLog("MEIZU CP: step=%u code=%u phase=%u RPTR=%u WPTR=%u initIdle=%u writebacks=%u\n",stage,ring.code,ring.phase,ring.rptr,ring.wptr,ring.init_idle,ring.writebacks);}
static int stop(void*,uint32_t){
 // Failure never frees or reuses memory. A fixed SQE halt is the only cleanup.
 if(!enabled || guard(nullptr))return 1;uint32_t v;
 if(MeizuGmu::wr32(nullptr,0x3d02020,0) || read(nullptr,0x3d02020,&v))return 1;
 return v!=0;
}
static int engine(void*){return !enabled || guard(nullptr);}
static int zapGuard(void*,unsigned phase){
 if(!ring.init_idle || ring.phase!=4 || ring.rptr!=10 || ring.wptr!=10 || guard(nullptr) || !MeizuZap::ready)return 0;
 if(phase>=MZL_PHASE_AUTH)return closed && copied?1:0;
 if(closed)return phase==MZL_PHASE_COPY && copied?1:0;
 return MeizuZap::translation(MeizuZap::metadata,MeizuZap::report.metadata) && MeizuZap::translation(MeizuZap::target+0x2000,MeizuZap::report.target_gpu)?1:0;
}
static int metadata(void*,void *ptr,uint64_t pa,unsigned bytes){
 return ptr!=(void*)MeizuZap::metadata || pa!=MeizuZap::report.metadata || bytes!=MZL_METADATA_BYTES || zapGuard(nullptr,MZL_PHASE_PUBLISH)!=1 || MeizuGmu::barrier(nullptr);
}
static int copy(void*,uint64_t dest,const uint8_t *src,unsigned bytes){
 if(dest!=MZL_RESERVATION_BASE || src!=meizuZapSegment || bytes!=MZL_SEGMENT_BYTES || closed || !zap.init_succeeded || !zap.mem_setup_succeeded || zapGuard(nullptr,MZL_PHASE_COPY)!=1)return 1;
 closed=1;auto p=(volatile uint8_t*)(MeizuZap::target+0x2000);
 for(unsigned i=0;i<bytes;i++)p[i]=src[i];MeizuGmu::barrier(nullptr);copied=1;return 0;
}
static int contextRoot(void*,uint32_t address,uint64_t *v){return guard(nullptr) || (address!=0x3dc0020 && address!=0x3dc0028)?1:MeizuGmu::rd64(nullptr,address,v);}
static int submit(const uint32_t *words,unsigned n,unsigned offset){
 if(!words || !n || offset+n>41 || ring.wptr!=offset || ring.rptr!=offset || guard(nullptr))return 1;
 auto p=cpu();for(unsigned i=0;i<n;i++)if(p[offset+i])return 1;
 for(unsigned i=0;i<n;i++)p[offset+i]=words[i];MeizuGmu::barrier(nullptr);
 ring.wptr+=n;const hhr_io io={.guard=guard,.read=read,.write=write,.delay=delay};
 return hhr_kick(&io,&ring) || hhr_idle(&io,&ring);
}
static int post(void*,hhr_result *r){
 if(r!=&ring || !r->init_idle || guard(nullptr))return 1;
 const mzl_io io={nullptr,zapGuard,metadata,copy,scm,scmDelay};
 const mzl_config cfg={(void*)MeizuZap::metadata,MeizuZap::report.metadata,4096,MZL_RESERVATION_BASE,MZL_RESERVATION_BYTES};
 unsigned code=mzl_run(&io,&cfg,&MeizuGmu::secure,&caps,&zap);
 IOLog("MEIZU CP: signed OEM ZAP code=%u phase=%u authenticated=%u; target CPU access closed=%u\n",code,zap.phase,zap.authenticated,closed);
 if(code)return 1;
 const uint32_t mode[]={hhr_pkt7(0x66,1),0};if(submit(mode,2,10))return 1;modeIdle=1;
 uint32_t words[HFC_WORDS];const hfc_io contextIO={nullptr,guard,contextRoot};
 const hfc_config contextConfig={gMeizuGpu.gpu.root_physical,gMeizuGpu.gpu.root_physical,1,1,1,1,1};
 code=hfc_build(&contextIO,&contextConfig,words,HFC_WORDS,&context);
 if(code || submit(words,HFC_WORDS,12))return 1;
 auto source=(const volatile uint8_t*)((uintptr_t)gMeizuGpuMemory.entry(12).backing.cpu+HGKI_CLASS_CURSOR);
 for(unsigned i=0;i<HGKI_BYTES;i++)if(source[i]!=hgki_initial_byte(i))return 1;
 if(submit(hgki_ib,4,37))return 1;MeizuGmu::barrier(nullptr);
 for(unsigned i=0;i<HGKI_BYTES;i++)readback[i]=source[i];
 code=hgki_verify(readback,HGKI_BYTES,&image);imageDone=code==0;
 IOLog("MEIZU GPU IMAGE: code=%u verified=%u CRC=%x firstBad=%u expected=%x actual=%x; 32x32 RGBA 2D only, no Metal claim\n",code,image.verified,image.output_crc,image.first_bad,image.expected,image.actual);
 return code;
}
static int keep(void*,hhr_result *r){
 if(r!=&ring || r->code || r->writebacks!=2 || !zap.authenticated || !modeIdle || !imageDone || guard(nullptr))return 0;
 return fhr_gpu_live_binding(&MeizuGmu::runtime,sizeof(MeizuGmu::runtime),&binding,sizeof(binding))==FHR_OK?1:0;
}
static int run(void*){
 const hhr_io io={nullptr,guard,prepare,aperture,read,write,publish,peek,delay,checkpoint,snapshot,stop,engine,post,keep};
 unsigned code=hhr_run(&io,&ring);
 IOLog("MEIZU CP RESULT: code=%u phase=%u authenticated=%u initIdle=%u writebacks=%u words=%x/%x retained=%u; no userspace accelerator published\n",code,ring.phase,zap.authenticated,ring.init_idle,ring.writebacks,ring.observed[0],ring.observed[1],ring.retained);
 return code || !ring.retained;
}
}
