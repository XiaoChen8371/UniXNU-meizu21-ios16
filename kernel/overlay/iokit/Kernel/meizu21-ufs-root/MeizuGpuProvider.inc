extern "C" { volatile uint32_t meizu21_gx_samples=0,meizu21_gx_off=0,meizu21_gx_last=0; } /* D443 */
extern "C" unsigned meizu21_screen_off(void); /* D442 */
extern "C" {volatile unsigned meizu21_gpu_target_now=0,meizu21_gpu_smart=1,meizu21_gpu_hold_fps=96,meizu21_gpu_down_fps=108,meizu21_gpu_hi_target=900;extern volatile uint64_t meizu21_accepts;volatile unsigned meizu21_gpu_target=750;volatile unsigned meizu21_gpu_fix=0;
 /* D243 frame-deadline mode (serial "tune gov 1"): while frames are presented but slower than 108 fps and the GPU is at least half busy, step up
  * one level per window and do not fall; at or above meizu21_gpu_dl_temp deci-degC the boost stops at level 8 (680 MHz). Off by default. */
 volatile unsigned meizu21_gpu_deadline=0,meizu21_gpu_dl_temp=700;}
extern "C" uint64_t meizu_zc_flips(void);extern "C" int meizu21_thermal_max_deciC(void);
static uint64_t gDlAt,gDlFlips,gDlBoosts,gDlHolds,gDlHot;static unsigned gDlFps;
/* SPDX-License-Identifier: MIT
 * IOKit publication only after this boot's Meizu CP, image, real fences and
 * dynamic map/draw/unmap have all succeeded. No successful-result emulation.
 */
