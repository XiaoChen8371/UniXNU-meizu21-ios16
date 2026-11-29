/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Fixed r131 CP_INIT/two-MEM_WRITE profile. No PAS, secure-mode transition,
 * arbitrary IB, shaders, user submissions or resource reclamation.
 */
#ifndef MEIZU21_GPU_NATIVE_CP_INC
#define MEIZU21_GPU_NATIVE_CP_INC
#include "GpuHostRing.h"
static void meizu21RuntimeAtStop(void);
static int meizu21GfxPrepare(void);
static int meizu21GfxCapabilities(void);
static unsigned meizu21GfxCanaryBase(void);
static bool meizu21GfxRingWrite(uint32_t,uint32_t);
static struct {
 hhr_result ring;ggs_state aperture;
 unsigned active,once,prepared,aperture_kind,aperture_ok,enabled,stopping,isolated,stop_stage;
 unsigned published,peeked,reads,writes,smc_calls,record_verified,save_attempted,save_returned;
 uint32_t ack[3];uint64_t roots[4];
} gMeizu21Cp;
#ifdef MEIZU21_FULL_HOST_NATIVE_HOST_TEST
static int meizu21CpHostSmc(ggs_regs*);
#endif
static bool meizu21CpReadAllowed(uint32_t a){
 const uint32_t addresses[]={0x3d02600,0x3d02604,0x3d00058,0x3d0005c,0x3d0f114,0x3d0f118,0x3d02800,0x3d3e00c,0x3d3e000,0x3d3e004,0x3d3e008,0x3d02000,0x3d02004,0x3d02008,0x3d02010,0x3d02014,0x3d02018,0x3d0201c,0x3d02020,0x3d02a60,0x3d02a64,0x3d00840,0x3d00804,0x3d02084,0x3d8ec30,0x3d8ec4c};
 for(auto x:addresses)if(a==x)return true;return false;
}
static bool meizu21CpBusLease(void){
 auto&c=gMeizu21Cp;auto&p=gMeizu21Full;if(!c.active || !p.active || p.lost || p.stage!=FHR_PRE_CP_BOUNDARY || p.held!=FHG_ALL || !p.zero_held || !p.record_published || !meizu21FullConfig() || !meizu21FullPower())return false;
 uint32_t v=0;uint64_t q=0;
 if(meizu21FullRaw32(0x3d7e340,&v) || (v&3) || meizu21FullRaw32(0x3d8ec40,&v) || v)return false;
 for(unsigned i=0;i<3;i++){const uint32_t smr=i?0x80000000u+(i-1):0x80000005u;if(meizu21FullRaw32(0x3da0800+4*i,&v) || v!=smr || meizu21FullRaw32(0x3da0c00+4*i,&v) || v!=(i?0u:2u))return false;}
 const uint32_t roots[]={0x3dc0020,0x3dc0028,0x3dc2020,0x3dc2028};const uint64_t wanted[]={p.gpu_fields[5],p.gpu_fields[6],p.stock.encoded[5],p.stock.encoded[6]};
 for(unsigned i=0;i<4;i++)if(meizu21FullRaw64(roots[i],&q) || q!=wanted[i])return false;
 return true;
}
static int meizu21CpGuard(void*){
 auto&c=gMeizu21Cp;uint32_t v=0;if(!meizu21CpBusLease() || c.stopping || c.isolated)return 1;
 if(!c.enabled && (meizu21FullRaw32(0x3d8ec30,&v) || (v&(1u<<23))))return 1;
 const uint32_t faults[]={0x3da0048,0x3dc0058,0x3dc2058};for(unsigned i=0;i<3;i++)if(meizu21FullRaw32(faults[i],&v) || (v&(i?0xc00001feu:0xffffffffu)))return 1;
 return 0;
}
static int meizu21CpRead(void*,uint32_t a,uint32_t*v){if(!v || !meizu21CpReadAllowed(a) || meizu21CpGuard(nullptr))return 1;++gMeizu21Cp.reads;return meizu21FullRaw32(a,v);}
static int meizu21CpStore(uint32_t a,uint32_t v){
 auto*ptr=meizu21FullPointer(a,4);if(!ptr)return 1;auto&p=gMeizu21Full;p.last_address=a;p.last_op=2;p.last_width=4;p.last_value=v;p.last_attempted=1;p.last_returned=0;
 *reinterpret_cast<volatile uint32_t*>(ptr)=v;meizu21StockWriteBarrier();p.last_returned=1;++p.writes;++gMeizu21Cp.writes;return 0;
}
static int meizu21CpWrite(void*,uint32_t a,uint32_t v){
 auto&c=gMeizu21Cp;auto&r=c.ring;if(!c.prepared || meizu21CpGuard(nullptr))return 1;
 const uint32_t addresses[]={0x3d02000,0x3d02004,0x3d02008,0x3d02010,0x3d02014,0x3d02a60,0x3d02a64};
 const uint32_t values[]={HHR_RING,0,0x20c,HHR_SCRATCH+0x100,0,HHR_SCRATCH+0x108,0};bool allowed=false;
 for(unsigned i=0;i<7;i++)if(r.phase==2 && !c.enabled && a==addresses[i] && v==values[i])allowed=true;
 if(a==0x3d02020 && v==1 && r.phase==3 && r.enabled && !c.enabled && c.published==1 && c.aperture_ok){allowed=true;c.enabled=1;}
 if(a==0x3d0201c && c.enabled && v==r.wptr && ((r.phase==4 && (v==10 || meizu21GfxRingWrite(a,v))) || (r.phase==5 && v==meizu21GfxCanaryBase()+5) || (r.phase==6 && v==meizu21GfxCanaryBase()+10)))allowed=true;
 return allowed?meizu21CpStore(a,v):1;
}
static volatile uint32_t*meizu21CpCpu(void){return (volatile uint32_t*)((uintptr_t)gMeizu21FullMemory.entry(12).backing.cpu+0xc0000);}
static int meizu21CpPrepare(void*){
 auto&c=gMeizu21Cp;if(c.prepared || meizu21CpGuard(nullptr) || !meizu21FullLease() || !meizu21FullTables())return 1;
 auto*cpu=meizu21CpCpu();for(unsigned i=0;i<0x40000/4;i++)if(cpu[i])return 1;
 const uint32_t a[]={0x3d0f114,0x3d00058,0x3d02800,0x3d3e00c,0x3d3e000,0x3d3e004,0x3d3e008};
 for(unsigned i=0;i<7;i++){uint32_t before=0,after=0;if(meizu21CpGuard(nullptr) || meizu21FullRaw32(a[i],&before) || meizu21CpStore(a[i],0) || meizu21FullRaw32(a[i],&after) || after)return 1;}
 c.prepared=1;return meizu21GfxPrepare() || meizu21CpGuard(nullptr);
}
static int meizu21CpSmc(void*,ggs_regs*r){
 auto&c=gMeizu21Cp;if(!r || meizu21CpGuard(nullptr) || r->x[7])return 1;
 const uint64_t fn=c.aperture_kind==1?0x42000601:0x42000c1b;
 if(!((r->x[0]==fn && !r->x[6]) || (r->x[0]==1 && c.aperture.last_output.x[0]==1 && r->x[6]==c.aperture.last_output.x[6])))return 1;
 if(c.aperture_kind==1){if(r->x[1]!=1 || r->x[2]!=0x02000c1b || r->x[3] || r->x[4] || r->x[5])return 1;}
 else if(c.aperture_kind!=2 || r->x[1]!=4 || r->x[2]!=0xffff0000u || r->x[3]!=0xffffffffu || r->x[4]!=0xffffffffu || r->x[5]!=0xffffffffu)return 1;
 ++c.smc_calls;
#ifdef MEIZU21_FULL_HOST_NATIVE_HOST_TEST
 return meizu21CpHostSmc(r);
#else
 return ggs_aarch64_call(nullptr,r);
#endif
}
static int meizu21CpBusyDelay(void*,unsigned ms){if(ms!=GGS_BUSY_DELAY_MS || meizu21CpGuard(nullptr))return 1;IOSleep(ms);return meizu21CpGuard(nullptr);}
static int meizu21CpAperture(void*){
 auto&c=gMeizu21Cp;if(!c.prepared || c.aperture_kind || meizu21CpGuard(nullptr))return 1;
 c.aperture.convention_verified=gMeizu21GpuSecureCx.scm.convention_verified;c.aperture.init_succeeded=gMeizu21GpuSecureCx.scm.init_succeeded;
 const ggs_ops ops={nullptr,meizu21CpSmc,meizu21CpBusyDelay,nullptr};c.aperture_kind=1;
 if(ggs_exchange(&ops,&c.aperture,0x42000601,0x02000c1b) || !c.aperture.last_output.x[1])return 1;c.aperture_kind=2;
 const ggs_regs request={{0x42000c1b,4,0xffff0000u,0xffffffffu,0xffffffffu,0xffffffffu,0,0}};
 if(ggs_exchange_frame(&ops,&c.aperture,&request) || c.aperture.last_output.x[0] || meizu21CpGuard(nullptr))return 1;c.aperture_ok=1;return meizu21GfxCapabilities();
}
static int meizu21CpPublish(void*,unsigned offset,const uint32_t*words,unsigned count){
 auto&c=gMeizu21Cp;auto&r=c.ring;if(!words || meizu21CpGuard(nullptr))return 1;
 const uint32_t init[]={0x70970001,0x08000000,0x70c80007,0x94b,3,0x20000000,2,HHR_RECORD,0,0x80000000};
 const uint32_t packet[]={0x703d8003,(uint32_t)HHR_SCRATCH+(r.phase==6?4u:0u),0,0xc0ffee00u+(r.phase==6?1:0),0x70928000};
 const uint32_t*expected=nullptr;
 if(r.phase==2 && offset==0 && count==10 && !c.published)expected=init;
 else if(r.phase==5 && offset==meizu21GfxCanaryBase() && count==5 && c.published==1)expected=packet;
 else if(r.phase==6 && offset==meizu21GfxCanaryBase()+5 && count==5 && c.published==2)expected=packet;
 if(!expected)return 1;auto*cpu=meizu21CpCpu();for(unsigned i=0;i<count;i++)if(words[i]!=expected[i] || cpu[offset+i])return 1;
 for(unsigned i=0;i<count;i++)cpu[offset+i]=words[i];meizu21StockFullBarrier();
 for(unsigned i=0;i<count;i++)if(cpu[offset+i]!=words[i])return 1;++c.published;return meizu21CpGuard(nullptr);
}
static int meizu21CpPeek(void*,unsigned i,uint32_t*v){if(!v || i>1 || meizu21CpGuard(nullptr))return 1;meizu21StockFullBarrier();*v=meizu21CpCpu()[HHR_WORDS+i];++gMeizu21Cp.peeked;return 0;}
static int meizu21CpDelay(void*,unsigned us){if((us!=10 && us!=100) || !meizu21CpBusLease())return 1;IODelay(us);return 0;}
static int meizu21CpCheckpoint(void*){return gMeizu21Cp.enabled || !gMeizu21Cp.aperture_ok || !gMeizu21Cp.prepared || !meizu21FullLease() || meizu21CpGuard(nullptr);}
static int meizu21CpEngine(void*){return !gMeizu21Cp.enabled || meizu21CpGuard(nullptr);}
static void meizu21CpSnapshot(void*,unsigned stage){if(stage==4)meizu21RuntimeAtStop();const auto&r=gMeizu21Cp.ring;IOLog("MEIZU21 NATIVE CP STEP: %u phase=%u code=%u kicks=%u RPTR=%u WPTR=%u idle=%u writebacks=%u words=%08x/%08x OP=%u A=%08x V=%08x valid=%u; RAM only\n",stage,r.phase,r.code,r.kicks,r.rptr,r.wptr,r.init_idle,r.writebacks,r.observed[0],r.observed[1],r.last_operation,r.last_address,r.last_value,r.last_valid);}
static int meizu21CpStop(void*,uint32_t){
 auto&c=gMeizu21Cp;if(c.stopping || !c.enabled || !meizu21CpBusLease())return 1;c.stopping=1;c.stop_stage=1;
 gMeizu21Full.reset_attempted=1;if(meizu21CpStore(0x3d7e000,1))return 1;uint32_t reset=0;if(meizu21FullRaw32(0x3d7e000,&reset) || reset!=1)return 1;gMeizu21Full.reset_returned=1;
 const uint32_t a[]={0x3d00058,0x3d0f114,0x3d0f114},ack[]={0x3d0005c,0x3d0f118,0x3d0f118},value[]={1,1,2};
 for(unsigned i=0;i<3;i++){c.stop_stage=2+i;if(!meizu21CpBusLease() || meizu21CpStore(a[i],value[i]))return 1;bool ok=false;for(unsigned j=0;j<1000;j++){if(!meizu21CpBusLease() || meizu21FullRaw32(ack[i],&c.ack[i]))return 1;if((c.ack[i]&value[i])==value[i]){ok=true;break;}IODelay(10);}if(!ok)return 1;}
 if(!meizu21CpBusLease() || !meizu21FullLease() || !meizu21FullTables())return 1;c.stop_stage=5;c.isolated=1;return 0;
}
#include "Meizu21GpuNativeGfx.inc"
#include "Meizu21GpuNativeSubmit.inc"
static void meizu21FullReport(void);
static void meizu21CpSaveFinal(void);
#include "Meizu21GpuNativeLive.inc"
static int meizu21CpAfterPrepare(void*){
 auto&c=gMeizu21Cp;if(c.once)return 1;c.once=1;c.active=1;
 const hhr_io ops={nullptr,meizu21CpGuard,meizu21CpPrepare,meizu21CpAperture,meizu21CpRead,meizu21CpWrite,meizu21CpPublish,meizu21CpPeek,meizu21CpDelay,meizu21CpCheckpoint,meizu21CpSnapshot,meizu21CpStop,meizu21CpEngine,meizu21GfxPostInit,meizu21CpKeepLive};
 unsigned code=hhr_run(&ops,&c.ring);
 IOLog("MEIZU21 NATIVE CP RESULT: code=%u phase=%u enabled=%u kicks=%u init-idle=%u writebacks=%u RPTR=%u WPTR=%u words=%08x/%08x stop=%u/%u ACK=%x/%x/%x SMC=%u; PAS/ZAP/2D in GFX RESULT, no Metal\n",code,c.ring.phase,c.enabled,c.ring.kicks,c.ring.init_idle,c.ring.writebacks,c.ring.rptr,c.ring.wptr,c.ring.observed[0],c.ring.observed[1],c.stop_stage,c.isolated,c.ack[0],c.ack[1],c.ack[2],c.smc_calls);
 if(c.ring.retained){IOLog("MEIZU21 NATIVE CP LIVE: retained=1 stopped=0 reset=0;84 native GPU jobs and independent UFS coexistence verified\n");return code;}
 meizu21GfxAfterStop();c.active=0;return code || !c.isolated;
}
static bool meizu21CpFinalSaveGate(void){
 const auto&c=gMeizu21Cp;const auto&p=gMeizu21Full;
 if(c.active || c.once!=1 || !c.enabled || !c.isolated || c.stop_stage!=5 || !(c.ack[0]&1) || !(c.ack[1]&1) || !(c.ack[2]&2) ||
  p.active || p.lost || !p.reset_attempted || !p.reset_returned || p.held!=FHG_ALL || !p.zero_held || !meizu21FullLease() || !meizu21FullTables())return false;
 for(unsigned i=0;i<7;i++){uint32_t v=0;if(meizu21FullRaw32(hsnp_gate_address(i),&v) || (v&hsnp_gate_mask(i))!=hsnp_gate_value(i))return false;}
 uint32_t reset=0,gx=0,arb=0;
 return !meizu21FullRaw32(0x3d7e000,&reset) && reset==1 && !meizu21FullRaw32(0x3d0005c,&gx) && (gx&1) && !meizu21FullRaw32(0x3d0f118,&arb) && (arb&3)==3;
}
static void meizu21CpSaveFinal(void){
 auto&c=gMeizu21Cp;
 if(!meizu21CpFinalSaveGate()){IOLog("MEIZU21 NATIVE CP LOG: no qualified bus isolation; retain/noFS\n");return;}
 c.save_attempted=1;IOLog("MEIZU21 NATIVE CP LOG: CM3 reset1 plus fresh GX/client/arb halt ACK1/3/3; all BO retained, no route/unmap/free; saving terminal records\n");
 meizu21_ufs_checkpoint("CP terminal records after real CM3-reset and three GPU/GBIF halt acknowledgements; no resources released",0);
 c.save_returned=1;IOLog("MEIZU21 NATIVE CP LOG: save returned; retained PSCI recovery next\n");
}
#endif
