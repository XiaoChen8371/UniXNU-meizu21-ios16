// SPDX-License-Identifier: BSD-2-Clause-Patent
// GPU hand-off of the display frames (boot argument fb-gpu=1), after the presenter of UniXNU's GopFramebuffer (NativeGOPPresenter.cpp, BSD-2-Clause-Patent).
// The display driver offers finished frames (the compositor's surface pages) in a small ring; the render server's GPU client takes them in order through the
// Adreno accelerator connection (methods 0x7000 + NGP_METHOD_*, memory type 0x5343 = the scanout, forwarded by NativeAdrenoPublish.cpp to the functions
// below), lets the GPU copy each into the scanout (several in flight) and completes it. Nothing here copies pixels; a frame the ring cannot take is
// copied by the display driver's own CPU path after the ring has drained (so an older frame never overwrites a newer one).
#include "MeizuGopWire.h"
extern "C" {
volatile uint64_t native_gop_rej[6],native_gop_ns,native_gop_nsmax;
volatile uint64_t native_gop_gpu_offers,native_gop_gpu_completions,native_gop_gpu_failures,native_gop_gpu_abandoned,native_gop_wait_calls,native_gop_wait_timeouts;
volatile uint64_t native_gop_inflight_peak,native_gop_full;
void native_legacy_gpu_complete(void *display,void *cookie,int status);
}
namespace {
struct MzGop {
 static constexpr unsigned kDepth=3,kKept=8;
 IOLock *gate=nullptr;IOMemoryDescriptor *scanout=nullptr;NGPMode mode={};
 bool mode_on=false,online=false,client=false;
 struct Slot {bool used,delivered;uint64_t sequence,offeredAt;void *display,*cookie;IOMemoryDescriptor *memory;IOMemoryMap *map;uint64_t stride;uint32_t width,height,format;};
 Slot slots[kDepth]={};
 uint64_t seq=0;
 /* the compositor swaps the same few surfaces: each one's mapping into the client stays under an id (NGPSwap reserved), so the client keeps its GPU import of them */
 struct Kept {IOMemoryDescriptor *memory;IOMemoryMap *map;task_t task;uint32_t id;uint64_t used;};
 Kept kept[kKept]={};uint32_t keptId=0;uint64_t keptUse=0;
} gGop;
void gopDropKept(void){
 if(!gGop.gate)return;
 MzGop::Kept all[MzGop::kKept];
 IOLockLock(gGop.gate);for(unsigned i=0;i<MzGop::kKept;++i){all[i]=gGop.kept[i];gGop.kept[i]={};}IOLockUnlock(gGop.gate);
 for(auto &k:all){OSSafeReleaseNULL(k.map);OSSafeReleaseNULL(k.memory);if(k.task)task_deallocate(k.task);}
}
/* D226: of the 13 ms a frame takes (D225: 75 fps), 4.8 ms are spent between the offer and the moment the client's waiting thread takes the frame, and the GPU copy's
 * 3.5 ms include the completion thread's wake: scheduling latency. Both threads get the real-time (time-constraint) class once, from inside their first call. */
thread_t gGopWaitThread=nullptr,gGopDoneThread=nullptr;
void gopBoost(thread_t t,const char *what){
 thread_time_constraint_policy_data_t p;uint64_t a=0;
 nanoseconds_to_absolutetime(8333333ull,&a);p.period=(uint32_t)a;
 nanoseconds_to_absolutetime(1500000ull,&a);p.computation=(uint32_t)a;
 nanoseconds_to_absolutetime(4000000ull,&a);p.constraint=(uint32_t)a;p.preemptible=TRUE;
 const kern_return_t kr=thread_policy_set(t,THREAD_TIME_CONSTRAINT_POLICY,(thread_policy_t)&p,THREAD_TIME_CONSTRAINT_POLICY_COUNT);
 IOLog("MEIZU GOP: D226 real-time policy for the %s thread %p -> %d\n",what,(void*)t,(int)kr);
}
uint64_t gGopCopyAvgUs=0;
unsigned gopInflight(void){unsigned n=0;for(auto &s:gGop.slots)if(s.used)++n;return n;}
bool gopEarlyOk(void){return gGop.online && gGop.mode_on && gopInflight()==0 && gGopCopyAvgUs>0 && gGopCopyAvgUs<6000;}
void gopRelease(MzGop::Slot &s){OSSafeReleaseNULL(s.map);if(s.memory)s.memory->release();s={};}
}
/* Called once by the display driver when the scanout surface exists; mode_on only with fb-gpu=1. */
static void meizuGopStart(IOMemoryDescriptor *scanout,uint32_t width,uint32_t height,uint32_t stride){
 unsigned v=0;PE_parse_boot_argn("fb-gpu",&v,sizeof v);
 if(v!=1 || !scanout)return;
 gGop.gate=IOLockAlloc();if(!gGop.gate)return;
 scanout->retain();gGop.scanout=scanout;
 gGop.mode={NGP_VERSION,NGP_BGRX8888,width,height,stride,(uint64_t)stride*height};
 gGop.mode_on=true;gGop.online=true;
}
static bool meizuGopReady(void){return gGop.mode_on && gGop.online && gGop.client;}
extern "C" {volatile unsigned meizu_gop_early_mode=2;}   /* D228: 0 tear-free, 1 early retire when the copy pipe is idle and copies are short (D227), 2 always early; tune early N */
static bool meizuGopEarlyOk(void){if(meizu_gop_early_mode==0)return false;if(meizu_gop_early_mode==2)return gGop.online&&gGop.mode_on;const bool r=gopEarlyOk();static bool said;if(r&&!said){said=true;IOLog("MEIZU GOP: D227 early retire in use (recent copy mean %llu us, nothing in flight)\n",(unsigned long long)gGopCopyAvgUs);}return r;}
/* All frames in the ring are dropped (the client is gone or stuck): a frame it held is lost; the next frame is a whole one. */
static void gopDropAll(void){
 MzGop::Slot old[MzGop::kDepth];
 IOLockLock(gGop.gate);for(unsigned i=0;i<MzGop::kDepth;++i){old[i]=gGop.slots[i];gGop.slots[i]={};}gGop.client=false;IOLockWakeup(gGop.gate,&gGop.slots,true);IOLockUnlock(gGop.gate);
 /* lost frames are reported failed, oldest first (the display driver retires its queue in order) */
 for(;;){
  MzGop::Slot *first=nullptr;for(auto &s:old)if(s.used && (!first || s.sequence<first->sequence))first=&s;
  if(!first)break;
  void *display=first->display,*cookie=first->cookie;gopRelease(*first);
  __atomic_fetch_add(&native_gop_gpu_abandoned,1,__ATOMIC_RELAXED);
  native_legacy_gpu_complete(display,cookie,(int)kIOReturnAborted);
 }
}
/* Offers a finished frame: false when the client is not serving, or when the ring stays full (then it is dropped and the caller copies on the CPU). */
static bool meizuGopOffer(void *display,void *cookie,IOMemoryDescriptor *memory,uint64_t stride,uint32_t width,uint32_t height,uint32_t format,uint64_t *seqOut){
 if(!gGop.mode_on || !memory || !display || !gGop.gate)return false;
 uint64_t deadline;clock_interval_to_deadline(40,kMillisecondScale,&deadline);
 IOLockLock(gGop.gate);
 for(;;){
  if(!gGop.online || !gGop.client){IOLockUnlock(gGop.gate);return false;}
  MzGop::Slot *free=nullptr;for(auto &s:gGop.slots)if(!s.used){free=&s;break;}
  if(free){
   memory->retain();
   *free={true,false,++gGop.seq,mach_absolute_time(),display,cookie,memory,nullptr,stride,width,height,format};*seqOut=gGop.seq;
   native_gop_gpu_offers=native_gop_gpu_offers+1;
   const unsigned n=gopInflight();if(n>native_gop_inflight_peak)native_gop_inflight_peak=n;
   IOLockWakeup(gGop.gate,&gGop.slots,false);
   IOLockUnlock(gGop.gate);return true;
  }
  ++native_gop_full;
  if(IOLockSleepDeadline(gGop.gate,&gGop.slots,deadline,THREAD_UNINT)!=THREAD_AWAKENED){IOLockUnlock(gGop.gate);gopDropAll();return false;}
 }
}
static IOReturn gopWait(task_t task,uint64_t timeoutMs,NGPSwap *out){
 if(!gGop.mode_on)return kIOReturnUnsupported;
 if(timeoutMs>1000)timeoutMs=1000;
 uint64_t deadline;clock_interval_to_deadline((uint32_t)timeoutMs,kMillisecondScale,&deadline);
 ++native_gop_wait_calls;
 IOLockLock(gGop.gate);
 gGop.client=true;
 MzGop::Slot *slot=nullptr;
 for(;;){
  if(!gGop.online){IOLockUnlock(gGop.gate);return kIOReturnNotReady;}
  for(auto &s:gGop.slots)if(s.used && !s.delivered && (!slot || s.sequence<slot->sequence))slot=&s;
  if(slot)break;
  if(IOLockSleepDeadline(gGop.gate,&gGop.slots,deadline,THREAD_ABORTSAFE)!=THREAD_AWAKENED){IOLockUnlock(gGop.gate);++native_gop_wait_timeouts;return kIOReturnTimeout;}
 }
 slot->delivered=true;
 IOMemoryDescriptor *memory=slot->memory;memory->retain();
 const uint64_t sequence=slot->sequence,stride=slot->stride;const uint32_t width=slot->width,height=slot->height,format=slot->format;
 IOMemoryMap *map=nullptr;uint32_t id=0;
 for(auto &k:gGop.kept)if(k.map && k.memory==memory && k.task==task && k.map->getLength()==memory->getLength()){map=k.map;map->retain();id=k.id;k.used=++gGop.keptUse;break;}
 IOLockUnlock(gGop.gate);
 if(!map){
  map=memory->createMappingInTask(task,0,kIOMapAnywhere);
  if(!map || !map->getVirtualAddress()){
   /* D225: the mapping into the client could not be made (each of those counted as a presenter failure and a frame that never reached the screen): give back every
    * kept mapping of this table and try once more */
   static unsigned said;if(said++<8)IOLog("MEIZU GOP: D225 mapping into the client failed (map %p), flushing the kept mappings and retrying\n",(void*)map);
   OSSafeReleaseNULL(map);
   MzGop::Kept olds[sizeof gGop.kept/sizeof gGop.kept[0]];unsigned on=0;
   IOLockLock(gGop.gate);
   for(auto &k:gGop.kept){olds[on++]=k;k={};}
   IOLockUnlock(gGop.gate);
   for(unsigned i=0;i<on;i++){OSSafeReleaseNULL(olds[i].map);OSSafeReleaseNULL(olds[i].memory);if(olds[i].task)task_deallocate(olds[i].task);}
   map=memory->createMappingInTask(task,0,kIOMapAnywhere);
  }
  if(map && map->getVirtualAddress()){
   IOLockLock(gGop.gate);
   MzGop::Kept *victim=&gGop.kept[0];
   for(auto &k:gGop.kept){if(!k.map){victim=&k;break;} if(k.used<victim->used)victim=&k;}
   MzGop::Kept old=*victim;
   memory->retain();map->retain();task_reference(task);
   id=++gGop.keptId;if(!id)id=++gGop.keptId;
   *victim={memory,map,task,id,++gGop.keptUse};
   IOLockUnlock(gGop.gate);
   OSSafeReleaseNULL(old.map);OSSafeReleaseNULL(old.memory);if(old.task)task_deallocate(old.task);
  }
 }
 memory->release();
 IOLockLock(gGop.gate);
 MzGop::Slot *again=nullptr;for(auto &s:gGop.slots)if(s.used && s.sequence==sequence)again=&s;
 if(!map || !map->getVirtualAddress() || !again){
  IOLockUnlock(gGop.gate);OSSafeReleaseNULL(map);__atomic_fetch_add(&native_gop_gpu_failures,1,__ATOMIC_RELAXED);return kIOReturnNoMemory;
 }
 again->map=map;
 out->sequence=sequence;out->address=map->getVirtualAddress();out->bytes=map->getLength();out->stride=stride;
 out->width=width;out->height=height;out->format=format;out->reserved=id;
 IOLockUnlock(gGop.gate);return kIOReturnSuccess;
}
static IOReturn gopComplete(uint64_t sequence,int status){
 IOLockLock(gGop.gate);
 MzGop::Slot *slot=nullptr;for(auto &s:gGop.slots)if(s.used && s.delivered && s.sequence==sequence)slot=&s;
 if(!slot){IOLockUnlock(gGop.gate);return kIOReturnBadArgument;}
 MzGop::Slot done=*slot;*slot={};
 IOLockWakeup(gGop.gate,&gGop.slots,true);
 IOLockUnlock(gGop.gate);
 uint64_t ns=0;absolutetime_to_nanoseconds(mach_absolute_time()-done.offeredAt,&ns);
 native_gop_ns+=ns;if(ns>native_gop_nsmax)native_gop_nsmax=ns;
 {const uint64_t us=ns/1000;gGopCopyAvgUs=gGopCopyAvgUs?(gGopCopyAvgUs*7+us)/8:us;}
 OSSafeReleaseNULL(done.map);done.memory->release();
 if(status)__atomic_fetch_add(&native_gop_gpu_failures,1,__ATOMIC_RELAXED);else{native_gop_gpu_completions=native_gop_gpu_completions+1;if(gGopDoneHook)gGopDoneHook();}
 native_legacy_gpu_complete(done.display,done.cookie,status);return kIOReturnSuccess;
}
/* The client's connection went away: frames it held are dropped. */
extern "C" void native_gop_handoff_abandon(void){
 if(!gGop.gate)return;
 gopDropKept();
 gopDropAll();
}
/* Waits (bounded) until no offered frame is outstanding, so a CPU copy cannot be overwritten by an older GPU copy. */
static void meizuGopDrain(void){
 if(!gGop.gate)return;
 uint64_t deadline;clock_interval_to_deadline(60,kMillisecondScale,&deadline);
 IOLockLock(gGop.gate);
 while(gopInflight()){
  if(IOLockSleepDeadline(gGop.gate,&gGop.slots,deadline,THREAD_UNINT)!=THREAD_AWAKENED){IOLockUnlock(gGop.gate);gopDropAll();return;}
 }
 IOLockUnlock(gGop.gate);
}
extern "C" IOReturn native_gop_handoff_call(uint32_t op,task_t task,const void *in,size_t inSize,void *out,size_t outSize){
 if(!gGop.mode_on || !gGop.online)return kIOReturnNotReady;
 switch(op){
 case NGP_METHOD_MODE:
  if(inSize || !out || outSize!=sizeof(NGPMode))return kIOReturnBadArgument;
  memcpy(out,&gGop.mode,sizeof(NGPMode));return kIOReturnSuccess;
 case NGP_METHOD_WAIT_SWAP:{
  if(!in || inSize!=sizeof(NGPWait) || !out || outSize!=sizeof(NGPSwap))return kIOReturnBadArgument;
  NGPWait q={};NGPSwap swap={};memcpy(&q,in,sizeof(q));
  const IOReturn status=gopWait(task,q.timeout_ms,&swap);
  if(status==kIOReturnSuccess)memcpy(out,&swap,sizeof(swap));return status;
 }
 case NGP_METHOD_COMPLETE_SWAP:{
  if(!in || inSize!=sizeof(NGPComplete) || outSize)return kIOReturnBadArgument;
  NGPComplete q={};memcpy(&q,in,sizeof(q));
  return gopComplete(q.sequence,(int)q.status);
 }
 default:return kIOReturnUnsupported;
 }
}
/* The scanout as a writable, retained descriptor; the caller maps it into its task. */
extern "C" IOMemoryDescriptor *native_gop_handoff_memory(void){
 if(!gGop.mode_on || !gGop.online || !gGop.scanout)return nullptr;
 gGop.scanout->retain();return gGop.scanout;
}