#include "Adreno740/NativeAdrenoStatus.h"
#include "Adreno740/NativeAdrenoTimer.h"
#include "Adreno740/NativeAdrenoABI.h"
extern "C" void meizu21_meizu_dvfs_start(void);
extern "C" volatile uint64_t meizu21_prep_stats[8];
extern "C" volatile uint64_t meizu21_prep_stats[8]={};
extern "C" unsigned meizu21_prep_row(char *out,unsigned capacity) {
 if(!out || !capacity)return 0;const volatile uint64_t *p=meizu21_prep_stats;uint64_t n=p[0]?p[0]:1;
 int r=snprintf(out,capacity,"PREP n=%llu mean=%lluus wait=%llu drain=%llu norm=%llu audit=%llu max=%lluus\n",
  (unsigned long long)p[0],(unsigned long long)(p[1]/n),(unsigned long long)(p[2]/n),(unsigned long long)(p[3]/n),(unsigned long long)(p[4]/n),(unsigned long long)(p[5]/n),(unsigned long long)p[6]);
 if(r<0)return 0;return (unsigned)r<capacity?(unsigned)r:capacity-1;
}
namespace MeizuProvider {
static bool owner,published;
static NativeAdrenoStatus counts;
static NativeAdrenoTimer timer;
static NativeAdrenoRingClock clock={nullptr,MeizuSubmit::now,MeizuSubmit::idle};
static const NativeAdrenoAbiDeviceInfo info={0x43051401u,3u<<20,0x1000000,0x1fffffffff000,MEIZU21_GPU_RENDER_START,MEIZU21_GPU_RENDER_BYTES,16,6,1,4,NativeAdrenoDeviceClientIova,0};
bool selected(){return owner;}
bool running(){return owner && published && MeizuVm::phase==6 && MeizuSubmit::active && !MeizuVm::vm.poisoned() && !MeizuVm::submit.poisoned();}
const NativeAdrenoStatus *status(){return &counts;}
bool window(uint64_t start,uint64_t bytes){
 if(!owner || !bytes || ((start|bytes)&4095) || start>=MEIZU21_GPU_APERTURE || bytes>MEIZU21_GPU_APERTURE-start)return false;
 auto overlap=[](uint64_t a,uint64_t n,uint64_t b,uint64_t m){return a<b+m && b<a+n;};
 if(overlap(start,bytes,0x1000000,3u<<20))return false;
 const auto &binding=MeizuCp::binding;
 if(!binding.boot_ranges || binding.boot_count!=12)return false;
 for(unsigned i=0;i<12;i++)if(overlap(start,bytes,binding.boot_ranges[i].iova,binding.boot_ranges[i].bytes))return false;
 return true;
}
bool fencePending(uint32_t fence){
 if(!running() || !fence)return false;
 auto p=MeizuCp::cpu()+(HHR_SCRATCH+0x104-HHR_RING)/4;
 uint32_t seen=*p;__asm__ volatile("dmb oshld":::"memory");return seen<fence;
}
IOReturn quiesce(){
 if(!running())return kIOReturnNotReady;
 const uint64_t t0=MeizuSubmit::now(nullptr);
 IOReturn result=MeizuVm::submit.waitAll(&clock,500000);
 if(result)return result;
 const uint64_t t1=MeizuSubmit::now(nullptr);
 if(MeizuSubmit::drain())return kIOReturnIOError;
 const uint64_t t2=MeizuSubmit::now(nullptr);
 MeizuVm::inOperation=1;
 const ArmSmmu4KIo io={nullptr,0x40000,MeizuVm::read32,MeizuVm::read64,MeizuVm::write32,MeizuVm::write64,MeizuVm::barrier};
 if(MeizuVm::normalize(&io))return kIOReturnIOError;
 const uint64_t t3=MeizuSubmit::now(nullptr);
 /* The full live-table audit cost 11.4 ms on every call (D42 PREP row: wait 2, drain 27, normalize 734, audit 11419 us) and every table update
  * is already proven by its own transaction. Run it when the tables changed AND it is at least one second since the last one; the first call
  * always audits. */
 static uint64_t auditedAt=0,auditedGeneration=~0ull;
 const uint64_t generation=MeizuCp::binding.state?MeizuCp::binding.state->generation:0;
 if(auditedAt==0 || (generation!=auditedGeneration && t3-auditedAt>=1000000)){
  result=MeizuVm::vm.auditLive();
  if(!result){auditedAt=t3?t3:1;auditedGeneration=generation;}
 } else result=kIOReturnSuccess;
 const uint64_t t4=MeizuSubmit::now(nullptr);
 volatile uint64_t *p=meizu21_prep_stats;
 p[0]=p[0]+1;p[1]=p[1]+(t4-t0);p[2]=p[2]+(t1-t0);p[3]=p[3]+(t2-t1);p[4]=p[4]+(t3-t2);p[5]=p[5]+(t4-t3);if(t4-t0>p[6])p[6]=t4-t0;
 return result;
}
/* A submitted job is still executing (its fence not yet written) and fewer than four are outstanding: the GPU is awake, so a further
 * submission needs neither the drain nor the SMMU context normalisation that follows a GPU power-up. */
bool inFlight(){
 /* Only while a submitted job really is still executing (its fence not written): the GPU cannot power-collapse then, so no context
  * re-normalisation is owed. The window after the job (the busy bit still set, power collapse pending) is NOT used: D41 pipelined there and
  * the desktop stayed black. */
 if(!running())return false;
 const unsigned n=MeizuVm::submit.outstanding();
 return n>0 && n<4 && fencePending(MeizuSubmit::ring.lastSubmitted());
}
unsigned outstanding(){return running()?(unsigned)MeizuVm::submit.outstanding():0;}
IOReturn prepare(){
 if(!running())return kIOReturnNotReady;
 IOReturn result=MeizuVm::submit.waitAll(&clock,0);return result?result:quiesce();
}
void teardown(const char *step,uint32_t handle,uint32_t method){IOLog("MEIZU GPU: client teardown %s handle=%u method=%u\n",step,handle,method);}
static int timerRead(void*,uint32_t reg,uint32_t *v){return !running() || (reg!=0x980 && reg!=0x981) || MeizuGmu::gxEnsure()?1:MeizuGmu::rd32(nullptr,0x3d00000+4*reg,v);}
static void start(){
 if(MeizuVm::phase!=6 || !MeizuCp::ring.retained || MeizuSubmit::frames!=3)return;
 owner=true;MeizuVm::inOperation=1;
 IOReturn result=MeizuVm::vm.enableAliasWorkspace();
 const NativeAdrenoTimeIo timeIO={nullptr,timerRead};
 if(!result)result=timer.attach(&timeIO,NativeAdrenoTimeCp);
 if(!result)result=native_adreno_publish(&MeizuVm::vm,&MeizuVm::submit,&MeizuSubmit::ring,&clock,&timer,&info,32,36);
 if(!result){published=true;result=meizu21_native_accelerator_register();}
 IOLog("MEIZU GPU PROVIDER: status=%x published=%u; current-boot image/fence/map gates passed before publication\n",result,published);
 if(result){counts.noteFault();published=false;}
 if(published)meizu21_meizu_dvfs_start();
}
}

