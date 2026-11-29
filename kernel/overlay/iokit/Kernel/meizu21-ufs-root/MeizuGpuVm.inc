/* SPDX-License-Identifier: MIT
 * Native 4K GPU mappings on a CPU16K Meizu kernel. No foreign memory owner.
 * Mapping qualification is kernel-only; it does not publish an accelerator.
 */
#include "Adreno740/NativeAdrenoSubmit.h"
#include "Meizu21GpuCoherencePolicy.h"
#include "Adreno740/NativeAdrenoCoherencePolicy.h"
extern "C" vm_offset_t ml_io_map_unmappable(vm_offset_t,vm_size_t,uint32_t);
extern "C" volatile uint32_t native_adreno_io_coherent;
extern "C" volatile uint32_t meizu21_coherence_result[12];
extern "C" volatile uint32_t meizu21_coherence_result[12]={};
extern "C" unsigned meizu21_coherence_row(char *out,unsigned capacity) {
 if(!out || !capacity)return 0;const volatile uint32_t *r=meizu21_coherence_result;
 int n=r[0]?snprintf(out,capacity,"COH st=%u ph=%u dirty=%u/64 gpu-rd=%u/%u cpu-wr=%u dram-wr=%u cp=%u rnd=%u/8 on=%u\n",r[1],r[2],r[4],r[5],r[6],r[7],r[8],r[9],r[10],r[11]):
  snprintf(out,capacity,"COH not run (boot arg meizu_gpu_coherent absent)\n");
 if(n<0)return 0;return (unsigned)n<capacity?(unsigned)n:capacity-1;
}
namespace MeizuVm {
static NativeAdrenoVm vm;
static NativeAdrenoSubmit submit;
static NativeAdrenoMemory target,commands;
static ArmSmmu4KContextConfig context;
static ArmSmmu4KStreamState streams;
static NativeAdrenoVmRegion region;
static unsigned inOperation,phase;
static uint64_t targetHandle,commandHandle;
static int lease(){return !inOperation || MeizuSubmit::drain();}
static int read32(void*,size_t at,uint32_t *v){return lease() || at>=0x40000?1:MeizuGmu::rd32(nullptr,0x3da0000+(uint32_t)at,v);}
static int read64(void*,size_t at,uint64_t *v){return lease() || (at!=0x20020 && at!=0x20028)?1:MeizuGmu::rd64(nullptr,0x3da0000+(uint32_t)at,v);}
static int write32(void*,size_t at,uint32_t v){
 if(lease() || !((at==0x20610 && v==0x751) || (at==0x207f0 && v==0xffffffffu) ||
    (at==0x20618 && v==0) || (at==0x20030 && v==0x80802020)))return 1;
 return MeizuGmu::wr32(nullptr,0x3da0000+(uint32_t)at,v);
}
static int write64(void*,size_t at,uint64_t v){
 if(lease() || at!=0x20620 || (v>>48)!=0x751)return 1;
 return MeizuGmu::wr64(nullptr,0x3da0000+(uint32_t)at,v);
}
static int barrier(void*){return lease()?1:MeizuGmu::barrier(nullptr);}
static int normalizeFull(const ArmSmmu4KIo *io){
 ArmSmmu4KProgramResult actual{};ArmSmmu4KContextImage want{};
 if(ArmSmmu4KEncodeContext(&context,&want))return 1;
 auto status=ArmSmmu4KObserveOwnedContext(io,0,&context,&actual);
 if(status){
  const auto &v=actual.readback;
  if(status!=ArmSmmu4KStateMismatch || !actual.readback_valid || actual.context_offset!=0x20000 ||
     want.tcr!=0x80802020 || v.tcr!=0x80002020 || v.cbar!=want.cbar || v.cba2r!=want.cba2r ||
     ((v.tcr2^want.tcr2)&~(v.tcr2&~want.tcr2&0x60u)) || v.mair0!=want.mair0 || v.mair1!=want.mair1 ||
     ((v.sctlr^want.sctlr)&~(want.sctlr&~v.sctlr&0x1000u)) || v.ttbr0!=want.ttbr0 || v.ttbr1!=want.ttbr1 || v.reserved_zero)return 1;
  if(write32(nullptr,0x20030,want.tcr) || barrier(nullptr) || ArmSmmu4KObserveOwnedContext(io,0,&context,&actual) ||
     ArmSmmu4KSyncContextTlb(io,0x20000,0x751,1,1000,&actual) || !actual.tlb_synchronized)return 1;
 }
 return ArmSmmu4KObserveOwnedContext(io,0,&context,&actual)!=ArmSmmu4KSuccess;
}
/* D128: the full check (encode, observe the whole context image, every register read behind a drain) cost about 0.74 ms under the issuer
 * lock before each submission to an idle GPU. After one passes, its TCR, SCTLR and TTBR0 are kept; while those three still read the same and
 * the last full check is under a second old, nothing was reset (a GPU power-up resets TCR) and the full check is skipped. Any difference, or
 * a second without a full check, runs it again. */
extern "C" {volatile uint64_t meizu21_normalize_stat[2];}
static uint32_t nmTcr,nmSctlr;static uint64_t nmTtbr,nmAt;static bool nmValid;
static bool nmRead(uint32_t *tcr,uint32_t *sctlr,uint64_t *ttbr){
 return !MeizuGmu::rd32(nullptr,0x3da0000+0x20030,tcr) && !MeizuGmu::rd32(nullptr,0x3da0000+0x20000,sctlr) && !MeizuGmu::rd64(nullptr,0x3da0000+0x20020,ttbr);
}
static int normalize(const ArmSmmu4KIo *io){
 if(nmValid && !lease() && MeizuSubmit::now(nullptr)-nmAt<1000000){
  uint32_t tcr=0,sctlr=0;uint64_t ttbr=0;
  if(nmRead(&tcr,&sctlr,&ttbr) && tcr==nmTcr && sctlr==nmSctlr && ttbr==nmTtbr){meizu21_normalize_stat[0]=meizu21_normalize_stat[0]+1;return 0;}
 }
 nmValid=false;
 const int r=normalizeFull(io);meizu21_normalize_stat[1]=meizu21_normalize_stat[1]+1;
 if(!r && !lease() && nmRead(&nmTcr,&nmSctlr,&nmTtbr)){nmAt=MeizuSubmit::now(nullptr);nmValid=true;}
 return r;
}
#include "MeizuGpuCoherence.inc"
static IOReturn trial(){
 auto &b=MeizuCp::binding;
 if(MeizuSubmit::frames!=3 || !b.arena || !b.state || b.boot_count!=12 || b.state->poisoned)return kIOReturnNotReady;
 inOperation=1;phase=1;
 context={&b.arena->config,nullptr,&b.state->tables,nullptr,0x4c017e18,0x5511,0x751,0,0,0,1};
 const ArmSmmu4KIo io={nullptr,0x40000,read32,read64,write32,write64,barrier};
 if(normalize(&io))return kIOReturnIOError;
 const ArmSmmu4KStream routes[]={{1,0},{2,1}};ArmSmmu4KStreamResult adopted{};
 if(ArmSmmu4KAdoptStreams(&io,&streams,routes,2,0,&context,&adopted))return kIOReturnIOError;
 region={const_cast<NativeAdrenoMemory*>(&gMeizuGpuMemory.bo(14)),b.arena,b.state};
 IOReturn result=vm.attachSeeded(&io,&context,&streams,&region,nullptr,65536,1000,b.boot_ranges,12,nullptr,0,false,false);
 if(result)return result;phase=2;
 if((result=target.allocate(16384,36,true,16384)) || (result=commands.allocate(16384,36,true,16384)))return result;
 if((result=vm.map(&target,0,0x40000000,3,0,3,&targetHandle)) || (result=vm.map(&commands,0,0x40008000,1,0,3,&commandHandle)))return result;
 phase=3;
 auto out=(volatile uint8_t*)target.mapping();auto words=(volatile uint32_t*)commands.mapping();
 for(unsigned i=0;i<16384;i++)out[i]=0x6d;
 for(unsigned i=0;i<4096;i++){uint32_t word=i<HGKI_SELECTED_COMMAND_WORDS?hgki_command_word(i):0;words[i]=word==HGKI_OUTPUT?0x40000000:word;}
 // Progress markers remain in the separately retained, owned boot mapping.
 if((result=submit.attach(&vm,&MeizuSubmit::ring)))return result;
 const NativeAdrenoSubmitBuffer buffer={commandHandle,0x40008000,HGKI_SELECTED_COMMAND_WORDS*4};
 uint32_t fence=0;const NativeAdrenoRingClock clock={nullptr,MeizuSubmit::now,MeizuSubmit::idle};
 result=submit.submit(&buffer,1,0,&fence);if(result)return result;phase=4;
 if((result=submit.wait(fence,&clock,500000)))return result;
 phase=41;MeizuGmu::barrier(nullptr);if(MeizuSubmit::drain())return kIOReturnIOError;
 // This is an owned allocation, not an imported BO. Submit::release only
 // acquires imported outputs, so explicitly acquire device writes after the
 // fence and CP idle, before any CPU verification reads of this target.
 phase=42;if((result=target.acquireDeviceWrites(0,target.bytes())))return result;
 phase=43;
 for(unsigned i=0;i<16384;i++)if(out[i]!=(i<4096?((i&3)==0 || (i&3)==3?255:0):0x6d))return kIOReturnIOError;
 phase=5;
 if((result=vm.unmap(commandHandle)) || (result=vm.unmap(targetHandle)) || (result=vm.auditLive()))return result;
 phase=6;coherence();return kIOReturnSuccess;
}
static void run(){
 IOReturn result=trial();inOperation=0;
 IOLog("MEIZU GPU VM: status=%x phase=%u target=%llx command=%llx generation=%llu; real dynamic BO map/draw/unmap, kernel-only\n",result,phase,targetHandle,commandHandle,MeizuCp::binding.state?MeizuCp::binding.state->generation:0);
 if(result){
  uint32_t fsr=0,intr=0,rp=0,wp=0;uint64_t far=0;
  (void)MeizuGmu::rd32(nullptr,0x3dc0058,&fsr);(void)MeizuGmu::rd64(nullptr,0x3dc0060,&far);
  (void)MeizuGmu::gxEnsure();(void)MeizuGmu::rd32(nullptr,0x3d00804,&intr);(void)MeizuGmu::rd32(nullptr,0x3d02018,&rp);(void)MeizuGmu::rd32(nullptr,0x3d0201c,&wp);
  IOLog("MEIZU GPU VM DETAIL: FSR=%x FAR=%llx INT=%x RPTR=%u WPTR=%u end=%u fences=%u/%u submit-poison=%u ring-poison=%u\n",fsr,far,intr,rp,wp,MeizuSubmit::end,MeizuSubmit::ring.completedFence(),MeizuSubmit::ring.lastSubmitted(),submit.poisoned(),MeizuSubmit::ring.poisoned());
  target.quarantine();commands.quarantine();gMeizuGpuMemory.retainFailure();}
}
}
