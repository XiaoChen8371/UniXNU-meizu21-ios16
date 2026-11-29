// SPDX-License-Identifier: BSD-2-Clause-Patent
// Adapted from UniXNU-sheng package/GpuPowerProbe.cpp coherenceProbe at
// 08cde20edc3254ed6f7df8d0f5384fb887786e8f. Same dirty-read and clean-resident
// write proofs, adapted to exclusive CPU16K pages and houji's retained owner.
// Mode 4 stops after qualification. Private opt-in mode 5 proceeds to the
// bounded desktop only after both copy and WB rendering proofs pass this boot.
#ifndef MEIZU21_GPU_COHERENCE_PROBE_INC
#define MEIZU21_GPU_COHERENCE_PROBE_INC
#include "Meizu21GpuCoherencePolicy.h"
#include "Adreno740/NativeAdrenoCoherencePolicy.h"
extern "C" vm_offset_t ml_io_map_unmappable(vm_offset_t,vm_size_t,uint32_t);
extern "C" volatile uint32_t native_adreno_io_coherent;
static struct {
 NativeAdrenoMemory backing,imported;
 uint64_t handle,physical[4],alias[4];
 unsigned active,phase,code,attempts,dirty,read_new,read_old,write_new,dram_new,direction;
 unsigned copies,command_mapped,unmapped,pass,done;
 unsigned draws,render_pass,render_bad_byte;uint32_t render_crc;
 unsigned view_page,view_sub;
 uint64_t cached_par,uncached_par;
 uint64_t started_us;
} gMeizu21Coherence;
static bool meizu21CoherenceTlbValue(uint64_t value) {
 uint64_t page=value&UINT64_C(0x0000ffffffffffff);
 return gMeizu21Coherence.active && meizu21ApiInOperation() &&
  (value>>48)==0x751 && ((page>=0x40008 && page<0x4000c) || (page>=0x40010 && page<0x40020));
}
static int meizu21CoherencePublish(const volatile uint32_t *words,size_t bytes) {
 auto &p=gMeizu21Coherence;auto &s=gMeizu21Submit;
 if(!p.active || (gMeizu21Live.mode!=4 && gMeizu21Live.mode!=5) || gMeizu21Api.phase!=12 || !meizu21ApiInOperation() ||
    meizu21SubmitGuard() || s.published || s.pending || words!=meizu21CpCpu() || bytes!=HHR_BYTES ||
    p.direction>3 || s.iteration!=s.ring.lastSubmitted()+1 || !p.command_mapped || !p.handle)return 1;
 uint32_t command[7];const unsigned count=p.direction<2?7:HGKI_SELECTED_COMMAND_WORDS;
 if(p.direction<2 && !meizu21CoherenceCopyPlan(p.direction,command))return 1;
 auto *actual=(const volatile uint32_t*)gMeizu21Api.bo[2]->mapping();
 for(unsigned i=0;i<count;i++){
  uint32_t expected=0;
  if(p.direction<2)expected=command[i];else if(!meizu21CoherenceDrawWord(p.direction,i,&expected))return 1;
  if(actual[i]!=expected)return 1;
 }
 const uint32_t seq=s.iteration,bv=HHR_SCRATCH+0x10c,fence=HHR_SCRATCH+0x104;
 const uint32_t expected[]={
  hhr_pkt7(0x17,1),0x80000001,hhr_pkt7(0x46,1),0x32,hhr_pkt7(0x46,1),0x33,hhr_pkt7(0x26,0),hhr_pkt7(0x17,1),3,hhr_pkt7(0x65,1),0x101,
  0x70bf8003,(uint32_t)Meizu21CoherenceCommandVa,0,count,
  0x48088501,seq,hhr_pkt7(0x17,1),1,hhr_pkt7(0x46,1),0x18,hhr_pkt7(0x46,1),0x19,hhr_pkt7(0x17,1),2,
  hhr_pkt7(0x46,4),0x08000031,bv,0,seq,hhr_pkt7(0x17,1),1,hhr_pkt7(0x14,4),0,bv,0,seq,
  hhr_pkt7(0x46,4),0x88000031,fence,0,seq,hhr_pkt7(0x17,1),3,hhr_pkt7(0x65,1),0x100};
 static_assert(sizeof(expected)/sizeof(expected[0])==46,"qualified framed copy");
 for(unsigned i=0;i<46;i++)if(words[(s.end+i)&(HHR_WORDS-1)]!=expected[i])return 1;
 s.expected_end=(s.end+46)&(HHR_WORDS-1);s.published=1;meizu21StockFullBarrier();return 0;
}
static bool meizu21CoherenceSubmit(unsigned direction) {
 auto &p=gMeizu21Coherence;auto &s=gMeizu21Submit;uint32_t command[7];
 if(direction>3 || !meizu21VmIdle() || gMeizu21Api.submit.outstanding() ||
    (direction<2 && !meizu21CoherenceCopyPlan(direction,command)))return false;
 p.direction=direction;
 const unsigned count=direction<2?7:HGKI_SELECTED_COMMAND_WORDS;
 static_assert(HGKI_SELECTED_COMMAND_WORDS*4<=Meizu21CoherencePage,"owned command page");
 auto *dst=(volatile uint32_t*)gMeizu21Api.bo[2]->mapping();
 for(unsigned i=0;i<count;i++){
  uint32_t word=0;
  if(direction<2)word=command[i];else if(!meizu21CoherenceDrawWord(direction,i,&word))return false;
  dst[i]=word;
 }
 meizu21StockFullBarrier();s.published=s.pending=0;s.iteration=s.ring.lastSubmitted()+1;
 const uint32_t ib[]={0x70bf8003,(uint32_t)Meizu21CoherenceCommandVa,0,count};
 // Deliberately use the raw owned ring, as upstream cpFence does. Going
 // through Submit::submit would clean every mapped page and invalidate the
 // experiment. Both BO mappings/references stay held until proven idle.
 if(s.ring.submitFramed(ib,4,&s.seq) || s.seq!=s.iteration || !s.pending)return false;
 if(s.ring.wait(s.seq,&gMeizu21Api.clock,200000,&s.observed) || s.observed!=s.seq ||
    meizu21SubmitDrainPointers() || !meizu21VmIdle())return false;
 if(direction<2)++p.copies;else ++p.draws;++s.completed;return true;
}
static bool meizu21CoherenceOwned(void) {
 auto &p=gMeizu21Coherence;auto &b=p.backing;NativeAdrenoCpuState cpu{};
 if(NativeAdrenoQueryCpuPages(&cpu) || cpu.kernel_page_bytes!=Meizu21CoherencePage || cpu.cpu_page_shift!=14 ||
    !b.backed() || b.imported() || b.quarantined() || b.writeCombined() || !b.mapping() ||
    b.cpuPageBytes()!=Meizu21CoherencePage || b.bytes()!=Meizu21CoherenceBytes || b.ownedBytes()!=Meizu21CoherenceBytes ||
    b.ownedSpanCount()!=1 || b.spanCount()!=1 || b.deviceReferences())return false;
 const auto &span=b.ownedSpans()[0];
 if(span.offset || span.bytes!=Meizu21CoherenceBytes || !span.physical || (span.physical&(Meizu21CoherencePage-1)) ||
    span.physical>=(UINT64_C(1)<<36) || Meizu21CoherenceBytes>(UINT64_C(1)<<36)-span.physical)return false;
 auto overlaps=[&](uint64_t pa,uint64_t bytes){return hzr_overlap(span.physical,span.bytes,pa,bytes);};
 for(unsigned i=0;i<15;i++){const auto &e=gMeizu21FullMemory.entry(i);if(overlaps(e.backing.physical,e.request.owned_bytes))return false;}
 for(unsigned i=0;i<3;i++){const auto &e=gMeizu21GpuExternalCanary.info[i];if(overlaps(e.pa,e.owned))return false;}
 for(unsigned i=0;i<9;i++){const auto &e=gMeizu21FirmwareMemory.info[i];if(overlaps(e.pa,e.owned))return false;}
 for(unsigned i=0;i<3;i++)for(size_t j=0;j<gMeizu21Api.bo[i]->ownedSpanCount();j++){
  const auto &e=gMeizu21Api.bo[i]->ownedSpans()[j];if(overlaps(e.physical,e.bytes))return false;
 }
 if(overlaps(gMeizu21Live.dma_pa,gMeizu21Live.dma_owned))return false;
 for(unsigned i=0;i<4;i++)p.physical[i]=span.physical+i*Meizu21CoherencePage;
 return true;
}
static bool meizu21CoherenceCpuViews(void) {
 auto &p=gMeizu21Coherence;
 for(unsigned page=0;page<4;page++)for(unsigned sub=0;sub<4;sub++){
  uint64_t offset=sub*4096+0x5a,va=(uintptr_t)p.backing.mapping()+page*Meizu21CoherencePage+offset;
  uint64_t cached=0,uncached=0;
  bool translated=meizu21FullHostAt(va,false,&cached) && meizu21FullHostAt(p.alias[page]+offset,false,&uncached);
  p.view_page=page;p.view_sub=sub;p.cached_par=cached;p.uncached_par=uncached;
  if(!translated ||
     (cached&1) || (uncached&1) || (cached>>56)!=0xff ||
     !meizu21CoherenceUncachedAttribute(uncached>>56) ||
     ((cached&UINT64_C(0x0000fffffffff000))|(va&4095))!=p.physical[page]+offset ||
     ((uncached&UINT64_C(0x0000fffffffff000))|((p.alias[page]+offset)&4095))!=p.physical[page]+offset)return false;
 }
 return true;
}
static int meizu21CoherenceRun(void) {
 auto &p=gMeizu21Coherence;auto &a=gMeizu21Api;
 if(p.active || (gMeizu21Live.mode!=4 && gMeizu21Live.mode!=5) || native_adreno_io_coherent ||
    a.phase!=10 || !meizu21FullKeepLive(nullptr) || a.submit.outstanding())return 1;
 p.active=1;p.started_us=meizu21SubmitNow(nullptr);p.phase=1;a.phase=12;
 p.code=p.backing.allocate(Meizu21CoherenceBytes,36,true,Meizu21CoherenceBytes,false);if(p.code)return 2;
 if(!meizu21CoherenceOwned())return 3;
 // Create aliases before dirtying any line. Confirm that their creation did
 // not silently turn the original CPU mapping uncached. All aliases remain
 // pinned until reset, including any failed/precondition-inconclusive test.
 for(unsigned i=0;i<4;i++){
  p.alias[i]=ml_io_map_unmappable(p.physical[i],Meizu21CoherencePage,0x7);
  if(!p.alias[i])return 4;
 }
 if(!meizu21CoherenceCpuViews())return 5;
 p.code=p.imported.importTask(kernel_task,(uintptr_t)p.backing.mapping(),Meizu21CoherenceBytes,36,Meizu21CoherenceBytes);
 if(p.code)return 6;
 if(p.imported.readOnly() || p.imported.spanCount()!=1 || p.imported.ownedSpanCount()!=1 ||
    p.imported.spans()[0].offset || p.imported.spans()[0].bytes!=Meizu21CoherenceBytes ||
    p.imported.spans()[0].physical!=p.physical[0] ||
    p.imported.ownedSpans()[0].offset || p.imported.ownedSpans()[0].bytes!=Meizu21CoherenceBytes ||
    p.imported.ownedSpans()[0].physical!=p.physical[0])return 6;
 p.code=a.vm.map(&p.imported,0,Meizu21CoherenceVa,3,1,3,&p.handle);
 if(p.code || !p.handle || meizu21ApiAuditTables())return 7;
 p.phase=2;
 NativeAdrenoAbiBoMap request={a.handle[2],Meizu21CoherenceCommandVa,1,0,3,0};NativeAdrenoAbiBoMapReply reply{};
 p.code=a.client.dispatch(NativeAdrenoMethodBoMap,&request,sizeof(request),&reply,sizeof(reply),&a.clock);
 if(p.code || reply.iova!=Meizu21CoherenceCommandVa || !meizu21ApiBo(2,1) || meizu21ApiAuditTables())return 8;
 p.command_mapped=1;
 volatile uint32_t *base=(volatile uint32_t*)p.backing.mapping();
 volatile uint32_t *S=base,*D=base+Meizu21CoherencePage/4,*R=base+2*Meizu21CoherencePage/4,*T=base+3*Meizu21CoherencePage/4;
 const volatile uint32_t *dramS=(const volatile uint32_t*)p.alias[0],*dramD=(const volatile uint32_t*)p.alias[1],*dramT=(const volatile uint32_t*)p.alias[3];
 uint64_t ctr=0;__asm__ volatile("mrs %0, ctr_el0":"=r"(ctr));
 if((4u<<((ctr>>16)&15))!=64)return 9; // upstream's 48-of-64 dirty-line criterion
 p.phase=3;
 for(unsigned attempt=0;attempt<Meizu21CoherenceAttempts && p.dirty<48;attempt++){
  p.attempts=attempt+1;
  for(unsigned i=0;i<Meizu21CoherenceWords;i++){S[i]=0x11110000u|i;D[i]=0;R[i]=0x33330000u|i;T[i]=0x44440000u|i;}
  p.code=NativeAdrenoMaintainOwnedPages(p.backing.mapping(),Meizu21CoherenceBytes,NativeAdrenoCleanInvalidate);if(p.code)return 10;
  for(unsigned i=0;i<Meizu21CoherenceWords;i++)S[i]=0x22220000u|i;
  meizu21StockFullBarrier();p.dirty=0;
  for(unsigned i=0;i<Meizu21CoherenceWords;i+=16)p.dirty+=dramS[i]==(0x11110000u|i);
 }
 if(p.dirty<48)return 11; // inconclusive precondition, not proof of non-coherence
 p.phase=4;if(!meizu21CoherenceSubmit(0))return 12;
 p.phase=5;
 for(unsigned i=0;i<Meizu21CoherenceWords;i++){p.read_new+=dramD[i]==(0x22220000u|i);p.read_old+=dramD[i]==(0x11110000u|i);}
 p.code=NativeAdrenoMaintainOwnedPages((void*)(uintptr_t)T,Meizu21CoherencePage,NativeAdrenoClean);if(p.code)return 13;
 uint32_t touch=0;for(unsigned i=0;i<Meizu21CoherenceWords;i++)touch+=T[i];(void)touch;meizu21StockFullBarrier();
 if(!meizu21CoherenceSubmit(1))return 14;
 p.phase=6;
 for(unsigned i=0;i<Meizu21CoherenceWords;i++)p.write_new+=T[i]==(0x33330000u|i);
 for(unsigned i=0;i<Meizu21CoherenceWords;i++)p.dram_new+=dramT[i]==(0x33330000u|i);
 if(!meizu21CoherenceCpuViews())return 15;
 p.pass=meizu21CoherenceProved(p.phase,p.dirty,p.read_new,p.read_old,p.write_new,p.dram_new,p.code);
 // CP copies do not exercise render-target cache flushes. Reuse the already
 // qualified 32x32 red CP_BLIT, changing only its output to an owned WB page.
 // Each target has clean resident CPU lines; no invalidate follows GPU work.
 if(p.pass){
  for(unsigned round=0;round<8;round++){
   unsigned page=(round&1)?3:1;
   auto *target=(volatile uint8_t*)((uintptr_t)p.backing.mapping()+page*Meizu21CoherencePage);
   const auto *dram=(const volatile uint8_t*)p.alias[page];
   for(unsigned i=0;i<Meizu21CoherencePage;i++)target[i]=0x6d;
   p.code=NativeAdrenoMaintainOwnedPages((void*)(uintptr_t)target,Meizu21CoherencePage,NativeAdrenoClean);if(p.code)return 19;
   unsigned touch=0;for(unsigned i=0;i<Meizu21CoherencePage;i++)touch+=target[i];(void)touch;meizu21StockFullBarrier();
   if(!meizu21CoherenceSubmit(2+(round&1)))return 20;
   for(unsigned i=0;i<Meizu21CoherencePage;i++){
    uint8_t want=i<HGKI_OUTPUT_BYTES?((i&3)==0 || (i&3)==3?0xff:0):0x6d;
    if(target[i]!=want || dram[i]!=want){p.render_bad_byte=i;return 21;}
   }
   p.render_crc=hgki_crc32((const uint8_t*)(uintptr_t)target,HGKI_OUTPUT_BYTES);
   if(p.render_crc!=0xe843b26a || !meizu21CoherenceCpuViews())return 22;
  }
  p.render_pass=p.draws==8;
 }
 // Successful stop/unmap must precede any ordinary cleanup. Retain the
 // backing, imported descriptor and aliases even on success until reset.
 p.code=a.vm.unmap(p.handle);if(p.code || meizu21ApiAuditTables())return 16;
 p.handle=0;
 p.code=a.client.unmapRetainedForTrial(a.handle[2]);if(p.code || !meizu21ApiBo(2,0) || meizu21ApiAuditTables())return 17;
 p.command_mapped=0;p.unmapped=1;
 p.code=NativeAdrenoMaintainOwnedPages(p.backing.mapping(),Meizu21CoherenceBytes,NativeAdrenoCleanInvalidate);
 return p.code?18:0;
}
static void meizu21CoherenceDeadline(void*,wait_result_t) {
 uint64_t began=meizu21SubmitNow(nullptr);
 while(!__atomic_load_n(&gMeizu21Coherence.done,__ATOMIC_ACQUIRE) && meizu21SubmitNow(nullptr)-began<30000000)IOSleep(100);
 if(!__atomic_load_n(&gMeizu21Coherence.done,__ATOMIC_ACQUIRE))panic("MEIZU21 COHERENCE: bounded probe deadline; all memory retained, no-FS recovery");
 thread_terminate(current_thread());
}
static void meizu21CoherenceTrial(void) {
 thread_t guard;if(kernel_thread_start(meizu21CoherenceDeadline,nullptr,&guard)!=KERN_SUCCESS)
  panic("MEIZU21 COHERENCE: guard unavailable; no experiment started");
 thread_deallocate(guard);
 meizu21_ufs_checkpoint("upstream two-way coherence self-test; CPU16K owned scratch; no userland or coherent fast path",0);
 unsigned status=meizu21CoherenceRun();auto &p=gMeizu21Coherence;
 IOLog("MEIZU21 COHERENCE: status=%u phase=%u io=%x attempts=%u dirty=%u/64 GPU-read=%u/%u CPU-write=%u DRAM-write=%u copies=%u unmapped=%u proof=%u; scratch=%u CPU-page=%u coherent-enabled=0\n",status,p.phase,p.code,p.attempts,p.dirty,p.read_new,p.read_old,p.write_new,p.dram_new,p.copies,p.unmapped,!status && p.pass,Meizu21CoherenceBytes,Meizu21CoherencePage);
 IOLog("MEIZU21 COHERENCE VIEWS: page=%u sub=%u cached-PAR=%llx uncached-PAR=%llx; original must stay WB, alias must be uncached, both must resolve owned page\n",p.view_page,p.view_sub,p.cached_par,p.uncached_par);
 IOLog("MEIZU21 COHERENCE RENDER: draws=%u/8 pass=%u CRC=%x bad-byte=%u copy-proof=%u; two owned WB targets, cached and DRAM pixels plus CPU16K guard bytes; no desktop claim\n",p.draws,p.render_pass,p.render_crc,p.render_bad_byte,p.pass);
 if(meizu21CpBusLease()){
  uint32_t rp=0,wp=0,rbbm=0,irq=0,protect=0,fsr=0;
  unsigned read=meizu21FullRaw32(0x3d02018,&rp)|meizu21FullRaw32(0x3d0201c,&wp)|
   meizu21FullRaw32(0x3d00840,&rbbm)|meizu21FullRaw32(0x3d00804,&irq)|
   meizu21FullRaw32(0x3d02084,&protect)|meizu21FullRaw32(0x3dc0058,&fsr);
  IOLog("MEIZU21 COHERENCE RING: direction=%u seq=%u observed=%u read=%u RPTR=%u WPTR=%u RBBM=%x IRQ=%x protect=%x FSR=%x\n",p.direction,gMeizu21Submit.seq,gMeizu21Submit.observed,read,rp,wp,rbbm,irq,protect,fsr);
 }
 if(gMeizu21Live.mode==5 && !status && p.pass && p.render_pass && p.copies==2 &&
    p.draws==8 && p.unmapped && !p.handle && !p.command_mapped && meizu21VmIdle() &&
    !gMeizu21Api.submit.outstanding() && meizu21FullLease() && meizu21FullTables()){
  // Private opt-in desktop mode: same-boot proofs completed with coherence
  // disabled. Preserve every ring/fence/issuer/presenter check. Only WB,
  // inner-shareable mappings can skip maintenance; NC imports still cannot.
  gMeizu21Api.phase=10;p.active=0;gMeizu21Live.mode=3;
  native_adreno_io_coherent=NativeAdrenoCoherenceReadWrite;
  IOLog("MEIZU21 COHERENCE DESKTOP: mode=2 proofs=2 copies+8 renders; WB/inner-shareable imports only, NC maintenance and submit/present waits retained\n");
  meizu21_ufs_checkpoint("same-boot coherence and WB-target proofs complete; opt-in bounded coherent desktop; original owner retained",0);
  __atomic_store_n(&p.done,1u,__ATOMIC_RELEASE);return;
 }
 // Use the already-qualified owner's stop sequence even when the scratch
 // experiment failed; never free a possibly referenced page on failure.
 if(meizu21CpStop(nullptr,gMeizu21Submit.end)){
  gMeizu21Live.deny=1;panic("MEIZU21 COHERENCE: stop uncertain; resources pinned, no-FS recovery");
 }
 gMeizu21Cp.active=0;gMeizu21Full.active=0;gMeizu21Submit.active=0;gMeizu21Api.active=gMeizu21Api.in_op=0;
 meizu21CpSaveFinal();__atomic_store_n(&p.done,1u,__ATOMIC_RELEASE);
 panic("MEIZU21 COHERENCE: diagnostic complete status=%u proof=%u; retained recovery, desktop fast path unchanged",status,!status && p.pass);
}
#endif
