/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Meizu-owned preparation for subsequent GMU/CP startup. No filesystem,
 * recovery partition, register access, or device execution in this stage.
 */
#ifndef MEIZU_GPU_MEMORY_INC
#define MEIZU_GPU_MEMORY_INC
#include "GpuPowerReport.h"
#include "MeizuGpuHfiProfile.h"
static FhgStorage gMeizuGpuGraph;
static Meizu21FullHostNativeMemory gMeizuGpuMemory;
static struct {
 unsigned once,ready,bridge,code;
 FhgSummary summary;
 FhgGraph gmu,gpu;
} gMeizuGpu;
static bool meizuGpuPrepareMemory(void) {
 if(gMeizuGpu.once)return gMeizuGpu.ready!=0;
 gMeizuGpu.once=1;
 if(!gMeizuGpuMemory.begin(nullptr,0)){gMeizuGpu.code=1;return false;}
 const FhgConfig config={FHG_ABI_VERSION,16384,{0,0}};
 const FhgOps ops=gMeizuGpuMemory.callbacks();
 gMeizuGpu.bridge=fhg_init(&gMeizuGpuGraph,sizeof(gMeizuGpuGraph),
     &config,sizeof(config),&ops,sizeof(ops));
 if(!gMeizuGpu.bridge)gMeizuGpu.bridge=fhg_prepare(&gMeizuGpuGraph,sizeof(gMeizuGpuGraph),
     gMeizu21GmuFirmwareImage,sizeof(gMeizu21GmuFirmwareImage),
     gMeizu21SqeFirmwareImage,sizeof(gMeizu21SqeFirmwareImage),
     gMeizu21AqeFirmwareImage,sizeof(gMeizu21AqeFirmwareImage),&gMeizuGpu.code);
 if(gMeizuGpu.bridge || gMeizuGpu.code || !gMeizuGpuMemory.sealPrepared(gMeizuGpuGraph)){
  gMeizuGpuMemory.retainFailure();
  IOLog("MEIZU GPU: memory preparation failed bridge=%u code=%u slot=%u; GPU not started\n",
      gMeizuGpu.bridge,gMeizuGpu.code,gMeizuGpuMemory.failure().slot);
  return false;
 }
 if(fhg_summary(&gMeizuGpuGraph,sizeof(gMeizuGpuGraph),&gMeizuGpu.summary,sizeof(gMeizuGpu.summary)) ||
    fhg_graph(&gMeizuGpuGraph,sizeof(gMeizuGpuGraph),0,&gMeizuGpu.gmu,sizeof(gMeizuGpu.gmu)) ||
    fhg_graph(&gMeizuGpuGraph,sizeof(gMeizuGpuGraph),1,&gMeizuGpu.gpu,sizeof(gMeizuGpu.gpu))){
  gMeizuGpu.code=2;gMeizuGpuMemory.retainFailure();return false;
 }
 gMeizuGpu.ready=1;
 IOLog("MEIZU GPU: native memory ready BOs=%u HFI=%u GMU-root=%llx GPU-root=%llx; device execution pending\n",
     gMeizuGpuMemory.count(),gMeizuGpu.summary.hfi_initialized,
     gMeizuGpu.gmu.root_physical,gMeizuGpu.gpu.root_physical);
 return true;
}
/* Saved Meizu FDT reserved-memory/aop_cmd_db_region@81c60000.
 * Read-only mapping; never import another phone's packed ARC votes. */
