/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Two-way GPU/CPU cache coherence qualification on the current Meizu-owned path (MeizuVm / MeizuSubmit).
 * Adapted from UniXNU-sheng package/GpuPowerProbe.cpp coherenceProbe at 08cde20edc3254ed6f7df8d0f5384fb887786e8f:
 * the same dirty-line GPU read proof, clean-resident CPU read proof and two owned write-back render targets, but on
 * this boot's ring and VM, with exclusive CPU16K pages. The older live-path version of this probe is not run any more.
 * Included inside namespace MeizuVm, before trial(). Never panics: any failed or inconclusive step leaves coherence off.
 * native_adreno_io_coherent is set to 2 only if every proof passed and boot argument meizu_gpu_coherent=2 is given.
 * Result words: [0] ran [1] status [2] phase [3] io code [4] dirty [5] gpu-read-new [6] gpu-read-old [7] cpu-write-new
 * [8] dram-write-new [9] copies [10] renders [11] enabled. All backing, imported descriptor and aliases stay pinned. */
static struct {
 NativeAdrenoMemory backing,imported;
 uint64_t handle,cmdHandle,physical[4],alias[4];
 unsigned phase,code,attempts,dirty,readNew,readOld,writeNew,dramNew,copies,draws,renderPass;
 uint32_t crc;
} coh;
static void cohPublishResult(unsigned status,unsigned pass) {
 volatile uint32_t *r=meizu21_coherence_result;
 r[1]=status;r[2]=coh.phase;r[3]=coh.code;r[4]=coh.dirty;r[5]=coh.readNew;r[6]=coh.readOld;r[7]=coh.writeNew;r[8]=coh.dramNew;
 r[9]=coh.copies;r[10]=coh.draws;r[11]=native_adreno_io_coherent==NativeAdrenoCoherenceReadWrite && pass?1u:0u;r[0]=1;
}
static bool cohViews(void) {
 for(unsigned page=0;page<4;page++)for(unsigned sub=0;sub<4;sub++){
  uint64_t offset=sub*4096+0x5a,va=(uintptr_t)coh.backing.mapping()+page*Meizu21CoherencePage+offset;
  uint64_t cached=0,uncached=0;
  const bool translated=meizu21FullHostAt(va,false,&cached) && meizu21FullHostAt(coh.alias[page]+offset,false,&uncached);
  if(!translated || (cached&1) || (uncached&1) || (cached>>56)!=0xff || !meizu21CoherenceUncachedAttribute(uncached>>56) ||
     ((cached&UINT64_C(0x0000fffffffff000))|(va&4095))!=coh.physical[page]+offset ||
     ((uncached&UINT64_C(0x0000fffffffff000))|((coh.alias[page]+offset)&4095))!=coh.physical[page]+offset)return false;
 }
 return true;
}
static bool cohOwned(void) {
 auto &b=coh.backing;NativeAdrenoCpuState cpu{};
 if(NativeAdrenoQueryCpuPages(&cpu) || cpu.kernel_page_bytes!=Meizu21CoherencePage || cpu.cpu_page_shift!=14 ||
    !b.backed() || b.imported() || b.quarantined() || b.writeCombined() || !b.mapping() ||
    b.cpuPageBytes()!=Meizu21CoherencePage || b.bytes()!=Meizu21CoherenceBytes || b.ownedBytes()!=Meizu21CoherenceBytes ||
    b.ownedSpanCount()!=1 || b.spanCount()!=1 || b.deviceReferences())return false;
 const auto &span=b.ownedSpans()[0];
 if(span.offset || span.bytes!=Meizu21CoherenceBytes || !span.physical || (span.physical&(Meizu21CoherencePage-1)) ||
    span.physical>=(UINT64_C(1)<<36) || Meizu21CoherenceBytes>(UINT64_C(1)<<36)-span.physical)return false;
 for(unsigned i=0;i<4;i++)coh.physical[i]=span.physical+i*Meizu21CoherencePage;
 return true;
}
/* Raw ring submission, as upstream does: going through NativeAdrenoSubmit::submit would clean every mapped page and void the test. */
static bool cohSubmit(unsigned direction) {
 uint32_t command[7];
 if(direction>3 || submit.outstanding() || MeizuSubmit::drain() || (direction<2 && !meizu21CoherenceCopyPlan(direction,command)))return false;
 const unsigned count=direction<2?7:HGKI_SELECTED_COMMAND_WORDS;
 auto *dst=(volatile uint32_t*)commands.mapping();
 for(unsigned i=0;i<count;i++){
  uint32_t word=0;
  if(direction<2)word=command[i];else if(!meizu21CoherenceDrawWord(direction,i,&word))return false;
  dst[i]=word;
 }
 __asm__ volatile("dsb sy":::"memory");
 if(NativeAdrenoMaintainOwnedPages((void*)commands.mapping(),Meizu21CoherencePage,NativeAdrenoCleanInvalidate))return false;
 const uint32_t ib[]={0x70bf8003,(uint32_t)Meizu21CoherenceCommandVa,0,count};
 const NativeAdrenoRingClock clk={nullptr,MeizuSubmit::now,MeizuSubmit::idle};
 uint32_t seq=0,observed=0;
 if(MeizuSubmit::ring.submitFramed(ib,4,&seq))return false;
 if(MeizuSubmit::ring.wait(seq,&clk,200000,&observed)!=NativeAdrenoRingFenceComplete || observed!=seq || MeizuSubmit::drain())return false;
 if(direction<2)++coh.copies;else ++coh.draws;
 return true;
}
static unsigned cohRun(void) {
 auto &p=coh;
 p.phase=1;
 p.code=p.backing.allocate(Meizu21CoherenceBytes,36,true,Meizu21CoherenceBytes,false);if(p.code)return 2;
 if(!cohOwned())return 3;
 for(unsigned i=0;i<4;i++){
  p.alias[i]=ml_io_map_unmappable(p.physical[i],Meizu21CoherencePage,0x7);
  if(!p.alias[i])return 4;
 }
 if(!cohViews())return 5;
 p.code=p.imported.importTask(kernel_task,(uintptr_t)p.backing.mapping(),Meizu21CoherenceBytes,36,Meizu21CoherenceBytes);
 if(p.code)return 6;
 if(p.imported.readOnly() || p.imported.spanCount()!=1 || p.imported.ownedSpanCount()!=1 ||
    p.imported.spans()[0].offset || p.imported.spans()[0].bytes!=Meizu21CoherenceBytes ||
    p.imported.spans()[0].physical!=p.physical[0] ||
    p.imported.ownedSpans()[0].offset || p.imported.ownedSpans()[0].bytes!=Meizu21CoherenceBytes ||
    p.imported.ownedSpans()[0].physical!=p.physical[0])return 6;
 p.code=vm.map(&p.imported,0,Meizu21CoherenceVa,3,1,3,&p.handle);
 if(p.code || !p.handle || vm.auditLive())return 7;
 p.phase=2;
 p.code=vm.map(&commands,0,Meizu21CoherenceCommandVa,1,0,3,&p.cmdHandle);
 if(p.code || !p.cmdHandle || vm.auditLive())return 8;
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
  for(unsigned k=0;k<Meizu21CoherenceWords;k++){unsigned i=(k*17u)&(Meizu21CoherenceWords-1);S[i]=0x22220000u|i;}
  __asm__ volatile("dsb sy":::"memory");p.dirty=0;
  for(unsigned i=0;i<Meizu21CoherenceWords;i+=16)p.dirty+=dramS[i]==(0x11110000u|i);
 }
 if(p.dirty<48)return 11; // inconclusive precondition, not proof of non-coherence
 p.phase=4;if(!cohSubmit(0))return 12;
 p.phase=5;
 for(unsigned i=0;i<Meizu21CoherenceWords;i++){p.readNew+=dramD[i]==(0x22220000u|i);p.readOld+=dramD[i]==(0x11110000u|i);}
 p.code=NativeAdrenoMaintainOwnedPages((void*)(uintptr_t)T,Meizu21CoherencePage,NativeAdrenoClean);if(p.code)return 13;
 uint32_t touch=0;for(unsigned i=0;i<Meizu21CoherenceWords;i++)touch+=T[i];(void)touch;__asm__ volatile("dsb sy":::"memory");
 if(!cohSubmit(1))return 14;
 p.phase=6;
 for(unsigned i=0;i<Meizu21CoherenceWords;i++)p.writeNew+=T[i]==(0x33330000u|i);
 for(unsigned i=0;i<Meizu21CoherenceWords;i++)p.dramNew+=dramT[i]==(0x33330000u|i);
 if(!cohViews())return 15;
 if(!meizu21CoherenceProved(p.phase,p.dirty,p.readNew,p.readOld,p.writeNew,p.dramNew,p.code))return 23;
 // The CP copies do not exercise render-target cache flushes: render the qualified 32x32 CP_BLIT into owned write-back pages whose
 // CPU lines are clean and resident, and read them back with no invalidate after the GPU work.
 for(unsigned round=0;round<8;round++){
  unsigned page=(round&1)?3:1;
  auto *target=(volatile uint8_t*)((uintptr_t)p.backing.mapping()+page*Meizu21CoherencePage);
  const auto *dram=(const volatile uint8_t*)p.alias[page];
  for(unsigned i=0;i<Meizu21CoherencePage;i++)target[i]=0x6d;
  p.code=NativeAdrenoMaintainOwnedPages((void*)(uintptr_t)target,Meizu21CoherencePage,NativeAdrenoClean);if(p.code)return 19;
  unsigned t2=0;for(unsigned i=0;i<Meizu21CoherencePage;i++)t2+=target[i];(void)t2;__asm__ volatile("dsb sy":::"memory");
  if(!cohSubmit(2+(round&1)))return 20;
  for(unsigned i=0;i<Meizu21CoherencePage;i++){
   uint8_t want=i<HGKI_OUTPUT_BYTES?((i&3)==0 || (i&3)==3?0xff:0):0x6d;
   if(target[i]!=want || dram[i]!=want)return 21;
  }
  p.crc=hgki_crc32((const uint8_t*)(uintptr_t)target,HGKI_OUTPUT_BYTES);
  if(p.crc!=0xe843b26a || !cohViews())return 22;
 }
 p.renderPass=p.draws==8;
 return p.renderPass?0:24;
}
/* Unmap only when the GPU is idle; a mapping left behind on a failure is safe, a mapping removed under running work is not. */
static void cohCleanup(void) {
 if(submit.outstanding() || MeizuSubmit::drain())return;
 if(coh.handle){if(!vm.unmap(coh.handle))coh.handle=0;}
 if(coh.cmdHandle){if(!vm.unmap(coh.cmdHandle))coh.cmdHandle=0;}
 (void)NativeAdrenoMaintainOwnedPages(coh.backing.mapping(),Meizu21CoherenceBytes,NativeAdrenoCleanInvalidate);
}
static void coherence(void) {
 int want=0;PE_parse_boot_argn("meizu_gpu_coherent",&want,sizeof(want));
 if(want<1 || native_adreno_io_coherent)return;
 const unsigned status=cohRun();
 cohCleanup();
 const bool pass=!status && coh.renderPass && !coh.handle && !coh.cmdHandle && !vm.poisoned() && !submit.poisoned();
 if(pass && want==2)native_adreno_io_coherent=NativeAdrenoCoherenceReadWrite;
 cohPublishResult(status,pass);
 IOLog("MEIZU GPU COHERENCE: status=%u phase=%u io=%x attempts=%u dirty=%u/64 GPU-read=%u/%u CPU-write=%u DRAM-write=%u copies=%u renders=%u/8 CRC=%x proof=%u enabled=%u (boot arg meizu_gpu_coherent=%d)\n",
  status,coh.phase,coh.code,coh.attempts,coh.dirty,coh.readNew,coh.readOld,coh.writeNew,coh.dramNew,coh.copies,coh.draws,coh.crc,pass,native_adreno_io_coherent==NativeAdrenoCoherenceReadWrite,want);
}
