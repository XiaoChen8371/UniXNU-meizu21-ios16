/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Independent Meizu GMU owner. Native allocations, retained firmware clocks,
 * no partition log/checkpoint and no imported board performance votes.
 * This stage boots CM3 and queries HFI only. It does not execute 3D work.
 */
#include "meizu21_full_host_runtime.h"
#include "MeizuGpuClockCheck.h"
#include "MeizuZapNative.inc"
extern "C" volatile unsigned meizu21_gpu_boot_mhz;
extern "C" volatile unsigned meizu21_gpu_boot_mhz=0;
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
extern "C" { volatile uint32_t meizu21_ifpc_enable=0,meizu21_ifpc_releases=0,meizu21_ifpc_acquires=0,meizu21_ifpc_fails=0; extern uint32_t meizu21_ifpc_feature; } /* D444 */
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
/* D444: GPU OOB vote (set 0x3d7e650 bit30, ack 0x3d7e648 bit31, ack clear 0x3d7e644; release = bit31 to the set register) */
static IOLock *gxLock;static volatile uint32_t gxReleased;static uint64_t gxUsedAt;
static int gxEnsure(void){
 gxUsedAt=mach_absolute_time();
 if(!__atomic_load_n(&gxReleased,__ATOMIC_ACQUIRE))return 0;
 IOLockLock(gxLock);int result=0;
 if(gxReleased){
  uint32_t v=0;unsigned i=0;result=1;
  if(!wr32(nullptr,0x3d7e650,1u<<30))for(;i<10000;i++){if(rd32(nullptr,0x3d7e648,&v))break;if(v&(1u<<31)){result=0;break;}IODelay(10);}
  if(!result && wr32(nullptr,0x3d7e644,1u<<31))result=1;
  if(!result){++meizu21_ifpc_acquires;__atomic_store_n(&gxReleased,0u,__ATOMIC_RELEASE);}
  else{++meizu21_ifpc_fails;meizu21_ifpc_enable=0;if(meizu21_ifpc_fails<=8)IOLog("MEIZU GPU IFPC: D444 keep-on request not acknowledged, status %x\n",v);}
 }
 IOLockUnlock(gxLock);gxUsedAt=mach_absolute_time();return result;
}
static void gxRelease(void){
 if(!meizu21_ifpc_enable || gxReleased || !gxUsedAt)return;
 uint64_t ns=0;absolutetime_to_nanoseconds(mach_absolute_time()-gxUsedAt,&ns);if(ns<50000000ull)return;
 if(!gxLock){gxLock=IOLockAlloc();if(!gxLock)return;}
 IOLockLock(gxLock);
 if(!wr32(nullptr,0x3d7e650,1u<<31)){++meizu21_ifpc_releases;__atomic_store_n(&gxReleased,1u,__ATOMIC_RELEASE);}
 IOLockUnlock(gxLock);
}
static int guard2(void*,unsigned stage);
static int guard(void*,unsigned stage){const uint64_t t0=mach_absolute_time();const int r=guard2(nullptr,stage);__atomic_add_fetch(&meizu21_gmu_stat[2],1,__ATOMIC_RELAXED);__atomic_add_fetch(&meizu21_gmu_stat[3],mach_absolute_time()-t0,__ATOMIC_RELAXED);return r;}
static int guard2(void*,unsigned stage){
 ownerStage=stage;if(!active || !power() || held!=FHG_ALL || !zeroHeld)return 1;
 if(stage>=FHR_CODE){if(gxEnsure())return 1;}
 static uint64_t okAt,window;   // D369: a pass of the fault check holds for 300 us
 if(!window)nanoseconds_to_absolutetime(300000,&window);
 if(stage>=FHR_CODE && (mach_absolute_time()-okAt)>window){
  uint32_t gx,fence,fault;
  if(rd32(nullptr,0x3d7e340,&gx) || (gx&3) || rd32(nullptr,0x3d8ec40,&fence) || fence)return 1;
  const uint32_t faults[]={0x3da0048,0x3dc0058,0x3dc2058};
  for(unsigned i=0;i<3;i++)if(rd32(nullptr,faults[i],&fault) || (fault&(i?0xc00001feu:0xffffffffu)))return 1;
  okAt=mach_absolute_time();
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
 {int on=0;PE_parse_boot_argn("meizu21_ifpc",&on,sizeof(on));meizu21_ifpc_feature=on==1;IOLog("MEIZU GPU IFPC: D444 feature %s at boot\n",on==1?"requested":"not requested");}
 if(!result && mode>=2){
  FhrMeizuProfile profile{};memcpy(profile.perf,meizuCommonProfile.perf,sizeof(profile.perf));
  memcpy(profile.bandwidth,meizuBandwidthProfile,sizeof(profile.bandwidth));
  unsigned bootLevel=meizuCommonProfile.boot_index;{int want=0;PE_parse_boot_argn("meizu_gpu_boot_level",&want,sizeof(want));
   if(want>=1 && (unsigned)want<meizuCommonProfile.gpu_levels)bootLevel=(unsigned)want;}
  meizu21_gpu_boot_mhz=meizuCommonProfile.perf[2+bootLevel*3+2]/1000;
  IOLog("MEIZU GMU: GPU boot level index=%u MHz=%u (500 MHz default, meizu_gpu_boot_level overrides)\n",bootLevel,meizu21_gpu_boot_mhz);
  profile.boot_level=bootLevel;profile.boot_bandwidth=meizuGpuCommonBwIndex(bootLevel);profile.stop_after_host=mode==2;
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