static MeizuArcResource meizuGfxRail,meizuCxRail,meizuMxRail;
static MeizuGpuHfiProfile meizuHfiProfiles[2];
static MeizuBcmResource meizuBcm[4];
static unsigned meizuHfiProfileMask;
static MeizuGpuHfiProfile meizuCommonProfile;
static uint32_t meizuBandwidthProfile[159];
static bool meizuHostProfileReady;
static bool meizuGpuReadRails(void){
 IODeviceMemory *memory=IODeviceMemory::withRange(0x81c60000ULL,0x20000);
 IOMemoryMap *map=memory?memory->map(kIOMapAnywhere|kIOMapInhibitCache|kIOMapReadOnly):nullptr;
 if(memory)memory->release();
 if(!map)return false;
 const void *bytes=(const void*)(uintptr_t)map->getVirtualAddress();
 bool ok=meizuArcResource(bytes,0x20000,"gfx.lvl",&meizuGfxRail) &&
   meizuArcResource(bytes,0x20000,"cx.lvl",&meizuCxRail) &&
   meizuArcResource(bytes,0x20000,"mx.lvl",&meizuMxRail);
 if(ok){
  meizuHfiProfileMask=(meizuGpuHfiProfile(bytes,0x20000,0,&meizuHfiProfiles[0])?1u:0u) |
                       (meizuGpuHfiProfile(bytes,0x20000,1,&meizuHfiProfiles[1])?2u:0u);
  meizuHostProfileReady=meizuGpuCommonProfile(bytes,0x20000,&meizuCommonProfile) && meizuGpuBandwidthProfile(bytes,0x20000,meizuBandwidthProfile);
  IOLog("MEIZU GPU: common host profile ready=%u levels=%u boot=%u bw=%u\n",meizuHostProfileReady,meizuCommonProfile.gpu_levels,meizuCommonProfile.boot_index,meizuGpuCommonBwIndex(meizuCommonProfile.boot_index));
  const char *names[]={"SH0","MC0","ACV","CN0"};
  for(unsigned i=0;i<4;i++)if(meizuBcmResource(bytes,0x20000,names[i],&meizuBcm[i]))
   IOLog("MEIZU GPU: BCM %s address=%x unit=%u width=%u vcd=%u\n",names[i],meizuBcm[i].address,meizuBcm[i].unit,meizuBcm[i].width,meizuBcm[i].vcd);
  IOLog("MEIZU GPU: Meizu HFI performance payloads mask=%x; fuse bin not selected; no GPU commands submitted\n",meizuHfiProfileMask);
 }
 map->release();
 if(!ok){IOLog("MEIZU GPU: live command database ARC tables unavailable; no guessed rail votes\n");return false;}
 for(unsigned rail=0;rail<3;rail++){
  const auto &r=rail==0?meizuGfxRail:rail==1?meizuCxRail:meizuMxRail;
  IOLog("MEIZU GPU: ARC rail=%u address=%x levels=%u\n",rail,r.address,r.count);
  char levels[256];unsigned used=0;levels[0]=0;
  for(unsigned i=0;i<r.count && used<sizeof(levels)-8;i++)used+=snprintf(levels+used,sizeof(levels)-used,"%s%u",i?",":"",r.levels[i]);
  IOLog("MEIZU GPU: ARC values=%s\n",levels);
 }
 return true;
}
#include "MeizuGmuStart.inc"
static void meizuGpuMemoryStart(void) {
 int tables=0,enable=0;
 PE_parse_boot_argn("meizu_gpu_tables",&tables,sizeof(tables));
 PE_parse_boot_argn("meizu_gpu_prepare",&enable,sizeof(enable));
 if(tables==1 && enable!=1)(void)meizuGpuReadRails();
 if(enable!=1)return;
 IORegistryEntry *chosen=IORegistryEntry::fromPath("/chosen",gIODTPlane);
 OSData *data=chosen?OSDynamicCast(OSData,chosen->getProperty("meizu,gpu-power")):nullptr;
 struct gpp_report power{};
 bool valid=data && data->getLength()==sizeof(power) && data->getBytesNoCopy();
 if(valid)memcpy(&power,data->getBytesNoCopy(),sizeof(power));
 OSData *ioData=chosen?OSDynamicCast(OSData,chosen->getProperty("meizu,gpu-clock-io")):nullptr;
 if(ioData && ioData->getLength()==64 && ioData->getBytesNoCopy()){
  uint64_t io[8];memcpy(io,ioData->getBytesNoCopy(),64);
  IOLog("MEIZU GPU IO D15: fid=%llx addr=%llx before=%llx after=%llx status=%llx r0=%llx r1=%llx attempts=%llu\n",io[0],io[1],io[2],io[3],io[4],io[5],io[6],io[7]);
 }
 OSData *resetData=chosen?OSDynamicCast(OSData,chosen->getProperty("meizu,gpu-clock-reset")):nullptr;
 if(resetData && resetData->getLength()==64 && resetData->getBytesNoCopy()){
  uint64_t r[8];memcpy(r,resetData->getBytesNoCopy(),64);
  IOLog("MEIZU GPU RESETS D15: XO=%llx->%llx CX=%llx->%llx HUB=%llx->%llx status=%llx addr=%llx\n",r[0],r[1],r[2],r[3],r[4],r[5],r[6],r[7]);
 }
 if(chosen)chosen->release();
 if(valid && gpp_report_valid(&power))IOLog("MEIZU GPU POWER: code=%u phase=%u op=%u resource=%u read=%u expected=%llx observed=%llx mask=%llx firmware=%llx GMU=%x reset=%x ready=%u\n",power.code,power.failure_phase,power.failure_operation,power.failure_resource,power.last_read,power.expected,power.observed,power.mask,power.firmware_status,power.values[3],power.values[11],(power.flags&GPP_READY)!=0);
 if(valid && gpp_report_valid(&power))IOLog("MEIZU GPU CLOCKS D15: valid=%x CX=%x CXHW=%x AHB=%x HUB=%x GMU=%x SMMU=%x\n",power.valid_reads,power.values[GPP_REG_CX],power.values[GPP_REG_CX_HW],power.values[GPP_REG_AHB],power.values[GPP_REG_HUB],power.values[GPP_REG_GMU],power.values[GPP_REG_SMMU]);
 if(valid && gpp_report_valid(&power) && (power.valid_reads&1u) && (power.values[GPP_REG_CFG]&1u)){
  IOMemoryDescriptor *regs=IOMemoryDescriptor::withPhysicalAddress(0x3d99000,0x1000,kIODirectionIn);
  IOMemoryMap *mapping=regs?regs->map(kIOMapAnywhere|kIOMapInhibitCache|kIOMapReadOnly):nullptr;
  if(regs)regs->release();
  if(mapping){
   volatile uint32_t *v=(volatile uint32_t*)(uintptr_t)mapping->getVirtualAddress();
   IOLog("MEIZU GPU AON D15: CXO=%x DEMET=%x\n",v[4/4],v[12/4]);
   IOLog("MEIZU GPU BUS D15: CX-BCR=%x HUB-BCR=%x HUB-RCG=%x CFG=%x DIV=%x AHB=%x HUB=%x\n",v[0x104/4],v[0x3e4/4],v[0x3ec/4],v[0x3f0/4],v[0x42c/4],v[0x11c/4],v[0x3e8/4]);
   mapping->release();
  }
 }
 if(!valid || !gpp_report_valid(&power) || power.code || !(power.flags&GPP_READY)){
  IOLog("MEIZU GPU: firmware power handoff absent or incomplete; GPU disabled\n");return;
 }
 IOLog("MEIZU GPU: firmware power handoff verified; resources retained, GMU reset held\n");
 (void)meizuGpuReadRails(); /* A CM3/HFI query uses firmware-owned clocks, not these optional host votes. */
 if(meizuGpuPrepareMemory()){int start=0;PE_parse_boot_argn("meizu_gmu_start",&start,sizeof(start));if(start>=1 && start<=5)MeizuGmu::run(start);}
}
#endif
