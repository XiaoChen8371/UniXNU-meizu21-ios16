/* SPDX-License-Identifier: MIT
 * NativeAdreno's actual runtime submit/fence implementation, adopting the
 * initialized same-owner ring without resetting it. Only fixed source-bound
 * CP_BLIT batches are admitted here; all resources remain retained to reset.
 */
#ifndef MEIZU21_GPU_NATIVE_SUBMIT_INC
#define MEIZU21_GPU_NATIVE_SUBMIT_INC
#include "NativeAdrenoRing.h"
static struct {
 NativeAdrenoRing ring;unsigned once,active,adopted,iteration,completed,published,pending,code;
 uint32_t end=51,expected_end,seq,observed,irq,protect,status,busy,rptr,wptr,crc;
 uint64_t start_us,elapsed_us,submit_us,wait_us;unsigned last_phase;
} gMeizu21Submit;
#ifdef MEIZU21_FULL_HOST_NATIVE_HOST_TEST
static uint64_t meizu21SubmitHostNow(void);
#endif
static uint64_t meizu21SubmitNow(void*){
#ifdef MEIZU21_FULL_HOST_NATIVE_HOST_TEST
 return meizu21SubmitHostNow();
#else
 uint64_t ns=0;absolutetime_to_nanoseconds(mach_absolute_time(),&ns);return ns/1000;
#endif
}
static bool meizu21ApiInOperation(void);
static bool meizu21ApiActive(void);
static bool meizu21ApiTlbValue(uint64_t);
static int meizu21ApiPublish(const volatile uint32_t*,size_t);
static int meizu21SubmitGuard(void){return !gMeizu21Submit.active || !gMeizu21Gfx.complete || !gMeizu21Gfx.zap.authenticated || meizu21CpGuard(nullptr);}
static int meizu21SubmitRead(void*,uint32_t reg,uint32_t*v){
 const uint32_t allowed[]={0x800,0x801,0x802,0x804,0x805,0xa98,0xa99,0x806,0x807,0x808};
 bool yes=false;for(auto r:allowed)if(reg==r)yes=true;
 return !v || !yes || meizu21SubmitGuard()?1:meizu21FullRaw32(0x3d00000+4*reg,v);
}
static int meizu21SubmitBarrier(void*){if(meizu21SubmitGuard())return 1;meizu21StockFullBarrier();return 0;}
static int meizu21SubmitWrite(void*,uint32_t reg,uint32_t v){
 auto&s=gMeizu21Submit;if(meizu21SubmitGuard() || reg!=0x807 || !s.adopted || !s.published || s.pending || v!=s.expected_end || v>=HHR_WORDS)return 1;
 s.pending=1;
 for(unsigned i=0;i<200;i++){uint32_t fence=0;if(meizu21SubmitGuard() || meizu21CpStore(0x3d0201c,v) || meizu21FullRaw32(0x3d8ec4c,&fence))return 1;if(!(fence&1)){s.end=v;return 0;}IODelay(10);}
 return 1;
}
// The hint reads only this boot's retained, Normal-NC CP completion word.
// The pointer is set once after adoptLive and an AT read verifies the exact
// backing PA/cache attribute; the owner never releases it before reset.
// No MMIO, cache invalidation, ring accounting or error state is changed here.
static const volatile uint32_t *meizu21SubmitFenceHint=nullptr;
extern "C" bool native_adreno_board_fence_pending(uint32_t fence) {if(MeizuProvider::selected())return MeizuProvider::fencePending(fence);
 const volatile uint32_t *word=meizu21SubmitFenceHint;
 if(!word || !fence)return false;
 const uint32_t seen=*word;meizu21StockReadBarrier();
 return seen<fence;
}
static int meizu21SubmitAcquire(void*,volatile uint32_t*words,size_t bytes){
 if(meizu21SubmitGuard() || words!=meizu21CpCpu()+(HHR_SCRATCH+0x100-HHR_RING)/4 || bytes!=64)return 1;meizu21StockFullBarrier();return 0;
}
static int meizu21SubmitPublish(void*,const volatile uint32_t*words,size_t bytes){
 if(meizu21ApiActive())return meizu21ApiPublish(words,bytes);
 auto&s=gMeizu21Submit;if(meizu21SubmitGuard() || !s.adopted || !s.iteration || s.iteration>64 || s.published || words!=meizu21CpCpu() || bytes!=HHR_BYTES)return 1;
 const uint32_t fence=HHR_SCRATCH+0x104,bv=HHR_SCRATCH+0x10c,seq=s.iteration;
 const uint32_t expected[]={
  hhr_pkt7(0x17,1),0x80000001,hhr_pkt7(0x46,1),0x32,hhr_pkt7(0x46,1),0x33,hhr_pkt7(0x26,0),hhr_pkt7(0x17,1),3,hhr_pkt7(0x65,1),0x101,
  0x70bf8003,HGKI_COMMAND,0,HGKI_SELECTED_COMMAND_WORDS,
  0x48088501,seq,hhr_pkt7(0x17,1),1,hhr_pkt7(0x46,1),0x18,hhr_pkt7(0x46,1),0x19,hhr_pkt7(0x17,1),2,
  hhr_pkt7(0x46,4),0x08000031,bv,0,seq,hhr_pkt7(0x17,1),1,hhr_pkt7(0x14,4),0,bv,0,seq,
  hhr_pkt7(0x46,4),0x88000031,fence,0,seq,hhr_pkt7(0x17,1),3,hhr_pkt7(0x65,1),0x100};
 static_assert(sizeof(expected)/sizeof(expected[0])==46,"canonical fixed framed batch");
 for(unsigned i=0;i<46;i++)if(words[(s.end+i)&(HHR_WORDS-1)]!=expected[i])return 1;
 s.expected_end=(s.end+46)&(HHR_WORDS-1);s.published=1;meizu21StockFullBarrier();return 0;
}
static int meizu21SubmitIdle(void*){if(meizu21SubmitGuard())return 1;IODelay(50);return 0;}
static int meizu21SubmitDrainPointers(void){
 auto&s=gMeizu21Submit;
 for(unsigned i=0;i<1000;i++){
  if(meizu21SubmitGuard() || meizu21FullRaw32(0x3d02018,&s.rptr) || meizu21FullRaw32(0x3d0201c,&s.wptr) ||
    meizu21FullRaw32(0x3d00840,&s.status) || meizu21FullRaw32(0x3d8ec30,&s.busy) ||
    meizu21FullRaw32(0x3d00804,&s.irq) || meizu21FullRaw32(0x3d02084,&s.protect))return 1;
  if(s.protect || (s.irq&~((1u<<0)|(1u<<17)|(1u<<18)|(1u<<20))))return 1;
  if(s.rptr==s.end && s.wptr==s.end && !(s.status&~1u) && !(s.busy&(1u<<23)))return 0;
  IODelay(50);
 }return 1;
}
#include "Meizu21GpuNativeVm.inc"
#include "Meizu21GpuNativeClient.inc"
static int meizu21VmDynamicBatch(void);
static void meizu21RuntimeAtStop(void){
 auto&s=gMeizu21Submit;auto&r=gMeizu21Cp.ring;
 if(s.once || r.phase!=7 || r.code || !gMeizu21Gfx.complete)return;s.once=1;s.active=1;s.start_us=meizu21SubmitNow(nullptr);s.last_phase=1;
 if(r.rptr!=51 || r.wptr!=51 || meizu21SubmitGuard() || !meizu21FullLease() || !meizu21FullTables()){s.code=1;goto done;}
 {const NativeAdrenoRingIo io={nullptr,meizu21SubmitWrite,meizu21SubmitRead,meizu21SubmitBarrier};const NativeAdrenoRingCache cache={nullptr,meizu21SubmitPublish,meizu21SubmitAcquire};
  s.code=gMeizu21Submit.ring.adoptLive(&io,&cache,(void*)meizu21CpCpu(),HHR_BYTES,HHR_RING,(void*)(meizu21CpCpu()+(HHR_SCRATCH+0x100-HHR_RING)/4),64,HHR_SCRATCH+0x100,51);if(s.code)goto done;}
 s.adopted=1;s.last_phase=2;
 {const auto&e=gMeizu21FullMemory.entry(12);
  const uint64_t offset=0xc0000+(HHR_SCRATCH+0x104-HHR_RING);
  const uintptr_t address=(uintptr_t)e.backing.cpu+offset;uint64_t translation=0;
  if(offset+sizeof(uint32_t)<=e.request.owned_bytes &&
     meizu21FullHostAt(address,false,&translation) && !(translation&1) &&
     (translation>>56)==0x44 &&
     ((translation&UINT64_C(0x0000fffffffff000))|(address&4095))==e.backing.physical+offset)
   meizu21SubmitFenceHint=(const volatile uint32_t*)address;
  IOLog("MEIZU21 FENCE HINT: enabled=%u; retained exact-PA Normal-NC word; locked completion still mandatory\n",meizu21SubmitFenceHint!=nullptr);
 }
 for(s.iteration=1;s.iteration<=32;s.iteration++){
  if(meizu21SubmitGuard() || (s.completed && meizu21SubmitDrainPointers())){s.code=2;goto done;}
  {auto*output=(volatile uint8_t*)((uintptr_t)gMeizu21FullMemory.entry(12).backing.cpu+HGKI_CLASS_CURSOR+5*4096);for(unsigned i=0;i<4096;i++)output[i]=0x6d;meizu21StockFullBarrier();}
  s.published=s.pending=0;s.last_phase=3;
  {uint64_t before=meizu21SubmitNow(nullptr);s.code=s.ring.submitFramed(hgki_ib,4,&s.seq);s.submit_us+=meizu21SubmitNow(nullptr)-before;if(s.code || s.seq!=s.iteration || !s.pending){if(!s.code)s.code=3;goto done;}}
  s.last_phase=4;
  {const NativeAdrenoRingClock clock={nullptr,meizu21SubmitNow,meizu21SubmitIdle};uint64_t before=meizu21SubmitNow(nullptr);s.code=s.ring.wait(s.seq,&clock,100000,&s.observed);s.wait_us+=meizu21SubmitNow(nullptr)-before;if(s.code || s.observed!=s.iteration){if(!s.code)s.code=4;goto done;}}
  s.last_phase=5;if(meizu21SubmitDrainPointers()){s.code=5;goto done;}
  meizu21GfxReadImage();{hgki_result checked{};s.code=hgki_verify(gMeizu21Gfx.readback,HGKI_BYTES,&checked);s.crc=checked.output_crc;if(s.code || !checked.verified){if(!s.code)s.code=6;goto done;}}
  ++s.completed;
  if(s.iteration==1 || s.iteration==8 || s.iteration==16 || s.iteration==32)IOLog("MEIZU21 NATIVE SUBMIT STEP: frames=%u sequence=%u observed=%u RPTR=%u WPTR=%u CRC=%08x IRQ=%08x; actual NativeAdrenoRing\n",s.completed,s.seq,s.observed,s.rptr,s.wptr,s.crc,s.irq);
 }
 s.last_phase=6;
 if(meizu21VmDynamicBatch()){IOLog("MEIZU21 NATIVE VM STOP: code=%u phase=%u maps=%u unmaps=%u draws=%u offset=%x op=%u value=%llx\n",gMeizu21Vm.code,gMeizu21Vm.phase,gMeizu21Vm.maps,gMeizu21Vm.unmaps,gMeizu21Vm.draws,gMeizu21Vm.last_offset,gMeizu21Vm.last_op,gMeizu21Vm.last_value);s.code=7;goto done;}
 if(meizu21NativeClientBatch()){s.code=8;goto done;}
done:
 s.elapsed_us=meizu21SubmitNow(nullptr)-s.start_us;
 IOLog("MEIZU21 NATIVE SUBMIT RESULT: code=%u phase=%u adopted=%u completed=%u/80 seq=%u observed=%u pending=%u RPTR=%u WPTR=%u CRC=%08x IRQ=%08x CP-fault=%08x elapsed-us=%llu submit-us=%llu wait-us=%llu; no user-client or desktop claim\n",s.code,s.last_phase,s.adopted,s.completed,s.seq,s.observed,s.pending,s.rptr,s.wptr,s.crc,s.irq,s.protect,s.elapsed_us,s.submit_us,s.wait_us);
 if(s.rptr==s.wptr && s.rptr==s.end){r.rptr=s.rptr;r.wptr=s.wptr;}
 if(s.code || s.completed!=80)r.code=HHR_POST_INIT;s.active=0;
}
#endif
