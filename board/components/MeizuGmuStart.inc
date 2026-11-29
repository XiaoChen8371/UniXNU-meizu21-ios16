/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Independent Meizu GMU owner. Native allocations, retained firmware clocks,
 * no partition log/checkpoint and no imported board performance votes.
 * This stage boots CM3 and queries HFI only. It does not execute 3D work.
 */
#include "meizu21_full_host_runtime.h"
#include "MeizuGpuClockCheck.h"
#include "MeizuZapNative.inc"
namespace MeizuCp {static int run(void*);}
namespace MeizuSubmit {static void run();}
namespace MeizuVm {static void run();}
namespace MeizuGmu {
static FhrStorage runtime;
static ggs_state secure;
static NativeAdrenoMemory zero;
static IOMemoryMap *maps[3];
static uintptr_t va[3];
static unsigned held,zeroHeld,active,started,reads,writes,ownerStage,recordPublished;
static uint32_t lastAddress,lastValue;
static constexpr uint64_t bases[]={0x170000,0x3d00000,0xb284000};
static constexpr unsigned sizes[]={0x4000,0x100000,0x4000};
static volatile uint8_t *pointer(uint32_t a,unsigned width){
 if((width!=4 && width!=8) || (a&(width-1)))return nullptr;
 for(unsigned i=0;i<3;i++)if(a>=bases[i] && a-bases[i]<=sizes[i]-width)return (volatile uint8_t*)(va[i]+a-bases[i]);
 return nullptr;
}
static int rd32(void*,uint32_t a,uint32_t *value){
 auto p=pointer(a,4);if(!active || !p || !value)return 1;
 lastAddress=a;*value=*(volatile uint32_t*)p;lastValue=*value;++reads;__asm__ volatile("dmb oshld":::"memory");return 0;
}
static int rd64(void*,uint32_t a,uint64_t *value){
 auto p=pointer(a,8);if(!active || !p || !value)return 1;
 lastAddress=a;*value=*(volatile uint64_t*)p;++reads;__asm__ volatile("dmb oshld":::"memory");return 0;
}
static bool writeAddress(uint32_t a,unsigned bytes){
 if(ownerStage>=FHR_CODE && a>=0x3d00000 && a-0x3d00000<=0x40000-bytes)return true;
 const uint32_t b[]={0x3d50000,0x3d6c000,0x3d7c000,0x3d8c000,0x3da0000,0xb284000};
 const uint32_t n[]={0x4000,0x10000,0x4000,0x4000,0x40000,0x4000};
 if(a==0x3d0f114 && bytes==4)return true;
 for(unsigned i=0;i<6;i++)if(a>=b[i] && a-b[i]<=n[i]-bytes)return true;
 return false;
}
static int wr32(void*,uint32_t a,uint32_t value){
 auto p=pointer(a,4);if(!active || held!=FHG_ALL || !zeroHeld || !p || !writeAddress(a,4))return 1;
 lastAddress=a;lastValue=value;*(volatile uint32_t*)p=value;++writes;__asm__ volatile("dsb sy":::"memory");return 0;
}
static int wr64(void*,uint32_t a,uint64_t value){
 auto p=pointer(a,8);if(!active || held!=FHG_ALL || !zeroHeld || !p || !writeAddress(a,8))return 1;
 lastAddress=a;*(volatile uint64_t*)p=value;++writes;__asm__ volatile("dsb sy":::"memory");return 0;
}
extern "C" {uint64_t meizu21_gmu_stat[4];}
static bool power(){
 const uint64_t t0=mach_absolute_time();bool ok=true;
 const uint32_t addr[]={0x171004,0x171010,0x171018,0x3d97000,0x3d99108,0x3d99168,0x3d9911c};
 for(unsigned i=0;i<7;i++){uint32_t v;if(rd32(nullptr,addr[i],&v) || !meizu_gpu_clock_gate(i,v)){ok=false;break;}}
 __atomic_add_fetch(&meizu21_gmu_stat[0],1,__ATOMIC_RELAXED);__atomic_add_fetch(&meizu21_gmu_stat[1],mach_absolute_time()-t0,__ATOMIC_RELAXED);
 return ok;
}
static int barrier(void*){if(!active)return 1;__asm__ volatile("dsb sy":::"memory");return 0;}
static int delay(void*,unsigned us){if(!active || us>1000)return 1;IODelay(us);return 0;}
static int hash(void*,const uint8_t *b,size_t n,uint8_t *out){if(!active)return 1;NativeAdrenoSha256::hash(b,n,out);return 0;}
static int claim(void*){
 uint32_t reset;
 return !active || held || !gMeizuGpuMemory.prepared() || !zero.backed() || !power() || rd32(nullptr,0x3d7e000,&reset) || reset!=1;
}
static int prerequisite(void*){
 uint32_t reset;if(!power() || rd32(nullptr,0x3d7e000,&reset) || reset!=1)return 0;
 for(unsigned i=0;i<15;i++)if(!(held&(1u<<i))){
  if(const_cast<NativeAdrenoMemory&>(gMeizuGpuMemory.bo(i)).holdForDevice())return 0;
  held|=1u<<i;
 }
 if(!zeroHeld){if(zero.holdForDevice())return 0;zeroHeld=1;}
 return held==FHG_ALL && zeroHeld;
}
static int checkpoint(void*,unsigned stage){return !active || (stage!=1 && stage!=2);}
static int stopped(void*){uint32_t reset;return rd32(nullptr,0x3d7e000,&reset) || reset!=1;}
static int guard2(void*,unsigned stage);
static int guard(void*,unsigned stage){const uint64_t t0=mach_absolute_time();const int r=guard2(nullptr,stage);__atomic_add_fetch(&meizu21_gmu_stat[2],1,__ATOMIC_RELAXED);__atomic_add_fetch(&meizu21_gmu_stat[3],mach_absolute_time()-t0,__ATOMIC_RELAXED);return r;}
static int guard2(void*,unsigned stage){
 ownerStage=stage;if(!active || !power() || held!=FHG_ALL || !zeroHeld)return 1;
 if(stage>=FHR_CODE){
  uint32_t gx,fence,fault;
  if(rd32(nullptr,0x3d7e340,&gx) || (gx&3) || rd32(nullptr,0x3d8ec40,&fence) || fence)return 1;
  const uint32_t faults[]={0x3da0048,0x3dc0058,0x3dc2058};
  for(unsigned i=0;i<3;i++)if(rd32(nullptr,faults[i],&fault) || (fault&(i?0xc00001feu:0xffffffffu)))return 1;
 }
 return 0;
}
static int publishRecord(void*){
 if(ownerStage!=FHR_GEN7 || guard(nullptr,FHR_GEN7) || barrier(nullptr))return 1;
 recordPublished=1;return 0;
}
static int keep(void*){return active && held==FHG_ALL && zeroHeld && power();}
static int scmPrerequisite(void*,unsigned op){uint32_t reset;return op==GGS_INIT && power() && !rd32(nullptr,0x3d7e000,&reset) && reset==1;}
static int scmCall(void*,ggs_regs *r){
 if(!scmPrerequisite(nullptr,GGS_INIT))return 1;
 return ggs_aarch64_call(nullptr,r);
}
static int scmDelay(void*,unsigned ms){if(ms!=GGS_BUSY_DELAY_MS)return 1;IOSleep(ms);return 0;}
static void run(unsigned mode){
 if(mode>=2 && !meizuHostProfileReady){IOLog("MEIZU GMU: board host profile unavailable; no host votes sent\n");return;}
 if(started++)return;
 for(unsigned i=0;i<3;i++){
  IODeviceMemory *m=IODeviceMemory::withRange(bases[i],sizes[i]);
  maps[i]=m?m->map(kIOMapAnywhere|kIOMapInhibitCache|(i==0?kIOMapReadOnly:0)):nullptr;if(m)m->release();
  if(!maps[i]){IOLog("MEIZU GMU: mapping failed region=%u\n",i);return;}
  va[i]=maps[i]->getVirtualAddress();
 }
 if(zero.allocate(16384,36,true,NativeAdrenoMemory::backingBudget(16384)) || zero.publishForDevice(0,16384,true)){
  IOLog("MEIZU GMU: PRR zero allocation/publication failed\n");return;
 }
 active=1;
 int reserve=0;PE_parse_boot_argn("meizu_zap_reserve",&reserve,sizeof(reserve));if(reserve==1)(void)MeizuZap::prepare();
 const ggs_ops scm={nullptr,scmCall,scmDelay,scmPrerequisite};
 unsigned initialized=ggs_run(&scm,&secure,GGS_INIT);
 IOLog("MEIZU GMU: secure-CX init=%u calls=%u status=%llx/%llx; no PAS authentication\n",initialized,secure.calls,secure.last_output.x[0],secure.last_output.x[1]);
 if(initialized)return;
 const FhrOps ops={FHR_ABI_VERSION,0,nullptr,hash,claim,rd32,rd64,wr32,wr64,barrier,delay,prerequisite,barrier,checkpoint,stopped,guard,publishRecord,mode>=4?MeizuCp::run:nullptr,keep};
 uint32_t code=0;int result=fhr_init(&runtime,sizeof(runtime),&ops,sizeof(ops));
 if(!result && mode==1)result=fhr_meizu_gmu_only(&runtime,sizeof(runtime));
 if(!result && mode>=2){
  FhrMeizuProfile profile{};memcpy(profile.perf,meizuCommonProfile.perf,sizeof(profile.perf));
  memcpy(profile.bandwidth,meizuBandwidthProfile,sizeof(profile.bandwidth));
  profile.boot_level=meizuCommonProfile.boot_index;profile.boot_bandwidth=meizuGpuCommonBwIndex(profile.boot_level);profile.stop_after_host=mode==2;
  result=fhr_meizu_profile(&runtime,sizeof(runtime),&profile,sizeof(profile));
 }
 IOLog("MEIZU GMU: starting OEM CM3 firmware mode=%u; Meizu host tables=%u; CP continuation in modes4/5\n",mode,mode>=2);
 if(!result)result=fhr_run(&runtime,sizeof(runtime),&gMeizuGpuGraph,sizeof(gMeizuGpuGraph),zero.spans()[0].physical,&code);
 FhrSummary summary{};(void)fhr_summary(&runtime,sizeof(runtime),&summary,sizeof(summary));
 IOLog("MEIZU GMU: bridge=%d core=%u phase=%u FW=%u HFI=%u query=%u/%u retained=%u IO=%u/%u last=%x:%x\n",result,code,summary.stock_phase,summary.fw_ready,summary.hfi_ready,summary.query_ack,summary.query_status,summary.retained_live,reads,writes,lastAddress,lastValue);
 IOLog("MEIZU GPU: bank=%u GX=%u code=%u gen7=%u preCP=%u record=%u; CP callback=%u\n",summary.bank0_attached,summary.gx_ready,summary.code_bind_verified,summary.gen7_completed,summary.pre_cp_boundary,recordPublished,summary.cp_attempted);
 IOLog("MEIZU GMU: host attempted=%u qualified=%u stage=%u completed=%u code=%u\n",summary.host_attempted,summary.host_qualified,summary.host_stage,summary.host_completed,summary.host_code);
 IOLog("MEIZU GMU: failure phase=%u address=%x value=%x SMMU=%x FAR=%llx; resources retained until reset\n",summary.failed_phase,summary.failed_address,summary.failed_value,summary.fsr,summary.far);
 if(mode>=4 && !result && !code && summary.retained_live){MeizuSubmit::run();MeizuVm::run();if(mode==5)MeizuProvider::start();}
 if(result || code || !summary.retained_live){gMeizuGpuMemory.retainFailure();zero.quarantine();}
}
}

#include "MeizuGpuCp.inc"

#include "MeizuGpuSubmit.inc"

#include "MeizuGpuVm.inc"

#include "MeizuGpuProvider.inc"