/* GPU frequency governor: from the lowest to the highest of the 12 levels (231..903 MHz) by load. A worker calls native_adreno_dvfs_poll() (issuer lock held),
 * which reaches meizu21_meizu_dvfs_tick(). Policy: Meizu21GpuGovernorPolicy.h (rising load acts at once, four low windows before a fall, idle goes to the
 * lowest level). Votes are GX perf/bandwidth HFI messages with this phone's own profile indices, the same message that set the boot level. Busy time is the
 * GMU XO counter that the GPU init already enabled. Any failed vote or invalid counter stops voting (GPUF row shows bad=1) and leaves the last level.
 * Boot argument meizu_gpu_dvfs=0 keeps the fixed boot level. */
extern "C" IOReturn native_adreno_dvfs_poll(void);
extern "C" uint64_t meizu21_dvfs_touch_time(void);
extern "C" uint64_t meizu21_dvfs_touch_burst_time(void);
extern "C" unsigned meizu21_thermal_gpu_cap(void);
namespace MeizuDvfs {
static struct {unsigned enabled,ready,bad,level,changes,failed,busyPermille,thermal,min,max,eff,turbo,sat,calm;bool idle;
 uint64_t changedAt,last,lastBusy,idleAt,wakeUntil,lastSubmits,touchWakeUntil,lastTouch,frameAt,at[13];uint32_t reply[6];Meizu21GpuGovernorPolicy policy;} g;
static bool busyCounter(uint64_t *out){
 uint32_t h=0,l=0,h2=0;
 if(MeizuGmu::rd32(nullptr,0x3d7e114,&h) || MeizuGmu::rd32(nullptr,0x3d7e110,&l) || MeizuGmu::rd32(nullptr,0x3d7e114,&h2))return false;
 if(h2!=h && MeizuGmu::rd32(nullptr,0x3d7e110,&l))return false;
 *out=(uint64_t(h2)<<32)|l;return true;
}
static int live(void*){return MeizuGmu::keep(nullptr);}
static int doorbell(void*){return MeizuGmu::wr32(nullptr,0x3d7e650,1);}
static int barrierIo(void*){return MeizuGmu::barrier(nullptr);}
static int delayIo(void*,unsigned us){return us==10?MeizuGmu::delay(nullptr,us):1;}
static void tick(void){
 if(!g.enabled || g.bad || !MeizuProvider::running())return;
 const uint64_t now=MeizuSubmit::now(nullptr);uint64_t busy=0;
 if(!busyCounter(&busy)){g.bad=1;return;}
 if(!g.ready){
  uint32_t enable=0,select=0;
  if(MeizuGmu::rd32(nullptr,0x3d7e100,&enable) || MeizuGmu::rd32(nullptr,0x3d7e104,&select) || enable!=1 || (select&255)!=32){
   g.bad=1;IOLog("MEIZU GPU DVFS: XO busy counter not enabled/selected (enable=%x select=%x); no votes\n",enable,select);return;
  }
  g.last=now;g.lastBusy=busy;g.idleAt=now;g.changedAt=now;g.level=meizuCommonProfile.boot_index;g.ready=1;
  {int lo=1,hi=12;PE_parse_boot_argn("meizu_gpu_dvfs_min",&lo,sizeof(lo));PE_parse_boot_argn("meizu_gpu_dvfs_max",&hi,sizeof(hi));
   const int top=(int)meizuCommonProfile.gpu_levels-1;if(lo<1)lo=1;if(hi>top)hi=top;if(hi<lo)hi=lo;g.min=(unsigned)lo;g.max=(unsigned)hi;
   int eff=12;PE_parse_boot_argn("meizu_gpu_dvfs_eff",&eff,sizeof(eff)); /* default 12 since D76 (was 9, and the arg meizu_gpu_dvfs_eff=12 in the command line): the command line has a limit */if(eff<lo)eff=lo;if(eff>hi)eff=hi;g.eff=(unsigned)eff;}
  IOLog("MEIZU GPU DVFS: governor on, levels 1..%u (231..903 MHz), boot level %u; HFI votes, no PLL writes\n",meizuCommonProfile.gpu_levels-1,g.level);
 }
 const uint64_t us=now-g.last;if(us<16000)return;
 const uint64_t delta=busy-g.lastBusy;g.lastBusy=busy;g.last=now;
 if(delta>us*192/10+19200)return;
 const uint64_t ns=us*1000;uint64_t busyNs=delta*625/12;if(busyNs>ns)busyNs=ns;
 g.busyPermille=(unsigned)(busyNs*1000/ns);g.at[g.level]+=ns;
 const uint64_t submits=MeizuSubmit::ring.lastSubmitted();const unsigned outstanding=(unsigned)MeizuVm::submit.outstanding();
 const bool active=busyNs || submits!=g.lastSubmits || outstanding;if(submits!=g.lastSubmits)g.frameAt=now;g.lastSubmits=submits;
 if(!active && now-g.idleAt>=80000)g.idle=true;
 if(active && g.idle){g.idle=false;g.wakeUntil=now+50000;}
 if(active)g.idleAt=now;
 uint64_t touch=meizu21_dvfs_touch_time(),touchNs=0;
 if(touch){uint64_t abs=mach_absolute_time();if(abs>=touch)absolutetime_to_nanoseconds(abs-touch,&touchNs);}
 uint64_t burstNs=0;absolutetime_to_nanoseconds(meizu21_dvfs_touch_burst_time(),&burstNs);
 meizu21GpuArmTouchWake(now,burstNs/1000,g.idle,&g.lastTouch,&g.touchWakeUntil);
 unsigned cap=HCO_COUNT,thermal=meizu21_thermal_gpu_cap();g.thermal=thermal;if(thermal && thermal<cap)cap=thermal;
 if(cap>meizuCommonProfile.gpu_levels-1)cap=meizuCommonProfile.gpu_levels-1;
 if(cap>g.max)cap=g.max;
 /* Efficiency: the top levels cost far more power per MHz, so ordinary use stays at or below level g.eff (default 9, 720 MHz). Levels above it (turbo)
  * open only after the GPU has been saturated (95% busy) at the efficient ceiling for about 100 ms, and close again once the load has been below 60% for
  * about 160 ms. */
 if(g.eff && cap>g.eff){
  if(!g.turbo){if(g.level>=g.eff && g.busyPermille>=950){if(++g.sat>=6){g.turbo=1;g.sat=0;g.calm=0;}}else g.sat=0;}
  else{if(g.policy.filtered<600){if(++g.calm>=10){g.turbo=0;g.calm=0;g.sat=0;}}else g.calm=0;}
  if(!g.turbo)cap=g.eff;
 }
 /* D296: frame-rate and cost aware governor. Levels above 9 cost far more power per MHz, so they must earn their place: the busy target rises to 90% there, and the delivered
  * frame rate (accepted frames per 100 ms) acts as the deadline: at 96 fps or more the display is served, so no step up; at 108 fps or more there is headroom, so one step down
  * (the normal load rule climbs again if the rate falls below 96). A closed rendering loop keeps the GPU 100% busy at any clock, which the load rule alone reads as faster. */
 static uint64_t sAt,sAc;static unsigned sFps;
 {const uint64_t a=meizu21_accepts;if(!sAt||now-sAt>=100000){if(sAt&&now>sAt)sFps=(unsigned)((a-sAc)*1000000ull/(now-sAt));sAt=now;sAc=a;}
  unsigned t=meizu21_gpu_target;if(meizu21_gpu_smart && g.level>=10){t+=150;if(t>meizu21_gpu_hi_target)t=meizu21_gpu_hi_target;}meizu21_gpu_target_now=t;}
 unsigned want=meizu21GpuChoose(&g.policy,g.level,cap,g.busyPermille,active,touch && touchNs<1000000000ULL,
  (now<g.wakeUntil?1u:0u)|(now<g.touchWakeUntil?2u:0u),outstanding);
 if(meizu21_gpu_smart && !meizu21_gpu_fix && sFps>=meizu21_gpu_hold_fps && g.level>6){
  if(want>g.level)want=g.level;
  if(sFps>=meizu21_gpu_down_fps && want>=g.level && g.level>g.min)want=g.level-1;
 }
 if(meizu21_gpu_deadline){   /* D243 */
  const uint64_t fl=meizu_zc_flips();
  if(!gDlAt || now-gDlAt>=100000){if(gDlAt && now>gDlAt)gDlFps=(unsigned)((fl-gDlFlips)*1000000ull/(now-gDlAt));gDlAt=now;gDlFlips=fl;}
  if(gDlFps>=24 && gDlFps<108 && g.busyPermille>=500){
   unsigned top=cap;if(meizu21_thermal_max_deciC()>=(int)meizu21_gpu_dl_temp){if(top>8)top=8;++gDlHot;}
   if(want<g.level)want=g.level,++gDlHolds;
   if(g.level<top && want<=g.level)want=g.level+1,++gDlBoosts;
   if(want>top && want>g.level)want=top>g.level?top:g.level;
  }
 }
 if(meizu21_gpu_fix && meizu21_gpu_fix<=meizuCommonProfile.gpu_levels-1){want=meizu21_gpu_fix;if(cap && want>cap)want=cap;}   /* D228: tune gpufix N */
 if(want && want<g.min)want=g.min;
 if(!want || want>meizuCommonProfile.gpu_levels-1){g.bad=1;IOLog("MEIZU GPU DVFS: invalid policy output %u; no votes\n",want);return;}
 if(want==g.level)return;
 /* Dwell times against thrashing (D48 changed level 1428 times in 256 s, 5.6 a second): a single step up waits 40 ms after the last change,
  * a fall waits 250 ms, and the drop to the lowest level only after 400 ms without any GPU work. Big jumps and wake boosts are not delayed. */
 if(!meizu21_gpu_fix){const uint64_t held=now-g.changedAt;
  if(want>g.level){if(held<40000 && want-g.level<3 && now>=g.wakeUntil && now>=g.touchWakeUntil)return;}
  else{if(held<250000)return;if(want<=g.min && now-g.idleAt<400000)return;}}
 const FhrRuntimeIo io={nullptr,live,doorbell,barrierIo,delayIo};
 const int code=fhr_meizu_vote(&MeizuGmu::runtime,sizeof(MeizuGmu::runtime),&io,want,meizuGpuCommonBwIndex(want),g.reply);
 if(code){++g.failed;g.bad=1;IOLog("MEIZU GPU DVFS FAIL: level %u bridge=%d HFI=%u sent=%u ACK=%u value=%u status=%u polls=%u; voting stopped\n",want,code,g.reply[0],g.reply[1],g.reply[2],g.reply[3],g.reply[4],g.reply[5]);return;}
 g.level=want;g.changedAt=now;++g.changes;
}
static void worker(void*,wait_result_t){
 /* D443: GFX_PWR_CLK_STATUS bit0 = GX power off, bit1 = GX clock off */
 IOSleep(15000);
 for(;;){IOSleep(meizu21_screen_off()?200:8);(void)native_adreno_dvfs_poll();uint32_t gx=0;if(!MeizuGmu::rd32(nullptr,0x3d7e340,&gx)){++meizu21_gx_samples;if(gx&1u)++meizu21_gx_off;meizu21_gx_last=gx;}}
}
}
extern "C" int meizu21_meizu_dvfs_tick(void){
 if(!MeizuProvider::selected())return 0;
 MeizuDvfs::tick();return 1;
}
extern "C" void meizu21_meizu_dvfs_start(void){
 int on=1;PE_parse_boot_argn("meizu_gpu_dvfs",&on,sizeof(on));
 if(!on){IOLog("MEIZU GPU DVFS: off (meizu_gpu_dvfs=0), fixed boot level\n");return;}
 if(MeizuDvfs::g.enabled)return;
 MeizuDvfs::g.enabled=1;
 thread_t thread=THREAD_NULL;
 if(kernel_thread_start(MeizuDvfs::worker,nullptr,&thread)==KERN_SUCCESS)thread_deallocate(thread);else MeizuDvfs::g.enabled=0;
}
extern "C" void meizu21_gpu_residency(uint64_t at[13]){for(unsigned i=0;i<13;i++)at[i]=MeizuDvfs::g.at[i];}   /* D243 */
extern "C" unsigned meizu21_gpu_level_mhz(unsigned l){return l>=1 && l<=12?meizuCommonProfile.perf[2+l*3+2]/1000:0;}
extern "C" void meizu21_gpu_deadline_stats(unsigned *fps,uint64_t *boosts,uint64_t *holds,uint64_t *hot){*fps=gDlFps;*boosts=gDlBoosts;*holds=gDlHolds;*hot=gDlHot;}
extern "C" unsigned meizu21_meizu_dvfs_row(char *out,unsigned capacity){
 if(!out || !capacity || !MeizuDvfs::g.enabled)return 0;auto &g=MeizuDvfs::g;
 unsigned mhz=g.level?meizuCommonProfile.perf[2+g.level*3+2]/1000:0;
 int n=snprintf(out,capacity,"GPUF governor on ready=%u bad=%u level=%u (%uMHz) range=%u..%u eff=%u turbo=%u busy=%u/1000 chg=%u fail=%u thermal=%u\nGPUT s@level:",g.ready,g.bad,g.level,mhz,g.min,g.max,g.eff,g.turbo,g.busyPermille,g.changes,g.failed,g.thermal);
 if(n<0)return 0;unsigned used=(unsigned)n<capacity?(unsigned)n:capacity-1;
 for(unsigned i=1;i<=12 && used+14<capacity;i++)used+=snprintf(out+used,capacity-used," %u:%llu",i,(unsigned long long)(g.at[i]/1000000000ULL));
 used+=snprintf(out+used,capacity-used,"\n");
 return used<capacity?used:capacity-1;
}
static bool gIfpcUserSet,gIfpcAuto; /* D445: serial "ifpc on|off" overrides the default */
/* D444: called with the issuer lock held after each governor poll: nothing executing -> the GPU may collapse */
extern "C" void meizu21_gpu_ifpc_idle(void){
 if(!MeizuProvider::selected() || !MeizuProvider::running())return;
 if(!gIfpcUserSet && !gIfpcAuto && MeizuGmu::meizu21_ifpc_feature){uint64_t ns=0;absolutetime_to_nanoseconds(mach_absolute_time(),&ns);
  if(ns>=120000000000ULL){gIfpcAuto=true;MeizuGmu::meizu21_ifpc_enable=1;IOLog("MEIZU GPU IFPC: D445 on by default from 120 s\n");}}
 if(!MeizuProvider::fencePending(MeizuSubmit::ring.lastSubmitted()))MeizuGmu::gxRelease();
}
extern "C" int meizu21_gpu_ifpc_set(int on){
 if(on && !MeizuGmu::meizu21_ifpc_feature)return 0;
 gIfpcUserSet=true;MeizuGmu::meizu21_ifpc_enable=on?1u:0u;
 if(!on && MeizuProvider::selected() && MeizuProvider::running())return MeizuGmu::gxEnsure()?0:1;
 return 1;
}
extern "C" uint64_t meizu21_gpu_submits(void){return (uint64_t)MeizuSubmit::ring.lastSubmitted();}   /* D247 */
