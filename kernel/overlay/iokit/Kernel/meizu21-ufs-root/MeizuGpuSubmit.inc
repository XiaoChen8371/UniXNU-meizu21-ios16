/* SPDX-License-Identifier: MIT
 * Native runtime ring over the Meizu-owned, authenticated GPU context.
 * Fixed known-image submissions only; no user command admission here.
 */
#include "Adreno740/NativeAdrenoRing.h"
namespace MeizuSubmit {
static NativeAdrenoRing ring;
static uint32_t end=51,pending;
static unsigned active,frames;
static int guard(){return !active || !MeizuCp::ring.retained || !MeizuCp::imageDone || MeizuCp::guard(nullptr);}
static int read(void*,uint32_t reg,uint32_t *v){
 const uint32_t allowed[]={0x800,0x801,0x802,0x804,0x805,0xa98,0xa99,0x806,0x807,0x808};
 bool found=false;for(auto a:allowed)if(reg==a)found=true;
 return !found || guard()?1:MeizuGmu::rd32(nullptr,0x3d00000+reg*4,v);
}
static int barrier(void*){return guard()?1:MeizuGmu::barrier(nullptr);}
static int write(void*,uint32_t reg,uint32_t v){
 if(guard() || reg!=0x807 || !pending || v>=HHR_WORDS)return 1;
 for(unsigned i=0;i<200;i++){
  uint32_t fenced;
  if(MeizuGmu::wr32(nullptr,0x3d0201c,v) || MeizuGmu::rd32(nullptr,0x3d8ec4c,&fenced))return 1;
  if(!(fenced&1)){end=v;pending=0;return 0;}IODelay(10);
 }
 return 1;
}
static int publish(void*,const volatile uint32_t *words,size_t bytes){
 if(guard() || pending || words!=MeizuCp::cpu() || bytes!=HHR_BYTES)return 1;
 if(MeizuGmu::barrier(nullptr))return 1;pending=1;return 0;
}
static int acquire(void*,volatile uint32_t *words,size_t bytes){
 if(guard() || words!=MeizuCp::cpu()+(HHR_SCRATCH+0x100-HHR_RING)/4 || bytes!=64)return 1;
 return MeizuGmu::barrier(nullptr);
}
static uint64_t now(void*){uint64_t ns;absolutetime_to_nanoseconds(mach_absolute_time(),&ns);return ns/1000;}
/* D244: a fence wait sleeps between polls instead of spinning a core (IODelay(50) kept one CPU at 100% while the GPU worked).
 * Serial "tune gpusleep N": N microseconds per sleep, 0 = the old 50 us spin. */
extern "C" {volatile unsigned meizu21_gpu_sleep_us=100;uint64_t meizu21_gpu_sleeps;}
static IOLock *gIdleLock;static int gIdleEvent;
static int idle(void*){
 if(guard())return 1;
 const unsigned us=meizu21_gpu_sleep_us;
 if(!us){IODelay(50);return 0;}
 if(!gIdleLock){IOLock *l=IOLockAlloc();if(!l){IODelay(50);return 0;}if(!OSCompareAndSwapPtr(nullptr,l,(void * volatile *)&gIdleLock))IOLockFree(l);}
 uint64_t d=0;clock_interval_to_deadline(us,NSEC_PER_USEC,&d);
 IOLockLock(gIdleLock);(void)IOLockSleepDeadline(gIdleLock,&gIdleEvent,d,THREAD_UNINT);IOLockUnlock(gIdleLock);
 __atomic_fetch_add(&meizu21_gpu_sleeps,1ull,__ATOMIC_RELAXED);return 0;
}
static int drain(){
 for(unsigned i=0;i<1000;i++){
  uint32_t rp,wp,status,busy;
  if(guard() || MeizuGmu::rd32(nullptr,0x3d02018,&rp) || MeizuGmu::rd32(nullptr,0x3d0201c,&wp) ||
     MeizuGmu::rd32(nullptr,0x3d00840,&status) || MeizuGmu::rd32(nullptr,0x3d8ec30,&busy))return 1;
  if(rp==end && wp==end && !(status&~1u) && !(busy&(1u<<23)))return 0;
  IODelay(50);
 }
 return 1;
}
/* One non-blocking look at the same four conditions drain() waits for: 1 drained, 0 still busy, -1 unreadable. */
static int drainState(){
 uint32_t rp,wp,status,busy;
 if(guard() || MeizuGmu::rd32(nullptr,0x3d02018,&rp) || MeizuGmu::rd32(nullptr,0x3d0201c,&wp) ||
    MeizuGmu::rd32(nullptr,0x3d00840,&status) || MeizuGmu::rd32(nullptr,0x3d8ec30,&busy))return -1;
 return (rp==end && wp==end && !(status&~1u) && !(busy&(1u<<23)))?1:0;
}
static void run(){
 active=1;MeizuCp::runtimeActive=1;
 const NativeAdrenoRingIo io={nullptr,write,read,barrier};
 const NativeAdrenoRingCache cache={nullptr,publish,acquire};
 const NativeAdrenoRingClock clock={nullptr,now,idle};
 auto fence=MeizuCp::cpu()+(HHR_SCRATCH+0x100-HHR_RING)/4;
 IOReturn result=ring.adoptLive(&io,&cache,(void*)MeizuCp::cpu(),HHR_BYTES,HHR_RING,(void*)fence,64,HHR_SCRATCH+0x100,51);
 uint32_t seq=0,observed=0;uint64_t started=now(nullptr);
 for(unsigned i=0;!result && i<3;i++){
  if(drain()){result=kIOReturnIOError;break;}
  auto target=(volatile uint8_t*)((uintptr_t)gMeizuGpuMemory.entry(12).backing.cpu+HGKI_CLASS_CURSOR);
  for(unsigned j=0;j<HGKI_OUTPUT_BYTES;j++)target[5*4096+j]=0x6d;
  MeizuGmu::barrier(nullptr);
  result=ring.submitFramed(hgki_ib,4,&seq);
  if(!result && ring.wait(seq,&clock,500000,&observed)!=NativeAdrenoRingFenceComplete)result=kIOReturnTimeout;
  if(!result && drain())result=kIOReturnIOError;
  if(result)break;
  for(unsigned j=0;j<HGKI_BYTES;j++)MeizuCp::readback[j]=target[j];
  unsigned code=hgki_verify(MeizuCp::readback,HGKI_BYTES,&MeizuCp::image);
  if(code){result=kIOReturnIOError;break;}++frames;
 }
 IOLog("MEIZU GPU RUNTIME: status=%x frames=%u fence=%u/%u CRC=%x elapsed-us=%llu; fixed 2D, no desktop/Metal claim\n",result,frames,seq,ring.completedFence(),MeizuCp::image.output_crc,now(nullptr)-started);
 if(result){gMeizuGpuMemory.retainFailure();active=0;}
}
}
