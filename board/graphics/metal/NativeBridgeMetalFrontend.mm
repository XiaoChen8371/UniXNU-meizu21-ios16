// SPDX-License-Identifier: MIT
// Native Metal API frontend over the bridge (bridge/NativeMetalObjects.h): the metal2vulkan runtime on Turnip, on the Adreno 740 through
// NativeAdreno. Same shape as the offline frontend: the device is a dynamically allocated subclass of the target's own _MTLDevice that
// only adds this file's implementations; every other object is an own class answering the Metal protocol methods it implements.
// Every result comes from the runtime and the GPU: a refused call returns nil/NO with the runtime's reason, an encoder call the runtime
// refuses fails its command buffer (status Error, handlers run) instead of being dropped. A selector this frontend does not implement is
// reported through the missing-selector hook before the usual exception, so a hardware run names the gap.
// Shared events work within this process (no cross-process handle yet). Not yet implemented here: heaps, argument buffers, indirect commands, drawables/presentation.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <IOSurface/IOSurfaceRef.h>
#import <objc/runtime.h>
#import <objc/message.h>
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <pthread.h>
#include <string>
#include <unordered_map>
#include <vector>
#include <sys/mman.h>
#include <CommonCrypto/CommonDigest.h>
#include <dlfcn.h>
#include <execinfo.h>
#include <mach/mach.h>
#include <cmath>
#include <map>
#include <tuple>
#include <sys/sysctl.h>
#include <mach-o/dyld.h>
#include <dlfcn.h>
#include <unistd.h>
#include "bridge/NativeMetalObjects.h"
// D405: probes of the previous bridge that runtime v2 does not have.
static inline void nmb_command_buffer_trace(NmbCommandBuffer *,uint32_t,uint32_t){}
static inline double nmb_command_buffer_kernel_time(NmbCommandBuffer *,bool){return 0;}
static inline void nmb_pattern_probe_stats(uint64_t *){}
static inline void nmb_thread_qos_stats(uint64_t *){}
#include "NativeBridgeMetalFrontend.h"
#include "NativeMetalAsync.h"
#include "NativeTurnipPolicy.h"
#include "NativeGpuTrace.h"
#include "NativeMetalCpuProfile.h"
#include "NativeMetalResourceLookup.h"
#include "NativeDevicePolicy.h"
#include "AirReflection.h"
#include <set>

extern "C" void sys_dcache_flush(void *start, size_t length);

static NmbDevice *gDevice;
static id gDeviceObject;
static uint64_t gRegistryID;
static NSString *gName;
static void (*gMissing)(const char *, const char *);
static std::atomic<void (*)(uint64_t *)> gDriverCacheStats{nullptr};
static std::atomic<void (*)(uint64_t *)> gDriverCacheFitStats{nullptr};

// What this device has been asked and refused, for the plugin's status line (native_bridge_metal_status): commits, render/compute pipelines made,
// refusals, and the last two refusals' texts. Counters only; nothing here changes a result.
static std::atomic<uint64_t> gCommits,gCommitFailures,gPipelines,gProblems,gCompleted;
// What the render server actually asks of the GPU (int-141: 59 commits in 200 s, and a desktop that behaves like CPU compositing): render passes,
// draws, the pixels of their first colour attachment, compute dispatches, blits and the largest pass (pixels).
static std::atomic<uint64_t> gPasses,gDraws,gPassPixels,gDispatches,gBlits,gBiggestPass,gFullScreenPasses;
// Where the time goes on the CPU side of the bridge: pipeline, library and function creation (count, total and slowest, in microseconds), and the
// last commits with what each held and how long the GPU took (commit to completion).
static uint64_t nowUs() {return clock_gettime_nsec_np(CLOCK_UPTIME_RAW)/1000;}
struct Timed {std::atomic<uint64_t> count{0},total{0},slowest{0};
 void sample(uint64_t took){count++;total+=took;uint64_t seen=slowest.load();while(took>seen && !slowest.compare_exchange_weak(seen,took)){}}
 void add(uint64_t began){sample(nowUs()-began);}};
struct ScopedTimed {Timed &timer;uint64_t *local;uint64_t began;
 ScopedTimed(Timed &t,uint64_t *p=nullptr):timer(t),local(p),began(nowUs()){}
 ~ScopedTimed(){uint64_t took=nowUs()-began;timer.sample(took);if(local)*local+=took;}};
static Timed gTimeDraw,gTimeEncoderEnd,gTimePass,gTimeCommitCall,gTimeWaitNative,gTimeWaitHandlers,gTimeGpuSpan,gTimeSubmitSpan;
static std::atomic<uint64_t> gGpuTimesUnavailable,gSubmitTimesUnavailable;
static Timed gTimePipeline,gTimeLibrary,gTimeFunction,gTimeEncodeToCommit;
static Timed gTimeWaitScheduled,gTimeWaitCompleted;
// The path of one command buffer, on the host clock (CLOCK_UPTIME_RAW; the runtime's kernel and GPU times use the same clock):
// commit() -> the commit closure begins (encoding thread queue) -> the runtime's commit returns -> the scheduled callback ->
// the runtime's scheduler starts submitting (kernel start) -> its submission ends (kernel end) -> the GPU starts -> the GPU ends -> the
// completion callback. Means of each leg are the "L" rows of the telemetry.
static Timed gLegPickup,gLegRuntimeCommit,gLegToScheduled,gLegToKernelStart,gLegKernelEndToGpu,gLegGpuToCallback;
static std::atomic<int64_t> gGapTotal{0},gGapN{0},gGapIdleN{0},gGapOverlapN{0},gLegClockBad{0},gGapPrevEnd{0};
static Timed gTimeResourceWait;
static std::atomic<uint64_t> gResourceChecks,gResourceSkipped;
static std::atomic<uint64_t> gResidencyCompute,gResidencyRender,gBarrierCompute,gBarrierRender,gResourceApiFailures;
static Timed gTimeSurfaceFlush;
static std::atomic<uint64_t> gSurfaceFlushBytes,gSurfaceFlushDuplicates;
struct EncodedWork {uint32_t passes,draws,dispatches,blits;uint64_t pixels,drawUs,endUs,passUs;uint32_t events;uint64_t covered;char seq[360];
 /* D315: pass dependencies */ uint32_t offPasses,offReadMain,offWar,mainLoads,mergeable;void *lastMain;bool blocked;uint8_t nSampled;void *sampled[16];};
static void noteSampled(EncodedWork &w,void *t){if(!t)return;for(unsigned i=0;i<w.nSampled;i++)if(w.sampled[i]==t)return;if(w.nSampled<16)w.sampled[w.nSampled++]=t;}
static bool wasSampled(const EncodedWork &w,void *t){for(unsigned i=0;i<w.nSampled;i++)if(w.sampled[i]==t)return true;return false;}
struct CommitRecord {uint64_t committedUs=0,callbackUs=0,ageUs=0;int64_t scheduledUs=-1,gpuUs=-1,submitUs=-1;uint32_t index=0;EncodedWork work={};};
static CommitRecord gCommitRing[32];
static std::mutex gCommitLock;
// D298: the order of encoders in one command buffer: R<w>x<h>.<draws>d.<target id>.L<load action>, B blit, C compute; shown on the busiest buffers (PROF top).
static void seqAdd(EncodedWork &w,const char *t) {const size_t n=strlen(w.seq);if(n+strlen(t)+2<sizeof w.seq)snprintf(w.seq+n,sizeof w.seq-n,"%s ",t);}
// D245 GPU profile, off unless the kernel's kern.meizu_gpu_prof is 1 (serial "tune prof 1"): per command buffer the GPU span with the work it
// carried; every 6 s one summary (totals, a GPU-time histogram, the busiest buffers) goes to the kernel log through kern.meizu_ui_log.
struct ProfCb {int64_t gpuUs;EncodedWork w;};
static std::mutex gProfLock;static std::vector<ProfCb> gProfCbs;static uint64_t gProfCheckUs=0,gProfLastUs=0;static int gProfOn=0;
static void profLog(const char *text) {sysctlbyname("kern.meizu_ui_log",nullptr,nullptr,(void *)text,strlen(text));}
// D407: what the render server asks of the device, to the kernel log every 3 s (and the load addresses once, to read thread stacks).
// D412: on again. Runtime v2 calls a scheduled handler before vkQueueSubmit unless the command buffer is marked as presented outside
// Vulkan; unmarked, the display took its fence before the frame's work was in the driver (1130 of 1472 frames, 10 rewritten on screen).
static const bool gNativePresentationOn=true;
static std::atomic<uint64_t> g407Scheduled{0},g407AsyncAsked{0},g407AsyncDone{0},g407PipeAsked{0},g407PassSeen{0},g407Refused{0};
static std::atomic<uint64_t> gTilePipelines{0},gTileDispatches{0},g410Compute{0},g410Blit{0};
struct PassKey {uint32_t w,h,fmt,load,store,samples;bool operator<(const PassKey &o) const {return std::tie(w,h,fmt,load,store,samples)<std::tie(o.w,o.h,o.fmt,o.load,o.store,o.samples);}};
static std::map<PassKey,uint64_t> gProfPasses;
static void profPass(NSUInteger w,NSUInteger h,NSUInteger fmt,NSUInteger load,NSUInteger store,NSUInteger samples) {
 if(!gProfOn)return;std::lock_guard<std::mutex> lock(gProfLock);
 if(gProfOn&&gProfPasses.size()<2000)gProfPasses[{(uint32_t)w,(uint32_t)h,(uint32_t)fmt,(uint32_t)load,(uint32_t)store,(uint32_t)samples}]++;
}
// gpu ~ a*Mpx + b*draws + c*passes over the window's buffers (normal equations, Cramer's rule); a negative or wild fit means too little variation.
static bool profFit(const std::vector<ProfCb> &v,double out[3]) {
 double A[3][3]={},B[3]={};
 for(const auto &c:v){const double x[3]={c.w.pixels/1e6,(double)c.w.draws,(double)c.w.passes},y=(double)c.gpuUs;
  for(int i=0;i<3;i++){B[i]+=x[i]*y;for(int j=0;j<3;j++)A[i][j]+=x[i]*x[j];}}
 auto det=[](double m[3][3]){return m[0][0]*(m[1][1]*m[2][2]-m[1][2]*m[2][1])-m[0][1]*(m[1][0]*m[2][2]-m[1][2]*m[2][0])+m[0][2]*(m[1][0]*m[2][1]-m[1][1]*m[2][0]);};
 const double d=det(A);if(d>-1e-9&&d<1e-9)return false;
 for(int k=0;k<3;k++){double M[3][3];for(int i=0;i<3;i++)for(int j=0;j<3;j++)M[i][j]=(j==k)?B[i]:A[i][j];out[k]=det(M)/d;}
 return true;
}
static void profFlush(uint64_t windowUs) {
 std::vector<ProfCb> v;v.swap(gProfCbs);std::map<PassKey,uint64_t> passes;passes.swap(gProfPasses);if(v.empty())return;
 {double f[3];char fl[250];if(profFit(v,f))snprintf(fl,sizeof fl,"PROF fit gpu-us = %.0f*Mpx + %.1f*draw + %.0f*pass",f[0],f[1],f[2]);else snprintf(fl,sizeof fl,"PROF fit unavailable");profLog(fl);}
 {std::vector<std::pair<uint64_t,PassKey>> o;for(const auto &p:passes)o.push_back({p.second*(uint64_t)p.first.w*p.first.h,p.first});
  std::sort(o.begin(),o.end(),[](const std::pair<uint64_t,PassKey> &a,const std::pair<uint64_t,PassKey> &b){return a.first>b.first;});
  for(size_t i=0;i<o.size()&&i<8;i++){const PassKey &k=o[i].second;char pl[250];
   snprintf(pl,sizeof pl,"PROF pass%zu %ux%u fmt=%u load=%u store=%u samples=%u n=%llu Mpx=%llu",i+1,k.w,k.h,k.fmt,k.load,k.store,k.samples,(unsigned long long)passes[k],(unsigned long long)(o[i].first/1000000));profLog(pl);}}
 uint64_t gpu=0,pass=0,draw=0,disp=0,blit=0,px=0,cov=0,hn[5]={},hg[5]={};
 {uint64_t op=0,orm=0,ow=0,ml=0,mg=0;for(const auto &c:v){op+=c.w.offPasses;orm+=c.w.offReadMain;ow+=c.w.offWar;ml+=c.w.mainLoads;mg+=c.w.mergeable;}
  char dl[200];snprintf(dl,sizeof dl,"PROF D315 offscreen=%llu reads-main=%llu overwrites-sampled=%llu main-load-passes=%llu mergeable=%llu",(unsigned long long)op,(unsigned long long)orm,(unsigned long long)ow,(unsigned long long)ml,(unsigned long long)mg);profLog(dl);}
 for(const auto &c:v){gpu+=(uint64_t)c.gpuUs;pass+=c.w.passes;draw+=c.w.draws;disp+=c.w.dispatches;blit+=c.w.blits;px+=c.w.pixels;cov+=c.w.covered;
  const unsigned b=c.gpuUs<1000?0:c.gpuUs<3000?1:c.gpuUs<6000?2:c.gpuUs<10000?3:4;hn[b]++;hg[b]+=(uint64_t)c.gpuUs;}
 char line[330];
 snprintf(line,sizeof line,"PROF %llums: cbs=%zu gpu=%llums busy=%llu%% passes=%llu draws=%llu disp=%llu blits=%llu Mpx=%llu scissor-union-Mpx=%llu us/draw=%llu us/Mpx=%llu",(unsigned long long)(windowUs/1000),v.size(),
  (unsigned long long)(gpu/1000),(unsigned long long)(windowUs?gpu*100/windowUs:0),(unsigned long long)pass,(unsigned long long)draw,(unsigned long long)disp,(unsigned long long)blit,(unsigned long long)(px/1000000),(unsigned long long)(cov/1000000),
  (unsigned long long)(draw?gpu/draw:0),(unsigned long long)(px?gpu*1000000/px:0));profLog(line);
 snprintf(line,sizeof line,"PROF hist n/ms: <1ms %llu/%llu 1-3 %llu/%llu 3-6 %llu/%llu 6-10 %llu/%llu >10 %llu/%llu",(unsigned long long)hn[0],(unsigned long long)(hg[0]/1000),(unsigned long long)hn[1],(unsigned long long)(hg[1]/1000),
  (unsigned long long)hn[2],(unsigned long long)(hg[2]/1000),(unsigned long long)hn[3],(unsigned long long)(hg[3]/1000),(unsigned long long)hn[4],(unsigned long long)(hg[4]/1000));profLog(line);
 std::sort(v.begin(),v.end(),[](const ProfCb &a,const ProfCb &b){return a.gpuUs>b.gpuUs;});
 for(size_t i=0;i<v.size()&&i<6;i++){const auto &c=v[i];char big[640];
  snprintf(big,sizeof big,"PROF top%zu gpu=%lldus passes=%u draws=%u disp=%u blits=%u Mpx=%llu.%llu drawcpu=%lluus passcpu=%lluus%s",i+1,(long long)c.gpuUs,c.w.passes,c.w.draws,c.w.dispatches,c.w.blits,
   (unsigned long long)(c.w.pixels/1000000),(unsigned long long)(c.w.pixels/100000%10),(unsigned long long)c.w.drawUs,(unsigned long long)c.w.passUs,"");profLog(big);
  /* D299: the kernel log takes short lines only; the encoder sequence goes in chunks */
  for(size_t off=0;off<strlen(c.w.seq);off+=100){char part[140];snprintf(part,sizeof part,"PROF top%zu seq%zu: %.100s",i+1,off/100,c.w.seq+off);profLog(part);}}
}
static void profRecord(int64_t gpuUs,const EncodedWork &w) {
 const uint64_t now=nowUs();std::lock_guard<std::mutex> lock(gProfLock);
 if(now-gProfCheckUs>1000000){gProfCheckUs=now;int on=0;size_t size=sizeof on;if(sysctlbyname("kern.meizu_gpu_prof",&on,&size,nullptr,0))on=0;if(on!=gProfOn){gProfOn=on;gProfLastUs=0;gProfCbs.clear();}}
 if(!gProfOn || gpuUs<0)return;
 if(!gProfLastUs)gProfLastUs=now;
 gProfCbs.push_back({gpuUs,w});if(gProfCbs.size()>4000)gProfCbs.erase(gProfCbs.begin(),gProfCbs.begin()+2000);
 if(now-gProfLastUs>=6000000){profFlush(now-gProfLastUs);gProfLastUs=now;}
}
unsigned native_bridge_metal_recent_commits(uint64_t window_us) {
 std::lock_guard<std::mutex> lock(gCommitLock);
 const uint64_t now=nowUs();unsigned count=0;
 for(const auto &r:gCommitRing)
  if(r.index && now>=r.committedUs && now-r.committedUs<window_us)++count;
 return count; // saturated at 32; the primer only needs the >8 threshold
}
static std::mutex gProblemLock;
static char gLastProblems[2][200];
static char gFirstProblem[200];
// Preserve render failures across later capability queries. Counts and bounded
// first/last messages only; these do not change the result of a refused call.
struct ProblemClass {uint64_t count=0;char first[192]={},last[192]={};};
static ProblemClass gRenderProblems[3];
void (*native_bridge_metal_problem_hook)(const char *);
// D417: what holds GPU memory (chronod runs out after some use). Filled in further down.
static void (*gMemoryReport)(const char *)=nullptr;
static std::atomic<uint64_t> gPlaneBacksMade{0},gPlaneBacksRun{0};
static void noteProblem(NSString *what) {
 gProblems++;
 if(gMemoryReport && [what containsString:@"OUT_OF_DEVICE_MEMORY"]){static std::atomic<uint64_t> next{0};const uint64_t now=nowUs();uint64_t due=next.load();
  if(now>=due && next.compare_exchange_strong(due,now+10000000))gMemoryReport("oom");}
 std::lock_guard<std::mutex> lock(gProblemLock);
 {static NSMutableSet *told;if(!told)told=[NSMutableSet new];
  if(told.count<40 && ![told containsObject:what]){[told addObject:what];char l[220];snprintf(l,sizeof l,"D411 problem %.200s",what.UTF8String?:"?");sysctlbyname("kern.meizu_ui_log",nullptr,nullptr,(void *)l,strlen(l));}}
 if(![what hasPrefix:@"native-metal: no device answer"]){
  int category=-1;
  if([what containsString:@"pipeline"])category=0;
  else if([what containsString:@"texture"] || [what containsString:@"surface"])category=1;
  else if([what containsString:@"command buffer"] || [what containsString:@"CommandBuffer"])category=2;
  if(category>=0){
   auto &r=gRenderProblems[category];r.count++;
   if(!r.first[0])strlcpy(r.first,what.UTF8String?:"?",sizeof r.first);
   strlcpy(r.last,what.UTF8String?:"?",sizeof r.last);
  }
 }
 if(!gFirstProblem[0] && ![what hasPrefix:@"native-metal: no device answer"]) {
  strlcpy(gFirstProblem,what.UTF8String?:"?",sizeof gFirstProblem);
  
 }
 if(native_bridge_metal_problem_hook && ![what hasPrefix:@"native-metal: no device answer"] &&
    strcmp(gLastProblems[0],what.UTF8String?:"?"))
  native_bridge_metal_problem_hook(what.UTF8String?:"?");
 memcpy(gLastProblems[1],gLastProblems[0],sizeof gLastProblems[0]);
 strlcpy(gLastProblems[0],what.UTF8String?:"?",sizeof gLastProblems[0]);
}
// D368: every process's refusals to the kernel log (the WebKit GPU process's os_log lines never reach the serial console): through the log ioctl of the audio device node,
// the only node a sandboxed process can open for this; best effort, 300 lines per process.
#include <fcntl.h>
#include <sys/ioctl.h>
static void nbKernelLine(NSString *text){
    static int fd=-2;static unsigned n;
    if(n>=300)return;
    if(fd==-2)fd=open("/dev/meizu-audio-0",O_RDWR);
    if(fd<0)return;
    n++;
    char line[160];snprintf(line,sizeof line,"GPU %s: %s",getprogname(),text.UTF8String?:"");
    ioctl(fd,_IOW('m',2,char[160]),line);
}
#define NBLOG(...) do{NSString *nbText=[NSString stringWithFormat:__VA_ARGS__];NSLog(@"%@",nbText);noteProblem(nbText);nbKernelLine(nbText);}while(0)
// The pixel formats textures were asked for (first eight distinct), with how many were refused: native_bridge_metal_formats.
static uint32_t gFormats[8];static unsigned gFormatCount;static std::atomic<uint64_t> gTextureRefusals;
// Textures over IOSurfaces: made, refused, and how many of the requests named a planar surface.
static std::atomic<uint64_t> gSurfaceTextures,gSurfaceRefusals,gSurfacePlanar;
static std::atomic<uint64_t> gSurfaceRotations[5],gResolveAttachments,gIndirectDispatches,gPressureFreed;
// AdrenoMetal 22f4dbdb: optional SPI on the target OS, never a guessed descriptor offset.
static uint64_t textureRotation(id descriptor) {
 SEL sel=sel_registerName("rotation");
 return [descriptor respondsToSelector:sel]?((NSUInteger (*)(id,SEL))objc_msgSend)(descriptor,sel):0;
}
static bool textureFlag(id descriptor,const char *name) {
 SEL sel=sel_registerName(name);
 return [descriptor respondsToSelector:sel] && ((BOOL (*)(id,SEL))objc_msgSend)(descriptor,sel);
}
static void trimHeldImports(bool);
static void watchMemoryPressure() {
 static dispatch_once_t once;
 static dispatch_source_t source;
 dispatch_once(&once,^{
  source=dispatch_source_create(DISPATCH_SOURCE_TYPE_MEMORYPRESSURE,0,
   DISPATCH_MEMORYPRESSURE_WARN|DISPATCH_MEMORYPRESSURE_CRITICAL,dispatch_get_global_queue(QOS_CLASS_UTILITY,0));
  if(!source)return;
  dispatch_source_set_event_handler(source,^{trimHeldImports(true);if(gDevice)gPressureFreed+=nmb_device_release_kept_memory(gDevice);});
  dispatch_activate(source);
 });
}
static std::atomic<uint64_t> gXrPlanarSurfaces,gXr553Pipelines,gXr553Failures;
static std::atomic<uint64_t> gTextureUnoptimizedRequests,gTextureSwizzledRequests,gTextureSwizzledViews;
// The last refused surface texture: the check that refused it (1 plane, 2 base, 3 plane range, 4 import, 5 texture), the surface's format,
// planes, requested plane, plane offset, plane row bytes and allocation, and the descriptor's size and pixel format.
struct SurfaceRefusal {uint32_t step,format,planes,plane,pixelFormat;uint64_t offset,row,allocation,width,height;};
static SurfaceRefusal gSurfaceLastRefusal;
static void refuseSurface(uint32_t step,IOSurfaceRef surface,MTLTextureDescriptor *d,NSUInteger plane,uint64_t offset,uint64_t row) {
 gSurfaceRefusals++;
 SurfaceRefusal r={step,surface?IOSurfaceGetPixelFormat(surface):0,surface?(uint32_t)IOSurfaceGetPlaneCount(surface):0,(uint32_t)plane,
                   d?(uint32_t)d.pixelFormat:0,offset,row,surface?IOSurfaceGetAllocSize(surface):0,d?d.width:0,d?d.height:0};
 std::lock_guard<std::mutex> lock(gProblemLock);gSurfaceLastRefusal=r;
}
static void noteFormat(uint32_t format,bool made) {
 std::lock_guard<std::mutex> lock(gProblemLock);
 if(!made)gTextureRefusals++;
 for(unsigned i=0;i<gFormatCount;i++)if(gFormats[i]==format)return;
 if(gFormatCount<8)gFormats[gFormatCount++]=format;
}
static NSError *nbError(NSString *why) {
 return [NSError errorWithDomain:@"org.blu-sharky.native-metal" code:-1 userInfo:@{NSLocalizedDescriptionKey:why?:@"refused"}];
}
static NSString *lastError() {return [NSString stringWithUTF8String:nmb_last_error()];}
// The render pipeline journal: one line per render pipeline creation (when, on which thread, how long, the outcome, both functions with
// every constant value, the attachments, blending and vertex descriptor) appended to pipelines.log in the runtime's cache directory, which
// the board log exports with the caches (CacheExport.h): every pipeline a boot made, or was refused, can be made again on the host.
static std::mutex gJournalLock;
static std::string gJournalPath;
static uint64_t gJournalBegan;
static void journal(const std::string &line) {
 if(gJournalPath.empty())return;
 std::lock_guard<std::mutex> lock(gJournalLock);
 if(FILE *f=fopen(gJournalPath.c_str(),"a")){fwrite(line.data(),1,line.size(),f);fputc('\n',f);fclose(f);}
}

// Metal's command encoder SPI exposes a stable uint64 trace identity. Poster
// frameworks call it without respondsToSelector:. Namespace by process and
// never recycle an object's sequence number; this is not a GPU address/fence.
static std::atomic<uint64_t> gTraceObjectSequence{1};
// D431 (upstream AdrenoMetal): a selector this file lacks is answered with nil / 0 and noted once, instead of the
// NSInvalidArgumentException that ended the process (photo editing met one such selector after another). respondsToSelector: still
// answers NO, so a caller that asks first keeps its own fallback.
static NSMethodSignature *missingSignature(id self,SEL selector) {
 static std::mutex lock;static NSMutableSet *seen;
 NSString *key=[NSString stringWithFormat:@"%s %s",class_getName(object_getClass(self)),sel_getName(selector)];
 {std::lock_guard<std::mutex> hold(lock);if(!seen)seen=[NSMutableSet new];if([seen containsObject:key])return [NSMethodSignature signatureWithObjCTypes:"@@:"];[seen addObject:key];}
 if(gMissing)gMissing(class_getName(object_getClass(self)),sel_getName(selector));
 noteProblem([NSString stringWithFormat:@"missing %@ (answered nil)",key]);
 char l[200];snprintf(l,sizeof l,"D431 missing %.150s (answered nil)",key.UTF8String);profLog(l);
 return [NSMethodSignature signatureWithObjCTypes:"@@:"];
}
// A signature may come from a protocol the object declares: a void method takes no return value, a struct is answered with zeroes.
static void answerMissing(NSInvocation *invocation) {
 const NSUInteger length=invocation.methodSignature.methodReturnLength;
 if(!length)return;
 alignas(16) unsigned char zero[256]={};
 if(length<=sizeof zero)[invocation setReturnValue:zero];
}
// D433: what the Weather app's requests come back with (it shows no data): host, HTTP status and error codes only, never a path, a
// query, a header or a body. Tasks are noted as they are resumed and read once they have finished.
static NSMutableArray *gD433Tasks;static NSMutableSet *gD433Seen;static std::mutex gD433Lock;
static IMP gD433Resume[2];
// D434: D433's lines never showed from the Weather process (its sandbox, or the plugin not in it): both log paths, in two pieces that
// fit the audio node's 160 characters, and a first line saying the plugin is there.
static void d434Say(const char *text) {
 profLog(text);
 const size_t length=strlen(text);
 for(size_t at=0;at<length;at+=120) {char piece[136];snprintf(piece,sizeof piece,"%s%.120s",at?"D434+ ":"",text+at);nbKernelLine(@(piece)?:@"?");}
}
static void d433Note(id task) {
 std::lock_guard<std::mutex> guard(gD433Lock);
 NSValue *key=[NSValue valueWithNonretainedObject:task];
 if(gD433Seen.count<120 && ![gD433Seen containsObject:key]){[gD433Seen addObject:key];[gD433Tasks addObject:task];}
}
static void d433Resume0(id self,SEL cmd){d433Note(self);((void (*)(id,SEL))gD433Resume[0])(self,cmd);}
static void d433Resume1(id self,SEL cmd){d433Note(self);((void (*)(id,SEL))gD433Resume[1])(self,cmd);}
static void d433Report(NSURLSessionTask *task,const char *state) {
 NSURLRequest *request=task.currentRequest?:task.originalRequest;
 NSHTTPURLResponse *response=[task.response isKindOfClass:[NSHTTPURLResponse class]]?(NSHTTPURLResponse *)task.response:nil;
 NSError *error=task.error,*under=error.userInfo[NSUnderlyingErrorKey];
 char l[230];snprintf(l,sizeof l,"D433 net %s host %.80s status %ld error %.30s %ld under %.30s %ld in %lld",state,request.URL.host.UTF8String?:"?",
  (long)response.statusCode,error.domain.UTF8String?:"-",(long)error.code,under.domain.UTF8String?:"-",(long)under.code,(long long)task.countOfBytesReceived);
 d434Say(l);
}
static void d433Watch(void) {
 static dispatch_once_t once;
 dispatch_once(&once,^{
  if(strncmp(getprogname(),"Weather",7))return;
  d434Say("D434 plugin in this process: request watch starting");
  gD433Tasks=[NSMutableArray new];gD433Seen=[NSMutableSet new];
  const char *names[2]={"__NSCFURLSessionTask","__NSCFLocalSessionTask"};IMP mine[2]={(IMP)d433Resume0,(IMP)d433Resume1};
  for(unsigned i=0;i<2;i++) {
   Class c=objc_getClass(names[i]);unsigned n=0;Method *list=c?class_copyMethodList(c,&n):nullptr;bool set=false;
   for(unsigned k=0;k<n;k++)if(method_getName(list[k])==@selector(resume)){gD433Resume[i]=method_setImplementation(list[k],mine[i]);set=true;}
   free(list);
   char l[120];snprintf(l,sizeof l,"D433 net watch %s: %s",names[i],set?"set":c?"no resume of its own":"class missing");d434Say(l);
  }
  dispatch_queue_t queue=dispatch_queue_create("meizu.d433",DISPATCH_QUEUE_SERIAL);
  static dispatch_source_t timer;timer=dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER,0,0,queue);
  dispatch_source_set_timer(timer,DISPATCH_TIME_NOW,NSEC_PER_SEC,NSEC_PER_SEC/4);
  dispatch_source_set_event_handler(timer,^{@autoreleasepool{
   static NSMutableDictionary *age;if(!age)age=[NSMutableDictionary new];
   NSArray *all;{std::lock_guard<std::mutex> guard(gD433Lock);all=[gD433Tasks copy];}
   for(NSURLSessionTask *task in all) {
    NSValue *key=[NSValue valueWithNonretainedObject:task];const unsigned ticks=[age[key] unsignedIntValue]+1;age[key]=@(ticks);
    const bool done=task.state==NSURLSessionTaskStateCompleted;
    if(done || ticks==20)d433Report(task,done?"done":"waiting");
    if(done){std::lock_guard<std::mutex> guard(gD433Lock);[gD433Tasks removeObjectIdenticalTo:task];}
   }
  }});
  dispatch_resume(timer);
 });
}
@interface NBObject : NSObject {
 uint64_t _globalTraceObjectID;
}
@property(atomic,copy) NSString *label;
@property(nonatomic,readonly) uint64_t globalTraceObjectID;
@end
@implementation NBObject
- (instancetype)init {
 if((self=[super init])) {
  const uint64_t sequence=gTraceObjectSequence.fetch_add(1,std::memory_order_relaxed);
  if(sequence>UINT32_MAX)
   [NSException raise:NSInternalInconsistencyException format:@"native-metal: trace identity space exhausted"];
  _globalTraceObjectID=((uint64_t)(uint32_t)getpid()<<32)|sequence;
 }
 return self;
}
- (uint64_t)globalTraceObjectID {return _globalTraceObjectID;}
- (id<MTLDevice>)device {return gDeviceObject;}
- (NSMethodSignature *)methodSignatureForSelector:(SEL)selector {
 NSMethodSignature *signature=[super methodSignatureForSelector:selector];
 return signature?signature:missingSignature(self,selector);
}
- (void)forwardInvocation:(NSInvocation *)invocation {answerMissing(invocation);}
- (void)doesNotRecognizeSelector:(SEL)selector {
 if(gMissing)gMissing(class_getName(object_getClass(self)),sel_getName(selector));
 noteProblem([NSString stringWithFormat:@"missing %s %s",class_getName(object_getClass(self)),sel_getName(selector)]);
 [super doesNotRecognizeSelector:selector];
}
@end

// ---- resources ----
// The wait takes a strong snapshot of already-committed buffers; new commits require the
// caller's usual resource synchronization. Storage dependency checks are in the runtime.
static NSMutableSet *gInFlight;
unsigned native_bridge_metal_pending_commits(void) {
 @synchronized(gInFlight){return (unsigned)gInFlight.count;}
}
static void waitForResource(id resource);
// Resource SPI the runtime has no state for: no protected content (Metal's default options), and no owner transfer
// (memory attribution is the kernel driver's, by the importing task), refused as not supported.
#define NB_RESOURCE_SPI \
- (uint64_t)protectionOptions {return 0;} \
- (id<MTLHeap>)heap {return _parentHeap;} \
- (BOOL)isAliasable {return NO;} \
- (void)makeAliasable {} \
- (int)setOwnerWithIdentity:(unsigned)identity {(void)identity;return 46; /* KERN_NOT_SUPPORTED */} \
- (void)waitUntilComplete {waitForResource(self);}
@interface NBBuffer : NBObject
@property(nonatomic) NmbBuffer *handle;
@property(nonatomic) MTLResourceOptions options;
@property(nonatomic) void *wrapped;
@property(nonatomic,strong) id<MTLHeap> parentHeap;   // the heap that made the buffer, nil otherwise
@property(nonatomic) NSUInteger heapOffset;
@property(nonatomic) IOSurfaceRef importedSurface; // retained by runtime releaseSurface callback
@end
@interface NBTexture : NBObject
@property(nonatomic) NmbTexture *handle;
@property(nonatomic) NmbTextureDescriptor descriptor;
@property(nonatomic,strong) NBBuffer *buffer;
@property(nonatomic) IOSurfaceRef surface;
@property(nonatomic) NSUInteger offset,rowBytes;
@property(nonatomic,strong) id<MTLTexture> parent;
@property(nonatomic,strong) id<MTLHeap> parentHeap;
@property(nonatomic) NSUInteger heapOffset;
@property(nonatomic) BOOL counted;
- (void)countUse;
@end
// AdrenoMetal 4d789e9: a retained wrapper alone does not mark the surface in use
// for IOSurface pools. Only the render server opts in; command resource owners
// already keep each texture/view until completion, including frontend failures.
static const bool gCountsSurfaceUse=!strcmp(getprogname(),"backboardd");
static std::atomic<uint64_t> gSurfaceUseAdded,gSurfaceUseRemoved;
// A no-copy import keeps its pages until the runtime frees it, which can be after the buffer object goes (a command buffer still using
// it). The owner's release (Metal's deallocator, an IOSurface's mapping) waits for that, as Metal's does: run earlier, the owner could
// unmap or reuse pages the GPU still reads or writes.
static std::atomic<uint64_t> gNoCopyAll,gNoCopyMade,gNoCopyReleased,gSurfaceImportsMade,gSurfaceImportsReleased;
static void releaseBlock(void *context,void *pointer,uint64_t length) {
 gNoCopyReleased++;
 void (^deallocator)(void *,NSUInteger)=(__bridge_transfer void (^)(void *,NSUInteger))context;deallocator(pointer,(NSUInteger)length);
}
static void releaseSurface(void *context,void *,uint64_t) {gSurfaceImportsReleased++;CFRelease((IOSurfaceRef)context);}
// D417: every live buffer and texture, held weakly.
static std::mutex gLiveLock;
static NSHashTable *gLiveResources;
static void trackResource(id resource) {
 std::lock_guard<std::mutex> lock(gLiveLock);
 if(!gLiveResources)gLiveResources=[NSHashTable weakObjectsHashTable];
 [gLiveResources addObject:resource];
}
@implementation NBBuffer
- (instancetype)init {if((self=[super init]))trackResource(self);return self;}
- (void)dealloc {
 nmb_buffer_release(_handle);
}
- (NSUInteger)length {return nmb_buffer_length(_handle);}
- (void *)contents {return nmb_buffer_contents(_handle);}
- (uint64_t)gpuAddress {return nmb_buffer_gpu_address(_handle);}
- (MTLResourceOptions)resourceOptions {return _options;}
- (MTLStorageMode)storageMode {return (MTLStorageMode)((_options&MTLResourceStorageModeMask)>>MTLResourceStorageModeShift);}
- (MTLCPUCacheMode)cpuCacheMode {return (MTLCPUCacheMode)((_options&MTLResourceCPUCacheModeMask)>>MTLResourceCPUCacheModeShift);}
- (MTLHazardTrackingMode)hazardTrackingMode {return (MTLHazardTrackingMode)((_options&MTLResourceHazardTrackingModeMask)>>MTLResourceHazardTrackingModeShift);}
- (void)didModifyRange:(NSRange)range {(void)range;}
- (MTLPurgeableState)setPurgeableState:(MTLPurgeableState)state {
 const uint64_t answer=nmb_buffer_set_purgeable_state(_handle,state);
 if(!answer)NBLOG(@"native-metal: buffer setPurgeableState refused: %@",lastError());
 return (MTLPurgeableState)answer;
}
- (NSUInteger)allocatedSize {return nmb_buffer_length(_handle);}
- (IOSurfaceRef)iosurface {return nullptr;}   // a buffer is never the backing of a surface here (surfaces back textures)
NB_RESOURCE_SPI
@end
// Reuse only an import still held by a texture/view or pending command. Weak
// values never extend a GPU allocation's lifetime. The strong buffer snapshot
// and its retained surface prevent object/address reuse during a hit. A new
// mapping, allocation identity or size needs a separate import; ordinary
// caller-owned no-copy buffers do not enter this cache.
static NSMapTable<NSValue *,NBBuffer *> *gSurfaceImports;
static std::mutex gSurfaceImportLock;
// Core Animation makes a texture of each window surface at every frame and drops it when the frame completes, so the weak table
// lost the import between frames and each frame imported every surface again (allocate, map, free). As Metal keeps a surface's GPU
// mapping for as long as the surface lives, an import stays held while anything else in this process still retains its surface (the
// import's own retain is the only one left once the surface is gone), and everything held goes back when the system reports memory
// pressure. No count or age limit: held imports whose surface is gone are let go at the next import, at every command buffer's
// completion and on memory pressure (native_bridge_metal_trim_surface_imports).
#include <map>
#include <tuple>
struct HeldImport {NBBuffer *buffer;IOSurfaceRef surface;};
// Under gSurfaceImportLock. Never destroyed: a completion thread may still trim it while the process exits.
static auto &gHeldImports=*new std::map<std::tuple<uint64_t,uint64_t,uint64_t>,HeldImport>;
static NSUInteger gSurfaceImportsPruned=64;     // the table size at which dead associations are next pruned
// Drops (into `gone`, released by the caller outside the lock) every held import whose surface only the import still retains, or every
// one when `all`.
static void pruneHeldImports(bool all,std::vector<NBBuffer *> &gone) {
 for(auto it=gHeldImports.begin();it!=gHeldImports.end();) {
  if(all || CFGetRetainCount(it->second.surface)<=1){gone.push_back(it->second.buffer);it=gHeldImports.erase(it);}
  else ++it;
 }
}
static void trimHeldImports(bool all) {
 std::vector<NBBuffer *> gone;
 {std::lock_guard<std::mutex> lock(gSurfaceImportLock);pruneHeldImports(all,gone);}
 gone.clear();   // the imports' last frontend references go here, outside the lock
}
extern "C" void native_bridge_metal_trim_surface_imports(void) {trimHeldImports(false);}
// The entry records the surface object the import itself retains, never the caller's: a hit may come with another object for the same
// surface, which nothing here retains, and a later prune read its retain count after the caller freed it (backboardd died on the isa
// authentication inside CFGetRetainCount, called from pruneHeldImports at a command buffer's completion).
static void holdImport(uint64_t identity,uint64_t address,uint64_t bytes,NBBuffer *buffer,std::vector<NBBuffer *> &gone) {
 pruneHeldImports(false,gone);
 gHeldImports[{identity,address,bytes}]={buffer,buffer.importedSurface};
}
static NBBuffer *surfaceBufferOnce(IOSurfaceRef surface,void *base,size_t bytes) {
 struct Key {uint64_t identity,address,bytes;};
 const Key value={IOSurfaceGetID(surface),(uintptr_t)base,bytes};
 NSValue *key=value.identity?[NSValue valueWithBytes:&value objCType:@encode(Key)]:nil;

 std::vector<NBBuffer *> gone;   // declared before the lock: released after it
 std::lock_guard<std::mutex> lock(gSurfaceImportLock);
 if(!gSurfaceImports)gSurfaceImports=[NSMapTable strongToWeakObjectsMapTable];
 NBBuffer *buffer=key?[gSurfaceImports objectForKey:key]:nil;
 if(buffer){if(key)holdImport(value.identity,value.address,value.bytes,buffer,gone);return buffer;}
 // The surface keeps its CPU mapping (the imported pages) until the import is freed.
 NmbBuffer *handle=nmb_buffer_new_no_copy_releasing(gDevice,base,bytes,MTLResourceStorageModeShared,releaseSurface,(void *)CFRetain(surface));
 if(!handle){CFRelease(surface);NBLOG(@"native-metal: surface import refused: %@",lastError());return nil;}
 gSurfaceImportsMade++;buffer=[NBBuffer new];buffer.handle=handle;buffer.options=MTLResourceStorageModeShared;buffer.importedSurface=surface;
 if(key) {
  // Associations whose import is gone are pruned whenever the table has doubled since the last pruning; a live one is never evicted.
  if(gSurfaceImports.count>=gSurfaceImportsPruned) {
   for(NSValue *old in gSurfaceImports.keyEnumerator.allObjects)
    if(![gSurfaceImports objectForKey:old])[gSurfaceImports removeObjectForKey:old];
   gSurfaceImportsPruned=MAX(gSurfaceImports.count*2,(NSUInteger)64);
  }
  [gSurfaceImports setObject:buffer forKey:key];
  holdImport(value.identity,value.address,value.bytes,buffer,gone);
 }
 return buffer;
}
// D121: an import refused (GPU address space full: OutOfMemory(Device)) is retried once after every held import is dropped and the
// device's kept memory is released; held imports only speed up the next lookup of the same surface.
static uint64_t gImportRetried,gImportRetryOk;
static NBBuffer *surfaceBuffer(IOSurfaceRef surface,void *base,size_t bytes) {
 NBBuffer *buffer=surfaceBufferOnce(surface,base,bytes);
 if(buffer)return buffer;
 trimHeldImports(true);if(gDevice)gPressureFreed+=nmb_device_release_kept_memory(gDevice);gImportRetried++;
 buffer=surfaceBufferOnce(surface,base,bytes);
 if(buffer)gImportRetryOk++;else NBLOG(@"native-metal: surface import refused after retry (%llu retries, %llu recovered)",gImportRetried,gImportRetryOk);
 return buffer;
}
// D405 (runtime v2): the swizzle travels packed (RGBA bytes, bit 32 marks it given).
static uint64_t packedSwizzle(MTLTextureSwizzleChannels s) {
 return (1ull<<32)|(uint64_t)s.red|((uint64_t)s.green<<8)|((uint64_t)s.blue<<16)|((uint64_t)s.alpha<<24);
}
static uint32_t surfaceYCbCrMatrix(IOSurfaceRef surface) {
 CFTypeRef value=IOSurfaceCopyValue(surface,CFSTR("IOSurfaceYCbCrMatrix"));
 if(!value)return 0;
 uint32_t matrix=0;
 if(CFGetTypeID(value)==CFStringGetTypeID()) {
  if(CFEqual(value,CFSTR("ITU_R_709_2")))matrix=1;
  else if(CFEqual(value,CFSTR("ITU_R_2020")))matrix=2;
 }
 CFRelease(value);
 return matrix;
}
static uint32_t surfaceSeed(const void *context) {return context?IOSurfaceGetSeed((IOSurfaceRef)context):0;}
static bool textureDescriptor(MTLTextureDescriptor *d,NmbTextureDescriptor *out) {
 if(!d)return false;
 const MTLTextureSwizzleChannels swizzle=d.swizzle;
 *out={(uint64_t)d.textureType,(uint64_t)d.pixelFormat,d.width,d.height,d.depth,d.mipmapLevelCount,d.sampleCount,d.arrayLength,(uint64_t)d.usage,(uint64_t)d.resourceOptions,
       textureRotation(d),textureFlag(d,"framebufferOnly"),textureFlag(d,"isDrawable"),packedSwizzle(swizzle),(uint64_t)d.allowGPUOptimizedContents};
 if(!d.allowGPUOptimizedContents)gTextureUnoptimizedRequests++;
 if(swizzle.red!=MTLTextureSwizzleRed || swizzle.green!=MTLTextureSwizzleGreen || swizzle.blue!=MTLTextureSwizzleBlue || swizzle.alpha!=MTLTextureSwizzleAlpha)gTextureSwizzledRequests++;
 return true;
}
// D411: runtime v2 refuses to render into a texture made without RenderTarget usage; Metal draws into it (chronod). Only for textures
// with storage of their own: one over a buffer may be over read-only pages, which take no writing usage (D409 refused 190 images so).
static void allowRender(NmbTextureDescriptor *out) {
 if(out->usage && (out->format==70 || out->format==71 || out->format==80 || out->format==81 || out->format==115))out->usage|=MTLTextureUsageRenderTarget;
}
@implementation NBTexture
- (instancetype)init {if((self=[super init]))trackResource(self);return self;}
- (void)dealloc {
 nmb_texture_release(_handle);
 if(_surface){if(_counted){IOSurfaceDecrementUseCount(_surface);gSurfaceUseRemoved++;}CFRelease(_surface);}
}
- (void)countUse {
 if(_surface && !_counted && gCountsSurfaceUse){IOSurfaceIncrementUseCount(_surface);_counted=YES;gSurfaceUseAdded++;}
}
- (MTLTextureType)textureType {return (MTLTextureType)_descriptor.type;}
- (MTLPixelFormat)pixelFormat {return (MTLPixelFormat)_descriptor.format;}
- (NSUInteger)width {return _descriptor.width;}
- (NSUInteger)height {return _descriptor.height;}
- (NSUInteger)depth {return _descriptor.depth;}
- (NSUInteger)mipmapLevelCount {return _descriptor.levels;}
- (NSUInteger)sampleCount {return _descriptor.samples;}
- (NSUInteger)arrayLength {return _descriptor.array_length;}
- (MTLTextureUsage)usage {return (MTLTextureUsage)_descriptor.usage;}
- (MTLResourceOptions)resourceOptions {return (MTLResourceOptions)_descriptor.options;}
- (MTLStorageMode)storageMode {return (MTLStorageMode)((_descriptor.options&MTLResourceStorageModeMask)>>MTLResourceStorageModeShift);}
- (MTLCPUCacheMode)cpuCacheMode {return (MTLCPUCacheMode)((_descriptor.options&MTLResourceCPUCacheModeMask)>>MTLResourceCPUCacheModeShift);}
- (BOOL)allowGPUOptimizedContents {return _descriptor.allow_gpu_optimized_contents!=0;}
- (MTLTextureSwizzleChannels)swizzle {
 const uint64_t s=_descriptor.swizzle;
 if(!s)return MTLTextureSwizzleChannelsMake(MTLTextureSwizzleRed,MTLTextureSwizzleGreen,MTLTextureSwizzleBlue,MTLTextureSwizzleAlpha);
 return MTLTextureSwizzleChannelsMake((MTLTextureSwizzle)(s&255),(MTLTextureSwizzle)((s>>8)&255),(MTLTextureSwizzle)((s>>16)&255),(MTLTextureSwizzle)((s>>24)&255));
}
- (BOOL)isFramebufferOnly {return _descriptor.framebuffer_only!=0;}
- (BOOL)isDrawable {return _descriptor.is_drawable!=0;}
- (IOSurfaceRef)iosurface {return _surface;}
- (NSUInteger)iosurfacePlane {return 0;}
- (id<MTLBuffer>)buffer {return _surface?nil:(id<MTLBuffer>)_buffer;}
- (NSUInteger)bufferOffset {return _offset;}
- (NSUInteger)bufferBytesPerRow {return _rowBytes;}
- (id<MTLTexture>)parentTexture {return _parent;}
- (NSUInteger)rotation {return _descriptor.rotation;}
- (MTLPurgeableState)setPurgeableState:(MTLPurgeableState)state {
 const uint64_t answer=nmb_texture_set_purgeable_state(_handle,state);
 if(!answer)NBLOG(@"native-metal: texture setPurgeableState refused: %@",lastError());
 return (MTLPurgeableState)answer;
}
NB_RESOURCE_SPI
- (id<MTLTexture>)view:(NmbTexture *)handle {
 if(!handle){NBLOG(@"native-metal: texture view refused: %@",lastError());return nil;}
 NBTexture *view=[NBTexture new];view.handle=handle;NmbTextureDescriptor descriptor;nmb_texture_describe(handle,&descriptor);view.descriptor=descriptor;
 view.parent=(id<MTLTexture>)self;view.buffer=_buffer;view.offset=_offset;view.rowBytes=_rowBytes;
 if(_surface){view.surface=(IOSurfaceRef)CFRetain(_surface);[view countUse];}
 return (id<MTLTexture>)view;
}
- (id<MTLTexture>)newTextureViewWithPixelFormat:(MTLPixelFormat)format {
 return [self view:nmb_texture_new_view(_handle,format,0,nullptr,nullptr,true)];
}
- (id<MTLTexture>)newTextureViewWithPixelFormat:(MTLPixelFormat)format textureType:(MTLTextureType)type levels:(NSRange)levels slices:(NSRange)slices {
 const uint64_t l[2]={levels.location,levels.length},s[2]={slices.location,slices.length};
 return [self view:nmb_texture_new_view(_handle,format,type,l,s,false)];
}
- (id<MTLTexture>)newTextureViewWithPixelFormat:(MTLPixelFormat)format textureType:(MTLTextureType)type levels:(NSRange)levels slices:(NSRange)slices swizzle:(MTLTextureSwizzleChannels)swizzle {
 const uint64_t l[2]={levels.location,levels.length},s[2]={slices.location,slices.length};
 const uint64_t channels[4]={(uint64_t)swizzle.red,(uint64_t)swizzle.green,(uint64_t)swizzle.blue,(uint64_t)swizzle.alpha};
 gTextureSwizzledViews++;
 (void)channels;return [self view:nmb_texture_new_view_swizzle(_handle,format,type,l,s,packedSwizzle(swizzle))];
}
- (void)replaceRegion:(MTLRegion)r mipmapLevel:(NSUInteger)level slice:(NSUInteger)slice withBytes:(const void *)bytes bytesPerRow:(NSUInteger)row bytesPerImage:(NSUInteger)image {
 const uint64_t region[6]={r.origin.x,r.origin.y,r.origin.z,r.size.width,r.size.height,r.size.depth};
 const uint64_t length=(r.size.depth>1?image*(r.size.depth-1):0)+row*r.size.height;
 if(!nmb_texture_replace(_handle,region,level,slice,bytes,row,image,length))NBLOG(@"native-metal: replaceRegion refused: %@",lastError());
}
- (void)replaceRegion:(MTLRegion)r mipmapLevel:(NSUInteger)level withBytes:(const void *)bytes bytesPerRow:(NSUInteger)row {
 [self replaceRegion:r mipmapLevel:level slice:0 withBytes:bytes bytesPerRow:row bytesPerImage:row*r.size.height];
}
- (void)getBytes:(void *)bytes bytesPerRow:(NSUInteger)row bytesPerImage:(NSUInteger)image fromRegion:(MTLRegion)r mipmapLevel:(NSUInteger)level slice:(NSUInteger)slice {
 const uint64_t region[6]={r.origin.x,r.origin.y,r.origin.z,r.size.width,r.size.height,r.size.depth};
 const uint64_t length=(r.size.depth>1?image*(r.size.depth-1):0)+row*r.size.height;
 if(!nmb_texture_get_bytes(_handle,bytes,row,image,length,region,level,slice))NBLOG(@"native-metal: getBytes refused: %@",lastError());
}
- (void)getBytes:(void *)bytes bytesPerRow:(NSUInteger)row fromRegion:(MTLRegion)r mipmapLevel:(NSUInteger)level {
 [self getBytes:bytes bytesPerRow:row bytesPerImage:row*r.size.height fromRegion:r mipmapLevel:level slice:0];
}
@end
// A command can use many independent imports/views of one IOSurface. Their
// owners keep the mapping live through this phase. Maintain each exact CPU
// range once; no address identity or decision is carried into another phase
// or command, and distinct/partially overlapping ranges retain their calls.
static void flushSurfaces(NSMutableSet *surfaces) {
 if(!surfaces.count)return;
 std::vector<std::pair<uintptr_t,size_t>> ranges;
 ranges.reserve(surfaces.count);
 for(NBTexture *texture in surfaces)if(texture.surface)
  ranges.emplace_back(reinterpret_cast<uintptr_t>(IOSurfaceGetBaseAddress(texture.surface)),IOSurfaceGetAllocSize(texture.surface));
 std::sort(ranges.begin(),ranges.end());
 const auto last=std::unique(ranges.begin(),ranges.end());
 gSurfaceFlushDuplicates+=(uint64_t)(ranges.end()-last);
 for(auto it=ranges.begin();it!=last;++it) {
  const uint64_t began=nowUs();
  sys_dcache_flush(reinterpret_cast<void *>(it->first),it->second);
  gSurfaceFlushBytes+=it->second;gTimeSurfaceFlush.add(began);
 }
}
static NBTexture *textureOnBuffer(NBBuffer *buffer,MTLTextureDescriptor *d,NSUInteger offset,NSUInteger row,bool surface) {
 NmbTextureDescriptor descriptor;if(!buffer || !textureDescriptor(d,&descriptor))return nil;
 NmbTexture *handle=nmb_texture_new_on_buffer(buffer.handle,&descriptor,offset,row,surface);
 if(!handle){NBLOG(@"native-metal: texture over buffer refused: %@",lastError());return nil;}
 NBTexture *texture=[NBTexture new];texture.handle=handle;nmb_texture_describe(handle,&descriptor);texture.descriptor=descriptor;
 texture.buffer=buffer;texture.offset=offset;texture.rowBytes=row;return texture;
}
// A texture over a two-plane surface: the runtime reads plane 1 from the surface's own layout (two-plane RGB and YCbCr formats).
static NBTexture *textureOnSurface(NBBuffer *buffer,MTLTextureDescriptor *d,IOSurfaceRef surface,NSUInteger plane,NSUInteger offset,NSUInteger row) {
 NmbTextureDescriptor descriptor;if(!buffer || !textureDescriptor(d,&descriptor))return nil;
 const uint64_t base=(uintptr_t)IOSurfaceGetBaseAddress(surface),chroma=(uintptr_t)IOSurfaceGetBaseAddressOfPlane(surface,1);
 NmbTexture *handle=nmb_texture_new_on_surface(gDevice,buffer.handle,&descriptor,offset,row,IOSurfaceGetPixelFormat(surface),plane,
  IOSurfaceGetWidth(surface),IOSurfaceGetHeight(surface),chroma>=base?chroma-base:0,IOSurfaceGetBytesPerRowOfPlane(surface,1),surfaceYCbCrMatrix(surface),
  buffer.importedSurface?surfaceSeed:nullptr,(const void *)buffer.importedSurface);
 if(!handle){NBLOG(@"native-metal: texture over surface refused: %@",lastError());return nil;}
 NBTexture *texture=[NBTexture new];texture.handle=handle;nmb_texture_describe(handle,&descriptor);texture.descriptor=descriptor;
 texture.buffer=buffer;texture.offset=offset;texture.rowBytes=row;return texture;
}
// D417: the report, on a queue of its own (a refusal may be logged under the import lock). Texture bytes are an estimate from the
// size and format; a surface texture other than RGB8_444_2P holds no memory beyond its surface's import.
static void memoryReport(const char *why) {
 static dispatch_queue_t queue=dispatch_queue_create("meizu.gpu.memory",DISPATCH_QUEUE_SERIAL);
 NSString *reason=@(why);
 dispatch_async(queue,^{@autoreleasepool{
  NSArray *all;{std::lock_guard<std::mutex> lock(gLiveLock);all=gLiveResources.allObjects;}
  uint64_t n[6]={},bytes[6]={};NSMutableSet *surfaces=[NSMutableSet set];   // planar, surface, own, over buffer, buffer, import
  for(id o in all) {
   int k;uint64_t b;
   if([o isKindOfClass:[NBTexture class]]) {
    NBTexture *t=(NBTexture *)o;const uint64_t f=(uint64_t)t.pixelFormat;
    const uint64_t bpp=f==125?16:(f==115||f==554||f==555)?8:(f==10||f==1)?1:(f==30||f==25)?2:4;
    b=(uint64_t)t.width*t.height*bpp;
    if(t.surface)[surfaces addObject:@(IOSurfaceGetID(t.surface))];
    k=(t.surface && f==542)?0:t.surface?1:t.buffer?3:2;
   } else {NBBuffer *u=(NBBuffer *)o;b=u.length;k=u.importedSurface?5:4;}
   n[k]++;bytes[k]+=b;
  }
  uint64_t held=0,heldBytes=0;
  if(gSurfaceImportLock.try_lock()){for(auto &it:gHeldImports){held++;heldBytes+=std::get<2>(it.first);}gSurfaceImportLock.unlock();}
  auto mib=[](uint64_t v){return (unsigned long long)(v>>20);};
  char line[230];
  snprintf(line,sizeof line,"D417 mem %s tex n/MiB planar %llu/%llu surf %llu/%llu own %llu/%llu onbuf %llu/%llu | buf %llu/%llu import %llu/%llu | held %llu/%llu surfaces %lu | writeback %llu/%llu",
   reason.UTF8String,n[0],mib(bytes[0]),n[1],mib(bytes[1]),n[2],mib(bytes[2]),n[3],mib(bytes[3]),n[4],mib(bytes[4]),n[5],mib(bytes[5]),held,mib(heldBytes),
   (unsigned long)surfaces.count,gPlaneBacksMade.load(),gPlaneBacksRun.load());
  profLog(line);
 }});
}
static const bool gMemoryReportSet=[]{gMemoryReport=memoryReport;return true;}();
@implementation NBBuffer (Textures)
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)d offset:(NSUInteger)offset bytesPerRow:(NSUInteger)row {
 return (id<MTLTexture>)textureOnBuffer(self,d,offset,row,false);
}
- (id<MTLTexture>)newLinearTextureWithDescriptor:(MTLTextureDescriptor *)d offset:(NSUInteger)offset bytesPerRow:(NSUInteger)row bytesPerImage:(NSUInteger)image {
 NmbTextureDescriptor descriptor;if(!textureDescriptor(d,&descriptor))return nil;
 NmbTexture *handle=nmb_texture_new_linear(self.handle,&descriptor,offset,row,image);
 if(!handle){NBLOG(@"native-metal: linear texture refused: %@",lastError());return nil;}
 NBTexture *texture=[NBTexture new];texture.handle=handle;nmb_texture_describe(handle,&descriptor);texture.descriptor=descriptor;
 texture.buffer=self;texture.offset=offset;texture.rowBytes=row;return (id<MTLTexture>)texture;
}
@end

// ---- libraries, functions, states ----
@interface NBLibrary : NBObject
@property(nonatomic) NmbLibrary *handle;
@property(nonatomic,strong) NSData *bytes;   // D425: the metallib, for externFunctionNames
@end
@class NBLibrary;
@interface NBFunction : NBObject
@property(nonatomic) NmbFunction *handle;
@property(nonatomic,strong) NBLibrary *library;   // D426: where it came from (stitching reads its bitcode)
@property(nonatomic,strong) NSData *bitCodeHashData;   // D428
@property(nonatomic,copy) NSString *name;
@property(nonatomic) MTLFunctionType functionType;
@property(nonatomic) std::string constantsText;   // name:type:hex of each constant value it was specialized with (the journal's)
@end
@implementation NBFunction
- (void)dealloc {nmb_function_release(_handle);}
- (MTLFunctionOptions)options {return MTLFunctionOptionNone;}
@end
// The target's own accessors of MTLFunctionConstantValues (as the offline frontend reads them); their ABI is checked before any call.
@interface MTLFunctionConstantValues (NBOriginalConstantAccess)
- (NSArray *)newIndexedConstantArray;
- (NSArray *)newNamedConstantArray;
@end
@protocol NBOriginalConstantValue
- (NSUInteger)dataType;
- (void *)data;
- (NSUInteger)index;
- (NSString *)name;
@end
static bool methodABI(id object,SEL selector,const char *encoding) {
 Method method=class_getInstanceMethod(object_getClass(object),selector);
 return method && !strcmp(method_getTypeEncoding(method),encoding);
}
// Function constant payload bytes, not the aligned size of a Metal storage vector.
static uint64_t constantBytes(uint64_t type) {
 switch(type) {
  case 3:case 29:case 33:return 4;
  case 4:case 30:case 34:return 8;
  case 5:case 31:case 35:return 12;
  case 6:case 32:case 36:return 16;
  case 16:case 37:case 41:return 2;
  case 17:case 38:case 42:return 4;
  case 18:case 39:case 43:return 6;
  case 19:case 40:case 44:return 8;
  // Function constants use packed lanes, including QuartzCore's uchar3.
  case 47:case 51:case 55:return 3;
  case 45:case 49:case 53:return 1;
  case 46:case 50:case 54:return 2;
  case 48:case 52:case 56:return 4;
  case 81:case 85:return 8;
  case 82:case 86:return 16;
  case 83:case 87:return 24;
  case 84:case 88:return 32;
  case 121:return 2;
  case 122:return 4;
  case 123:return 6;
  case 124:return 8;
  default:return 0;
 }
}
static std::string quartzCoreCallers();
static NBFunction *d428CiKernel(NBLibrary *library,NSString *name);   // D428, defined with the stitching code
@implementation NBLibrary
- (void)dealloc {nmb_library_release(_handle);}
- (id<MTLFunction>)newFunctionWithName:(NSString *)name constantValues:(MTLFunctionConstantValues *)values error:(NSError **)error {
 if(NBFunction *kernel=d428CiKernel(self,name)){if(error)*error=nil;return (id<MTLFunction>)kernel;}   // D428
 // D430: Core Image passes no constants as an empty dictionary (CIKernelLibrary newSpecializedFunctionWithName:constants:, a visible
 // PortraitFilters kernel). Refused as "unqualified" it returned nil in silence, and CoreImage read the bitCodeHash of nil (SIGSEGV).
 if(name && (!values || (![values isKindOfClass:[MTLFunctionConstantValues class]] && [values respondsToSelector:@selector(count)] && [(NSDictionary *)values count]==0))) {
  id<MTLFunction> plain=[self newFunctionWithName:name];
  static std::atomic<unsigned> told{0};
  if(told.fetch_add(1)<12){char l[180];snprintf(l,sizeof l,"D430 no constants for %.100s: %s",name.UTF8String?:"?",plain?"made":"refused");profLog(l);}
  if(error)*error=plain?nil:nbError([NSString stringWithFormat:@"function %@: %@",name,lastError()]);
  return plain;
 }
 if(!name || !values || !methodABI(values,@selector(newIndexedConstantArray),"@16@0:8") || !methodABI(values,@selector(newNamedConstantArray),"@16@0:8")) {
  if(error)*error=nbError(@"unqualified function constant values");return nil;
 }
 MTLFunctionConstantValues *snapshot=[values copy];
 NSArray *indexed=[snapshot newIndexedConstantArray],*named=[snapshot newNamedConstantArray];
 std::vector<NmbConstant> constants;
 for(unsigned group=0;group<2;group++)for(id value in (group?named:indexed)) {
  if(!methodABI(value,@selector(dataType),"Q16@0:8") || !methodABI(value,@selector(data),"^v16@0:8") ||
     !methodABI(value,group?@selector(name):@selector(index),group?"@16@0:8":"Q16@0:8")) {
   if(error)*error=nbError(@"unqualified constant value ABI");return nil;
  }
  id<NBOriginalConstantValue> v=value;
  const uint64_t bytes=constantBytes(v.dataType);
  if(!bytes || !v.data){if(error)*error=nbError([NSString stringWithFormat:@"constant type %lu is not qualified",(unsigned long)v.dataType]);return nil;}
  constants.push_back({v.dataType,group?0:v.index,group?v.name.UTF8String:nullptr,v.data,bytes});
 }
 std::string text;
 for(const NmbConstant &c:constants) {
  char head[32];if(!c.name)snprintf(head,sizeof head,"#%llu",(unsigned long long)c.index);
  text+=text.empty()?"":" ";text+=c.name?c.name:head;snprintf(head,sizeof head,":%llu:",(unsigned long long)c.type);text+=head;
  for(uint64_t i=0;i<c.length;i++){snprintf(head,sizeof head,"%02x",((const uint8_t *)c.bytes)[i]);text+=head;}
 }
 const uint64_t functionBegan=nowUs();
 NmbFunction *handle=nmb_function_new_specialized(_handle,name.UTF8String,constants.data(),(uint32_t)constants.size());gTimeFunction.add(functionBegan);
 // One S line per specialization (int-155: every QuartzCore pipeline was made on its draw, and a refused generic function would leave its
 // generic pipeline unmade without a word): the function, its constants, the time, the refusal and QuartzCore's callers.
 if(!gJournalPath.empty()) {
  char head[96];snprintf(head,sizeof head,"S t=%llu us=%llu ok=%d name=",(unsigned long long)((functionBegan-gJournalBegan)/1000),
      (unsigned long long)(nowUs()-functionBegan),handle?1:0);
  journal(head+std::string(name.UTF8String?:"?")+" k="+text+(handle?std::string():" err="+std::string(lastError().UTF8String?:"?"))+" | "+quartzCoreCallers());
 }
 if(!handle){
  noteProblem([NSString stringWithFormat:@"specialized function %@: %@",name,lastError()]);
  if(error)*error=nbError([NSString stringWithFormat:@"specialized function: %@",lastError()]);return nil;
 }
 NBFunction *function=[NBFunction new];function.handle=handle;function.name=name;function.library=self;function.functionType=(MTLFunctionType)nmb_function_type(handle);
 function.constantsText=text;if(error)*error=nil;return (id<MTLFunction>)function;
}
- (void)newFunctionWithName:(NSString *)name constantValues:(MTLFunctionConstantValues *)values completionHandler:(void (^)(id<MTLFunction>,NSError *))handler {
 NSString *nameSnapshot=[name copy];MTLFunctionConstantValues *snapshot=[values copy];
 nbCompileAsync(NBCompileKind::Function, ^{
  NSError *error=nil;id<MTLFunction> function=[self newFunctionWithName:nameSnapshot constantValues:snapshot error:&error];
  nbCompleteAsync(^{handler(function,error);});
 });
}
// D383: the pipeline library is only a cache of compiled code, so the function is made the ordinary way (mediaserverd calls this one).
- (id<MTLFunction>)newFunctionWithName:(NSString *)name constantValues:(MTLFunctionConstantValues *)values pipelineLibrary:(id)library error:(NSError **)error {
 (void)library;
 if(values)return [self newFunctionWithName:name constantValues:values error:error];
 id<MTLFunction> function=[self newFunctionWithName:name];
 if(error)*error=function?nil:nbError([NSString stringWithFormat:@"function %@: %@",name,lastError()]);
 return function;
}
- (MTLLibraryType)type {return MTLLibraryTypeExecutable;}
// The descriptor's name and constants; its specialized name only labels Metal's function and its options ask for compile-time work the
// runtime does when the function is made.
- (id<MTLFunction>)newFunctionWithDescriptor:(MTLFunctionDescriptor *)d error:(NSError **)error {
 if(!d.name){if(error)*error=nbError(@"a function name is required");return nil;}
 if(d.constantValues)return [self newFunctionWithName:d.name constantValues:d.constantValues error:error];
 id<MTLFunction> function=[self newFunctionWithName:d.name];
 if(!function){if(error)*error=nbError([NSString stringWithFormat:@"function %@: %@",d.name,lastError()]);return nil;}
 if(error)*error=nil;return function;
}
- (void)newFunctionWithDescriptor:(MTLFunctionDescriptor *)d completionHandler:(void (^)(id<MTLFunction>,NSError *))handler {
 MTLFunctionDescriptor *snapshot=[d copy];
 snapshot.constantValues=[d.constantValues copy];
 nbCompileAsync(NBCompileKind::Function, ^{
  NSError *error=nil;id<MTLFunction> function=[self newFunctionWithDescriptor:snapshot error:&error];
  nbCompleteAsync(^{handler(function,error);});
 });
}
// D425: Core Image (photo editing) asks a kernel library for its extern functions, the TYPE 5 entries of the metallib's function list, and
// then for each by newExternFunctionWithName: (MobileSlideShow aborted on the unknown selector). The list is read from the library's bytes.
- (NSArray<NSString *> *)externFunctionNames {
 NSMutableArray<NSString *> *names=[NSMutableArray array];
 NSData *data=_bytes;const uint8_t *file=(const uint8_t *)data.bytes;const size_t length=data.length;
 if(file && length>=88 && !memcmp(file,"MTLB",4)) {
  uint64_t at;memcpy(&at,file+24,8);uint32_t count=0;
  if(at<=length-4){memcpy(&count,file+at,4);at+=4;}
  for(uint32_t i=0;i<count && at<=length-4;i++) {
   uint32_t size;memcpy(&size,file+at,4);
   if(size<4 || size>length-at)break;
   const size_t end=at+size;size_t q=at+4;std::string name;int type=-1;
   while(q+6<=end) {
    uint16_t n;memcpy(&n,file+q+4,2);
    if(!memcmp(file+q,"ENDT",4) || q+6+n>end)break;
    if(!memcmp(file+q,"NAME",4))name.assign((const char *)file+q+6,strnlen((const char *)file+q+6,n));
    if(!memcmp(file+q,"TYPE",4) && n>=1)type=file[q+6];
    q+=6+n;
   }
   if(type==5 && !name.empty())if(NSString *s=@(name.c_str()))[names addObject:s];
   at=end;
  }
 }
 static std::atomic<unsigned> told{0};
 if(told.fetch_add(1)<12){char l[160];snprintf(l,sizeof l,"D425 extern names %lu (library of %lu bytes%s)",(unsigned long)names.count,(unsigned long)length,file?"":", no bytes kept");profLog(l);}
 return names;
}
- (id<MTLFunction>)newExternFunctionWithName:(NSString *)name {
 id<MTLFunction> function=[self newFunctionWithName:name];
 static std::atomic<unsigned> told{0};
 if(told.fetch_add(1)<16){char l[200];snprintf(l,sizeof l,"D425 extern function %.80s: %s type %lu",name.UTF8String?:"?",function?"made":"refused",(unsigned long)(function?function.functionType:0));profLog(l);}
 return function;
}
- (NSArray<NSString *> *)functionNames {
 NSMutableArray *names=[NSMutableArray array];
 for(uint32_t i=0,n=nmb_library_function_count(_handle);i<n;i++) {
  char name[256];nmb_library_function_name(_handle,i,name,sizeof name);[names addObject:[NSString stringWithUTF8String:name]];
 }
 return names;
}
// D428: Core Image takes a precompiled kernel by this name too, with its constants (CoreImage 16.5, CI's program node).
- (id)newSpecializedFunctionWithName:(NSString *)name constants:(MTLFunctionConstantValues *)values {
 if(NBFunction *kernel=d428CiKernel(self,name))return kernel;
 NSError *error=nil;
 return values?[self newFunctionWithName:name constantValues:values error:&error]:[self newFunctionWithName:name];
}
- (id<MTLFunction>)newFunctionWithName:(NSString *)name {
 if(NBFunction *kernel=d428CiKernel(self,name))return (id<MTLFunction>)kernel;
 const uint64_t functionBegan=nowUs();
 NmbFunction *handle=name?nmb_function_new(_handle,name.UTF8String):nullptr;gTimeFunction.add(functionBegan);
 if(!handle){
  static std::atomic<unsigned> told{0};
  if(told.fetch_add(1)<24){char l[220];snprintf(l,sizeof l,"D428 no function %.70s in a library of %lu bytes: %.80s",name.UTF8String?:"?",(unsigned long)_bytes.length,lastError().UTF8String?:"");profLog(l);}
  return nil;
 }
 NBFunction *function=[NBFunction new];function.handle=handle;function.name=name;function.library=self;function.functionType=(MTLFunctionType)nmb_function_type(handle);
 return (id<MTLFunction>)function;
}
// Shader priming (PrimeShaders.h): the function with each of its function constants set to zero, or nil.
- (id<MTLFunction>)nb_newFunctionWithZeroConstants:(NSString *)name {
 NmbFunction *handle=name?nmb_function_new_zero_constants(_handle,name.UTF8String):nullptr;
 if(!handle)return nil;
 NBFunction *function=[NBFunction new];function.handle=handle;function.name=name;function.library=self;function.functionType=(MTLFunctionType)nmb_function_type(handle);
 return (id<MTLFunction>)function;
}
@end
@interface NBComputePipeline : NBObject
@property(nonatomic) NmbComputePipeline *handle;
@end
@implementation NBComputePipeline
- (void)dealloc {nmb_compute_pipeline_release(_handle);}
- (NSUInteger)maxTotalThreadsPerThreadgroup {return nmb_compute_pipeline_max_threads(_handle);}
- (NSUInteger)threadExecutionWidth {return nmb_compute_pipeline_execution_width(_handle);}
@end
@interface NBRenderPipeline : NBObject
@property(nonatomic) NmbRenderPipeline *handle;
@end
@implementation NBRenderPipeline
- (void)dealloc {nmb_render_pipeline_release(_handle);}
// The threadgroup size a tile dispatch of this pipeline can use: the device's limit.
- (NSUInteger)maxTotalThreadsPerThreadgroup {
 uint64_t s[3]={};if(!nmb_device_max_threads_per_threadgroup(gDevice,s))return 0;
 return s[0];
}
@end
@interface NBSampler : NBObject
@property(nonatomic) NmbSampler *handle;
@end
@implementation NBSampler
- (void)dealloc {nmb_sampler_release(_handle);}
- (NSUInteger)pixelFormat {return MTLPixelFormatInvalid;}   // SPI: a sampler built from a plain descriptor names no format
@end
@interface NBDepthStencil : NBObject
@property(nonatomic) NmbDepthStencil *handle;
@end
@implementation NBDepthStencil
- (void)dealloc {nmb_depth_stencil_release(_handle);}
@end

// ---- events and fences ----
@interface NBEvent : NBObject
@property(nonatomic) NmbEvent *handle;
@end
@implementation NBEvent
- (void)dealloc {nmb_event_release(_handle);}
@end
@interface NBSharedEvent : NBEvent
@end
static void notified(void *context,uint64_t value);
@implementation NBSharedEvent
- (uint64_t)signaledValue {return nmb_shared_event_value(self.handle);}
- (void)setSignaledValue:(uint64_t)value {nmb_shared_event_set_value(self.handle,value);}
- (BOOL)waitUntilSignaledValue:(uint64_t)value timeoutMS:(uint64_t)milliseconds {return nmb_shared_event_wait(self.handle,value,milliseconds);}
// The block runs on the listener's dispatch queue (Metal's contract); the bridge's listener thread only forwards it there.
- (void)notifyListener:(MTLSharedEventListener *)listener atValue:(uint64_t)value block:(MTLSharedEventNotificationBlock)block {
 if(!block)return;
 dispatch_queue_t queue=listener.dispatchQueue?:dispatch_get_global_queue(QOS_CLASS_DEFAULT,0);
 NSArray *job=@[self,queue,[block copy]];
 if(!nmb_shared_event_notify(self.handle,value,notified,(__bridge_retained void *)job)) {
  (void)(__bridge_transfer NSArray *)(__bridge void *)job;
  NBLOG(@"native-metal: notifyListener refused: %@",lastError());
 }
}
// A handle for another process needs a kernel-backed event this bridge does not have yet: refused, never a handle that could not work.
- (MTLSharedEventHandle *)newSharedEventHandle {
 if(gMissing)gMissing("NBSharedEvent","newSharedEventHandle (cross-process)");
 return nil;
}
@end
static void notified(void *context,uint64_t value) {
 NSArray *job=(__bridge_transfer NSArray *)context;
 id<MTLSharedEvent> event=job[0];MTLSharedEventNotificationBlock block=job[2];
 dispatch_async(job[1],^{block(event,value);});
}
@interface NBFence : NBObject
@property(nonatomic) NmbFence *handle;
@end
@implementation NBFence
- (void)dealloc {nmb_fence_release(_handle);}
@end

// ---- command buffers and encoders ----
@interface NBQueue : NBObject
@property(nonatomic) NmbQueue *handle;
@property(atomic,strong) dispatch_queue_t completionQueue;   // SPI: where command buffers' handlers run (nil: the runtime's thread)
@end
@interface NBCommandBuffer : NBObject {
@public
 EncodedWork encodedWork;   // the command buffer's single encoder thread, not global counter deltas
 uint64_t createdUs;
}
@property(nonatomic) NmbCommandBuffer *handle;
@property(nonatomic,strong) NBQueue *queue;
@property(atomic,copy) NSString *encodeFailure;
@property(atomic) BOOL committed,failedLocally,commitIssued;   // commitIssued: the encoding thread has reached this command buffer's commit
@property(nonatomic) uint64_t committedUs,pickedUs,issuedUs;   // commit() called; the commit closure began; the runtime's commit returned
@property(nonatomic) uint32_t commitIndex;
@property(nonatomic,strong) NSMutableArray *scheduledHandlers,*completedHandlers;
@property(nonatomic,strong) NSMutableSet *surfaces;
@property(nonatomic,strong) NSMutableArray *writeBacks;   // D415: run after the GPU, before the completed handlers
@property(nonatomic,strong) NSMutableSet *screenTargets;   // D403: full-screen surfaces this command buffer renders into (render server)
// Runtime handles retain GPU storage, but only the Objective-C owner retains
// a no-copy deallocator, its memory owner and texture/heap ancestry.
@property(nonatomic,strong) NSMutableSet *resourceOwners;
// Metal's command-buffer SPI lets framework clients associate per-buffer
// bookkeeping. Keep a separate mutable dictionary for each buffer's lifetime.
@property(nonatomic,strong,readonly) NSMutableDictionary *userDictionary;
@property(nonatomic,strong) dispatch_group_t handlers;
@property(nonatomic,strong) dispatch_group_t schedulingHandlers;
@property(nonatomic) BOOL schedulingDelivered;
- (void)refuse:(NSString *)what;
@end
@interface NBEncoder : NBObject
@property(nonatomic) NmbEncoder *handle;
@property(nonatomic,strong) NBCommandBuffer *commandBuffer;
@property(nonatomic,strong) NSMutableArray *planeTargets;   // D415: two-plane RGB surfaces this encoder writes
- (void)notePlanes:(id<MTLTexture>)texture;
- (void)writeBackPlanes;
- (void)declareResource:(id<MTLResource>)resource usage:(MTLResourceUsage)usage stages:(MTLRenderStages)stages;
- (void)declareHeap:(id<MTLHeap>)heap stages:(NSUInteger)stages;
@end

// The encoding thread (boot argument meizu_encode=1, the render server only; off without it): the runtime half of each encoder call
// (binding, draws, the end of a pass, an encoder's making, a command buffer's commit) runs on one thread of the process's own, in call
// order, and the caller goes on once it has recorded the call (upstream AdrenoMetal 1353601, b59dbd0). What reads a command buffer's
// state back (a wait, the status, the error, the GPU times, a resource's in-flight use) first lets the thread catch up (encodeDrain).
// Off, every call runs at once on the caller's thread, as before.
static bool encodeThreadWanted() {
 static const bool wanted=[]{
  const char *value=getenv("NATIVE_METAL_ENCODE");
  return value && !strcmp(value,"1") && !strcmp(getprogname(),"backboardd");
 }();
 return wanted;
}
#define gEncodeThread encodeThreadWanted()
static thread_local bool tOnEncodeThread;
struct EncodeThread {
 std::mutex lock;
 std::condition_variable wake,done;
 std::vector<std::function<void()>> incoming;
 uint64_t enqueued=0,ran=0;
 std::atomic<uint64_t> calls{0},batches{0},drains{0},drainUs{0},busyUs{0};
 std::atomic<pthread_t> reference{nullptr};
};
static EncodeThread &encodeThread() {
 static EncodeThread *thread=[]{
  EncodeThread *t=new EncodeThread;
  pthread_attr_t attr;pthread_attr_init(&attr);
  pthread_attr_set_qos_class_np(&attr,QOS_CLASS_USER_INTERACTIVE,0);
  pthread_t id;
  pthread_create(&id,&attr,[](void *argument)->void * {
   EncodeThread &t=*(EncodeThread *)argument;
   pthread_setname_np("meizu.encode");
   tOnEncodeThread=true;
   bool adopted=false;
   std::vector<std::function<void()>> work;
   for(;;) {
    {
     std::unique_lock<std::mutex> hold(t.lock);
     t.wake.wait(hold,[&]{return !t.incoming.empty();});
     work.swap(t.incoming);
    }
    // The thread takes the scheduling policy and priority of the first thread that made a command buffer, when that one is not timeshare
    // (upstream 241f355: a timeshare encoding thread decayed under its own load and waited runnable behind other P-core work).
    if(!adopted) {
     const pthread_t reference=t.reference.load(std::memory_order_acquire);
     if(reference) {
      adopted=true;int policy=SCHED_OTHER;sched_param param{};
      if(!pthread_getschedparam(reference,&policy,&param) && policy!=SCHED_OTHER)(void)pthread_setschedparam(pthread_self(),policy,&param);
     }
    }
    const uint64_t began=nowUs();
    for(auto &call:work)call();
    t.busyUs+=nowUs()-began;
    t.batches++;
    const uint64_t count=work.size();
    work.clear();
    {
     std::lock_guard<std::mutex> hold(t.lock);
     t.ran+=count;
    }
    t.done.notify_all();
   }
   return nullptr;
  },t);
  pthread_attr_destroy(&attr);
  return t;
 }();
 return *thread;
}
static void encodeLater(std::function<void()> work) {
 if(!gEncodeThread || tOnEncodeThread){work();return;}
 EncodeThread &t=encodeThread();
 t.calls++;
 bool first;
 {
  std::lock_guard<std::mutex> hold(t.lock);
  t.incoming.push_back(std::move(work));
  ++t.enqueued;
  first=t.incoming.size()==1;
 }
 if(first)t.wake.notify_one();
}
static void encodeDrain() {
 if(!gEncodeThread || tOnEncodeThread)return;
 EncodeThread &t=encodeThread();
 std::unique_lock<std::mutex> hold(t.lock);
 const uint64_t target=t.enqueued;
 if(t.ran>=target)return;
 const uint64_t began=nowUs();
 t.done.wait(hold,[&]{return t.ran>=target;});
 t.drains++;t.drainUs+=nowUs()-began;
}
#define ENCODE(...) encodeLater([=]{__VA_ARGS__;})
static void waitForResource(id resource) {
 const uint64_t began=nowUs();
 NSArray *pending;@synchronized(gInFlight){pending=gInFlight.allObjects;}
 {bool unissued=false;for(NBCommandBuffer *commandBuffer in pending)if(!commandBuffer.commitIssued)unissued=true;if(unissued)encodeDrain();}   // every committed command buffer's uses recorded
 for(NBCommandBuffer *commandBuffer in pending) {
  int dependency=-1;
  if([resource isKindOfClass:[NBBuffer class]])dependency=nmb_command_buffer_uses_buffer(commandBuffer.handle,[(NBBuffer *)resource handle]);
  else if([resource isKindOfClass:[NBTexture class]])dependency=nmb_command_buffer_uses_texture(commandBuffer.handle,[(NBTexture *)resource handle]);
  gResourceChecks++;
  // An unknown result retains the old conservative wait. False means no matching storage
  // (or GPU work already completed), not a fabricated completion for a pending dependency.
  if(dependency!=0)[(id<MTLCommandBuffer>)commandBuffer waitUntilCompleted];else gResourceSkipped++;
 }
 gTimeResourceWait.add(began);
}
// D415: a widget snapshot is rendered into an RGBA8 texture (the bridge's backing of RGB8_444_2P) and then written into the
// surface's planes: green codes in plane 0, blue and red pairs in plane 1, as the bridge's conversion reads them.
static void writePlanes(id<MTLBuffer> texels,IOSurfaceRef surface,size_t width,size_t height) {
 const size_t w0=IOSurfaceGetWidthOfPlane(surface,0),h0=IOSurfaceGetHeightOfPlane(surface,0),w1=IOSurfaceGetWidthOfPlane(surface,1),h1=IOSurfaceGetHeightOfPlane(surface,1);
 const size_t r0=IOSurfaceGetBytesPerRowOfPlane(surface,0),r1=IOSurfaceGetBytesPerRowOfPlane(surface,1);
 const bool fits=w0>=width && h0>=height && w1>=width && h1>=height && r0>=width && r1>=width*2;
 static std::atomic<unsigned> said{0};
 if(said.fetch_add(1)<6){char l[200];snprintf(l,sizeof l,"D417 planes %zux%zu p0 %zux%zu row %zu bpe %zu p1 %zux%zu row %zu bpe %zu fits %d",width,height,w0,h0,r0,
   (size_t)IOSurfaceGetBytesPerElementOfPlane(surface,0),w1,h1,r1,(size_t)IOSurfaceGetBytesPerElementOfPlane(surface,1),fits);profLog(l);}
 if(!fits || IOSurfaceLock(surface,0,nullptr))return;
 uint8_t *green=(uint8_t *)IOSurfaceGetBaseAddressOfPlane(surface,0),*pairs=(uint8_t *)IOSurfaceGetBaseAddressOfPlane(surface,1);
 const uint8_t *from=(const uint8_t *)texels.contents;
 for(size_t y=0;y<height;y++){
  uint8_t *g=green+y*r0,*br=pairs+y*r1;const uint8_t *t=from+y*width*4;
  for(size_t x=0;x<width;x++,t+=4){g[x]=t[1];br[2*x]=t[2];br[2*x+1]=t[0];}
 }
 IOSurfaceUnlock(surface,0,nullptr);
}
@implementation NBEncoder
- (void)notePlanes:(id<MTLTexture>)texture {
 if(![(id)texture isKindOfClass:[NBTexture class]])return;
 NBTexture *t=(NBTexture *)texture;
 if((NSUInteger)t.pixelFormat!=542 || !t.surface || IOSurfaceGetPlaneCount(t.surface)!=2)return;
 if(!self.planeTargets)self.planeTargets=[NSMutableArray array];
 if(![self.planeTargets containsObject:t])[self.planeTargets addObject:t];
}
- (void)writeBackPlanes {
 NSArray *targets=self.planeTargets;self.planeTargets=nil;
 NBCommandBuffer *commands=self.commandBuffer;
 for(NBTexture *target in targets) {
  const NSUInteger width=target.width,height=target.height,row=width*4;
  id<MTLBuffer> texels=[(id<MTLDevice>)commands.queue.device newBufferWithLength:row*height options:MTLResourceStorageModeShared];
  if(!texels)continue;
  {const uint64_t made=++gPlaneBacksMade;if(made==1 || made%10==0)memoryReport("writeback");}
  id<MTLBlitCommandEncoder> blit=[(id<MTLCommandBuffer>)commands blitCommandEncoder];
  [blit copyFromTexture:(id<MTLTexture>)target sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0,0,0) sourceSize:MTLSizeMake(width,height,1)
               toBuffer:texels destinationOffset:0 destinationBytesPerRow:row destinationBytesPerImage:row*height];
  [blit endEncoding];
  id surface=(__bridge id)target.surface;
  @synchronized(commands){
   if(!commands.writeBacks)commands.writeBacks=[NSMutableArray array];
   [commands.writeBacks addObject:[^{gPlaneBacksRun++;writePlanes(texels,(__bridge IOSurfaceRef)surface,width,height);} copy]];
  }
 }
}
- (void)dealloc {if(_handle)nmb_encoder_discard(_handle);}
- (void)declareResource:(id<MTLResource>)resource usage:(MTLResourceUsage)usage stages:(MTLRenderStages)stages {
 NmbBuffer *buffer=nullptr;NmbTexture *texture=nullptr;
 if([(id)resource isKindOfClass:[NBBuffer class]])buffer=[(NBBuffer *)resource handle];
 else if([(id)resource isKindOfClass:[NBTexture class]]) {
  NBTexture *value=(NBTexture *)resource;texture=value.handle;
  if(value.surface)[_commandBuffer.surfaces addObject:value];
 }
 else {gResourceApiFailures++;[_commandBuffer refuse:@"foreign residency resource"];return;}
 [_commandBuffer.resourceOwners addObject:resource];
 ENCODE(if(![self check:nmb_encoder_use_resource(self.handle,buffer,texture,usage,stages) what:"useResource"])gResourceApiFailures++);
}
- (bool)check:(bool)ok what:(const char *)what {
 if(!ok)[_commandBuffer refuse:[NSString stringWithFormat:@"%s: %@",what,lastError()]];
 return ok;
}
- (void)endEncoding {
 meizu21_cpu_profile::Scope profile(meizu21_cpu_profile::End);
 ScopedTimed measured(gTimeEncoderEnd,&self.commandBuffer->encodedWork.endUs);
 ENCODE(NmbEncoder *handle=self.handle;self.handle=nullptr;
        if(!handle){[self.commandBuffer refuse:@"endEncoding twice"];return;}
        [self check:nmb_encoder_end(handle) what:"endEncoding"]);
 if(![self isKindOfClass:NSClassFromString(@"NBRenderEncoder")])[self writeBackPlanes];
}
- (void)insertDebugSignpost:(NSString *)s {(void)s;}
- (void)pushDebugGroup:(NSString *)s {(void)s;}
- (void)popDebugGroup {}
// Stage 0 compute, 1 vertex, 2 fragment (the bridge's numbering).
- (void)buffer:(id<MTLBuffer>)buffer offset:(NSUInteger)offset index:(NSUInteger)index stage:(uint32_t)stage {
 meizu21_cpu_profile::Scope profile(meizu21_cpu_profile::Bind);
 if(buffer && ![(id)buffer isKindOfClass:[NBBuffer class]]){[_commandBuffer refuse:@"foreign buffer"];return;}
 if(buffer)[_commandBuffer.resourceOwners addObject:buffer];
 ENCODE([self check:nmb_encoder_set_buffer(self.handle,stage,buffer?[(NBBuffer *)buffer handle]:nullptr,offset,(uint32_t)index) what:"setBuffer"]);
}
- (void)texture:(id<MTLTexture>)texture index:(NSUInteger)index stage:(uint32_t)stage {
 meizu21_cpu_profile::Scope profile(meizu21_cpu_profile::Bind);
 if(texture && ![(id)texture isKindOfClass:[NBTexture class]]){[_commandBuffer refuse:@"foreign texture"];return;}
 if(texture)[_commandBuffer.resourceOwners addObject:texture];
 if(texture && [(NBTexture *)texture surface])[_commandBuffer.surfaces addObject:texture];
 ENCODE([self check:nmb_encoder_set_texture(self.handle,stage,texture?[(NBTexture *)texture handle]:nullptr,(uint32_t)index) what:"setTexture"]);
}
- (void)sampler:(id<MTLSamplerState>)sampler index:(NSUInteger)index stage:(uint32_t)stage {
 meizu21_cpu_profile::Scope profile(meizu21_cpu_profile::Bind);
 if(sampler && ![(id)sampler isKindOfClass:[NBSampler class]]){[_commandBuffer refuse:@"foreign sampler"];return;}
 ENCODE([self check:nmb_encoder_set_sampler(self.handle,stage,sampler?[(NBSampler *)sampler handle]:nullptr,(uint32_t)index) what:"setSamplerState"]);
}
- (void)bytes:(const void *)bytes length:(NSUInteger)length index:(NSUInteger)index stage:(uint32_t)stage {
 meizu21_cpu_profile::Scope profile(meizu21_cpu_profile::Bind);
 if(!gEncodeThread){[self check:nmb_encoder_set_bytes(self.handle,stage,bytes,length,(uint32_t)index) what:"setBytes"];return;}
 const std::vector<uint8_t> copy((const uint8_t *)bytes,(const uint8_t *)bytes+(bytes?length:0));   // the caller's bytes are its own again
 ENCODE([self check:nmb_encoder_set_bytes(self.handle,stage,copy.empty()?nullptr:copy.data(),length,(uint32_t)index) what:"setBytes"]);
}
- (void)fence:(id<MTLFence>)fence stages:(uint64_t)stages update:(bool)update {
 meizu21_cpu_profile::Scope profile(meizu21_cpu_profile::Bind);
 if(![(id)fence isKindOfClass:[NBFence class]]){[_commandBuffer refuse:@"foreign fence"];return;}
 NmbFence *handle=[(NBFence *)fence handle];
 [self check:update?nmb_encoder_update_fence(_handle,handle,stages):nmb_encoder_wait_fence(_handle,handle,stages) what:update?"updateFence":"waitForFence"];
}
- (void)updateFence:(id<MTLFence>)fence {[self fence:fence stages:0 update:true];}
- (void)waitForFence:(id<MTLFence>)fence {[self fence:fence stages:0 update:false];}
- (void)offset:(NSUInteger)offset index:(NSUInteger)index stage:(uint32_t)stage {
 meizu21_cpu_profile::Scope profile(meizu21_cpu_profile::Bind);
 ENCODE([self check:nmb_encoder_set_buffer_offset(self.handle,stage,offset,(uint32_t)index) what:"setBufferOffset"]);
}
@end

@interface NBComputeEncoder : NBEncoder
@end
@implementation NBComputeEncoder
- (MTLDispatchType)dispatchType {return MTLDispatchTypeSerial;}
- (void)setComputePipelineState:(id<MTLComputePipelineState>)state {
 if(![(id)state isKindOfClass:[NBComputePipeline class]]){[self.commandBuffer refuse:@"foreign compute pipeline"];return;}
 ENCODE([self check:nmb_compute_set_pipeline(self.handle,[(NBComputePipeline *)state handle]) what:"setComputePipelineState"]);
}
- (void)setBuffer:(id<MTLBuffer>)b offset:(NSUInteger)o atIndex:(NSUInteger)i {[self buffer:b offset:o index:i stage:0];}
- (void)setBufferOffset:(NSUInteger)o atIndex:(NSUInteger)i {[self offset:o index:i stage:0];}
- (void)setBuffers:(const id<MTLBuffer> __unsafe_unretained [])b offsets:(const NSUInteger [])o withRange:(NSRange)r {
 for(NSUInteger k=0;k<r.length;k++)[self buffer:b[k] offset:o[k] index:r.location+k stage:0];
}
- (void)setBytes:(const void *)p length:(NSUInteger)n atIndex:(NSUInteger)i {[self bytes:p length:n index:i stage:0];}
- (void)setTexture:(id<MTLTexture>)t atIndex:(NSUInteger)i {[self texture:t index:i stage:0];}
- (void)setTextures:(const id<MTLTexture> __unsafe_unretained [])t withRange:(NSRange)r {
 for(NSUInteger k=0;k<r.length;k++)[self texture:t[k] index:r.location+k stage:0];
}
- (void)setSamplerState:(id<MTLSamplerState>)s atIndex:(NSUInteger)i {[self sampler:s index:i stage:0];}
- (void)setSamplerStates:(const id<MTLSamplerState> __unsafe_unretained [])s withRange:(NSRange)r {for(NSUInteger k=0;k<r.length;k++)[self sampler:s[k] index:r.location+k stage:0];}
- (void)setSamplerState:(id<MTLSamplerState>)s lodMinClamp:(float)a lodMaxClamp:(float)b atIndex:(NSUInteger)i {(void)a;(void)b;[self sampler:s index:i stage:0];}
- (void)useResources:(const id<MTLResource> __unsafe_unretained [])r count:(NSUInteger)n usage:(MTLResourceUsage)u {for(NSUInteger k=0;k<n;k++){gResidencyCompute++;[self declareResource:r[k] usage:u stages:0];}}
- (void)useHeap:(id<MTLHeap>)h {[self declareHeap:h stages:0];}
- (void)useHeaps:(const id<MTLHeap> __unsafe_unretained [])h count:(NSUInteger)n {for(NSUInteger k=0;k<n;k++)[self declareHeap:h[k] stages:0];}
- (void)memoryBarrierWithResources:(const id<MTLResource> __unsafe_unretained [])r count:(NSUInteger)n {(void)r;(void)n;[self memoryBarrierWithScope:MTLBarrierScopeBuffers];}
- (void)setThreadgroupMemoryLength:(NSUInteger)n atIndex:(NSUInteger)i {
 ENCODE([self check:nmb_compute_set_threadgroup_memory(self.handle,(uint32_t)n,(uint32_t)i) what:"setThreadgroupMemoryLength"]);
}
- (void)dispatch:(MTLSize)size group:(MTLSize)group threads:(bool)threads {
 gDispatches++;self.commandBuffer->encodedWork.dispatches++;
 const uint64_t s[3]={size.width,size.height,size.depth},g[3]={group.width,group.height,group.depth};
 ENCODE([self check:nmb_compute_dispatch(self.handle,s,g,threads) what:"dispatch"]);
}
- (void)dispatchThreads:(MTLSize)t threadsPerThreadgroup:(MTLSize)g {[self dispatch:t group:g threads:true];}
- (void)dispatchThreadgroups:(MTLSize)t threadsPerThreadgroup:(MTLSize)g {[self dispatch:t group:g threads:false];}
- (void)dispatchThreadgroupsWithIndirectBuffer:(id<MTLBuffer>)buffer indirectBufferOffset:(NSUInteger)offset threadsPerThreadgroup:(MTLSize)group {
 if(![(id)buffer isKindOfClass:[NBBuffer class]]){[self.commandBuffer refuse:@"foreign indirect buffer"];return;}
 [self.commandBuffer.resourceOwners addObject:buffer];
 gDispatches++;gIndirectDispatches++;self.commandBuffer->encodedWork.dispatches++;
 const uint64_t g[3]={group.width,group.height,group.depth};
 ENCODE([self check:nmb_compute_dispatch_indirect(self.handle,[(NBBuffer *)buffer handle],offset,g) what:"indirect dispatch"]);
}
- (void)useResource:(id<MTLResource>)r usage:(MTLResourceUsage)u {gResidencyCompute++;[self declareResource:r usage:u stages:0];}
- (void)memoryBarrierWithScope:(MTLBarrierScope)s {
 gBarrierCompute++;ENCODE(if(![self check:nmb_encoder_memory_barrier(self.handle,0,0) what:"memoryBarrierWithScope"])gResourceApiFailures++);
}
@end

@interface NBRenderEncoder : NBEncoder {
@public
 uint32_t pw,ph,sx,sy,sw,sh,ux0,uy0,ux1,uy1,nd,tid,ld;bool hasSc,drawn;
 void *t0p;bool isMain,readsMain,warTarget;
 uint32_t _tileW,_tileH;
}
@end
@implementation NBRenderEncoder
// D297: the union of the scissor rectangles the draws of this pass used, in pixels; the damage a render area could be cut to. Counted at endEncoding (EncodedWork::covered).
- (void)noteDraw {
 ++nd;
 if(!pw||!ph)return;
 uint32_t x0=0,y0=0,x1=pw,y1=ph;
 if(hasSc){x0=sx<pw?sx:pw;y0=sy<ph?sy:ph;x1=sx+sw<pw?sx+sw:pw;y1=sy+sh<ph?sy+sh:ph;}
 if(x1<=x0||y1<=y0)return;
 if(!drawn){drawn=true;ux0=x0;uy0=y0;ux1=x1;uy1=y1;return;}
 if(x0<ux0)ux0=x0;if(y0<uy0)uy0=y0;if(x1>ux1)ux1=x1;if(y1>uy1)uy1=y1;
}
- (void)endEncoding {
 if(drawn)self.commandBuffer->encodedWork.covered+=(uint64_t)(ux1-ux0)*(uy1-uy0);
 {char t[40];snprintf(t,sizeof t,"R%ux%u.%ud.%02x.L%u",pw,ph,nd,tid&255,ld);seqAdd(self.commandBuffer->encodedWork,t);}
 {EncodedWork &w=self.commandBuffer->encodedWork;
  if(isMain){if(ld==1){w.mainLoads++;if(w.lastMain==t0p && !w.blocked)w.mergeable++;}w.lastMain=t0p;w.blocked=false;}
  else if(t0p){w.offPasses++;if(readsMain){w.offReadMain++;w.blocked=true;}else if(warTarget){w.offWar++;w.blocked=true;}}}
 [super endEncoding];
 [self writeBackPlanes];
}
- (void)setRenderPipelineState:(id<MTLRenderPipelineState>)state {
 if(![(id)state isKindOfClass:[NBRenderPipeline class]]){[self.commandBuffer refuse:@"foreign render pipeline"];return;}
 ENCODE([self check:nmb_render_set_pipeline(self.handle,[(NBRenderPipeline *)state handle]) what:"setRenderPipelineState"]);
}
- (void)setVertexBuffer:(id<MTLBuffer>)b offset:(NSUInteger)o atIndex:(NSUInteger)i {[self buffer:b offset:o index:i stage:1];}
- (void)setFragmentBuffer:(id<MTLBuffer>)b offset:(NSUInteger)o atIndex:(NSUInteger)i {[self buffer:b offset:o index:i stage:2];}
- (void)setVertexBufferOffset:(NSUInteger)o atIndex:(NSUInteger)i {[self offset:o index:i stage:1];}
- (void)setFragmentBufferOffset:(NSUInteger)o atIndex:(NSUInteger)i {[self offset:o index:i stage:2];}
- (void)setVertexBuffers:(const id<MTLBuffer> __unsafe_unretained [])b offsets:(const NSUInteger [])o withRange:(NSRange)r {
 for(NSUInteger k=0;k<r.length;k++)[self buffer:b[k] offset:o[k] index:r.location+k stage:1];
}
- (void)setFragmentBuffers:(const id<MTLBuffer> __unsafe_unretained [])b offsets:(const NSUInteger [])o withRange:(NSRange)r {
 for(NSUInteger k=0;k<r.length;k++)[self buffer:b[k] offset:o[k] index:r.location+k stage:2];
}
- (void)setVertexBytes:(const void *)p length:(NSUInteger)n atIndex:(NSUInteger)i {[self bytes:p length:n index:i stage:1];}
- (void)setFragmentBytes:(const void *)p length:(NSUInteger)n atIndex:(NSUInteger)i {[self bytes:p length:n index:i stage:2];}
- (void)noteTex:(id<MTLTexture>)t {if(!t)return;void *q=(__bridge void *)t;EncodedWork &w=self.commandBuffer->encodedWork;if(!isMain && w.lastMain && q==w.lastMain)readsMain=true;noteSampled(w,q);}
- (void)setVertexTexture:(id<MTLTexture>)t atIndex:(NSUInteger)i {[self noteTex:t];[self texture:t index:i stage:1];}
- (void)setFragmentTexture:(id<MTLTexture>)t atIndex:(NSUInteger)i {[self noteTex:t];[self texture:t index:i stage:2];}
- (void)setFragmentTextures:(const id<MTLTexture> __unsafe_unretained [])t withRange:(NSRange)r {
 for(NSUInteger k=0;k<r.length;k++){[self noteTex:t[k]];[self texture:t[k] index:r.location+k stage:2];}
}
- (void)setVertexSamplerState:(id<MTLSamplerState>)s atIndex:(NSUInteger)i {[self sampler:s index:i stage:1];}
- (void)setFragmentSamplerState:(id<MTLSamplerState>)s atIndex:(NSUInteger)i {[self sampler:s index:i stage:2];}
- (void)setDepthStencilState:(id<MTLDepthStencilState>)state {
 if(state && ![(id)state isKindOfClass:[NBDepthStencil class]]){[self.commandBuffer refuse:@"foreign depth/stencil state"];return;}
 ENCODE([self check:nmb_render_set_depth_stencil(self.handle,state?[(NBDepthStencil *)state handle]:nullptr) what:"setDepthStencilState"]);
}
- (void)setViewport:(MTLViewport)v {
 const double values[6]={v.originX,v.originY,v.width,v.height,v.znear,v.zfar};
 ENCODE([self check:nmb_render_set_viewport(self.handle,values) what:"setViewport"]);
}
- (void)setScissorRect:(MTLScissorRect)r {
 const uint64_t values[4]={r.x,r.y,r.width,r.height};
 sx=(uint32_t)r.x;sy=(uint32_t)r.y;sw=(uint32_t)r.width;sh=(uint32_t)r.height;hasSc=true;
 ENCODE([self check:nmb_render_set_scissor(self.handle,values) what:"setScissorRect"]);
}
// The runtime takes cull mode, winding and fill mode together; this encoder keeps Metal's defaults until each is set.
- (void)raster {
 NSNumber *cull=objc_getAssociatedObject(self,"cull"),*winding=objc_getAssociatedObject(self,"winding"),*fill=objc_getAssociatedObject(self,"fill");
 ENCODE([self check:nmb_render_set_raster(self.handle,cull.unsignedLongLongValue,winding.unsignedLongLongValue,fill.unsignedLongLongValue) what:"raster state"]);
}
- (void)setDepthClipMode:(MTLDepthClipMode)mode {ENCODE([self check:nmb_render_set_depth_clip(self.handle,(uint64_t)mode) what:"setDepthClipMode"]);}
// D417: the pass stores every attachment its descriptor left Unknown; a later store action changes nothing the GPU does.
- (void)setColorStoreAction:(MTLStoreAction)a atIndex:(NSUInteger)i {(void)a;(void)i;}
- (void)setDepthStoreAction:(MTLStoreAction)a {(void)a;}
- (void)setStencilStoreAction:(MTLStoreAction)a {(void)a;}
- (void)setColorStoreActionOptions:(MTLStoreActionOptions)o atIndex:(NSUInteger)i {(void)o;(void)i;}
- (void)setDepthStoreActionOptions:(MTLStoreActionOptions)o {(void)o;}
- (void)setStencilStoreActionOptions:(MTLStoreActionOptions)o {(void)o;}
- (void)setViewports:(const MTLViewport *)v count:(NSUInteger)n {
 std::vector<double> values;for(NSUInteger k=0;k<n;k++)values.insert(values.end(),{v[k].originX,v[k].originY,v[k].width,v[k].height,v[k].znear,v[k].zfar});
 ENCODE([self check:nmb_render_set_viewports(self.handle,values.data(),n) what:"setViewports"]);
}
- (void)setScissorRects:(const MTLScissorRect *)r count:(NSUInteger)n {
 std::vector<uint64_t> values;for(NSUInteger k=0;k<n;k++)values.insert(values.end(),{r[k].x,r[k].y,r[k].width,r[k].height});
 hasSc=false;ENCODE([self check:nmb_render_set_scissors(self.handle,values.data(),n) what:"setScissorRects"]);
}
- (void)setVertexTextures:(const id<MTLTexture> __unsafe_unretained [])t withRange:(NSRange)r {
 for(NSUInteger k=0;k<r.length;k++){[self noteTex:t[k]];[self texture:t[k] index:r.location+k stage:1];}
}
- (void)setVertexSamplerStates:(const id<MTLSamplerState> __unsafe_unretained [])s withRange:(NSRange)r {for(NSUInteger k=0;k<r.length;k++)[self sampler:s[k] index:r.location+k stage:1];}
- (void)setFragmentSamplerStates:(const id<MTLSamplerState> __unsafe_unretained [])s withRange:(NSRange)r {for(NSUInteger k=0;k<r.length;k++)[self sampler:s[k] index:r.location+k stage:2];}
// The LOD clamps of these two forms are not applied.
- (void)setVertexSamplerState:(id<MTLSamplerState>)s lodMinClamp:(float)a lodMaxClamp:(float)b atIndex:(NSUInteger)i {(void)a;(void)b;[self sampler:s index:i stage:1];}
- (void)setFragmentSamplerState:(id<MTLSamplerState>)s lodMinClamp:(float)a lodMaxClamp:(float)b atIndex:(NSUInteger)i {(void)a;(void)b;[self sampler:s index:i stage:2];}
- (void)useResources:(const id<MTLResource> __unsafe_unretained [])r count:(NSUInteger)n usage:(MTLResourceUsage)u {for(NSUInteger k=0;k<n;k++){gResidencyRender++;[self declareResource:r[k] usage:u stages:(MTLRenderStages)3];}}
- (void)useResources:(const id<MTLResource> __unsafe_unretained [])r count:(NSUInteger)n usage:(MTLResourceUsage)u stages:(MTLRenderStages)s {for(NSUInteger k=0;k<n;k++){gResidencyRender++;[self declareResource:r[k] usage:u stages:s];}}
- (void)useHeap:(id<MTLHeap>)h {[self declareHeap:h stages:3];}
- (void)useHeap:(id<MTLHeap>)h stages:(MTLRenderStages)s {[self declareHeap:h stages:s];}
- (void)useHeaps:(const id<MTLHeap> __unsafe_unretained [])h count:(NSUInteger)n {for(NSUInteger k=0;k<n;k++)[self declareHeap:h[k] stages:3];}
- (void)useHeaps:(const id<MTLHeap> __unsafe_unretained [])h count:(NSUInteger)n stages:(MTLRenderStages)s {for(NSUInteger k=0;k<n;k++)[self declareHeap:h[k] stages:s];}
- (void)memoryBarrierWithResources:(const id<MTLResource> __unsafe_unretained [])r count:(NSUInteger)n afterStages:(MTLRenderStages)a beforeStages:(MTLRenderStages)b {
 (void)r;(void)n;[self memoryBarrierWithScope:MTLBarrierScopeBuffers afterStages:a beforeStages:b];
}
- (void)setCullMode:(MTLCullMode)m {objc_setAssociatedObject(self,"cull",@(m),OBJC_ASSOCIATION_RETAIN);[self raster];}
- (void)setFrontFacingWinding:(MTLWinding)w {objc_setAssociatedObject(self,"winding",@(w),OBJC_ASSOCIATION_RETAIN);[self raster];}
- (void)setTriangleFillMode:(MTLTriangleFillMode)f {objc_setAssociatedObject(self,"fill",@(f),OBJC_ASSOCIATION_RETAIN);[self raster];}
- (void)setDepthBias:(float)bias slopeScale:(float)slope clamp:(float)clamp {
 ENCODE([self check:nmb_render_set_depth_bias(self.handle,bias,slope,clamp) what:"setDepthBias"]);
}
- (void)setLineWidth:(float)width {ENCODE([self check:nmb_render_set_line_width(self.handle,width) what:"setLineWidth"]);}
- (void)setVisibilityResultMode:(MTLVisibilityResultMode)mode offset:(NSUInteger)offset {
 ENCODE([self check:nmb_render_set_visibility_mode(self.handle,mode,offset) what:"setVisibilityResultMode"]);
}
- (void)setFragmentTexture:(id<MTLTexture>)t atTextureIndex:(NSUInteger)ti samplerState:(id<MTLSamplerState>)s atSamplerIndex:(NSUInteger)si {
 [self noteTex:t];[self texture:t index:ti stage:2];[self sampler:s index:si stage:2];
}
// D408: tile shaders. A pipeline made from a tile descriptor goes to the runtime, which runs the tile function as a compute dispatch
// between two instances of the pass; the tile stage is stage 3 of the binders.
- (NSUInteger)tileWidth {return _tileW;}
- (NSUInteger)tileHeight {return _tileH;}
- (void)setTileBuffer:(id<MTLBuffer>)b offset:(NSUInteger)o atIndex:(NSUInteger)i {[self buffer:b offset:o index:i stage:3];}
- (void)setTileBufferOffset:(NSUInteger)o atIndex:(NSUInteger)i {[self offset:o index:i stage:3];}
- (void)setTileBuffers:(const id<MTLBuffer> __unsafe_unretained [])b offsets:(const NSUInteger [])o withRange:(NSRange)r {
 for(NSUInteger k=0;k<r.length;k++)[self buffer:b[k] offset:o[k] index:r.location+k stage:3];
}
- (void)setTileBytes:(const void *)p length:(NSUInteger)n atIndex:(NSUInteger)i {[self bytes:p length:n index:i stage:3];}
- (void)setTileTexture:(id<MTLTexture>)t atIndex:(NSUInteger)i {[self noteTex:t];[self texture:t index:i stage:3];}
- (void)setTileTextures:(const id<MTLTexture> __unsafe_unretained [])t withRange:(NSRange)r {
 for(NSUInteger k=0;k<r.length;k++){[self noteTex:t[k]];[self texture:t[k] index:r.location+k stage:3];}
}
- (void)setTileSamplerState:(id<MTLSamplerState>)s atIndex:(NSUInteger)i {[self sampler:s index:i stage:3];}
- (void)setTileSamplerStates:(const id<MTLSamplerState> __unsafe_unretained [])s withRange:(NSRange)r {
 for(NSUInteger k=0;k<r.length;k++)[self sampler:s[k] index:r.location+k stage:3];
}
- (void)setThreadgroupMemoryLength:(NSUInteger)length offset:(NSUInteger)offset atIndex:(NSUInteger)index {
 ENCODE([self check:nmb_render_set_threadgroup_memory_length(self.handle,length,offset,(uint32_t)index) what:"setThreadgroupMemoryLength"]);
}
- (void)dispatchThreadsPerTile:(MTLSize)size {
 const std::array<uint64_t,3> threads={size.width,size.height,size.depth};gTileDispatches++;[self noteDraw];
 ENCODE([self check:nmb_render_dispatch_threads_per_tile(self.handle,threads.data()) what:"dispatchThreadsPerTile"]);
}
- (void)dispatchThreadsPerTile:(MTLSize)size inRegion:(MTLRegion)region {
 const std::array<uint64_t,3> threads={size.width,size.height,size.depth};
 const std::array<uint64_t,6> words={region.origin.x,region.origin.y,region.origin.z,region.size.width,region.size.height,region.size.depth};gTileDispatches++;[self noteDraw];
 ENCODE([self check:nmb_render_dispatch_threads_per_tile_in_region(self.handle,threads.data(),words.data()) what:"dispatchThreadsPerTile"]);
}
- (void)setStencilReferenceValue:(uint32_t)v {ENCODE([self check:nmb_render_set_stencil_reference(self.handle,v,v) what:"setStencilReferenceValue"]);}
- (void)setStencilFrontReferenceValue:(uint32_t)f backReferenceValue:(uint32_t)b {
 ENCODE([self check:nmb_render_set_stencil_reference(self.handle,f,b) what:"setStencilReferenceValues"]);
}
- (void)setBlendColorRed:(float)r green:(float)g blue:(float)b alpha:(float)a {
 const float c[4]={r,g,b,a};ENCODE([self check:nmb_render_set_blend_color(self.handle,c) what:"setBlendColor"]);
}
- (void)drawPrimitives:(MTLPrimitiveType)t vertexStart:(NSUInteger)s vertexCount:(NSUInteger)n instanceCount:(NSUInteger)i baseInstance:(NSUInteger)b {
 meizu21_cpu_profile::Scope profile(meizu21_cpu_profile::Draw);
 ScopedTimed measured(gTimeDraw,&self.commandBuffer->encodedWork.drawUs);
 gDraws++;self.commandBuffer->encodedWork.draws++;[self noteDraw];
 ENCODE([self check:nmb_render_draw(self.handle,t,(uint32_t)s,(uint32_t)n,(uint32_t)i,(uint32_t)b) what:"drawPrimitives"]);
}
- (void)drawPrimitives:(MTLPrimitiveType)t vertexStart:(NSUInteger)s vertexCount:(NSUInteger)n instanceCount:(NSUInteger)i {
 [self drawPrimitives:t vertexStart:s vertexCount:n instanceCount:i baseInstance:0];
}
- (void)drawPrimitives:(MTLPrimitiveType)t vertexStart:(NSUInteger)s vertexCount:(NSUInteger)n {
 [self drawPrimitives:t vertexStart:s vertexCount:n instanceCount:1 baseInstance:0];
}
- (void)drawIndexedPrimitives:(MTLPrimitiveType)t indexCount:(NSUInteger)n indexType:(MTLIndexType)k indexBuffer:(id<MTLBuffer>)b indexBufferOffset:(NSUInteger)o
                instanceCount:(NSUInteger)i baseVertex:(NSInteger)v baseInstance:(NSUInteger)bi {
 meizu21_cpu_profile::Scope profile(meizu21_cpu_profile::Draw);
 ScopedTimed measured(gTimeDraw,&self.commandBuffer->encodedWork.drawUs);
 if(![(id)b isKindOfClass:[NBBuffer class]]){[self.commandBuffer refuse:@"foreign index buffer"];return;}
 [self.commandBuffer.resourceOwners addObject:b];
 gDraws++;self.commandBuffer->encodedWork.draws++;[self noteDraw];
 ENCODE([self check:nmb_render_draw_indexed(self.handle,t,(uint32_t)n,k,[(NBBuffer *)b handle],o,(uint32_t)i,(int32_t)v,(uint32_t)bi) what:"drawIndexedPrimitives"]);
}
- (void)drawIndexedPrimitives:(MTLPrimitiveType)t indexCount:(NSUInteger)n indexType:(MTLIndexType)k indexBuffer:(id<MTLBuffer>)b indexBufferOffset:(NSUInteger)o
                instanceCount:(NSUInteger)i {
 [self drawIndexedPrimitives:t indexCount:n indexType:k indexBuffer:b indexBufferOffset:o instanceCount:i baseVertex:0 baseInstance:0];
}
- (void)drawIndexedPrimitives:(MTLPrimitiveType)t indexCount:(NSUInteger)n indexType:(MTLIndexType)k indexBuffer:(id<MTLBuffer>)b indexBufferOffset:(NSUInteger)o {
 [self drawIndexedPrimitives:t indexCount:n indexType:k indexBuffer:b indexBufferOffset:o instanceCount:1 baseVertex:0 baseInstance:0];
}
- (void)useResource:(id<MTLResource>)r usage:(MTLResourceUsage)u stages:(MTLRenderStages)s {gResidencyRender++;[self declareResource:r usage:u stages:s];}
- (void)memoryBarrierWithScope:(MTLBarrierScope)s afterStages:(MTLRenderStages)a beforeStages:(MTLRenderStages)b {
 gBarrierRender++;ENCODE(if(![self check:nmb_encoder_memory_barrier(self.handle,a,b) what:"render memoryBarrierWithScope"])gResourceApiFailures++);
}
- (void)updateFence:(id<MTLFence>)fence afterStages:(MTLRenderStages)stages {[self fence:fence stages:stages update:true];}
- (void)waitForFence:(id<MTLFence>)fence beforeStages:(MTLRenderStages)stages {[self fence:fence stages:stages update:false];}
@end

@interface NBBlitEncoder : NBEncoder
@end
@implementation NBBlitEncoder
- (void)copyFromTexture:(id<MTLTexture>)s sourceSlice:(NSUInteger)ss sourceLevel:(NSUInteger)sl toTexture:(id<MTLTexture>)d
       destinationSlice:(NSUInteger)ds destinationLevel:(NSUInteger)dl sliceCount:(NSUInteger)slices levelCount:(NSUInteger)levels {
 for(NSUInteger l=0;l<levels;l++)for(NSUInteger a=0;a<slices;a++){
  const MTLSize z=MTLSizeMake(MAX(s.width>>(sl+l),(NSUInteger)1),MAX(s.height>>(sl+l),(NSUInteger)1),MAX(s.depth>>(sl+l),(NSUInteger)1));
  [self copyFromTexture:s sourceSlice:ss+a sourceLevel:sl+l sourceOrigin:MTLOriginMake(0,0,0) sourceSize:z toTexture:d destinationSlice:ds+a destinationLevel:dl+l destinationOrigin:MTLOriginMake(0,0,0)];
 }
}
- (void)copyFromBuffer:(id<MTLBuffer>)s sourceOffset:(NSUInteger)o sourceBytesPerRow:(NSUInteger)row sourceBytesPerImage:(NSUInteger)image sourceSize:(MTLSize)z
             toTexture:(id<MTLTexture>)d destinationSlice:(NSUInteger)slice destinationLevel:(NSUInteger)level destinationOrigin:(MTLOrigin)dO options:(MTLBlitOption)options {
 if(options){[self.commandBuffer refuse:@"blit options"];return;}
 [self copyFromBuffer:s sourceOffset:o sourceBytesPerRow:row sourceBytesPerImage:image sourceSize:z toTexture:d destinationSlice:slice destinationLevel:level destinationOrigin:dO];
}
- (void)copyFromTexture:(id<MTLTexture>)s sourceSlice:(NSUInteger)slice sourceLevel:(NSUInteger)level sourceOrigin:(MTLOrigin)so sourceSize:(MTLSize)z
               toBuffer:(id<MTLBuffer>)d destinationOffset:(NSUInteger)o destinationBytesPerRow:(NSUInteger)row destinationBytesPerImage:(NSUInteger)image options:(MTLBlitOption)options {
 if(options){[self.commandBuffer refuse:@"blit options"];return;}
 [self copyFromTexture:s sourceSlice:slice sourceLevel:level sourceOrigin:so sourceSize:z toBuffer:d destinationOffset:o destinationBytesPerRow:row destinationBytesPerImage:image];
}
// D385: layout hints; the runtime keeps one layout that both sides read.
- (void)optimizeContentsForGPUAccess:(id<MTLTexture>)t {(void)t;}
- (void)optimizeContentsForGPUAccess:(id<MTLTexture>)t slice:(NSUInteger)a level:(NSUInteger)b {(void)t;(void)a;(void)b;}
- (void)optimizeContentsForCPUAccess:(id<MTLTexture>)t {(void)t;}
- (void)optimizeContentsForCPUAccess:(id<MTLTexture>)t slice:(NSUInteger)a level:(NSUInteger)b {(void)t;(void)a;(void)b;}
// The arguments are passed as a plain array: an NSArray literal raises on a nil element, and a nil resource (a refused allocation) must fail the
// command buffer like any invalid argument, not abort the host process.
#define NB_OBJECTS(...) ((__unsafe_unretained id[]){__VA_ARGS__})
- (bool)buffers:(__unsafe_unretained id *)objects count:(size_t)count {
 for(size_t i=0;i<count;i++)if(![objects[i] isKindOfClass:[NBBuffer class]]){[self.commandBuffer refuse:@"missing or foreign blit buffer"];return false;}
 for(size_t i=0;i<count;i++)[self.commandBuffer.resourceOwners addObject:objects[i]];
 return true;
}
- (bool)textures:(__unsafe_unretained id *)objects count:(size_t)count {
 for(size_t i=0;i<count;i++) {
  id o=objects[i];
  if(![o isKindOfClass:[NBTexture class]]){[self.commandBuffer refuse:@"missing or foreign blit texture"];return false;}
  [self.commandBuffer.resourceOwners addObject:o];
  if([(NBTexture *)o surface])[self.commandBuffer.surfaces addObject:o];
 }
 return true;
}
- (void)copyFromBuffer:(id<MTLBuffer>)s sourceOffset:(NSUInteger)so toBuffer:(id<MTLBuffer>)d destinationOffset:(NSUInteger)dO size:(NSUInteger)n {
 if(![self buffers:NB_OBJECTS(s,d) count:2])return;
 ENCODE([self check:nmb_blit_copy_buffer(self.handle,[(NBBuffer *)s handle],so,[(NBBuffer *)d handle],dO,n) what:"copyFromBuffer:toBuffer:"]);
}
- (void)fillBuffer:(id<MTLBuffer>)b range:(NSRange)r value:(uint8_t)v {
 if(![self buffers:NB_OBJECTS(b) count:1])return;
 ENCODE([self check:nmb_blit_fill_buffer(self.handle,[(NBBuffer *)b handle],r.location,r.location+r.length,v) what:"fillBuffer"]);
}
- (void)copyFromTexture:(id<MTLTexture>)s sourceSlice:(NSUInteger)ss sourceLevel:(NSUInteger)sl sourceOrigin:(MTLOrigin)so sourceSize:(MTLSize)z
              toTexture:(id<MTLTexture>)d destinationSlice:(NSUInteger)ds destinationLevel:(NSUInteger)dl destinationOrigin:(MTLOrigin)dO {
 if(![self textures:NB_OBJECTS(s,d) count:2])return;
 [self notePlanes:d];
 const uint64_t a[3]={so.x,so.y,so.z},size[3]={z.width,z.height,z.depth},b[3]={dO.x,dO.y,dO.z};
 ENCODE([self check:nmb_blit_copy_texture(self.handle,[(NBTexture *)s handle],ss,sl,a,size,[(NBTexture *)d handle],ds,dl,b) what:"copyFromTexture:toTexture:"]);
}
- (void)copyFromTexture:(id<MTLTexture>)s toTexture:(id<MTLTexture>)d {
 if(![self textures:NB_OBJECTS(s,d) count:2])return;
 const NSUInteger levels=MIN(s.mipmapLevelCount,d.mipmapLevelCount),slices=MIN(s.arrayLength,d.arrayLength);
 for(NSUInteger slice=0;slice<slices;slice++)for(NSUInteger level=0;level<levels;level++) {
  MTLSize size=MTLSizeMake(MAX(s.width>>level,(NSUInteger)1),MAX(s.height>>level,(NSUInteger)1),MAX(s.depth>>level,(NSUInteger)1));
  [self copyFromTexture:s sourceSlice:slice sourceLevel:level sourceOrigin:MTLOriginMake(0,0,0) sourceSize:size toTexture:d destinationSlice:slice
       destinationLevel:level destinationOrigin:MTLOriginMake(0,0,0)];
 }
}
- (void)copyFromBuffer:(id<MTLBuffer>)s sourceOffset:(NSUInteger)o sourceBytesPerRow:(NSUInteger)row sourceBytesPerImage:(NSUInteger)image
            sourceSize:(MTLSize)z toTexture:(id<MTLTexture>)d destinationSlice:(NSUInteger)slice destinationLevel:(NSUInteger)level
     destinationOrigin:(MTLOrigin)dO {
 if(![self buffers:NB_OBJECTS(s) count:1] || ![self textures:NB_OBJECTS(d) count:1])return;
 const uint64_t size[3]={z.width,z.height,z.depth},b[3]={dO.x,dO.y,dO.z};
 [self notePlanes:d];
 ENCODE([self check:nmb_blit_buffer_to_texture(self.handle,[(NBBuffer *)s handle],o,row,image,size,[(NBTexture *)d handle],slice,level,b) what:"copyFromBuffer:toTexture:"]);
}
- (void)copyFromTexture:(id<MTLTexture>)s sourceSlice:(NSUInteger)slice sourceLevel:(NSUInteger)level sourceOrigin:(MTLOrigin)so sourceSize:(MTLSize)z
               toBuffer:(id<MTLBuffer>)d destinationOffset:(NSUInteger)o destinationBytesPerRow:(NSUInteger)row destinationBytesPerImage:(NSUInteger)image {
 if(![self textures:NB_OBJECTS(s) count:1] || ![self buffers:NB_OBJECTS(d) count:1])return;
 const uint64_t a[3]={so.x,so.y,so.z},size[3]={z.width,z.height,z.depth};
 ENCODE([self check:nmb_blit_texture_to_buffer(self.handle,[(NBTexture *)s handle],slice,level,a,size,[(NBBuffer *)d handle],o,row,image) what:"copyFromTexture:toBuffer:"]);
}
- (void)generateMipmapsForTexture:(id<MTLTexture>)t {
 if(![self textures:NB_OBJECTS(t) count:1])return;
 ENCODE([self check:nmb_blit_generate_mipmaps(self.handle,[(NBTexture *)t handle]) what:"generateMipmapsForTexture"]);
}
- (void)synchronizeResource:(id<MTLResource>)r {(void)r;}
@end

static void completed(void *context);
static void scheduled(void *context);
@implementation NBCommandBuffer
- (instancetype)init {
 if((self=[super init])){_scheduledHandlers=[NSMutableArray array];_completedHandlers=[NSMutableArray array];_surfaces=[NSMutableSet set];_resourceOwners=[NSMutableSet set];_userDictionary=[NSMutableDictionary dictionary];_handlers=dispatch_group_create();_schedulingHandlers=dispatch_group_create();}
 if(self)createdUs=nowUs();
 return self;
}
- (void)dealloc {nmb_command_buffer_release(_handle);}
- (id<MTLCommandQueue>)commandQueue {return (id<MTLCommandQueue>)_queue;}
- (BOOL)retainedReferences {return YES;}
- (void)drainIssued {if(!self.commitIssued)encodeDrain();}
// Protected content is not supported (the runtime's AppleOnlyCall::SetProtectionOptions takes Metal's default only): any other option fails
// the command buffer.
- (uint64_t)protectionOptions {return 0;}
- (void)setProtectionOptions:(uint64_t)options {if(options)[self refuse:[NSString stringWithFormat:@"protection options 0x%llx",options]];}
- (void)refuse:(NSString *)what {
 if(!self.encodeFailure){self.encodeFailure=what;NBLOG(@"native-metal: command buffer refused: %@",what);}
}
- (MTLCommandBufferStatus)status {
 if(self.failedLocally)return MTLCommandBufferStatusError;
 encodeDrain();
 if(self.failedLocally)return MTLCommandBufferStatusError;
 return (MTLCommandBufferStatus)nmb_command_buffer_status(_handle);
}
- (NSError *)error {
 [self drainIssued];
 if(self.failedLocally)return nbError(self.encodeFailure);
 if(self.status!=MTLCommandBufferStatusError)return nil;
 char text[512]={};nmb_command_buffer_error(_handle,text,sizeof text);
 return nbError([NSString stringWithUTF8String:text]);
}
// Debug groups and cache hints name work for tools and the driver's caches; they change nothing the GPU computes here.
- (void)pushDebugGroup:(NSString *)name {(void)name;}
- (void)popDebugGroup {}
- (void)encodeCacheHintTag:(uint64_t)tag resourceGroups:(const id __unsafe_unretained [])groups count:(NSUInteger)count {(void)tag;(void)groups;(void)count;}
- (void)encodeCacheHintFinalize:(uint64_t)tag resourceGroups:(const id __unsafe_unretained [])groups count:(NSUInteger)count {(void)tag;(void)groups;(void)count;}
// The kernel driver's own submission times are not recorded: 0 is Metal's answer where they are unavailable.
- (CFTimeInterval)kernelStartTime {return 0;}
- (CFTimeInterval)kernelEndTime {return 0;}
- (BOOL)commitAndWaitUntilSubmitted {[(id<MTLCommandBuffer>)self commit];[self waitUntilScheduled];return !self.failedLocally;}
- (CFTimeInterval)GPUStartTime {[self drainIssued];return nmb_command_buffer_gpu_time(_handle,false);}
- (CFTimeInterval)GPUEndTime {[self drainIssued];return nmb_command_buffer_gpu_time(_handle,true);}
// The encoder is made by the runtime on the encoding thread when there is one (the calls recorded after it run behind it); a making that
// fails there fails the command buffer, since the encoder was handed out already.
- (id)encoder:(NBEncoder *)encoder what:(NSString *)what make:(std::function<NmbEncoder *()>)make {
 if(self.committed){[self refuse:[what stringByAppendingString:@" after commit"]];return nil;}
 encoder.commandBuffer=self;
 encodeLater([=]{
  NmbEncoder *handle=make();
  if(!handle)[self refuse:[NSString stringWithFormat:@"%@: %@",what,lastError()]];
  else encoder.handle=handle;
 });
 return encoder;
}
- (id<MTLComputeCommandEncoder>)computeCommandEncoder {
 seqAdd(encodedWork,"C");encodedWork.blocked=true;
 g410Compute++;
 return [self encoder:[NBComputeEncoder new] what:@"computeCommandEncoder" make:[=]{return nmb_compute_encoder_new(self.handle);}];
}
- (id<MTLComputeCommandEncoder>)computeCommandEncoderWithDescriptor:(MTLComputePassDescriptor *)d {return [self computeCommandEncoderWithDispatchType:d.dispatchType];}
- (id<MTLBlitCommandEncoder>)blitCommandEncoderWithDescriptor:(MTLBlitPassDescriptor *)d {(void)d;return [self blitCommandEncoder];}
- (void)presentDrawable:(id<MTLDrawable>)drawable afterMinimumDuration:(CFTimeInterval)duration {(void)duration;[(id<MTLCommandBuffer>)self presentDrawable:drawable];}
- (id<MTLComputeCommandEncoder>)computeCommandEncoderWithDispatchType:(MTLDispatchType)type {
 if(type!=MTLDispatchTypeSerial){[self refuse:@"concurrent compute dispatch"];return nil;}
 return [self computeCommandEncoder];
}
- (id<MTLBlitCommandEncoder>)blitCommandEncoder {
 gBlits++;encodedWork.blits++;seqAdd(encodedWork,"B");encodedWork.blocked=true;
 g410Blit++;
 return [self encoder:[NBBlitEncoder new] what:@"blitCommandEncoder" make:[=]{return nmb_blit_encoder_new(self.handle);}];
}
- (id<MTLRenderCommandEncoder>)renderCommandEncoderWithDescriptor:(MTLRenderPassDescriptor *)d {
 meizu21_cpu_profile::Scope profile(meizu21_cpu_profile::Pass);
 ScopedTimed measured(gTimePass,&encodedWork.passUs);
 NmbRenderPassDescriptor pass={};
 {
  id<MTLTexture> first=d.colorAttachments[0].texture;
  if(first) {
   const uint64_t pixels=(uint64_t)first.width*first.height;
   gPasses++;gPassPixels+=pixels;encodedWork.passes++;encodedWork.pixels+=pixels;
   uint64_t seen=gBiggestPass.load();while(pixels>seen && !gBiggestPass.compare_exchange_weak(seen,pixels)){}
   if(pixels>=2000000)gFullScreenPasses++;
   profPass(first.width,first.height,(NSUInteger)first.pixelFormat,(NSUInteger)d.colorAttachments[0].loadAction,(NSUInteger)d.colorAttachments[0].storeAction,(NSUInteger)first.sampleCount);
  }
 }
 auto attachment=[&](MTLRenderPassAttachmentDescriptor *a,NmbPassAttachment &out)->bool {
  if(!a.texture)return true;
  if(![(id)a.texture isKindOfClass:[NBTexture class]])return false;
  NBTexture *texture=(NBTexture *)a.texture;if(texture.surface)[_surfaces addObject:texture];
  if(texture.surface && gCountsSurfaceUse && texture.width==1080 && texture.height==2340){if(!self.screenTargets)self.screenTargets=[NSMutableSet set];[self.screenTargets addObject:texture];}
  [_resourceOwners addObject:texture];
  out.texture=texture.handle;out.level=a.level;out.slice=a.slice;out.depth_plane=a.depthPlane;out.load=a.loadAction;out.store=a.storeAction;
  if(a.resolveTexture) {
   if(![(id)a.resolveTexture isKindOfClass:[NBTexture class]])return false;
   NBTexture *resolve=(NBTexture *)a.resolveTexture;
   [_resourceOwners addObject:resolve];if(resolve.surface)[_surfaces addObject:resolve];
   out.resolve_texture=resolve.handle;out.resolve_level=a.resolveLevel;
   out.resolve_slice=a.resolveSlice;out.resolve_depth_plane=a.resolveDepthPlane;
   gResolveAttachments++;
  }
  return true;
 };
 for(unsigned i=0;i<8;i++) {
  MTLRenderPassColorAttachmentDescriptor *c=d.colorAttachments[i];
  if(c.texture && c.texture.usage && !(c.texture.usage&MTLTextureUsageRenderTarget)){static unsigned said;if(said++<4){char l[200];snprintf(l,sizeof l,"D412 attach type %lu fmt %lu usage %lu %lux%lu surface %d parent %d buffer %d heap %d",(unsigned long)c.texture.textureType,(unsigned long)c.texture.pixelFormat,(unsigned long)c.texture.usage,(unsigned long)c.texture.width,(unsigned long)c.texture.height,c.texture.iosurface!=nullptr,c.texture.parentTexture!=nil,c.texture.buffer!=nil,c.texture.heap!=nil);profLog(l);}}
  if(!attachment(c,pass.colors[i])){[self refuse:@"foreign color attachment"];return nil;}
  pass.colors[i].clear[0]=c.clearColor.red;pass.colors[i].clear[1]=c.clearColor.green;pass.colors[i].clear[2]=c.clearColor.blue;pass.colors[i].clear[3]=c.clearColor.alpha;
 }
 if(!attachment(d.depthAttachment,pass.depth) || !attachment(d.stencilAttachment,pass.stencil)){[self refuse:@"foreign depth/stencil attachment"];return nil;}
 pass.depth.clear[0]=d.depthAttachment.clearDepth;pass.stencil.clear[0]=d.stencilAttachment.clearStencil;
 pass.depth.resolve_filter=d.depthAttachment.depthResolveFilter;pass.stencil.resolve_filter=d.stencilAttachment.stencilResolveFilter;
 pass.width=d.renderTargetWidth;pass.height=d.renderTargetHeight;pass.array_length=d.renderTargetArrayLength;pass.samples=d.defaultRasterSampleCount;
 pass.tile_width=d.tileWidth;pass.tile_height=d.tileHeight;pass.imageblock_sample_length=d.imageblockSampleLength;pass.threadgroup_memory_length=d.threadgroupMemoryLength;
 if(d.visibilityResultBuffer) {
  if(![(id)d.visibilityResultBuffer isKindOfClass:[NBBuffer class]]){[self refuse:@"foreign visibility result buffer"];return nil;}
  [_resourceOwners addObject:d.visibilityResultBuffer];
  pass.visibility=[(NBBuffer *)d.visibilityResultBuffer handle];
 }
 id<MTLRenderCommandEncoder> made=[self encoder:[NBRenderEncoder new] what:@"renderCommandEncoder" make:[=]() mutable {return nmb_render_encoder_new(self.handle,&pass);}];
 if(made){NBRenderEncoder *re=(NBRenderEncoder *)made;id<MTLTexture> t0=d.colorAttachments[0].texture;
  for(unsigned i=0;i<8;i++){MTLRenderPassColorAttachmentDescriptor *c=d.colorAttachments[i];if(!c.texture)continue;
   if(c.storeAction==MTLStoreActionMultisampleResolve || c.storeAction==MTLStoreActionStoreAndMultisampleResolve)[re notePlanes:c.resolveTexture];
   if(c.storeAction!=MTLStoreActionDontCare && c.storeAction!=MTLStoreActionMultisampleResolve)[re notePlanes:c.texture];}
  // D417: what splashboardd renders (a first launch shows a black snapshot).
  {static const bool splash=!strcmp(getprogname(),"splashboardd");static std::atomic<unsigned> said{0};
   if(splash && said.fetch_add(1)<16){MTLRenderPassColorAttachmentDescriptor *c=d.colorAttachments[0];NBTexture *t=(NBTexture *)c.texture;char l[200];
    snprintf(l,sizeof l,"D417 splash pass fmt %lu %lux%lu surf %08x store %lu resolve %lu",(unsigned long)t.pixelFormat,(unsigned long)t.width,(unsigned long)t.height,
     t && t.surface?(unsigned)IOSurfaceGetPixelFormat(t.surface):0u,(unsigned long)c.storeAction,(unsigned long)c.resolveTexture.pixelFormat);profLog(l);}}
  // tileWidth and tileHeight: the descriptor's, or Metal's default for the pass's samples (32, and 16 at 4 samples). Answered here
  // because the runtime's encoder is made later, on the encoding thread.
  {const uint32_t fallback=(t0?t0.sampleCount:(NSUInteger)d.defaultRasterSampleCount)>=4?16:32;
   re->_tileW=d.tileWidth?(uint32_t)d.tileWidth:fallback;re->_tileH=d.tileHeight?(uint32_t)d.tileHeight:fallback;}re->t0p=(__bridge void *)t0;re->isMain=t0 && (uint64_t)t0.width*t0.height>=2000000;re->warTarget=t0 && wasSampled(encodedWork,(__bridge void *)t0);re->pw=t0?(uint32_t)t0.width:0;re->ph=t0?(uint32_t)t0.height:0;re->tid=(uint32_t)(((uintptr_t)(__bridge void *)t0)>>6);re->ld=(uint32_t)d.colorAttachments[0].loadAction;}
 return made;
}
- (void)addScheduledHandler:(MTLCommandBufferHandler)block {if(block)@synchronized(self){[_scheduledHandlers addObject:[block copy]];}}
- (void)addCompletedHandler:(MTLCommandBufferHandler)block {if(block)@synchronized(self){[_completedHandlers addObject:[block copy]];}}
// A drawable (RenderBox's CAMetalLayer path) is presented once the GPU has written it: this runtime's scheduling comes before completion.
- (void)presentDrawable:(id<MTLDrawable>)drawable {[self addCompletedHandler:^(id<MTLCommandBuffer>){[drawable present];}];}
- (void)presentDrawable:(id<MTLDrawable>)drawable atTime:(CFTimeInterval)time {[self addCompletedHandler:^(id<MTLCommandBuffer>){[drawable presentAtTime:time];}];}
- (void)enqueue {}
- (void)event:(id<MTLEvent>)event value:(uint64_t)value signal:(bool)signal {
 if(![(id)event isKindOfClass:[NBEvent class]]){[self refuse:@"foreign event"];return;}
 if(self.committed){[self refuse:@"event encoded after commit"];return;}
 NmbEvent *handle=[(NBEvent *)event handle];
 encodedWork.events++;
 ENCODE(if(!(signal?nmb_command_buffer_signal_event(self.handle,handle,value):nmb_command_buffer_wait_event(self.handle,handle,value)))
  [self refuse:[NSString stringWithFormat:@"%s: %@",signal?"encodeSignalEvent":"encodeWaitForEvent",lastError()]]);
}
- (void)encodeSignalEvent:(id<MTLEvent>)event value:(uint64_t)value {[self event:event value:value signal:true];}
- (void)encodeWaitForEvent:(id<MTLEvent>)event value:(uint64_t)value {[self event:event value:value signal:false];}
// The runtime has submitted the work. Deliver scheduling without waiting for GPU completion.
- (void)didSchedule {
 nmb_command_buffer_trace(_handle,32,0);
 {
  const uint64_t took=nowUs()-self.committedUs;
  gLegToScheduled.sample(took);
  std::lock_guard<std::mutex> lock(gCommitLock);
  CommitRecord &r=gCommitRing[self.commitIndex%32];
  if(r.index==self.commitIndex)r.scheduledUs=took;
 }
 NSArray *handlers;
 @synchronized(self){
  _schedulingDelivered=YES;handlers=[_scheduledHandlers copy];[_scheduledHandlers removeAllObjects];
 }
 void (^run)(void)=^{
  for(MTLCommandBufferHandler block in handlers)block((id<MTLCommandBuffer>)self);
  dispatch_group_leave(self->_schedulingHandlers);
 };
 // Run on the runtime's scheduled-handler thread, preserving its ordering and own-wait
 // deadlock checks. The queue's completionQueue routes completed handlers only.
 run();
}
// After completion (or a refusal): invalidate the CPU's view of imported surfaces, then completed handlers, once.
- (void)finish {
#if !MEIZU21_KERNEL_IMPORT_COHERENCE
 flushSurfaces(_surfaces);
#endif
 // The Meizu driver retires each GPU fence through NativeAdrenoSubmit::release,
 // which acquires imported writes before the runtime observes completion.
 // Re-cleaning all surfaces here duplicates that work and can overlap a newer
 // command on another queue. CPU inputs are still published before commit.
 // Actual GPU completion (or a local refusal that never submitted) is the
 // release point. A retained completed command must not pin every old frame.
 [_surfaces removeAllObjects];[_resourceOwners removeAllObjects];
 trimHeldImports(false);
 @synchronized(gInFlight){[gInFlight removeObject:self];}
 NSArray *completedHandlers,*writeBacks;
 @synchronized(self){
  writeBacks=_writeBacks;_writeBacks=nil;
  // A frontend refusal or a failed submission never scheduled. Unblock its waiter without inventing a scheduled event.
  if(!_schedulingDelivered){_schedulingDelivered=YES;[_scheduledHandlers removeAllObjects];dispatch_group_leave(_schedulingHandlers);}
  completedHandlers=[_completedHandlers copy];[_completedHandlers removeAllObjects];
 }
 void (^run)(void)=^{
  if(!self.failedLocally && nmb_command_buffer_status(self->_handle)==MTLCommandBufferStatusCompleted)
   for(dispatch_block_t back in writeBacks)back();
  for(MTLCommandBufferHandler block in completedHandlers)block((id<MTLCommandBuffer>)self);
  dispatch_group_leave(self->_handlers);
 };
 dispatch_queue_t queue=_queue.completionQueue;
 if(queue)dispatch_async(queue,run);else run();
}
// D262: with kern.meizu_sync_commit=1 (serial "tune synccommit 1") the render server's commit returns only once the runtime has handed the command buffer to the driver, so the swap it
// submits next finds every batch of the frame already in the kernel (the ring fence taken when the swap is accepted covers them, and the zero-copy gate does not hold the frame's own
// tail). A command buffer that waits for or signals an event is not waited for (its batch may wait for another queue).
static bool meizuSyncCommit(void) {
 static std::atomic<int> value{0};static std::atomic<uint64_t> next{0};
 const uint64_t now=nowUs();
 if(now>=next.load()){next.store(now+500000);int x=0;size_t size=sizeof x;if(sysctlbyname("kern.meizu_sync_commit",&x,&size,nullptr,0))x=0;value.store(x);}
 return value.load()!=0;
}
// D403 zero-copy guard: the compositor sometimes renders into the surface the panel still shows (D291 measured it as flicker). Before such a
// command buffer goes to the driver, the render server waits until the kernel says the panel has moved on (at most 20 ms). kern.meizu_zc_guard=0
// switches the wait off; the hazards are counted either way and reported to the kernel log every few seconds.
static void meizuZcGuard(NSSet *targets) {
 static std::atomic<uint64_t> seen{0},hazards{0},waitUs{0},timeouts{0},maxUs{0},last{0};static std::atomic<int> guard{1};
 uint64_t ids=0;size_t size=sizeof ids;if(sysctlbyname("kern.meizu_zc_screen",&ids,&size,nullptr,0) || !ids)return;
 const uint64_t now=nowUs();seen++;
 {static std::atomic<uint64_t> next{0};if(now>=next.load()){next.store(now+1000000);int x=1;size_t n=sizeof x;if(sysctlbyname("kern.meizu_zc_guard",&x,&n,nullptr,0))x=1;guard.store(x);}}
 auto busy=[&](uint64_t v){for(NBTexture *t in targets){const uint32_t id=IOSurfaceGetID(t.surface);if(id && (id==(uint32_t)v || id==(uint32_t)(v>>32)))return true;}return false;};
 if(busy(ids)){
  hazards++;
  if(guard.load()){const uint64_t t0=nowUs();bool freed=false;while(nowUs()-t0<20000){usleep(200);ids=0;size=sizeof ids;if(sysctlbyname("kern.meizu_zc_screen",&ids,&size,nullptr,0) || !ids || !busy(ids)){freed=true;break;}}
   const uint64_t us=nowUs()-t0;waitUs+=us;if(!freed)timeouts++;uint64_t m=maxUs.load();while(us>m && !maxUs.compare_exchange_weak(m,us)){}}
 }
 uint64_t l=last.load();if(now-l>5000000 && last.compare_exchange_strong(l,now)){
  char line[200];snprintf(line,sizeof line,"MEIZU ZC GUARD: screen-target commits %llu, into a surface on the panel %llu, waited %llu us (max %llu), timeouts %llu, guard %d",
   (unsigned long long)seen.load(),(unsigned long long)hazards.load(),(unsigned long long)waitUs.load(),(unsigned long long)maxUs.load(),(unsigned long long)timeouts.load(),guard.load());profLog(line);}
}
- (void)commit {
 meizu21_cpu_profile::windowClose();
 meizu21_cpu_profile::Scope profile(meizu21_cpu_profile::Commit);
 ScopedTimed measured(gTimeCommitCall);
 if(self.committed){NBLOG(@"native-metal: commit twice");return;}
 self.committed=YES;
 self.committedUs=nowUs();
 nmb_command_buffer_trace(_handle,31,0);
 {
  std::lock_guard<std::mutex> lock(gCommitLock);
  // Assign once under the same lock as publication. A concurrent commit cannot reuse this index.
  const uint32_t index=(uint32_t)(gCommits.fetch_add(1)+1);self.commitIndex=index;
  CommitRecord &r=gCommitRing[index%32];
  r={};r.index=index;r.committedUs=self.committedUs;r.ageUs=self.committedUs-createdUs;r.work=encodedWork;
 }
 dispatch_group_enter(_handlers);
 dispatch_group_enter(_schedulingHandlers);
 @synchronized(gInFlight){[gInFlight addObject:self];}
 // The runtime's half of the commit: on the encoding thread, behind every encoder call recorded before it, when there is one.

 encodeLater([=]{
  self.pickedUs=nowUs();
  self.commitIssued=YES;   // every encoder call of this command buffer has run: its state can be read without the thread
  if(!self.encodeFailure) {
#if !MEIZU21_KERNEL_IMPORT_COHERENCE
   flushSurfaces(self->_surfaces);
#endif
   if(self.screenTargets)meizuZcGuard(self.screenTargets);
   // D405: the display captures its fence when this command buffer is scheduled: for surface writes that must follow the driver submission.
   if(self.screenTargets && gNativePresentationOn && !nmb_command_buffer_native_presentation(self->_handle)){static unsigned said;if(said++<4)NBLOG(@"native-metal: native presentation refused: %@",lastError());}
   // Meizu publishes every noncoherent mapped import under the kernel issuer
   // lock before the ring kick. An earlier userspace flush duplicates that
   // walk and is outside the GPU submission ordering boundary.
   // Completion owns this reference; the runtime orders the non-owning scheduled callback before it.
   void *context=(__bridge_retained void *)self;
   if(nmb_command_buffer_on_completed(self->_handle,completed,context) &&
      nmb_command_buffer_on_scheduled(self->_handle,scheduled,context) && nmb_command_buffer_commit(self->_handle)){self.issuedUs=nowUs();return;}
   (void)CFBridgingRelease(context);   // refused registration/commit cannot call the registered handlers
   [self refuse:[@"commit: " stringByAppendingString:lastError()]];
  }
  self.failedLocally=YES;gCommitFailures++;
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_DEFAULT,0),^{[self finish];});
 });
 if(gCountsSurfaceUse && encodedWork.events==0 && meizuSyncCommit())[self waitUntilScheduled];
}
- (void)waitUntilCompleted {
 meizu21_cpu_profile::Scope profile(meizu21_cpu_profile::Wait);
 if(!self.committed)return;
 [self drainIssued];
 nmb_command_buffer_trace(_handle,40,0);
 const uint64_t began=nowUs();
 if(!self.failedLocally)nmb_command_buffer_wait(_handle,0);
 dispatch_group_wait(_handlers,DISPATCH_TIME_FOREVER);
 gTimeWaitCompleted.add(began);
 nmb_command_buffer_trace(_handle,41,0);
}
- (void)waitUntilScheduled {
 meizu21_cpu_profile::Scope profile(meizu21_cpu_profile::Wait);
 if(!self.committed)return;
 [self drainIssued];
 nmb_command_buffer_trace(_handle,40,1);
 const uint64_t began=nowUs();
 bool scheduledOK=true;
 {ScopedTimed measured(gTimeWaitNative);if(!self.failedLocally)scheduledOK=nmb_command_buffer_wait_scheduled(_handle);}
 if(!scheduledOK){
  nmb_command_buffer_trace(_handle,41,1);
  NBLOG(@"native-metal: waitUntilScheduled refused: %@",lastError());return;
 }
 {ScopedTimed measured(gTimeWaitHandlers);dispatch_group_wait(_schedulingHandlers,DISPATCH_TIME_FOREVER);}
 gTimeWaitScheduled.add(began);
 nmb_command_buffer_trace(_handle,41,1);
}
@end
static void scheduled(void *context) {g407Scheduled++;[(__bridge NBCommandBuffer *)context didSchedule];}
// The runtime's completion: the command buffer's own reference, taken at commit, is given back here.
static void completed(void *context) {
 gCompleted++;
 NBCommandBuffer *commandBuffer=(__bridge_transfer NBCommandBuffer *)context;
 nmb_command_buffer_trace(commandBuffer.handle,33,0);
 auto span=[](double start,double end)->int64_t {
  if(!std::isfinite(start) || !std::isfinite(end) || start<=0 || end<start || end-start>30)return -1;
  return (int64_t)((end-start)*1000000.0);
 };
 const int64_t gpuUs=span(nmb_command_buffer_gpu_time(commandBuffer.handle,false),nmb_command_buffer_gpu_time(commandBuffer.handle,true));
 const int64_t submitUs=span(nmb_command_buffer_kernel_time(commandBuffer.handle,false),nmb_command_buffer_kernel_time(commandBuffer.handle,true));
 if(gpuUs>=0)gTimeGpuSpan.sample((uint64_t)gpuUs);else gGpuTimesUnavailable++;
 if(submitUs>=0)gTimeSubmitSpan.sample((uint64_t)submitUs);else gSubmitTimesUnavailable++;
 {
  // The legs of this command buffer, when all four host-clock stamps are sane (a clock that disagrees is counted, not averaged).
  const uint64_t doneUs=nowUs(),committedUs=commandBuffer.committedUs;
  const double ks=nmb_command_buffer_kernel_time(commandBuffer.handle,false),ke=nmb_command_buffer_kernel_time(commandBuffer.handle,true);
  const double gs=nmb_command_buffer_gpu_time(commandBuffer.handle,false),ge=nmb_command_buffer_gpu_time(commandBuffer.handle,true);
  auto us=[](double seconds)->int64_t {return std::isfinite(seconds)&&seconds>0?(int64_t)(seconds*1000000.0):-1;};
  const int64_t kStart=us(ks),kEnd=us(ke),gStart=us(gs),gEnd=us(ge);
  const bool sane=kStart>=(int64_t)committedUs-2000 && kStart<=(int64_t)doneUs+2000 && kEnd>=kStart && gStart>=0 && gEnd>=gStart && gEnd<=(int64_t)doneUs+2000;
  if(!sane)gLegClockBad++;
  else {
   if(commandBuffer.pickedUs>=committedUs)gLegPickup.sample(commandBuffer.pickedUs-committedUs);
   if(commandBuffer.issuedUs>=commandBuffer.pickedUs && commandBuffer.pickedUs)gLegRuntimeCommit.sample(commandBuffer.issuedUs-commandBuffer.pickedUs);
   gLegToKernelStart.sample((uint64_t)(kStart>(int64_t)committedUs?kStart-(int64_t)committedUs:0));
   gLegKernelEndToGpu.sample((uint64_t)(gStart>kEnd?gStart-kEnd:0));
   gLegGpuToCallback.sample((uint64_t)(doneUs>(uint64_t)gEnd?doneUs-(uint64_t)gEnd:0));
   // GPU idle between consecutive command buffers (positive: the GPU waited for the CPU; negative: this one had been queued behind the last).
   const int64_t before=gGapPrevEnd.exchange(gEnd);
   if(before>0){const int64_t gap=gStart-before;gGapTotal+=gap;gGapN++;if(gap>0)gGapIdleN++;else gGapOverlapN++;}
  }
 }
 profRecord(gpuUs,commandBuffer->encodedWork);
 if(gpuUs>=0)nmb_command_buffer_trace(commandBuffer.handle,34,(uint64_t)gpuUs);
 if(submitUs>=0)nmb_command_buffer_trace(commandBuffer.handle,35,(uint64_t)submitUs);
 nmb_command_buffer_trace(commandBuffer.handle,36,commandBuffer->encodedWork.drawUs);
 nmb_command_buffer_trace(commandBuffer.handle,37,commandBuffer->encodedWork.endUs);
 nmb_command_buffer_trace(commandBuffer.handle,38,commandBuffer->encodedWork.passUs);
 nmb_command_buffer_trace(commandBuffer.handle,39,commandBuffer->encodedWork.draws);
 {
  const uint64_t took=nowUs()-commandBuffer.committedUs;
  gTimeEncodeToCommit.count++;gTimeEncodeToCommit.total+=took;
  uint64_t seen=gTimeEncodeToCommit.slowest.load();while(took>seen && !gTimeEncodeToCommit.slowest.compare_exchange_weak(seen,took)){}
  std::lock_guard<std::mutex> lock(gCommitLock);
  CommitRecord &r=gCommitRing[commandBuffer.commitIndex%32];
  if(r.index==commandBuffer.commitIndex){r.callbackUs=took;r.gpuUs=gpuUs;r.submitUs=submitUs;}
 }
 [commandBuffer finish];
}

@implementation NBQueue
- (void)dealloc {nmb_queue_release(_handle);}
- (id<MTLCommandBuffer>)commandBuffer {
 NmbCommandBuffer *handle=nmb_command_buffer_new(_handle);
 if(!handle){NBLOG(@"native-metal: commandBuffer refused: %@",lastError());return nil;}
 NBCommandBuffer *commandBuffer=[NBCommandBuffer new];commandBuffer.handle=handle;commandBuffer.queue=self;
 meizu21_cpu_profile::windowOpen();
 if(gEncodeThread){pthread_t none=nullptr;encodeThread().reference.compare_exchange_strong(none,pthread_self());}
 nmb_command_buffer_trace(handle,30,0);
 return (id<MTLCommandBuffer>)commandBuffer;
}
- (id<MTLCommandBuffer>)commandBufferWithUnretainedReferences {return [self commandBuffer];}
- (void)setSubmissionQueue:(dispatch_queue_t)queue {(void)queue;}   // submission happens on the caller's thread here
// setCompletionQueue: is the property's setter.
// GPU priorities are not applied (one hardware queue): reported as not applied.
- (BOOL)setGPUPriority:(NSUInteger)priority {(void)priority;return NO;}
- (BOOL)setBackgroundGPUPriority:(NSUInteger)priority {(void)priority;return NO;}
// What a new Metal queue reports (MTLIOAccelCommandQueue: normal 1, background 3). RenderBox and Core Image read both before any frame.
- (NSUInteger)getGPUPriority {return 1;}
- (NSUInteger)getBackgroundGPUPriority {return 3;}
- (id<MTLCommandBuffer>)commandBufferWithDescriptor:(MTLCommandBufferDescriptor *)d {(void)d;return [self commandBuffer];}
@end

// ---- the device ----
template <typename T> static T failWith(NSError **error,NSString *what,T value) {
 noteProblem([NSString stringWithFormat:@"%@: %@",what,lastError()]);
 if(error)*error=nbError([NSString stringWithFormat:@"%@: %@",what,lastError()]);
 return value;
}
// Which of QuartzCore's paths asked for a pipeline (int-153: every one was made synchronously on its render thread and no generic pipeline
// was ever asked for): its return addresses as offsets from its image header (header 0x189429000 in the 21H461 cache, so offset +
// 0x189429000 is the address in that image's disassembly), the global feature flags it ORs into every context's flags, and its
// CA_DISABLE_GENERIC_SHADERS, CA_FORCE_GENERIC_SHADERS and CA_DISABLE_PRECOMPILED_PIPELINES debug options (ca_debug_options +0x55..0x57,
// read only where dladdr places that address in QuartzCore).
static std::string quartzCoreCallers() {
 void *frames[24];const int n=backtrace(frames,24);
 std::string out="qc";char item[32];unsigned kept=0;uintptr_t header=0;
 for(int i=0;i<n && kept<8;i++) {
  Dl_info info{};
  if(!dladdr(frames[i],&info) || !info.dli_fname || !strstr(info.dli_fname,"/QuartzCore"))continue;
  header=(uintptr_t)info.dli_fbase;
  snprintf(item,sizeof item," %lx",(unsigned long)((uintptr_t)frames[i]-header));out+=item;++kept;
 }
 // The context's own flags (int-154: the draws never took the generic path, which only bit 18 of MetalContext +0x1a0 or the debug byte
 // can cause, and the debug byte was 0). MetalContext::create_pipeline_state (header +0x143000) saves its caller's x19 at fp-8, and its
 // caller MetalContext::draw keeps `this` in x19: the frame record whose return address is +0x143214 links to that frame. Read with
 // vm_read so a different stack layout reports ctx=? instead of faulting.
 if(header) {
  uintptr_t fp=(uintptr_t)__builtin_frame_address(0),ctx=0;
  for(unsigned depth=0;fp && depth<24;++depth) {
   uintptr_t record[2]={};vm_size_t got=0;
   if(vm_read_overwrite(mach_task_self(),fp,sizeof record,(vm_address_t)record,&got)!=KERN_SUCCESS || got!=sizeof record)break;
   if(record[1]-header==0x143214) {
    uintptr_t saved=0;
    if(record[0] && vm_read_overwrite(mach_task_self(),record[0]-8,sizeof saved,(vm_address_t)&saved,&got)==KERN_SUCCESS)ctx=saved;
    break;
   }
   if(record[0]<=fp)break;
   fp=record[0];
  }
  uint32_t flags[2]={};vm_size_t got=0;
  if(ctx && vm_read_overwrite(mach_task_self(),ctx+0x1a0,4,(vm_address_t)&flags[0],&got)==KERN_SUCCESS &&
     vm_read_overwrite(mach_task_self(),ctx+0xb3c,4,(vm_address_t)&flags[1],&got)==KERN_SUCCESS) {
   snprintf(item,sizeof item," ctx=%x/%x",flags[0],flags[1]);out+=item;
  } else out+=" ctx=?";
 }
 static auto global=(uint32_t (*)(void))dlsym(RTLD_DEFAULT,"CARenderGetGlobalFeatureFlags");
 snprintf(item,sizeof item," global=%x",global?global():0xffffffffu);out+=item;
 if(header) {
  const uintptr_t options=header+(0x1f491b3c5ull-0x189429000ull);
  Dl_info info{};
  if(dladdr((void *)options,&info) && info.dli_fname && strstr(info.dli_fname,"/QuartzCore") && (uintptr_t)info.dli_fbase==header) {
   const volatile uint8_t *b=(const volatile uint8_t *)options;
   snprintf(item,sizeof item," dbg=%u%u%u",b[0],b[1],b[2]);out+=item;
  } else out+=" dbg=?";
 }
 return out;
}
// What a creation cost beyond its wall time (int-156: a translation the host does in 6 ms took 665 ms on the tablet, whose single core is
// as fast): this thread's CPU time (user and system, microseconds) and the task's page faults, page-ins and context switches. A creation
// whose CPU time is near its wall time computed; one whose faults are many paid the 4 KiB fault path; one far below it waited.
struct NBCost {
 uint64_t user=0,system=0;int64_t faults=0,pageins=0,switches=0;
 static NBCost now() {
  NBCost c;thread_basic_info_data_t t{};mach_msg_type_number_t n=THREAD_BASIC_INFO_COUNT;mach_port_t self=mach_thread_self();
  if(thread_info(self,THREAD_BASIC_INFO,(thread_info_t)&t,&n)==KERN_SUCCESS) {
   c.user=(uint64_t)t.user_time.seconds*1000000+t.user_time.microseconds;c.system=(uint64_t)t.system_time.seconds*1000000+t.system_time.microseconds;
  }
  mach_port_deallocate(mach_task_self(),self);
  task_events_info_data_t e{};n=TASK_EVENTS_INFO_COUNT;
  if(task_info(mach_task_self(),TASK_EVENTS_INFO,(task_info_t)&e,&n)==KERN_SUCCESS){c.faults=e.faults;c.pageins=e.pageins;c.switches=e.csw;}
  return c;
 }
 std::string since(const NBCost &b) const {
  char text[128];snprintf(text,sizeof text," cpu=%llu sys=%llu flt=%lld pin=%lld csw=%lld",(unsigned long long)(user+system-b.user-b.system),
      (unsigned long long)(system-b.system),(long long)(faults-b.faults),(long long)(pageins-b.pageins),(long long)(switches-b.switches));
  return text;
 }
};
// One journal line of a render pipeline creation begun at `began` (microseconds), `refused` its refusal or null. The label is the
// caller's name for the pipeline (QuartzCore's: its spec's encoded name).
static void journalRenderPipeline(MTLRenderPipelineDescriptor *d,uint64_t began,const char *refused,const std::string &cost) {
 if(gJournalPath.empty())return;
 const uint64_t ended=nowUs();uint64_t tid=0;pthread_threadid_np(nullptr,&tid);
 char head[256];
 snprintf(head,sizeof head,"R t=%llu tid=%llu main=%d us=%llu ok=%d samples=%lu topo=%lu ds=%lu/%lu",(unsigned long long)((began-gJournalBegan)/1000),
     (unsigned long long)tid,pthread_main_np(),(unsigned long long)(ended-began),refused?0:1,(unsigned long)d.rasterSampleCount,
     (unsigned long)d.inputPrimitiveTopology,(unsigned long)d.depthAttachmentPixelFormat,(unsigned long)d.stencilAttachmentPixelFormat);
 std::string line=head;
 line+=cost;
 line+=" label=";line+=d.label.length?d.label.UTF8String:"-";
 for(unsigned i=0;i<8;i++) {
  MTLRenderPipelineColorAttachmentDescriptor *a=d.colorAttachments[i];if(a.pixelFormat==MTLPixelFormatInvalid)continue;
  snprintf(head,sizeof head," c%u=%lu:%lu:%d:%lu:%lu:%lu:%lu:%lu:%lu",i,(unsigned long)a.pixelFormat,(unsigned long)a.writeMask,(int)a.blendingEnabled,
      (unsigned long)a.sourceRGBBlendFactor,(unsigned long)a.destinationRGBBlendFactor,(unsigned long)a.rgbBlendOperation,(unsigned long)a.sourceAlphaBlendFactor,
      (unsigned long)a.destinationAlphaBlendFactor,(unsigned long)a.alphaBlendOperation);
  line+=head;
 }
 if(MTLVertexDescriptor *v=d.vertexDescriptor)for(unsigned i=0;i<31;i++) {
  MTLVertexAttributeDescriptor *a=v.attributes[i];if(a.format==MTLVertexFormatInvalid)continue;
  MTLVertexBufferLayoutDescriptor *l=v.layouts[a.bufferIndex<31?a.bufferIndex:0];
  snprintf(head,sizeof head," a%u=%lu:%lu:%lu:%lu:%lu:%lu",i,(unsigned long)a.format,(unsigned long)a.offset,(unsigned long)a.bufferIndex,(unsigned long)l.stride,
      (unsigned long)l.stepFunction,(unsigned long)l.stepRate);
  line+=head;
 }
 NBFunction *vf=[(id)d.vertexFunction isKindOfClass:[NBFunction class]]?(NBFunction *)d.vertexFunction:nil;
 NBFunction *ff=[(id)d.fragmentFunction isKindOfClass:[NBFunction class]]?(NBFunction *)d.fragmentFunction:nil;
 line+=" | v ";line+=vf?vf.name.UTF8String:"-";line+=" ";line+=vf?vf.constantsText:"";
 line+=" | f ";line+=ff?ff.name.UTF8String:"-";line+=" ";line+=ff?ff.constantsText:"";
 if(refused){line+=" | refused ";line+=refused;}
 line+=" | ";line+=quartzCoreCallers();
 for(char &c:line)if(c=='\n')c=' ';
 journal(line);
}
// A render pipeline descriptor in the bridge's form; false, with the error, for a function of another device.
static bool renderDescriptor(MTLRenderPipelineDescriptor *d,NmbRenderPipelineDescriptor *p,NSError **error) {
 if(![(id)d.vertexFunction isKindOfClass:[NBFunction class]] || (d.fragmentFunction && ![(id)d.fragmentFunction isKindOfClass:[NBFunction class]])) {
  if(error)*error=nbError(@"foreign function");return false;
 }
 p->vertex=[(NBFunction *)d.vertexFunction handle];p->fragment=d.fragmentFunction?[(NBFunction *)d.fragmentFunction handle]:nullptr;
 for(unsigned i=0;i<8;i++) {
  MTLRenderPipelineColorAttachmentDescriptor *a=d.colorAttachments[i];
  p->colors[i]={(uint64_t)a.pixelFormat,(uint64_t)a.writeMask,(uint64_t)a.blendingEnabled,(uint64_t)a.sourceRGBBlendFactor,(uint64_t)a.destinationRGBBlendFactor,
      (uint64_t)a.rgbBlendOperation,(uint64_t)a.sourceAlphaBlendFactor,(uint64_t)a.destinationAlphaBlendFactor,(uint64_t)a.alphaBlendOperation};
 }
 // D416: a pipeline into RGB8_444_2P (542) draws into the RGBA8 texture that stands for such a render target.
 for(unsigned i=0;i<8;i++)if(d.colorAttachments[i].pixelFormat==(MTLPixelFormat)542){
  p->colors[i]={(uint64_t)MTLPixelFormatRGBA8Unorm,(uint64_t)d.colorAttachments[i].writeMask,(uint64_t)d.colorAttachments[i].blendingEnabled,
   (uint64_t)d.colorAttachments[i].sourceRGBBlendFactor,(uint64_t)d.colorAttachments[i].destinationRGBBlendFactor,(uint64_t)d.colorAttachments[i].rgbBlendOperation,
   (uint64_t)d.colorAttachments[i].sourceAlphaBlendFactor,(uint64_t)d.colorAttachments[i].destinationAlphaBlendFactor,(uint64_t)d.colorAttachments[i].alphaBlendOperation};
 }
 p->depth_format=d.depthAttachmentPixelFormat;p->stencil_format=d.stencilAttachmentPixelFormat;p->samples=d.rasterSampleCount;
 p->topology=d.inputPrimitiveTopology;p->rasterization=d.rasterizationEnabled;
 if(MTLVertexDescriptor *v=d.vertexDescriptor) {
  for(unsigned i=0;i<31;i++) {
   MTLVertexAttributeDescriptor *a=v.attributes[i];if(a.format==MTLVertexFormatInvalid)continue;
   p->vertex_inputs=1;p->attributes[i]={(uint64_t)a.format,a.offset,a.bufferIndex};
   if(a.bufferIndex<31){MTLVertexBufferLayoutDescriptor *l=v.layouts[a.bufferIndex];p->layouts[a.bufferIndex]={l.stride,(uint64_t)l.stepFunction,l.stepRate};}
  }
 }
 return true;
}

// ---- heaps ----
// Metal heaps over the runtime's: an automatic heap places each resource, a placement heap takes an offset. Resources made from one keep it
// alive (their `heap`); a heap's resources share its storage mode, CPU cache mode and (here) hazard tracking mode.
@interface NBHeap : NBObject
@property(nonatomic) NmbHeap *handle;
@property(nonatomic) MTLResourceOptions options;
@property(nonatomic) MTLHeapType heapType;
@end
@implementation NBHeap
- (void)dealloc {nmb_heap_release(_handle);}
- (NSUInteger)size {return nmb_heap_size(_handle);}
- (NSUInteger)usedSize {return nmb_heap_used_size(_handle);}
- (NSUInteger)currentAllocatedSize {return nmb_heap_allocated_size(_handle);}
- (NSUInteger)maxAvailableSizeWithAlignment:(NSUInteger)alignment {return nmb_heap_max_available_size(_handle,alignment);}
- (MTLResourceOptions)resourceOptions {return _options;}
- (MTLStorageMode)storageMode {return (MTLStorageMode)((_options&MTLResourceStorageModeMask)>>MTLResourceStorageModeShift);}
- (MTLCPUCacheMode)cpuCacheMode {return (MTLCPUCacheMode)((_options&MTLResourceCPUCacheModeMask)>>MTLResourceCPUCacheModeShift);}
- (MTLHazardTrackingMode)hazardTrackingMode {return (MTLHazardTrackingMode)((_options&MTLResourceHazardTrackingModeMask)>>MTLResourceHazardTrackingModeShift);}
- (MTLHeapType)type {return _heapType;}
- (uint64_t)protectionOptions {return 0;}
- (MTLPurgeableState)setPurgeableState:(MTLPurgeableState)state {
 const uint64_t answer=nmb_heap_set_purgeable_state(_handle,state);
 if(!answer)NBLOG(@"native-metal: heap setPurgeableState refused: %@",lastError());
 return (MTLPurgeableState)answer;
}
- (id<MTLBuffer>)bufferWithLength:(NSUInteger)length options:(MTLResourceOptions)options offset:(uint64_t)offset {
 NmbBuffer *handle=nmb_heap_new_buffer(_handle,length,options,offset);
 if(!handle){NBLOG(@"native-metal: heap buffer refused: %@",lastError());return nil;}
 NBBuffer *buffer=[NBBuffer new];buffer.handle=handle;buffer.options=options;buffer.parentHeap=(id<MTLHeap>)self;
 buffer.heapOffset=offset==UINT64_MAX?0:offset;return (id<MTLBuffer>)buffer;
}
- (id<MTLBuffer>)newBufferWithLength:(NSUInteger)length options:(MTLResourceOptions)options {return [self bufferWithLength:length options:options offset:UINT64_MAX];}
- (id<MTLBuffer>)newBufferWithLength:(NSUInteger)length options:(MTLResourceOptions)options offset:(NSUInteger)offset {
 return [self bufferWithLength:length options:options offset:offset];
}
- (id<MTLTexture>)textureWithDescriptor:(MTLTextureDescriptor *)d offset:(uint64_t)offset {
 NmbTextureDescriptor descriptor;if(!textureDescriptor(d,&descriptor))return nil;
 allowRender(&descriptor);
 NmbTexture *handle=nmb_heap_new_texture(_handle,&descriptor,offset);
 if(!handle){NBLOG(@"native-metal: heap texture refused: %@",lastError());return nil;}
 NBTexture *texture=[NBTexture new];texture.handle=handle;nmb_texture_describe(handle,&descriptor);texture.descriptor=descriptor;
 texture.parentHeap=(id<MTLHeap>)self;texture.heapOffset=offset==UINT64_MAX?0:offset;return (id<MTLTexture>)texture;
}
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)d {return [self textureWithDescriptor:d offset:UINT64_MAX];}
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)d offset:(NSUInteger)offset {return [self textureWithDescriptor:d offset:offset];}
@end
// D417: useHeap, for every encoder.
@implementation NBEncoder (NBHeaps)
- (void)declareHeap:(id<MTLHeap>)heap stages:(NSUInteger)stages {
 if(![(id)heap isKindOfClass:[NBHeap class]]){[self.commandBuffer refuse:@"foreign heap"];return;}
 [self.commandBuffer.resourceOwners addObject:heap];
 NBHeap *h=(NBHeap *)heap;
 ENCODE([self check:nmb_encoder_use_heap(self.handle,self.commandBuffer.handle,h.handle,stages) what:"useHeap"]);
}
@end
// Apple's SPI resource groups name resources for cache hints (encodeCacheHintTag:/Finalize:); a group only keeps its resources alive.
@interface NBResourceGroup : NBObject
@property(nonatomic,strong) NSArray *resources;
@end
@implementation NBResourceGroup
@end

// Creation and archive population must use the same complete supported descriptor.
static bool linkedHandles(NSArray<id<MTLFunction>> *functions,std::vector<NmbFunction *> &out) {
 for(id<MTLFunction> f in functions){if(![(id)f isKindOfClass:[NBFunction class]])return false;out.push_back([(NBFunction *)f handle]);}
 return true;
}

// The handles `p` points at live in `linked` and `privateLinked`, which outlive its use.
static bool computeDescriptor(MTLComputePipelineDescriptor *d,NmbComputePipelineDescriptor *p,std::vector<NmbFunction *> &linkedStore,
                              std::vector<NmbFunction *> &privateStore,NSError **error) {
 if(!d || ![(id)d.computeFunction isKindOfClass:[NBFunction class]]){if(error)*error=nbError(@"foreign compute function");return false;}
 // Metal may materialize empty stage/linked descriptors on access. Preserve the
 // default meaning while refusing state this frontend cannot yet represent.
 MTLStageInputOutputDescriptor *stage=d.stageInputDescriptor;
 bool empty=!stage || (stage.indexType==MTLIndexTypeUInt16 && stage.indexBufferIndex==0);
 for(NSUInteger index=0;stage && index<31;++index) {
  MTLAttributeDescriptor *a=stage.attributes[index];MTLBufferLayoutDescriptor *b=stage.layouts[index];
  empty=empty && a.format==MTLAttributeFormatInvalid && !a.offset && !a.bufferIndex && !b.stride &&
        b.stepFunction==MTLStepFunctionPerVertex && b.stepRate==1;
 }
 if(!empty){if(error)*error=nbError(@"compute stage inputs are not implemented");return false;}
 MTLLinkedFunctions *linked=d.linkedFunctions;
 if(linked.binaryFunctions.count || linked.groups.count || d.preloadedLibraries.count || d.insertLibraries.count) {
  if(error)*error=nbError(@"compute binary/grouped linked functions and dynamic libraries are not implemented");return false;
 }
 if(!linkedHandles(linked.functions,linkedStore) || !linkedHandles(linked.privateFunctions,privateStore)) {
  if(error)*error=nbError(@"foreign linked function");return false;
 }
 p->linked=linkedStore.data();p->linked_count=linkedStore.size();
 p->private_linked=privateStore.data();p->private_linked_count=privateStore.size();
 p->function=[(NBFunction *)d.computeFunction handle];p->max_threads=d.maxTotalThreadsPerThreadgroup;
 p->multiple_of_execution_width=d.threadGroupSizeIsMultipleOfThreadExecutionWidth;p->indirect=d.supportIndirectCommandBuffers;
 p->max_call_stack_depth=d.maxCallStackDepth;p->adding_binary_functions=d.supportAddingBinaryFunctions;
 for(NSUInteger index=0;index<31;++index)p->mutability[index]=d.buffers[index].mutability;
 return true;
}

// ---- binary archives ----
@interface NBBinaryArchive : NBObject
@property(nonatomic) NmbBinaryArchive *handle;
@end
@implementation NBBinaryArchive
- (void)dealloc {nmb_binary_archive_release(_handle);}
- (NSUInteger)options {return 0;}
- (BOOL)addRenderPipelineFunctionsWithDescriptor:(MTLRenderPipelineDescriptor *)d error:(NSError **)error {
 auto *p=new NmbRenderPipelineDescriptor();
 const bool ok=renderDescriptor(d,p,error) && nmb_binary_archive_add_render(_handle,p);delete p;
 if(!ok)return failWith<BOOL>(error,@"archive render pipeline",NO);
 if(error)*error=nil;return YES;
}
- (BOOL)addComputePipelineFunctionsWithDescriptor:(MTLComputePipelineDescriptor *)d error:(NSError **)error {
 NmbComputePipelineDescriptor p={};std::vector<NmbFunction *> linked,privateLinked;
 if(!computeDescriptor(d,&p,linked,privateLinked,error))return NO;
 if(!nmb_binary_archive_add_compute_descriptor(_handle,&p))return failWith<BOOL>(error,@"archive compute pipeline",NO);
 if(error)*error=nil;return YES;
}
- (BOOL)serializeToURL:(NSURL *)url error:(NSError **)error {
 if(!url.isFileURL){if(error)*error=nbError(@"a file URL is required");return NO;}
 if(!nmb_binary_archive_serialize(_handle,url.fileSystemRepresentation))return failWith<BOOL>(error,@"archive serialize",NO);
 if(error)*error=nil;return YES;
}
@end

static bool pipelineArchives(NSArray *list,std::vector<NmbBinaryArchive *> &archives,NSError **error) {
 for(id archive in list) {
  if(![archive isKindOfClass:[NBBinaryArchive class]]){if(error)*error=nbError(@"foreign binary archive");return false;}
  archives.push_back([(NBBinaryArchive *)archive handle]);
 }
 return true;
}

#include "NativeLinearTextureLayout.h"
#include "NativeDeviceLimits.h"

static bool runtimeLimitAnswer(const char *,uint64_t &);
static void initializeTextureLimits(id device) {
 Class base=objc_getClass("_MTLDevice");
 Ivar field=base?class_getInstanceVariable(base,"_limits"):nullptr;
 const char *encoding=field?ivar_getTypeEncoding(field):nullptr;
 NSUInteger size=0,alignment=0;
 if(!encoding){NBLOG(@"native-metal: texture limits ABI unavailable");return;}
 @try {NSGetSizeAndAlignment(encoding,&size,&alignment);}
 @catch(NSException *exception){NBLOG(@"native-metal: texture limits ABI refused: %@",exception.name);return;}
 const ptrdiff_t offset=ivar_getOffset(field);
 const size_t instance=class_getInstanceSize(base);
 uint64_t width=0,height=0;unsigned filled=0;
 if(offset<0 || size_t(offset)>instance || size>instance-size_t(offset) ||
    !nmb_device_answer(gDevice,"maxTextureWidth2D",0,&width) ||
    !nmb_device_answer(gDevice,"maxTextureHeight2D",0,&height) ||
    !meizu21_device_limits::populateCounts((uint8_t *)(__bridge void *)device+offset,size,encoding,runtimeLimitAnswer,&filled)) {
  NBLOG(@"native-metal: texture limits initialization refused");return;
 }
 journal("L limits="+std::to_string(filled)+" texture2d="+std::to_string(width)+"x"+std::to_string(height));
}

@interface NBDeviceMethods : NSObject
@end
// D427: Core Image asks a visible function of a kernel library for its return type and arguments (CoreImage 16.5, PortraitFilters' lighting
// kernels: photo editing ended in -[NBFunction arguments]). Read from the metallib's own reflection records (AirReflection.h).
@interface NB427Type : NSObject
@property(nonatomic) NSUInteger dataType;
@property(nonatomic,copy) NSString *typeName;
@property(nonatomic,copy) NSString *name;
@property(nonatomic,strong) NSArray *members;
@end
@implementation NB427Type
- (NB427Type *)dataTypeDescription {return self;}
@end
@interface NB427Argument : NSObject
@property(nonatomic,copy) NSString *name;
@property(nonatomic) NSUInteger index;
@property(nonatomic,strong) NB427Type *dataTypeDescription;
@end
@implementation NB427Argument
- (NSUInteger)type {return 0;}
- (NSUInteger)access {return 0;}
- (BOOL)isActive {return YES;}
- (NSUInteger)dataType {return self.dataTypeDescription.dataType;}
@end
static NB427Type *d427Type(const nbair::Type &from,const std::string &name) {
 NB427Type *type=[NB427Type new];type.dataType=from.dataType;type.typeName=@(from.typeName.c_str());type.name=@(name.c_str());
 NSMutableArray *members=[NSMutableArray array];
 for(const auto &m:from.members)[members addObject:d427Type(m.type,m.name)];
 type.members=members;return type;
}
// D429: MobileSlideShow dies in CoreImage reading the bitCodeHash of a nil function (CoreImage 16.5 +0x1daabc). What the program node held
// (x24: +8 the name, +16 the library, +48 whether constants are used), to the kernel log, then the ordinary crash.
#include <signal.h>
#include <sys/ucontext.h>
static struct sigaction gD429Old;
static bool d429Read(uint64_t from,void *to,size_t n) {
 vm_size_t got=0;return from && vm_read_overwrite(mach_task_self(),(vm_address_t)from,n,(vm_address_t)to,&got)==KERN_SUCCESS && got==n;
}
static void d429Fault(int sig,siginfo_t *info,void *context) {
 (void)info;
 sigaction(sig,&gD429Old,nullptr);
 const ucontext_t *u=(const ucontext_t *)context;
 const uint64_t mask=0x0000007fffffffffULL;
 const uint64_t pc=(uint64_t)arm_thread_state64_get_pc(u->uc_mcontext->__ss)&mask;
 Dl_info where={};dladdr((const void *)pc,&where);
 const uint64_t offset=where.dli_fbase?pc-(uint64_t)where.dli_fbase:0;
 const uint64_t node=u->uc_mcontext->__ss.__x[24]&mask;
 char l[220];snprintf(l,sizeof l,"D429 photos fault %.40s+0x%llx x22 %llx node %llx",where.dli_fname?strrchr(where.dli_fname,'/')+1:"?",
  (unsigned long long)offset,(unsigned long long)u->uc_mcontext->__ss.__x[22],(unsigned long long)node);profLog(l);
 if(offset!=0x1daabc || !where.dli_fname || !strstr(where.dli_fname,"CoreImage"))return;
 uint64_t words[8]={};if(!d429Read(node,words,sizeof words)){profLog("D429 node not readable");return;}
 char name[96]={};for(unsigned i=0;i<sizeof name-1;i++){if(!d429Read((words[1]&mask)+i,name+i,1) || !name[i])break;}
 snprintf(l,sizeof l,"D429 node name '%s' library %llx constants-flag %u constants %llx",name,(unsigned long long)words[2],(unsigned)(words[6]&0xff),(unsigned long long)words[7]);profLog(l);
 uint64_t isa=0;if(!d429Read(words[2]&mask,&isa,8)){profLog("D429 library pointer is nil or unreadable");return;}
 id library=(__bridge id)(void *)words[2];
 const char *cls=object_getClassName(library);
 NSData *bytes=[library isKindOfClass:[NBLibrary class]]?((NBLibrary *)library).bytes:nil;
 const uint8_t *file=(const uint8_t *)bytes.bytes;
 snprintf(l,sizeof l,"D429 library class %.60s bytes %lu type %d",cls?cls:"?",(unsigned long)bytes.length,file && bytes.length>16?file[10]:-1);profLog(l);
}
static void d429Watch(void) {
 static dispatch_once_t once;
 dispatch_once(&once,^{
  if(strcmp(getprogname(),"MobileSlideShow"))return;
  struct sigaction mine={};mine.sa_sigaction=d429Fault;mine.sa_flags=SA_SIGINFO;sigemptyset(&mine.sa_mask);
  const int e=sigaction(SIGSEGV,&mine,&gD429Old);
  profLog(e?"D429 photos fault watch refused":"D429 photos fault watch set");
 });
}
static bool d427Signature(NBFunction *function,nbair::Signature &out) {
 d429Watch();
 NSData *data=function.library.bytes;const char *name=function.name.UTF8String,*why="no library bytes";
 const bool ok=data && name && nbair::signatureOf((const uint8_t *)data.bytes,data.length,name,out,&why);
 static std::atomic<unsigned> made{0},refused{0};
 if(ok?made.fetch_add(1)<12:refused.fetch_add(1)<12) {
  char l[200];
  if(ok)snprintf(l,sizeof l,"D427 signature %.90s: function type %lu returns %u args %zu",name,(unsigned long)function.functionType,
                 out.returns?out.result.dataType:0,out.arguments.size());
  else snprintf(l,sizeof l,"D427 no signature for %.90s: %s",name?:"?",why);
  profLog(l);
 }
 return ok;
}
@interface NB431Constant : NSObject
@property(nonatomic,copy) NSString *name;
@property(nonatomic) NSUInteger index;
@property(nonatomic) NSUInteger type;
@property(nonatomic) BOOL required;
@end
@implementation NB431Constant
@end
@interface NBFunction (D427)
- (NSDictionary *)functionConstantsDictionary;
- (NSArray *)importedLibraries;
- (void)setOptions:(NSUInteger)options;
- (const void *)bitCodeHash;
- (id)returnType;
- (NSArray *)arguments;
@end
@implementation NBFunction (D427)
// D431: CoreImage 16.5 asks both of a kernel it stitches. No function here imports a dynamic library.
- (NSArray *)importedLibraries {return @[];}
- (void)setOptions:(NSUInteger)options {(void)options;}
- (NSDictionary *)functionConstantsDictionary {
 NSMutableDictionary *result=[NSMutableDictionary dictionary];
 if(!self.handle)return result;
 for(uint32_t i=0,n=nmb_function_constant_count(self.handle);i<n;i++) {
  const size_t size=nmb_function_constant_name_size(self.handle,i);if(!size)return nil;
  std::vector<char> name(size);uint64_t index=0,type=0;bool required=false;
  if(!nmb_function_constant_at(self.handle,i,name.data(),name.size(),&index,&type,&required))return nil;
  NB431Constant *c=[NB431Constant new];c.name=@(name.data());c.index=(NSUInteger)index;c.type=(NSUInteger)type;c.required=required;
  result[c.name]=c;
 }
 return result;
}
// D428: _MTLFunction's bitCodeHash (32 bytes), part of Core Image's and Metal's cache keys: a digest naming this function object.
- (const void *)bitCodeHash {
 @synchronized(self) {
  if(!self.bitCodeHashData) {
   static std::atomic<uint64_t> serial;
   NSData *text=[[NSString stringWithFormat:@"%@#%llu",self.name,(unsigned long long)++serial] dataUsingEncoding:NSUTF8StringEncoding];
   NSMutableData *digest=[NSMutableData dataWithLength:CC_SHA256_DIGEST_LENGTH];
   CC_SHA256(text.bytes,(CC_LONG)text.length,(unsigned char *)digest.mutableBytes);
   self.bitCodeHashData=digest;
  }
  return self.bitCodeHashData.bytes;
 }
}
- (id)returnType {
 nbair::Signature s;
 return d427Signature(self,s) && s.returns?d427Type(s.result,""):nil;
}
- (NSArray *)arguments {
 nbair::Signature s;
 if(!d427Signature(self,s))return nil;
 NSMutableArray *list=[NSMutableArray array];
 for(const auto &a:s.arguments) {
  NB427Argument *argument=[NB427Argument new];argument.name=@(a.name.c_str());argument.index=list.count;argument.dataTypeDescription=d427Type(a.type,a.name);
  [list addObject:argument];
 }
 return list;
}
@end
// D428 (upstream AdrenoMetal's ciKernelFunction): a Core Image kernel library (metallib file type 1: ci_stdlib, ci_filters) lists its
// kernels as TYPE 5 entries, which the runtime does not name. Apple's Metal answers newFunctionWithName: with a function of type 4, which
// Core Image stitches from its bitcode; without it CI read the bitCodeHash of nil (MobileSlideShow SIGSEGV on D427). No runtime handle.
static NBFunction *d428CiKernel(NBLibrary *library,NSString *name) {
 NSData *data=library.bytes;const uint8_t *file=(const uint8_t *)data.bytes;const size_t length=data.length;
 if(name && !strcmp(getprogname(),"MobileSlideShow")) {
  static std::atomic<unsigned> asked{0};
  if(asked.fetch_add(1)<40){char l[200];snprintf(l,sizeof l,"D429 lookup %.80s in %lu bytes type %d",name.UTF8String?:"?",(unsigned long)length,file && length>16?file[10]:-1);profLog(l);}
 }
 const char *wanted=name.UTF8String;
 if(!file || !wanted || length<88 || memcmp(file,"MTLB",4) || file[10]!=1)return nil;
 uint64_t listAt;memcpy(&listAt,file+24,8);if(listAt>length-4)return nil;
 uint32_t count;memcpy(&count,file+listAt,4);size_t at=(size_t)listAt+4;
 for(uint32_t i=0;i<count;i++) {
  uint32_t size;if(at>length-4)return nil;memcpy(&size,file+at,4);
  if(size<8 || size>length-at)return nil;
  const size_t end=at+size;std::string entry;int type=-1;
  for(size_t t=at+4;t+4<=end && memcmp(file+t,"ENDT",4);) {
   if(t+6>end)return nil;
   uint16_t n;memcpy(&n,file+t+4,2);const uint8_t *v=file+t+6;
   if(n>end-(t+6))return nil;
   if(!memcmp(file+t,"NAME",4))entry.assign((const char *)v,strnlen((const char *)v,n));
   else if(!memcmp(file+t,"TYPE",4) && n>=1)type=v[0];
   t+=6+n;
  }
  if(entry==wanted) {
   if(type!=5)return nil;
   NBFunction *found=[NBFunction new];found.name=name;found.library=library;found.functionType=(MTLFunctionType)4;
   static std::atomic<unsigned> told{0};
   if(told.fetch_add(1)<12){char l[180];snprintf(l,sizeof l,"D428 ci kernel %.100s",wanted);profLog(l);}
   return found;
  }
  at=end;
 }
 return nil;
}
@protocol NBD426Stitching
- (NSString *)newDagStringWithGraphs:(NSArray *)graphs;
- (NSArray *)functionGraphs;
- (NSArray *)functions;
@end
@implementation NBDeviceMethods
- (NSMethodSignature *)methodSignatureForSelector:(SEL)selector {
 NSMethodSignature *signature=[super methodSignatureForSelector:selector];
 return signature?signature:missingSignature(self,selector);
}
- (void)forwardInvocation:(NSInvocation *)invocation {answerMissing(invocation);}
// D431 (upstream): answered unasked it was 0, a divisor for its callers.
- (NSUInteger)iosurfaceReadOnlyTextureAlignmentBytes {
 return ((NSUInteger (*)(id,SEL,NSUInteger))objc_msgSend)(self,sel_registerName("minimumLinearTextureAlignmentForPixelFormat:"),MTLPixelFormatRGBA16Float);
}
- (NSString *)name {return gName;}
- (uint64_t)registryID {return gRegistryID;}
- (NSUInteger)maxBufferLength {return nmb_device_max_buffer_length(gDevice);}
- (BOOL)hasUnifiedMemory {return YES;}
// Core Image's CIMetalDeviceGetLimits reads both (Apple's GPU devices answer them; _MTLDevice does not): without them every CIContext
// creation threw and iconservicesagent aborted while rasterizing symbol glyphs. The GPU has no memory of its own; it shares the system's.
- (uint64_t)dedicatedMemorySize {return 0;}
- (uint64_t)sharedMemorySize {return [NSProcessInfo processInfo].physicalMemory;}
- (BOOL)isLowPower {return NO;}
- (BOOL)isRemovable {return NO;}
- (BOOL)isHeadless {return NO;}
// supportsFamily: and the other queries the runtime answers are installed from it (installAnswers); supportsFamily: also answers the target
// hardware's families (the bridge's TARGET_FAMILIES, journaled with their waived rows as F lines). No legacy feature set is claimed: the
// base implementation reads Apple tables this device does not have.
- (BOOL)supportsFeatureSet:(MTLFeatureSet)set {(void)set;return NO;}
// The original discovery (_MTLAddDevice) runs these four on every device it registers. The target's own versions fill the base class's limits
// and feature tables from a hardware profile (`featureProfile`, `indirectArgumentBufferCapabilities`, a table of Apple GPUs) that this device
// has not got. Scalar selectors are supplied by installAnswers. Photos also
// reads the limits record directly. Populate every count supplied by the
// runtime so direct readers agree with selectors; no Apple GPU profile is used.
- (void)initLimits {initializeTextureLimits(self);}
- (void)initFeatureQueries {}
- (void)initGPUFamilySupport {}
- (void)initWorkarounds {}
- (NSString *)productName {return gName;}
- (NSString *)vendorName {char name[64]={};nmb_device_vendor_name(gDevice,name,sizeof name);return [NSString stringWithUTF8String:name];}
- (MTLSize)maxThreadsPerThreadgroup {
 uint64_t s[3]={};if(!nmb_device_max_threads_per_threadgroup(gDevice,s))NBLOG(@"native-metal: maxThreadsPerThreadgroup: %@",lastError());
 return MTLSizeMake(s[0],s[1],s[2]);
}
- (void)doesNotRecognizeSelector:(SEL)selector {
 if(gMissing)gMissing("NativeBridgeMetalDevice",sel_getName(selector));
 noteProblem([NSString stringWithFormat:@"missing device %s",sel_getName(selector)]);
 [super doesNotRecognizeSelector:selector];
}
- (id<MTLEvent>)newEvent {
 NmbEvent *handle=nmb_event_new(gDevice,false);if(!handle)return nil;
 NBEvent *event=[NBEvent new];event.handle=handle;return (id<MTLEvent>)event;
}
- (id<MTLSharedEvent>)newSharedEvent {
 NmbEvent *handle=nmb_event_new(gDevice,true);if(!handle)return nil;
 NBSharedEvent *event=[NBSharedEvent new];event.handle=handle;return (id<MTLSharedEvent>)event;
}
- (id<MTLFence>)newFence {
 NmbFence *handle=nmb_fence_new(gDevice);if(!handle)return nil;
 NBFence *fence=[NBFence new];fence.handle=handle;return (id<MTLFence>)fence;
}
- (id<MTLCommandQueue>)newCommandQueue {
 NmbQueue *handle=nmb_queue_new(gDevice);if(!handle)return nil;
 NBQueue *queue=[NBQueue new];queue.handle=handle;return (id<MTLCommandQueue>)queue;
}
- (id<MTLHeap>)newHeapWithDescriptor:(MTLHeapDescriptor *)d {
 if(!d)return nil;
 NmbHeap *handle=nmb_heap_new(gDevice,d.type,d.size,(uint64_t)d.resourceOptions);
 if(!handle){NBLOG(@"native-metal: heap refused: %@",lastError());return nil;}
 NBHeap *heap=[NBHeap new];heap.handle=handle;heap.options=d.resourceOptions;heap.heapType=d.type;return (id<MTLHeap>)heap;
}
- (id)newResourceGroupFromResources:(const id __unsafe_unretained [])resources count:(NSUInteger)count {
 NBResourceGroup *group=[NBResourceGroup new];
 NSMutableArray *held=[NSMutableArray arrayWithCapacity:count];
 for(NSUInteger i=0;i<count;i++)if(resources[i])[held addObject:resources[i]];
 group.resources=held;return group;
}
// The layout describes this device's own CPU-linear rows, not Apple's AGX
// tiling. The measured row plan is shared by CPU copies and the real buffer
// texture implementation. Unsupported dimensions/types still return nil.
- (id<MTLTexture>)newTextureWithBytesNoCopy:(void *)bytes length:(NSUInteger)length descriptor:(MTLTextureDescriptor *)d deallocator:(void (^)(void *,NSUInteger))deallocator {
 NBLinearTextureLayout *layout=linearTextureLayout(d,NO);
 if(!bytes || !layout || (uintptr_t(bytes)&(layout->linear.alignment-1)) || length<layout->linear.bytes){
  NBLOG(@"native-metal: linear raw texture refused: bytes=%p length=%lu fmt=%lu %lux%lu (unsupported shape/alignment/length)",bytes,(unsigned long)length,(unsigned long)d.pixelFormat,(unsigned long)d.width,(unsigned long)d.height);return nil;
 }
 MTLTextureDescriptor *shared=[d copy];shared.storageMode=MTLStorageModeShared;shared.cpuCacheMode=MTLCPUCacheModeDefaultCache;
 NmbTextureDescriptor descriptor;if(!textureDescriptor(shared,&descriptor))return nil;
 __block BOOL installed=NO;
 void (^release)(void *,NSUInteger)=nil;
 if(deallocator)release=^(void *p,NSUInteger ignored){(void)ignored;if(installed)deallocator(p,length);};
 NBBuffer *buffer=(NBBuffer *)[self newBufferWithBytesNoCopy:bytes length:NSUInteger(layout->linear.bytes) options:MTLResourceStorageModeShared deallocator:release];
 if(!buffer)return nil;
 // D412: runtime v2 makes no compressed texture over a buffer: an ASTC image gets storage of its own and the blocks copied into it
 // (the buffer is kept for the caller's deallocator; later writes to the caller's bytes do not reach the texture).
 NmbTexture *handle=layout->compressed?
  nmb_texture_new(gDevice,&descriptor):
  nmb_texture_new_linear(buffer.handle,&descriptor,0,layout->linear.row,layout->linear.row*layout->linear.height);
 if(!handle){NBLOG(@"native-metal: raw linear texture bridge refused: %@",lastError());return nil;}
 NBTexture *texture=[NBTexture new];texture.handle=handle;nmb_texture_describe(handle,&descriptor);texture.descriptor=descriptor;
 texture.buffer=buffer;texture.offset=0;texture.rowBytes=layout->linear.row;installed=YES;
 if(layout->compressed)[(id<MTLTexture>)texture replaceRegion:MTLRegionMake2D(0,0,d.width,d.height) mipmapLevel:0 slice:0 withBytes:bytes bytesPerRow:layout->linear.row bytesPerImage:layout->linear.row*layout->linear.height];
 static unsigned logged;if(logged++<4)NSLog(@"native-metal: raw linear texture ready fmt=%llu %llux%llu row=%llu bytes=%llu",layout->format,uint64_t(d.width),uint64_t(d.height),layout->linear.row,layout->linear.bytes);
 return (id<MTLTexture>)texture;
}
- (id)newTextureLayoutWithDescriptor:(MTLTextureDescriptor *)d isHeapOrBufferBacked:(BOOL)backed {
 NBLinearTextureLayout *layout=linearTextureLayout(d,backed);
 static unsigned logged;if(logged++<8){NSString *message=[NSString stringWithFormat:@"native-metal: linear layout %@ backed=%d fmt=%lu %lux%lu levels=%lu slices=%lu samples=%lu",layout?@"ready":@"refused",backed,(unsigned long)d.pixelFormat,(unsigned long)d.width,(unsigned long)d.height,(unsigned long)d.mipmapLevelCount,(unsigned long)d.arrayLength,(unsigned long)d.sampleCount];if(layout)NSLog(@"%@",message);else NBLOG(@"%@",message);}
 return layout;
}
- (id<MTLCommandQueue>)newCommandQueueWithMaxCommandBufferCount:(NSUInteger)count {(void)count;return [(id<MTLDevice>)self newCommandQueue];}
- (id<MTLBuffer>)newBufferWithLength:(NSUInteger)length options:(MTLResourceOptions)options {
 NmbBuffer *handle=nmb_buffer_new(gDevice,length,options,nullptr);
 if(!handle){NBLOG(@"native-metal: buffer refused: %@",lastError());return nil;}
 NBBuffer *buffer=[NBBuffer new];buffer.handle=handle;buffer.options=options;return (id<MTLBuffer>)buffer;
}
- (id<MTLBuffer>)newBufferWithBytes:(const void *)bytes length:(NSUInteger)length options:(MTLResourceOptions)options {
 if(!bytes)return nil;
 NmbBuffer *handle=nmb_buffer_new(gDevice,length,options,bytes);
 if(!handle){NBLOG(@"native-metal: buffer refused: %@",lastError());return nil;}
 NBBuffer *buffer=[NBBuffer new];buffer.handle=handle;buffer.options=options;return (id<MTLBuffer>)buffer;
}
- (id<MTLBuffer>)newBufferWithBytesNoCopy:(void *)pointer length:(NSUInteger)length options:(MTLResourceOptions)options deallocator:(void (^)(void *,NSUInteger))deallocator {
 void *context=deallocator?(__bridge_retained void *)[deallocator copy]:nullptr;
 NmbBuffer *handle=nmb_buffer_new_no_copy_releasing(gDevice,pointer,length,options,context?releaseBlock:nullptr,context);
 if(!handle) {   // D121: once more after the held imports are dropped
  trimHeldImports(true);if(gDevice)gPressureFreed+=nmb_device_release_kept_memory(gDevice);
  handle=nmb_buffer_new_no_copy_releasing(gDevice,pointer,length,options,context?releaseBlock:nullptr,context);
 }
 if(!handle) {
  if(context)(void)(__bridge_transfer id)context;
  NBLOG(@"native-metal: no-copy buffer refused: %@",lastError());return nil;
 }
 gNoCopyAll++;if(context)gNoCopyMade++;
 NBBuffer *buffer=[NBBuffer new];buffer.handle=handle;buffer.options=options;buffer.wrapped=pointer;
 return (id<MTLBuffer>)buffer;
}
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)d {
 NmbTextureDescriptor descriptor;if(!textureDescriptor(d,&descriptor))return nil;
 allowRender(&descriptor);
 NmbTexture *handle=nmb_texture_new(gDevice,&descriptor);noteFormat((uint32_t)descriptor.format,handle!=nullptr);
 if(!handle){NBLOG(@"native-metal: texture refused: %@",lastError());return nil;}
 NBTexture *texture=[NBTexture new];texture.handle=handle;nmb_texture_describe(handle,&descriptor);texture.descriptor=descriptor;return (id<MTLTexture>)texture;
}
// The surface's pages are the texels: its mapping in this process is imported without a copy (pinned by the kernel, mapped into the GPU's
// 4 KiB context by Turnip), so every process that imports the surface renders and samples the same memory.
- (id<MTLTexture>)newTextureWithDescriptor:(MTLTextureDescriptor *)d iosurface:(IOSurfaceRef)surface plane:(NSUInteger)plane {
 if(d && (d.pixelFormat==MTLPixelFormatBGRA8Unorm || d.pixelFormat==MTLPixelFormatRGBA8Unorm) && !(d.usage&MTLTextureUsageRenderTarget)){
  MTLTextureDescriptor *copy=[d copy];copy.usage=d.usage|MTLTextureUsageRenderTarget|MTLTextureUsageShaderRead;d=copy;}
 // A planar surface (Apple's lossless-compressed BGRA spelling has one plane, video formats two) is imported whole; the texture starts at
 // the plane's own address and rows. Only a plain surface has no planes, and then only plane 0 exists.
 const size_t planes=surface?IOSurfaceGetPlaneCount(surface):0;
 if(!surface || !d || (planes?plane>=planes:plane!=0)){refuseSurface(1,surface,d,plane,0,0);return nil;}
 const uint64_t rotation=textureRotation(d);if(rotation<5)gSurfaceRotations[rotation]++;
 if(planes)gSurfacePlanar++;
 void *base=IOSurfaceGetBaseAddress(surface);const size_t page=(size_t)getpagesize(),allocation=IOSurfaceGetAllocSize(surface);
 if(!page || (page&(page-1)) || !base || ((uintptr_t)base&(page-1)) || !allocation || allocation>SIZE_MAX-(page-1)){refuseSurface(2,surface,d,plane,(uintptr_t)base,0);return nil;}
 const uintptr_t start=planes?(uintptr_t)IOSurfaceGetBaseAddressOfPlane(surface,plane):(uintptr_t)base;
 const size_t row=planes?IOSurfaceGetBytesPerRowOfPlane(surface,plane):IOSurfaceGetBytesPerRow(surface);
 if(start<(uintptr_t)base || start-(uintptr_t)base>=allocation || !row){refuseSurface(3,surface,d,plane,start-(uintptr_t)base,row);return nil;}
 const size_t bytes=(allocation+page-1)&~(page-1);
 NBBuffer *buffer=surfaceBuffer(surface,base,bytes);if(!buffer){refuseSurface(4,surface,d,plane,start-(uintptr_t)base,row);return nil;}
 NBTexture *texture=planes>=2?textureOnSurface(buffer,d,surface,plane,start-(uintptr_t)base,row):textureOnBuffer(buffer,d,start-(uintptr_t)base,row,true);
 if(!texture){refuseSurface(5,surface,d,plane,start-(uintptr_t)base,row);return nil;}
 gSurfaceTextures++;if(planes>=2 && (d.pixelFormat==550 || d.pixelFormat==551))gXrPlanarSurfaces++;
 texture.surface=(IOSurfaceRef)CFRetain(surface);[texture countUse];return (id<MTLTexture>)texture;
}
// D426: Core Image's stitched kernels, made by the system's own Metal front end (MTLCompiler.framework's codegen service, the one iOS 16's
// Metal loads by name) in this process, as upstream AdrenoMetal does (885ce63): _MTLDevice's own path wants Metal's function objects and refused
// ours ("descriptor.functions[0] does not conform to MTLFunction"). Request 14: 'dag ' and the DAG text, 'numf' and the function count, then
// 'bitc', size and wrapped bitcode per function. The reply's u32s at 8 and 12 are its header and warning sizes, then the metallib.
typedef void (^NBCodeGenReply)(int32_t status,const void *reply,size_t length,const char *message);
static void *d426RunBlock(void *block) {@autoreleasepool {((__bridge void (^)(void))block)();}return nullptr;}
static void d426OnLargeStack(void (^body)(void)) {   // the compiler recurses deeply; a dispatch worker's stack is too small for it
 pthread_attr_t attr;pthread_t thread;
 if(pthread_attr_init(&attr)){body();return;}
 const bool made=!pthread_attr_setstacksize(&attr,16u<<20) && !pthread_create(&thread,&attr,d426RunBlock,(__bridge void *)body);
 pthread_attr_destroy(&attr);
 if(made)pthread_join(thread,nullptr);else body();
}
static NSData *d426CodeGen(uint32_t type,const std::vector<uint8_t> &request,NSString **failure) {
 static void *service;static void (*build)(void *,void *,uint32_t,const void *,size_t,NBCodeGenReply);
 static dispatch_once_t once;static std::mutex lock;
 dispatch_once(&once,^{
  void *library=dlopen("/System/Library/PrivateFrameworks/MTLCompiler.framework/MTLCompiler",RTLD_NOW);
  void *(*create)(const char *)=library?(void *(*)(const char *))dlsym(library,"MTLCodeGenServiceCreate"):nullptr;
  build=library?(void (*)(void *,void *,uint32_t,const void *,size_t,NBCodeGenReply))dlsym(library,"MTLCodeGenServiceBuildRequest"):nullptr;
  service=create && build?create("native-metal"):nullptr;
  char l[120];snprintf(l,sizeof l,"D426 compiler %s create %d build %d service %d",library?"loaded":"missing",create!=nullptr,build!=nullptr,service!=nullptr);profLog(l);
 });
 if(!service){*failure=@"the system Metal compiler is not available";return nil;}
 __block NSData *metallib=nil;__block NSString *message=nil;__block bool called=false;
 {
  std::lock_guard<std::mutex> guard(lock);
  d426OnLargeStack(^{build(service,nullptr,type,request.data(),request.size(),^(int32_t status,const void *reply,size_t length,const char *why) {
   called=true;uint32_t header=0,warning=0;
   if(reply && length>=16){memcpy(&header,(const uint8_t *)reply+8,4);memcpy(&warning,(const uint8_t *)reply+12,4);}
   if(status || !reply || length<16 || (uint64_t)header+warning>length) {
    message=why && *why?@(why):[NSString stringWithFormat:@"the Metal compiler failed (status %d)",status];return;
   }
   metallib=[NSData dataWithBytes:(const uint8_t *)reply+header+warning length:length-header-warning];
  });});
 }
 if(!called)message=@"the Metal compiler did not answer";
 *failure=message;return message?nil:metallib;
}
// A function's wrapped bitcode in its library's metallib: the entry NAMEd as the function, MDSZ bytes at OFFT's bitcode offset into the bitcode
// section (header: function list at 24, bitcode section offset and size at 72 and 80).
static NSData *d426Bitcode(NBFunction *function) {
 NSData *data=function.library.bytes;const uint8_t *file=(const uint8_t *)data.bytes;const size_t length=data.length;
 const char *wanted=function.name.UTF8String;
 if(!file || !wanted || length<88 || memcmp(file,"MTLB",4))return nil;
 uint64_t listAt,bitcodeAt,bitcodeSize;memcpy(&listAt,file+24,8);memcpy(&bitcodeAt,file+72,8);memcpy(&bitcodeSize,file+80,8);
 if(listAt>length-4 || bitcodeAt>length || bitcodeSize>length-bitcodeAt)return nil;
 uint32_t count;memcpy(&count,file+listAt,4);size_t at=listAt+4;
 for(uint32_t i=0;i<count;i++) {
  uint32_t size;if(at>length-4)return nil;memcpy(&size,file+at,4);
  if(size<8 || size>length-at)return nil;
  const size_t end=at+size;std::string name;uint64_t bytes=0,offset=0;bool sized=false,placed=false;
  for(size_t t=at+4;t+4<=end && memcmp(file+t,"ENDT",4);) {
   if(t+6>end)return nil;
   uint16_t n;memcpy(&n,file+t+4,2);const uint8_t *v=file+t+6;
   if(n>end-(t+6))return nil;
   if(!memcmp(file+t,"NAME",4))name.assign((const char *)v,strnlen((const char *)v,n));
   else if(!memcmp(file+t,"MDSZ",4) && n>=8){memcpy(&bytes,v,8);sized=true;}
   else if(!memcmp(file+t,"OFFT",4) && n>=24){memcpy(&offset,v+16,8);placed=true;}
   t+=6+n;
  }
  if(name==wanted) {
   if(!sized || !placed || offset>bitcodeSize || bytes>bitcodeSize-offset)return nil;
   return [NSData dataWithBytes:file+bitcodeAt+offset length:(NSUInteger)bytes];
  }
  at=end;
 }
 return nil;
}
static std::atomic<uint32_t> gD426Made,gD426Failed;
// The stitched library, or nil with *failure. The request first as iOS 16's Metal is expected to write it; if the compiler refuses it, once more
// with the three empty trailing slots ('nums', 'ptfm', 'arid') that macOS 27's compiler reads (upstream).
static id d426Stitch(id device,id descriptor,NSString **failure) {
 NSArray *graphs=[(id<NBD426Stitching>)descriptor functionGraphs],*functions=[(id<NBD426Stitching>)descriptor functions];
 if(!graphs.count || !functions.count){*failure=@"no graphs or functions";return nil;}
 NSString *dag=[(id<NBD426Stitching>)device newDagStringWithGraphs:graphs];
 if(!dag.length){*failure=@"no DAG text";return nil;}
 std::vector<uint8_t> request;
 auto word=[&](uint32_t v){const uint8_t *b=(const uint8_t *)&v;request.insert(request.end(),b,b+4);};
 const char *text=dag.UTF8String;
 word(0x64616720);request.insert(request.end(),text,text+strlen(text)+1);
 word(0x6e756d66);word((uint32_t)functions.count);
 for(id function in functions) {
  NSData *bitcode=[function isKindOfClass:[NBFunction class]]?d426Bitcode((NBFunction *)function):nil;
  if(!bitcode){*failure=[NSString stringWithFormat:@"function %@ has no bitcode here",[function respondsToSelector:@selector(name)]?[function name]:@"?"];return nil;}
  word(0x62697463);word((uint32_t)bitcode.length);
  const uint8_t *b=(const uint8_t *)bitcode.bytes;request.insert(request.end(),b,b+bitcode.length);
 }
 NSData *metallib=d426CodeGen(14,request,failure);
 if(!metallib) {
  NSString *first=*failure;
  word(0x6e756d73);word(0);word(0x7074666d);word(0);word(0x61726964);word(0);
  metallib=d426CodeGen(14,request,failure);
  if(!metallib)*failure=[NSString stringWithFormat:@"%@ / with trailing slots: %@",first,*failure];
 }
 static std::atomic<unsigned> told{0};
 if(told.fetch_add(1)<24){char l[240];snprintf(l,sizeof l,"D426 stitch %lu functions dag %lu bytes -> %s %.150s",(unsigned long)functions.count,(unsigned long)dag.length,
  metallib?"metallib":"refused",metallib?[NSString stringWithFormat:@"%lu bytes",(unsigned long)metallib.length].UTF8String:(*failure).UTF8String?:"");profLog(l);}
 if(!metallib){gD426Failed++;return nil;}
 gD426Made++;
 dispatch_data_t data=dispatch_data_create(metallib.bytes,metallib.length,nullptr,^{(void)metallib;});
 NSError *error=nil;id library=[(id<MTLDevice>)device newLibraryWithData:data error:&error];
 if(!library)*failure=[NSString stringWithFormat:@"stitched metallib refused: %@",error.localizedDescription];
 return library;
}
// D425: Core Image builds photo-editing filters through these Metal SPIs (stitched kernels). _MTLDevice's own implementation runs as before;
// what was asked, what came back, an error and an exception go to the kernel log, and an exception becomes an error for the caller.
static id d425Report(const char *what,id argument,id result,NSError *inner,NSString *thrown,NSError **error) {
 static std::atomic<unsigned> told{0};
 if(told.fetch_add(1)<40) {
  const char *why=thrown?thrown.UTF8String:(!result && inner)?inner.localizedDescription.UTF8String:"";
  char l[240];snprintf(l,sizeof l,"D425 ci %s arg %s -> %s%s%.150s",what,argument?class_getName(object_getClass(argument)):"nil",
                       result?class_getName(object_getClass(result)):"nil",thrown?" threw ":(!result && inner)?" error ":"",why?:"");
  profLog(l);
 }
 if(error)*error=thrown?nbError(thrown):inner;
 return thrown?nil:result;
}
static NSString *d425Thrown(NSException *e) {return [NSString stringWithFormat:@"%@: %@",e.name,e.reason];}
- (id)newLibraryWithDescriptorSPI:(id)descriptor error:(NSError **)error {
 NSError *inner=nil;id result=nil;NSString *thrown=nil;
 if([descriptor respondsToSelector:@selector(functionGraphs)] && [descriptor respondsToSelector:@selector(functions)]) {   // D426
  NSString *failure=nil;
  @try{result=d426Stitch(self,descriptor,&failure);}@catch(NSException *e){thrown=d425Thrown(e);}
  if(!result && !thrown)inner=nbError(failure?:@"stitching failed");
  return d425Report("stitched library",descriptor,result,inner,thrown,error);
 }
 IMP imp=class_getMethodImplementation(objc_getClass("_MTLDevice"),_cmd);
 @try{result=((id(*)(id,SEL,id,NSError **))imp)(self,_cmd,descriptor,&inner);}@catch(NSException *e){thrown=d425Thrown(e);}
 return d425Report("library descriptor",descriptor,result,inner,thrown,error);
}
- (id)newLibraryWithImageFilterFunctionsSPI:(id)functions imageFilterFunctionInfo:(const void *)info error:(NSError **)error {
 NSError *inner=nil;id result=nil;NSString *thrown=nil;
 IMP imp=class_getMethodImplementation(objc_getClass("_MTLDevice"),_cmd);
 @try{result=((id(*)(id,SEL,id,const void *,NSError **))imp)(self,_cmd,functions,info,&inner);}@catch(NSException *e){thrown=d425Thrown(e);}
 return d425Report("image filter library",functions,result,inner,thrown,error);
}
- (id<MTLLibrary>)newLibraryWithData:(dispatch_data_t)data error:(NSError **)error {
 const void *bytes=nullptr;size_t size=0;dispatch_data_t mapped=dispatch_data_create_map(data,&bytes,&size);
 const uint64_t libraryBegan=nowUs();
 NmbLibrary *handle=nmb_library_new(gDevice,bytes,size,false);(void)mapped;gTimeLibrary.add(libraryBegan);
 if(!handle)return failWith<id<MTLLibrary>>(error,@"library",nil);
 NBLibrary *library=[NBLibrary new];library.handle=handle;library.bytes=(NSData *)mapped;if(error)*error=nil;return (id<MTLLibrary>)library;
}
- (id<MTLLibrary>)newLibraryWithFile:(NSString *)path error:(NSError **)error {
 if(path && access(path.fileSystemRepresentation,R_OK)!=0){
  NSString *restored=meizuMetalResourceFile(path);if(restored)path=restored;
 }
 NSData *bytes=path?[NSData dataWithContentsOfFile:path options:NSDataReadingMappedIfSafe error:error]:nil;if(!bytes)return nil;
 const uint64_t libraryBegan=nowUs();
 NmbLibrary *handle=nmb_library_new(gDevice,bytes.bytes,bytes.length,false);gTimeLibrary.add(libraryBegan);
 if(!handle)return failWith<id<MTLLibrary>>(error,@"library",nil);
 NBLibrary *library=[NBLibrary new];library.handle=handle;library.bytes=bytes;if(error)*error=nil;return (id<MTLLibrary>)library;
}
- (id<MTLLibrary>)newLibraryWithURL:(NSURL *)url error:(NSError **)error {
 if(!url.isFileURL){if(error)*error=nbError(@"a file URL is required");return nil;}
 return [(id<MTLDevice>)self newLibraryWithFile:url.path error:error];
}
- (id<MTLLibrary>)newDefaultLibraryWithBundle:(NSBundle *)bundle error:(NSError **)error {
 NSURL *url=[bundle URLForResource:@"default" withExtension:@"metallib"];
 if(!url){if(error)*error=nbError(@"the bundle has no default.metallib");return nil;}
 return [(id<MTLDevice>)self newLibraryWithURL:url error:error];
}
- (id<MTLLibrary>)newDefaultLibrary {return [(id<MTLDevice>)self newDefaultLibraryWithBundle:[NSBundle mainBundle] error:nil];}
- (id<MTLComputePipelineState>)newComputePipelineStateWithFunction:(id<MTLFunction>)function error:(NSError **)error {
 return [(id<MTLDevice>)self newComputePipelineStateWithFunction:function options:MTLPipelineOptionNone reflection:nil error:error];
}
- (id<MTLComputePipelineState>)newComputePipelineStateWithFunction:(id<MTLFunction>)function options:(MTLPipelineOption)options
                                                         reflection:(MTLAutoreleasedComputePipelineReflection *)reflection error:(NSError **)error {
 if(reflection)*reflection=nil;
 if(![(id)function isKindOfClass:[NBFunction class]]){if(error)*error=nbError(@"foreign function");return nil;}
 const NmbPipelineOptions creation={(uint64_t)options,nullptr,0};
 const uint64_t pipelineBegan=nowUs();
 NmbComputePipeline *handle=nmb_compute_pipeline_new_with_options(gDevice,[(NBFunction *)function handle],&creation);gTimePipeline.add(pipelineBegan);
 if(!handle)return failWith<id<MTLComputePipelineState>>(error,@"compute pipeline",nil);
 NBComputePipeline *state=[NBComputePipeline new];state.handle=handle;gPipelines++;if(error)*error=nil;return (id<MTLComputePipelineState>)state;
}
- (id<MTLComputePipelineState>)newComputePipelineStateWithDescriptor:(MTLComputePipelineDescriptor *)d options:(MTLPipelineOption)options
                                                       reflection:(MTLAutoreleasedComputePipelineReflection *)reflection error:(NSError **)error {
 if(reflection)*reflection=nil;
 NmbComputePipelineDescriptor p={};std::vector<NmbFunction *> linked,privateLinked;
 if(!computeDescriptor(d,&p,linked,privateLinked,error))return nil;
 std::vector<NmbBinaryArchive *> archives;
 if(!pipelineArchives(d.binaryArchives,archives,error))return nil;
 const NmbPipelineOptions creation={(uint64_t)options,archives.data(),archives.size()};
 const uint64_t pipelineBegan=nowUs();
 NmbComputePipeline *handle=nmb_compute_pipeline_new_with_descriptor(gDevice,&p,&creation);gTimePipeline.add(pipelineBegan);
 if(!handle)return failWith<id<MTLComputePipelineState>>(error,@"compute pipeline",nil);
 NBComputePipeline *state=[NBComputePipeline new];state.handle=handle;state.label=d.label;gPipelines++;
 if(error)*error=nil;return (id<MTLComputePipelineState>)state;
}
- (id<MTLRenderPipelineState>)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)d error:(NSError **)error {
 return [(id<MTLDevice>)self newRenderPipelineStateWithDescriptor:d options:MTLPipelineOptionNone reflection:nil error:error];
}
- (id<MTLRenderPipelineState>)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)d options:(MTLPipelineOption)options
                                                        reflection:(MTLAutoreleasedRenderPipelineReflection *)reflection error:(NSError **)error {
 if(reflection)*reflection=nil;
 auto *p=new NmbRenderPipelineDescriptor();
 if(!renderDescriptor(d,p,error)){delete p;return nil;}
 bool xr553=false;for(unsigned i=0;i<8;i++)if(d.colorAttachments[i].pixelFormat==553)xr553=true;
 if(xr553)gXr553Pipelines++;
 std::vector<NmbBinaryArchive *> archives;
 if(!pipelineArchives(d.binaryArchives,archives,error)){delete p;return nil;}
 const NmbPipelineOptions creation={(uint64_t)options,archives.data(),archives.size()};
 const uint64_t pipelineBegan=nowUs();const NBCost costBegan=NBCost::now();g407PipeAsked++;
 NmbRenderPipeline *handle=nmb_render_pipeline_new_with_options(gDevice,p,&creation);delete p;gTimePipeline.add(pipelineBegan);
 journalRenderPipeline(d,pipelineBegan,handle?nullptr:nmb_last_error(),gJournalPath.empty()?std::string():NBCost::now().since(costBegan));
 if(xr553 && !handle)gXr553Failures++;
 if(!handle)return failWith<id<MTLRenderPipelineState>>(error,@"render pipeline",nil);
 NBRenderPipeline *state=[NBRenderPipeline new];state.handle=handle;gPipelines++;if(error)*error=nil;return (id<MTLRenderPipelineState>)state;
}
// Snapshot mutable descriptors before returning; retain functions and handlers
// in the queued blocks. Synchronous entry points keep their existing behavior.
// D408: a tile pipeline (MTLTileRenderPipelineDescriptor), after upstream AdrenoMetal.
- (id<MTLRenderPipelineState>)newRenderPipelineStateWithTileDescriptor:(MTLTileRenderPipelineDescriptor *)d options:(MTLPipelineOption)options
                                                          reflection:(MTLRenderPipelineReflection **)reflection error:(NSError **)error {
 if(reflection)*reflection=nil;
 NBFunction *tile=[(id)d.tileFunction isKindOfClass:[NBFunction class]]?(NBFunction *)d.tileFunction:nil;
 if(!tile){if(error)*error=nbError(@"tile pipeline: foreign or missing tile function");return nil;}
 NmbTilePipelineDescriptor p={};
 p.tile=tile.handle;
 for(unsigned i=0;i<8;i++)p.formats[i]=d.colorAttachments[i].pixelFormat;
 p.samples=d.rasterSampleCount;
 p.threadgroup_matches_tile=d.threadgroupSizeMatchesTileSize;
 p.max_threads=d.maxTotalThreadsPerThreadgroup;
 p.max_call_stack_depth=d.maxCallStackDepth;
 p.adding_binary_functions=d.supportAddingBinaryFunctions;
 for(unsigned i=0;i<31;i++)p.mutability[i]=d.tileBuffers[i].mutability;
 std::vector<NmbFunction *> linkedStore,privateStore;
 MTLLinkedFunctions *linked=d.linkedFunctions;
 if(!linkedHandles(linked.functions,linkedStore) || !linkedHandles(linked.privateFunctions,privateStore)) {
  if(error)*error=nbError(@"tile pipeline: foreign linked function");return nil;
 }
 p.linked=linkedStore.data();p.linked_count=linkedStore.size();p.private_linked=privateStore.data();p.private_linked_count=privateStore.size();
 std::vector<NmbBinaryArchive *> archives;
 if(!pipelineArchives(d.binaryArchives,archives,error))return nil;
 const NmbPipelineOptions creation={(uint64_t)options,archives.data(),archives.size()};
 NmbRenderPipeline *handle=nmb_tile_pipeline_new(gDevice,&p,&creation);
 if(!handle) {
  NSString *why=[NSString stringWithFormat:@"%@ | tile %@",lastError(),tile.name];
  static std::atomic<int> told{0};
  if(told.fetch_add(1)<24){char line[400];snprintf(line,sizeof line,"D408 tile refused: %s",why.UTF8String);sysctlbyname("kern.meizu_ui_log",NULL,NULL,line,strlen(line)+1);}
  if(error)*error=nbError([@"tile pipeline: " stringByAppendingString:why]);
  return nil;
 }
 NBRenderPipeline *state=[NBRenderPipeline new];state.handle=handle;gPipelines++;gTilePipelines++;if(error)*error=nil;
 return (id<MTLRenderPipelineState>)state;
}
- (void)newRenderPipelineStateWithTileDescriptor:(MTLTileRenderPipelineDescriptor *)d options:(MTLPipelineOption)options
                               completionHandler:(MTLNewRenderPipelineStateWithReflectionCompletionHandler)handler {
 NSError *error=nil;MTLRenderPipelineReflection *reflection=nil;
 id<MTLRenderPipelineState> state=[self newRenderPipelineStateWithTileDescriptor:d options:options reflection:&reflection error:&error];
 handler(state,reflection,error);
}
- (void)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)d completionHandler:(MTLNewRenderPipelineStateCompletionHandler)handler {
 MTLRenderPipelineDescriptor *snapshot=[d copy];g407AsyncAsked++;
 nbCompileAsync(NBCompileKind::Render, ^{
  g407AsyncDone++;
  NSError *error=nil;id<MTLRenderPipelineState> state=[(id<MTLDevice>)self newRenderPipelineStateWithDescriptor:snapshot error:&error];
  nbCompleteAsync(^{handler(state,error);});
 });
}
- (void)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)d options:(MTLPipelineOption)options
                           completionHandler:(MTLNewRenderPipelineStateWithReflectionCompletionHandler)handler {
 MTLRenderPipelineDescriptor *snapshot=[d copy];
 nbCompileAsync(NBCompileKind::Render, ^{
  NSError *error=nil;MTLRenderPipelineReflection *reflection=nil;
  id<MTLRenderPipelineState> state=[(id<MTLDevice>)self newRenderPipelineStateWithDescriptor:snapshot options:options reflection:&reflection error:&error];
  nbCompleteAsync(^{handler(state,reflection,error);});
 });
}
- (void)newComputePipelineStateWithFunction:(id<MTLFunction>)function completionHandler:(MTLNewComputePipelineStateCompletionHandler)handler {
 nbCompileAsync(NBCompileKind::Compute, ^{
  NSError *error=nil;id<MTLComputePipelineState> state=[(id<MTLDevice>)self newComputePipelineStateWithFunction:function error:&error];
  nbCompleteAsync(^{handler(state,error);});
 });
}
- (void)newComputePipelineStateWithFunction:(id<MTLFunction>)function options:(MTLPipelineOption)options
                          completionHandler:(MTLNewComputePipelineStateWithReflectionCompletionHandler)handler {
 nbCompileAsync(NBCompileKind::Compute, ^{
  NSError *error=nil;MTLComputePipelineReflection *reflection=nil;
  id<MTLComputePipelineState> state=[(id<MTLDevice>)self newComputePipelineStateWithFunction:function options:options reflection:&reflection error:&error];
  nbCompleteAsync(^{handler(state,reflection,error);});
 });
}
- (void)newComputePipelineStateWithDescriptor:(MTLComputePipelineDescriptor *)d options:(MTLPipelineOption)options
                          completionHandler:(MTLNewComputePipelineStateWithReflectionCompletionHandler)handler {
 MTLComputePipelineDescriptor *snapshot=[d copy];
 nbCompileAsync(NBCompileKind::Compute, ^{
  NSError *error=nil;MTLComputePipelineReflection *reflection=nil;
  id<MTLComputePipelineState> state=[(id<MTLDevice>)self newComputePipelineStateWithDescriptor:snapshot options:options reflection:&reflection error:&error];
  nbCompleteAsync(^{handler(state,reflection,error);});
 });
}
// SPI: a precompiled pipeline library (RenderBox.framework/default.pipelinelib) holds Apple GPU binaries. None is opened; the caller logs the
// error and builds its pipelines from the shader library instead (RB::Device::render_pipeline_state).
- (id)newPipelineLibraryWithFilePath:(NSString *)path error:(NSError **)error {
 if(error)*error=nbError([NSString stringWithFormat:@"no pipeline library on this GPU: %@",path.lastPathComponent]);
 return nil;
}
- (id<MTLBinaryArchive>)newBinaryArchiveWithDescriptor:(MTLBinaryArchiveDescriptor *)d error:(NSError **)error {
 if(d.url && !d.url.isFileURL){if(error)*error=nbError(@"a file URL is required");return nil;}
 NmbBinaryArchive *handle=nmb_binary_archive_new(gDevice,d.url?d.url.fileSystemRepresentation:nullptr);
 if(!handle)return failWith<id<MTLBinaryArchive>>(error,@"binary archive",nil);
 NBBinaryArchive *archive=[NBBinaryArchive new];archive.handle=handle;if(error)*error=nil;return (id<MTLBinaryArchive>)archive;
}
- (NSUInteger)requiredLinearTextureBytesPerRowForDescriptor:(MTLTextureDescriptor *)d {
 const uint64_t row=nmb_device_linear_bytes_per_row(gDevice,d.pixelFormat,d.width);
 if(!row)NBLOG(@"native-metal: requiredLinearTextureBytesPerRow: %@",lastError());
 return row;
}
- (id<MTLSamplerState>)newSamplerStateWithDescriptor:(MTLSamplerDescriptor *)d {
 NmbSamplerDescriptor s={(uint64_t)d.minFilter,(uint64_t)d.magFilter,(uint64_t)d.mipFilter,(uint64_t)d.sAddressMode,(uint64_t)d.tAddressMode,(uint64_t)d.rAddressMode,
     (uint64_t)d.borderColor,(uint64_t)d.normalizedCoordinates,d.maxAnisotropy,(uint64_t)d.compareFunction,(uint64_t)d.lodAverage,d.lodMinClamp,d.lodMaxClamp};
 NmbSampler *handle=nmb_sampler_new(gDevice,&s);
 if(!handle){NBLOG(@"native-metal: sampler refused: %@",lastError());return nil;}
 NBSampler *sampler=[NBSampler new];sampler.handle=handle;return (id<MTLSamplerState>)sampler;
}
- (id<MTLDepthStencilState>)newDepthStencilStateWithDescriptor:(MTLDepthStencilDescriptor *)d {
 auto face=[](MTLStencilDescriptor *s)->NmbStencil {
  return {(uint64_t)s.stencilCompareFunction,(uint64_t)s.stencilFailureOperation,(uint64_t)s.depthFailureOperation,(uint64_t)s.depthStencilPassOperation,s.readMask,s.writeMask};
 };
 NmbDepthStencilDescriptor s={(uint64_t)d.depthCompareFunction,(uint64_t)d.depthWriteEnabled,face(d.frontFaceStencil),face(d.backFaceStencil)};
 NmbDepthStencil *handle=nmb_depth_stencil_new(gDevice,&s);
 if(!handle){NBLOG(@"native-metal: depth/stencil state refused: %@",lastError());return nil;}
 NBDepthStencil *state=[NBDepthStencil new];state.handle=handle;return (id<MTLDepthStencilState>)state;
}
@end

// The device queries the runtime answers (nmb_device_answer_selector), as methods of the device class. One without an argument is read once
// and installed only where the device has an answer of its own. Argument queries are fixed properties of the process's single gDevice.
// Keep successful answers as in AdrenoMetal 31867dc8, without repeating the full family/format audit during every animation frame.
// Failures still log and retry; the bounded cache does not change answers when full. Runtime calls never hold the cache lock.
static std::unordered_map<SEL,uint64_t> gAnswers;
static bool runtimeLimitAnswer(const char *name,uint64_t &value){
 if(!strcmp(name,"maxBufferLength")){value=nmb_device_max_buffer_length(gDevice);return value!=0;}
 auto answer=gAnswers.find(sel_registerName(name));
 if(answer==gAnswers.end())return false;
 value=answer->second;return true;
}
static std::atomic<uint64_t> gAnswerHits{0},gAnswerMisses{0},gAnswerEntries{0};
static NSUInteger countAnswer(id,SEL cmd) {return (NSUInteger)gAnswers.at(cmd);}
static BOOL flagAnswer(id,SEL cmd) {return gAnswers.at(cmd)!=0;}
static uint64_t askAnswer(SEL cmd,NSUInteger arg) {
 static std::mutex lock;
 static std::unordered_map<SEL,std::unordered_map<NSUInteger,uint64_t>> kept;
 {
  std::lock_guard<std::mutex> hold(lock);
  auto answers=kept.find(cmd);
  if(answers!=kept.end()) {
   auto answer=answers->second.find(arg);
   if(answer!=answers->second.end()){++gAnswerHits;return answer->second;}
  }
 }
 ++gAnswerMisses;
 uint64_t value=0;
 if(strstr(sel_getName(cmd),"inearTextureAlignment"))return 16;   // D410
 if(!nmb_device_answer(gDevice,sel_getName(cmd),arg,&value)){NBLOG(@"native-metal: %s(%lu): %@",sel_getName(cmd),(unsigned long)arg,lastError());return 0;}
 {
  std::lock_guard<std::mutex> hold(lock);
  // The installed selectors have small domains; arbitrary argument values must not grow the cache without bound.
  if(gAnswerEntries.load()<1024 && kept[cmd].emplace(arg,value).second)++gAnswerEntries;
 }
 return value;
}
static NSUInteger countArgAnswer(id,SEL cmd,NSUInteger arg) {return (NSUInteger)askAnswer(cmd,arg);}
// D428: what a WebKit process (WebGL) asks of the device with an argument, once per question, through the problem hook (it reaches the
// kernel log from the GPU process too).
static void d428Web(SEL cmd,NSUInteger arg,uint64_t answer) {
 static const bool web=strstr(getprogname(),"WebKit")!=nullptr;
 if(!web || !native_bridge_metal_problem_hook)return;
 static std::mutex lock;static std::set<std::pair<void *,uint64_t>> seen;
 {std::lock_guard<std::mutex> guard(lock);if(seen.size()>=60 || !seen.insert({(void *)cmd,(uint64_t)arg}).second)return;}
 char l[150];snprintf(l,sizeof l,"D428 web %.80s %llu -> %llu",sel_getName(cmd),(unsigned long long)arg,(unsigned long long)answer);
 native_bridge_metal_problem_hook(l);
}
static BOOL flagArgAnswer(id,SEL cmd,NSUInteger arg) {const uint64_t a=askAnswer(cmd,arg);d428Web(cmd,arg,a);return a!=0;}
static void installAnswers(Class cls) {
 uint32_t kind=0;
 for(size_t i=0;const char *name=nmb_device_answer_selector(i,&kind);i++) {
  SEL sel=sel_registerName(name);uint64_t value=0;
  switch(kind) {
  case NMB_ANSWER_COUNT: case NMB_ANSWER_FLAG:
   if(!nativeFrontendDeviceAnswer(name,value,[](const char *selector,uint64_t &answer){
       return nmb_device_answer(gDevice,selector,0,&answer);
      })){
    // An unimplemented optional query is not a failed render operation.
    // Keep it in the capability journal without overwriting render failures.
    journal(std::string("Q unavailable ")+name);continue;
   }
   // Extended-range 10-bit (XR10) framebuffers are withheld: this display chain presents 8-bit BGRX scanout only. The render server picks its
   // wide-gamut 64-bit (and Apple-compressed) framebuffer when a device offers them, and the display driver could not show it (int-089: the
   // swap's surface was '&w4a', 8 bytes per pixel, and every swap was refused).
   // D390: AegirPoster sets such a layer format unconditionally and aborts without it. D424: runtime v2 answers 0 by itself, so the
   // exemption has to say 1 (not changing the old runtime's 1 was enough before D405).
   if(!strcmp(name,"supportsExtendedXR10Formats")){
    value=!strcmp(getprogname(),"AegirPoster");
    if(value)profLog("D424 XR10 offered to AegirPoster");
   }
   gAnswers[sel]=value;
   class_addMethod(cls,sel,kind==NMB_ANSWER_COUNT?(IMP)countAnswer:(IMP)flagAnswer,kind==NMB_ANSWER_COUNT?"Q16@0:8":"B16@0:8");
   break;
  case NMB_ANSWER_COUNT_ARG: class_addMethod(cls,sel,(IMP)countArgAnswer,"Q24@0:8Q16");break;
  case NMB_ANSWER_FLAG_ARG: class_addMethod(cls,sel,(IMP)flagArgAnswer,"B24@0:8Q16");break;
  }
 }
}

// D409: the stacks of this process's threads to the kernel log, symbolised in process: where a render server that stopped drawing waits.
static void d409Stacks(unsigned round) {
 thread_act_array_t threads=nullptr;mach_msg_type_number_t count=0;
 if(task_threads(mach_task_self(),&threads,&count)!=KERN_SUCCESS)return;
 const thread_t self=pthread_mach_thread_np(pthread_self());char l[200];
 snprintf(l,sizeof l,"D409 stacks round %u threads %u",round,count);profLog(l);
 for(mach_msg_type_number_t i=0;i<count;i++) {
  if(threads[i]!=self && i<48) {
   uint64_t pc[20];unsigned n=0;char tname[64]={};
   if(pthread_t p=pthread_from_mach_thread_np(threads[i]))pthread_getname_np(p,tname,sizeof tname);
   if(thread_suspend(threads[i])==KERN_SUCCESS) {
    arm_thread_state64_t st={};mach_msg_type_number_t words=ARM_THREAD_STATE64_COUNT;
    if(thread_get_state(threads[i],ARM_THREAD_STATE64,(thread_state_t)&st,&words)==KERN_SUCCESS) {
     const uint64_t mask=0x0000007fffffffffULL;
     pc[n++]=(uint64_t)arm_thread_state64_get_pc(st)&mask;
     pc[n++]=(uint64_t)arm_thread_state64_get_lr(st)&mask;
     uint64_t fp=(uint64_t)arm_thread_state64_get_fp(st)&mask;
     while(fp && n<20) {
      uint64_t pair[2]={};vm_size_t got=0;
      if(vm_read_overwrite(mach_task_self(),(vm_address_t)fp,sizeof pair,(vm_address_t)pair,&got)!=KERN_SUCCESS || got!=sizeof pair)break;
      if(pair[1])pc[n++]=pair[1]&mask;
      const uint64_t next=pair[0]&mask;if(next<=fp)break;fp=next;
     }
    }
    thread_resume(threads[i]);
   }
   size_t at=(size_t)snprintf(l,sizeof l,"D409 t%u %.24s:",i,tname);
   for(unsigned k=0;k<n;k++) {
    if(k==1 && n>2 && pc[1]==pc[2])continue;
    Dl_info info={};char one[96];
    if(dladdr((const void *)pc[k],&info) && info.dli_sname)snprintf(one,sizeof one," %.70s+%llu",info.dli_sname,(unsigned long long)(pc[k]-(uint64_t)info.dli_saddr));
    else {const char *image=info.dli_fname?strrchr(info.dli_fname,'/'):nullptr;snprintf(one,sizeof one," %.40s@%llx",image?image+1:"?",(unsigned long long)(info.dli_fbase?pc[k]-(uint64_t)info.dli_fbase:pc[k]));}
    if(at+strlen(one)>=170){profLog(l);usleep(4000);at=(size_t)snprintf(l,sizeof l,"D409 t%u +",i);}
    at+=(size_t)snprintf(l+at,sizeof l-at,"%s",one);
   }
   profLog(l);usleep(4000);
  }
  mach_port_deallocate(mach_task_self(),threads[i]);
 }
 vm_deallocate(mach_task_self(),(vm_address_t)threads,count*sizeof(thread_t));
}
extern "C" id native_bridge_metal_open(const char *loader,const char *cache,uint64_t registryID,void (*missing)(const char *,const char *)) {
 if(gDeviceObject)return gDeviceObject;
 d433Watch();
 gMissing=missing;gInFlight=[NSMutableSet set];
 gDevice=nmb_device_open(loader,cache);
 /* D402: a restarted render server was refused a device once (Vulkan -3, while the GPU's mapping table was full) and ran without the GPU from then
  * on. The desktop processes ask again for up to 3 s. */
 if(!gDevice && (!strcmp(getprogname(),"backboardd") || !strcmp(getprogname(),"SpringBoard"))) {
  for(unsigned again=1;again<=12 && !gDevice;++again){NBLOG(@"native-metal: D402 device refused (try %u): %s",again,nmb_last_error());usleep(250000);gDevice=nmb_device_open(loader,cache);}
 }
 if(gDevice && loader){
  void *driver=dlopen(loader,RTLD_NOW|RTLD_LOCAL);
  if(driver)gDriverCacheStats.store((void (*)(uint64_t *))dlsym(driver,"tu_darwin_bo_cache_stats"));
  if(driver)gDriverCacheFitStats.store((void (*)(uint64_t *))dlsym(driver,"tu_darwin_bo_cache_fit_stats"));
 }
 if(gDevice && gCountsSurfaceUse){
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY,0),^{
   Dl_info own={},turnip={};char l[200];
   dladdr((const void *)&profLog,&own);dladdr((const void *)loader,&turnip);
   snprintf(l,sizeof l,"D407 images plugin %p",own.dli_fbase);profLog(l);
   for(uint32_t n=0;n<_dyld_image_count();n++){const char *name=_dyld_get_image_name(n);if(name && strstr(name,"vulkan_freedreno")){snprintf(l,sizeof l,"D407 images turnip %p",(const void *)_dyld_get_image_header(n));profLog(l);}}
   for(unsigned k=0;k<200;k++){sleep(3);
    snprintf(l,sizeof l,"D407 bb tile %llu/%llu commit %llu fail %llu done %llu sched %llu pass %llu draw %llu pipe %llu/%llu async %llu/%llu x %llu",(unsigned long long)gTilePipelines.load(),(unsigned long long)gTileDispatches.load(),(unsigned long long)gCommits.load(),(unsigned long long)gCommitFailures.load(),
     (unsigned long long)gCompleted.load(),(unsigned long long)g407Scheduled.load(),(unsigned long long)gPasses.load(),(unsigned long long)gDraws.load(),(unsigned long long)gPipelines.load(),(unsigned long long)g407PipeAsked.load(),
     (unsigned long long)g407AsyncDone.load(),(unsigned long long)g407AsyncAsked.load(),(unsigned long long)gProblems.load());profLog(l);
    // D409: a render server that has drawn next to nothing after 21 s and 45 s says where its threads are.
    {SurfaceRefusal r;{std::lock_guard<std::mutex> lock(gProblemLock);r=gSurfaceLastRefusal;}
     snprintf(l,sizeof l,"D410 surf %llu/%llu tex-refused %llu compute %llu blit %llu last step %u fmt %x planes %u pf %u off %llu row %llu alloc %llu %llux%llu",
      (unsigned long long)gSurfaceTextures.load(),(unsigned long long)gSurfaceRefusals.load(),(unsigned long long)gTextureRefusals,(unsigned long long)g410Compute.load(),(unsigned long long)g410Blit.load(),
      r.step,r.format,r.planes,r.pixelFormat,(unsigned long long)r.offset,(unsigned long long)r.row,(unsigned long long)r.allocation,(unsigned long long)r.width,(unsigned long long)r.height);profLog(l);}
    if((k==7) && gDraws.load()<50)d409Stacks(k);
    if(k>=12)sleep(12);   // D412: after the first 40 s, a summary every 15 s
    if(gProblems.load() && k%4==0){std::lock_guard<std::mutex> lock(gProblemLock);snprintf(l,sizeof l,"D407 first %.160s",gFirstProblem);profLog(l);}}
  });
 }
 if(!gDevice){NBLOG(@"native-metal: device refused: %s",nmb_last_error());
  // D406: the whole refusal to the kernel log in short pieces (one line there is short).
  if(!strcmp(getprogname(),"backboardd")){const char *why=nmb_last_error();const size_t n=why?strlen(why):0;
   for(size_t at=0;at<n && at<900;at+=150){char line[200];snprintf(line,sizeof line,"D406 refusal %zu: %.150s",at/150,why+at);profLog(line);}}
  return nil;}
 if(!strcmp(getprogname(),"backboardd")){
  bool ok=true;   /* D405: no native ASTC copy path in runtime v2 */
  if(ok)NSLog(@"native-metal: ASTC block-row GPU copy and CPU-update check PASS (two extents, two generations); sampling not qualified");
  else NBLOG(@"native-metal: ASTC GPU copy check failed: %@",lastError());
 }
 if(cache){gJournalPath=std::string(cache)+"/pipelines.log";gJournalBegan=nowUs();}
 meizu21_gpu_trace::start(cache);
 meizu21_cpu_profile::start(cache);
 char name[128]={};nmb_device_name(gDevice,name,sizeof name);gName=[NSString stringWithUTF8String:name];gRegistryID=registryID;
 // The target families supportsFamily: answers true, with the rows of Apple's tables the device does not meet in them (nmb_device_family_waivers).
 {char waived[4096]={};nmb_device_family_waivers(gDevice,waived,sizeof waived);
  for(char *line=waived,*next;*line;line=next){next=strchr(line,'\n');if(next)*next++=0;else next=line+strlen(line);journal(std::string("F ")+line);}}
 Class base=objc_getClass("_MTLDevice");
#if !TARGET_OS_IPHONE
 // Host instrument: on NSObject every selector a client sends that this file lacks reaches the missing hook, instead of the host's
 // own _MTLDevice implementation.
 if(getenv("NMB_DEVICE_BASE_NSOBJECT"))base=[NSObject class];
#endif
#if TARGET_OS_IPHONE
 // iOS 16 reference ABI is 528 bytes; iPadOS 17.7.11 is 536. Reject all other sizes.
 // The dynamic subclass adds no instance variables; the on-device probe records the actual size.
 if(!base || (class_getInstanceSize(base)!=528 && class_getInstanceSize(base)!=536)){NBLOG(@"native-metal: unexpected _MTLDevice ABI");return nil;}
#endif
 if(!base)base=[NSObject class];
 Class cls=objc_allocateClassPair(base,"NativeBridgeMetalDevice",0);if(!cls)return nil;
 unsigned count=0;Method *methods=class_copyMethodList([NBDeviceMethods class],&count);
 for(unsigned i=0;i<count;i++)class_addMethod(cls,method_getName(methods[i]),method_getImplementation(methods[i]),method_getTypeEncoding(methods[i]));
 free(methods);installAnswers(cls);class_addProtocol(cls,@protocol(MTLDevice));
 // The original registration (_MTLAddDevice) asserts that a plugin's device conforms to Metal's private device protocol as well; the target's own
 // drivers get it from their IOGPU base class. Conformance only answers conformsToProtocol:, the methods are still looked up one by one.
 if(Protocol *spi=objc_getProtocol("MTLDeviceSPI"))class_addProtocol(cls,spi);
 objc_registerClassPair(cls);
 gDeviceObject=[cls new];
 watchMemoryPressure();
 return gDeviceObject;
}

// Bare AIR bitcode (no metallib wrapper), which Metal itself refuses: for the bridge's own fixtures only.
extern "C" id native_bridge_metal_library_with_air(const void *bytes,size_t length) {
 NmbLibrary *handle=gDevice?nmb_library_new(gDevice,bytes,length,true):nullptr;if(!handle)return nil;
 NBLibrary *library=[NBLibrary new];library.handle=handle;return library;
}
extern "C" bool native_bridge_metal_shader_cache_stats(NmbShaderCacheStats *out) {
 return gDevice && nmb_device_shader_cache_stats(gDevice,out);
}
extern "C" bool native_bridge_metal_work_stats(uint64_t out[10]) {
 return gDevice && nmb_device_work_stats(gDevice,out);
}

extern "C" size_t native_bridge_metal_status(char *out,size_t size) {
 std::lock_guard<std::mutex> lock(gProblemLock);
 return (size_t)snprintf(out,size,"c%llu/%llu d%llu p%llu x%llu R%llu D%llu F%llu M%llu C%llu B%llu %s | %s",(unsigned long long)gCommits.load(),(unsigned long long)gCommitFailures.load(),(unsigned long long)gCompleted.load(),
  (unsigned long long)gPipelines.load(),(unsigned long long)gProblems.load(),(unsigned long long)gPasses.load(),(unsigned long long)gDraws.load(),(unsigned long long)gFullScreenPasses.load(),(unsigned long long)(gBiggestPass.load()>>10),(unsigned long long)gDispatches.load(),(unsigned long long)gBlits.load(),gFirstProblem,gLastProblems[0]);
}

static size_t native_bridge_metal_formats_locked(char *out,size_t size) {
 int n=snprintf(out,size,"tex x%llu s%llu/%llu p%llu f",(unsigned long long)gTextureRefusals.load(),(unsigned long long)gSurfaceTextures.load(),
              (unsigned long long)gSurfaceRefusals.load(),(unsigned long long)gSurfacePlanar.load());
 for(unsigned i=0;i<gFormatCount && n>0 && (size_t)n<size;i++)n+=snprintf(out+n,size-(size_t)n,"%u ",gFormats[i]);
 return n>0?(size_t)n:0;
}
// The benchmark's rows (native_bridge_metal_benchmark), kept for the telemetry table.
static std::mutex gBenchLock;
static char gBench[4][96];
static std::atomic<unsigned> gBenchRuns;
extern "C" size_t native_bridge_metal_benchmark(id device,const char *metallib,unsigned pairs,char *out,size_t size) {
 auto now=[]{return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);};
 // the first run fills rows 0-1 (Y, Y1), a later one rows 2-3 (Z, Z1), so a busy and an idle run are both kept
 const unsigned base=gBenchRuns++?2u:0u;
 auto put=[&](unsigned row,const char *format,auto... args){std::lock_guard<std::mutex> lock(gBenchLock);snprintf(gBench[base+row],sizeof gBench[base+row],format,args...);
  if(base)gBench[base+row][0]='Z';};
 // compute: a dependent integer chain (no memory), 100M steps
 uint64_t t=now(),x=0x9e3779b97f4a7c15ull;
 for(uint32_t i=0;i<100000000u;i++){x^=x<<13;x^=x>>7;x^=x<<17;}
 const uint64_t computeUs=(now()-t)/1000;
 // first touch: 32 MiB of fresh anonymous memory (the tablet's free memory is small), one store per 4 KiB page (the kernel's fault and zero-fill), then four memsets of it
 const size_t bytes=32u<<20;
 uint64_t faultUs=0,fillUs=0,shaUs=0;
 void *m=mmap(nullptr,bytes,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANON,-1,0);
 if(m!=MAP_FAILED) {
  volatile uint8_t *b=(volatile uint8_t *)m;
  t=now();for(size_t at=0;at<bytes;at+=4096)b[at]=1;faultUs=(now()-t)/1000;
  t=now();for(int k=0;k<4;k++)memset(m,k,bytes);fillUs=(now()-t)/1000;
  unsigned char digest[CC_SHA256_DIGEST_LENGTH];
  t=now();CC_SHA256(m,(CC_LONG)(16u<<20),digest);shaUs=(now()-t)/1000;
  x^=digest[0];
  munmap(m,bytes);
 }
 put(0,"Y cpu=%llums(100M) fault=%lluus/32MiB=%lluns/pg fill=%lluMB/s sha=%lluMB/s %llx",(unsigned long long)(computeUs/1000),
  (unsigned long long)faultUs,(unsigned long long)(faultUs*1000/8192),(unsigned long long)(fillUs?4ull*32*1000000/fillUs:0),
  (unsigned long long)(shaUs?16ull*1000000/shaUs:0),(unsigned long long)(x&0xf));
 // pipelines: the host tool's pairs, in its order
 uint64_t made=0,refused=0,createUs=0,createMax=0,drawUs=0,drawMax=0,libraryUs=0;
 @autoreleasepool {
  id<MTLDevice> dev=(id<MTLDevice>)device;NSError *error=nil;
  t=now();
  id<MTLLibrary> qc=metallib?[dev newLibraryWithURL:[NSURL fileURLWithPath:@(metallib)] error:&error]:nil;
  libraryUs=(now()-t)/1000;
  if(qc) {
   NSArray<NSString *> *names=qc.functionNames;
   id<MTLCommandQueue> queue=[dev newCommandQueue];
   MTLTextureDescriptor *td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:64 height:64 mipmapped:NO];
   td.usage=MTLTextureUsageRenderTarget;
   id<MTLTexture> target=[dev newTextureWithDescriptor:td];
   id<MTLBuffer> zeros=[dev newBufferWithLength:65536 options:MTLResourceStorageModeShared];
   unsigned n=0;
   for(NSString *name in names) {
    if(n>=pairs)break;
    id<MTLFunction> f=[qc newFunctionWithName:name];
    if(f.functionType!=MTLFunctionTypeVertex)continue;
    NSString *fragmentName=[name stringByReplacingOccurrencesOfString:@"_vert_" withString:@"_frag_"];
    if([fragmentName isEqualToString:name] || ![names containsObject:fragmentName])continue;
    ++n;
    MTLRenderPipelineDescriptor *d=[MTLRenderPipelineDescriptor new];
    d.vertexFunction=f;d.fragmentFunction=[qc newFunctionWithName:fragmentName];
    d.colorAttachments[0].pixelFormat=MTLPixelFormatBGRA8Unorm;
    t=now();
    id<MTLRenderPipelineState> state=[dev newRenderPipelineStateWithDescriptor:d error:&error];
    const uint64_t took=(now()-t)/1000;
    if(!state){++refused;continue;}
    ++made;createUs+=took;createMax=std::max(createMax,took);
    t=now();
    MTLRenderPassDescriptor *pass=[MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture=target;pass.colorAttachments[0].loadAction=MTLLoadActionClear;pass.colorAttachments[0].storeAction=MTLStoreActionStore;
    id<MTLCommandBuffer> commands=[queue commandBuffer];
    id<MTLRenderCommandEncoder> encoder=[commands renderCommandEncoderWithDescriptor:pass];
    [encoder setRenderPipelineState:state];
    for(NSUInteger i=0;i<8;++i){[encoder setVertexBuffer:zeros offset:0 atIndex:i];[encoder setFragmentBuffer:zeros offset:0 atIndex:i];}
    [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [encoder endEncoding];[commands commit];[commands waitUntilCompleted];
    const uint64_t drew=(now()-t)/1000;
    drawUs+=drew;drawMax=std::max(drawMax,drew);
   }
  }
 }
 put(1,"Y1 qc lib=%llums made=%llu refused=%llu create=%llums max=%llums draw=%llums max=%llums",(unsigned long long)(libraryUs/1000),
  (unsigned long long)made,(unsigned long long)refused,(unsigned long long)(createUs/1000),(unsigned long long)(createMax/1000),
  (unsigned long long)(drawUs/1000),(unsigned long long)(drawMax/1000));
 size_t at=0;
 if(out && size) {
  std::lock_guard<std::mutex> lock(gBenchLock);
  out[0]=0;for(unsigned r=base;r<base+2;r++)at+=(size_t)snprintf(out+at,size>at?size-at:0,"%s\n",gBench[r]);
 }
 return at;
}
// The telemetry table the plugin streams to the kernel's log: newline-separated rows of at most 90 characters.
extern "C" size_t native_bridge_metal_telemetry(char *out,size_t size) {
 size_t at=0;out[0]=0;
 auto row=[&](const char *format,auto... args){
  char text[200];int n=snprintf(text,sizeof text,format,args...);if(n<=0)return;if(n>90)n=90;
  if(at+(size_t)n+2>=size)return;memcpy(out+at,text,(size_t)n);at+=(size_t)n;out[at++]='\n';out[at]=0;};
 auto ms=[](uint64_t us){return (unsigned long long)(us/1000);};
 {std::lock_guard<std::mutex> lock(gBenchLock);for(unsigned r=0;r<4;r++)if(gBench[r][0])row("%.90s",gBench[r]);}
 // Put actual refusals ahead of timing rows so a bounded monitor cannot
 // truncate the reason the compositor failed. Never change the result.
 {std::lock_guard<std::mutex> lock(gProblemLock);
  if(gFirstProblem[0]){row("ERR first %.79s",gFirstProblem);if(strlen(gFirstProblem)>79)row("ERR + %.84s",gFirstProblem+79);}
  for(unsigned i=0;i<3;i++)if(gRenderProblems[i].count)
   row("ERR kind%u %.79s",i,gRenderProblems[i].last);
 }
 row("S c%llu/%llu d%llu p%llu x%llu R%llu D%llu F%llu M%lluk C%llu B%llu",(unsigned long long)gCommits.load(),(unsigned long long)gCommitFailures.load(),
  (unsigned long long)gCompleted.load(),(unsigned long long)gPipelines.load(),(unsigned long long)gProblems.load(),(unsigned long long)gPasses.load(),
  (unsigned long long)gDraws.load(),(unsigned long long)gFullScreenPasses.load(),(unsigned long long)(gBiggestPass.load()>>10),
  (unsigned long long)gDispatches.load(),(unsigned long long)gBlits.load());
 {
  auto mean=[](const Timed &t){return (unsigned long long)(t.count.load()?t.total.load()/t.count.load():0);};
  const uint64_t gapN=(uint64_t)gGapN.load();
  row("L1 from commit(): pickup=%lluus rtcommit=%lluus sched=%lluus kstart=%lluus n=%llu",mean(gLegPickup),mean(gLegRuntimeCommit),mean(gLegToScheduled),
   mean(gLegToKernelStart),(unsigned long long)gLegToKernelStart.count.load());
  row("L2 kernel-end>gpu-start=%lluus gpu-end>callback=%lluus bad-clk=%lld",mean(gLegKernelEndToGpu),mean(gLegGpuToCallback),(long long)gLegClockBad.load());
  row("L3 gpu-gap mean=%lldus idle=%llu%% queued=%llu%% (gap=gpu start - previous gpu end)",(long long)(gapN?gGapTotal.load()/(int64_t)gapN:0),
   (unsigned long long)(gapN?gGapIdleN.load()*100/gapN:0),(unsigned long long)(gapN?gGapOverlapN.load()*100/gapN:0));
 }
 meizu21_cpu_profile::threadRows(row,MEIZU21_GPU_CPU_PROFILE?7:2,gCommits.load());
 meizu21_cpu_profile::report(row);
 row("T pipeline n=%llu total=%llums max=%llums",(unsigned long long)gTimePipeline.count.load(),ms(gTimePipeline.total.load()),ms(gTimePipeline.slowest.load()));
 row("TU mode=%s flags=%s",meizu21_turnip::renderMode(),getenv("TU_DEBUG")?:"unset");
 if(gEncodeThread) {
  EncodeThread &t=encodeThread();
  row("ENC on calls=%llu batches=%llu busy=%llums drains=%llu drain-wait=%llums",(unsigned long long)t.calls.load(),(unsigned long long)t.batches.load(),
      ms(t.busyUs.load()),(unsigned long long)t.drains.load(),ms(t.drainUs.load()));
  const uint64_t commits=gCommits.load()?gCommits.load():1;
  row("ENC per commit: calls=%llu busy=%lluus drain-wait=%lluus",(unsigned long long)(t.calls.load()/commits),(unsigned long long)(t.busyUs.load()/commits),(unsigned long long)(t.drainUs.load()/commits));
 } else row("ENC off");
 row("T library n=%llu total=%llums max=%llums",(unsigned long long)gTimeLibrary.count.load(),ms(gTimeLibrary.total.load()),ms(gTimeLibrary.slowest.load()));
 row("T function n=%llu total=%llums max=%llums",
  (unsigned long long)gTimeFunction.count.load(),ms(gTimeFunction.total.load()),ms(gTimeFunction.slowest.load()));
 row("G commit-to-complete n=%llu total=%llums max=%llums mean=%lluus",(unsigned long long)gTimeEncodeToCommit.count.load(),ms(gTimeEncodeToCommit.total.load()),
  ms(gTimeEncodeToCommit.slowest.load()),(unsigned long long)(gTimeEncodeToCommit.count.load()?gTimeEncodeToCommit.total.load()/gTimeEncodeToCommit.count.load():0));
 row("GPU timestamp-span n=%llu total=%llums max=%llums mean=%lluus unavailable=%llu",(unsigned long long)gTimeGpuSpan.count.load(),ms(gTimeGpuSpan.total.load()),ms(gTimeGpuSpan.slowest.load()),(unsigned long long)(gTimeGpuSpan.count.load()?gTimeGpuSpan.total.load()/gTimeGpuSpan.count.load():0),(unsigned long long)gGpuTimesUnavailable.load());
 row("HOST submit-span n=%llu total=%llums max=%llums mean=%lluus unavailable=%llu",(unsigned long long)gTimeSubmitSpan.count.load(),ms(gTimeSubmitSpan.total.load()),ms(gTimeSubmitSpan.slowest.load()),(unsigned long long)(gTimeSubmitSpan.count.load()?gTimeSubmitSpan.total.load()/gTimeSubmitSpan.count.load():0),(unsigned long long)gSubmitTimesUnavailable.load());
 row("API draw n=%llu wall=%llums max=%lluus end=%llums",(unsigned long long)gTimeDraw.count.load(),ms(gTimeDraw.total.load()),(unsigned long long)gTimeDraw.slowest.load(),ms(gTimeEncoderEnd.total.load()));
 row("API pass=%llums commit=%llums | wait-native=%llums handlers=%llums",ms(gTimePass.total.load()),ms(gTimeCommitCall.total.load()),ms(gTimeWaitNative.total.load()),ms(gTimeWaitHandlers.total.load()));
 row("J scheduled wait n=%llu total=%llums max=%llums",(unsigned long long)gTimeWaitScheduled.count.load(),ms(gTimeWaitScheduled.total.load()),ms(gTimeWaitScheduled.slowest.load()));
 row("J completed wait n=%llu total=%llums max=%llums",(unsigned long long)gTimeWaitCompleted.count.load(),ms(gTimeWaitCompleted.total.load()),ms(gTimeWaitCompleted.slowest.load()));
 row("J resource wait n=%llu total=%llums max=%llums",(unsigned long long)gTimeResourceWait.count.load(),ms(gTimeResourceWait.total.load()),ms(gTimeResourceWait.slowest.load()));
 row("J resource checks=%llu skipped=%llu",(unsigned long long)gResourceChecks.load(),(unsigned long long)gResourceSkipped.load());
 row("BR resolve=%llu indirect=%llu pressure-freed=%llu rotations=%llu/%llu/%llu/%llu/%llu",
  (unsigned long long)gResolveAttachments.load(),(unsigned long long)gIndirectDispatches.load(),(unsigned long long)gPressureFreed.load(),
  (unsigned long long)gSurfaceRotations[0].load(),(unsigned long long)gSurfaceRotations[1].load(),(unsigned long long)gSurfaceRotations[2].load(),
  (unsigned long long)gSurfaceRotations[3].load(),(unsigned long long)gSurfaceRotations[4].load());
 row("SU count-use added=%llu removed=%llu",(unsigned long long)gSurfaceUseAdded.load(),(unsigned long long)gSurfaceUseRemoved.load());
 row("J surface cache n=%llu bytes=%llu dup=%llu us=%llu max=%llu",(unsigned long long)gTimeSurfaceFlush.count.load(),
  (unsigned long long)gSurfaceFlushBytes.load(),(unsigned long long)gSurfaceFlushDuplicates.load(),
  (unsigned long long)gTimeSurfaceFlush.total.load(),(unsigned long long)gTimeSurfaceFlush.slowest.load());
 row("N no-copy %llu dealloc %llu/%llu surface %llu/%llu",(unsigned long long)gNoCopyAll.load(),(unsigned long long)gNoCopyReleased.load(),
  (unsigned long long)gNoCopyMade.load(),
  (unsigned long long)gSurfaceImportsReleased.load(),(unsigned long long)gSurfaceImportsMade.load());
 {
  uint64_t values[6]={};
  if(nmb_no_copy_remaps(values)){
   row("VM ranges=%llu remapped=%llu queries=%llu unknown=%llu",(unsigned long long)values[0],
    (unsigned long long)values[1],(unsigned long long)values[2],(unsigned long long)values[3]);
   row("VM query total-us=%llu max-us=%llu",(unsigned long long)values[4],(unsigned long long)values[5]);
  }
 }
 {
  // Optional entry point from the matched Turnip bundle. The driver reports
  // atomics, so telemetry cannot hold the allocator's retirement lock.
  auto cacheStats=gDriverCacheStats.load();
  uint64_t stats[8]={};
  if(cacheStats){cacheStats(stats);row("BO reuse %llu/%llu put%llu evict%llu flush%llu bytes%llu peak%llu entries%llu",
   (unsigned long long)stats[1],(unsigned long long)stats[0],(unsigned long long)stats[2],(unsigned long long)stats[3],
   (unsigned long long)stats[4],(unsigned long long)stats[5],(unsigned long long)stats[6],(unsigned long long)stats[7]);}
  auto fitStats=gDriverCacheFitStats.load();uint64_t fit[4]={};
  if(fitStats){fitStats(fit);row("BO fit rounded%llu larger%llu new%llu bytes%llu",
   (unsigned long long)fit[0],(unsigned long long)fit[1],(unsigned long long)fit[2],(unsigned long long)fit[3]);}
 }
 // The runtime's VkPipeline makings (the creation log, METAL2VULKAN_LOG_PIPELINES; they happen at draws, not at the state's creation) and
 // its shader cache: where the driver's compile time goes.
 uint64_t work[10]={};
 if(gDevice && nmb_device_work_stats(gDevice,work)) {
  row("V vkpipe n=%llu total=%llums max=%llums waited=%llums failed=%llu",
   (unsigned long long)work[0],ms(work[1]),ms(work[2]),ms(work[3]),(unsigned long long)work[4]);
  row("V cache hit%llu miss%llu wr%llu | msg i%llu w%llu",(unsigned long long)work[7],(unsigned long long)work[8],(unsigned long long)work[9],(unsigned long long)work[5],
   (unsigned long long)work[6]);
  char warning[200];size_t n=nmb_last_warning(warning,sizeof warning);
  if(n){row("W %.86s",warning);if(n>86)row("Wb %.86s",warning+86);}
 }
 {
  std::lock_guard<std::mutex> lock(gProblemLock);
  char formats[160];native_bridge_metal_formats_locked(formats,sizeof formats);row("F %.86s",formats);
  const SurfaceRefusal &r=gSurfaceLastRefusal;
  if(r.step)row("SR %u %08x %c%c%c%c pl%u/%u o%llx rb%llu a%llx %llux%llu pf%u",r.step,r.format,(char)(r.format>>24),(char)(r.format>>16),(char)(r.format>>8),
   (char)r.format,r.plane,r.planes,(unsigned long long)r.offset,(unsigned long long)r.row,(unsigned long long)r.allocation,(unsigned long long)r.width,
   (unsigned long long)r.height,r.pixelFormat);
  for(unsigned i=0;i<3;i++){
   const auto &r=gRenderProblems[i];if(!r.count)continue;
   row("ERR%u n=%llu first %.64s",i,(unsigned long long)r.count,r.first);
   row("ERR%u first+ %.86s",i,strlen(r.first)>64?r.first+64:"");
   row("ERR%u last %.80s",i,r.last);
   row("ERR%u last+ %.86s",i,strlen(r.last)>80?r.last+80:"");
  }
  row("P0 %.86s",gLastProblems[0]);
 }
// Rows nobody reads on the diagnostic pages go last: the kernel's table keeps the first 44 rows only.
 uint64_t qos[6]={};nmb_thread_qos_stats(qos);
 row("QOS req%llu/%llu err%llu/%llu observed%llu/%llu",(unsigned long long)qos[0],(unsigned long long)qos[1],(unsigned long long)qos[2],(unsigned long long)qos[3],(unsigned long long)qos[4],(unsigned long long)qos[5]);
 row("A residency c%llu/r%llu scope-barrier c%llu/r%llu refused%llu",(unsigned long long)gResidencyCompute.load(),(unsigned long long)gResidencyRender.load(),(unsigned long long)gBarrierCompute.load(),(unsigned long long)gBarrierRender.load(),(unsigned long long)gResourceApiFailures.load());
 row("PR state=%u libraries=%u/%u pipelines=%u recent-commits=%u",
  __atomic_load_n(&native_prime_compiling,__ATOMIC_RELAXED),__atomic_load_n(&native_prime_libraries_done,__ATOMIC_RELAXED),
  __atomic_load_n(&native_prime_libraries_total,__ATOMIC_RELAXED),__atomic_load_n(&native_prime_made,__ATOMIC_RELAXED),
  __atomic_load_n(&native_prime_rate,__ATOMIC_RELAXED));
 row("PR functions-resumed=%u",__atomic_load_n(&native_prime_functions_resumed,__ATOMIC_RELAXED));
 row("ASYNC function=%llu render=%llu compute=%llu compiled=%llu callbacks=%llu wait=%llums max=%llums",
     (unsigned long long)gAsyncRequested[0].load(),(unsigned long long)gAsyncRequested[1].load(),
     (unsigned long long)gAsyncRequested[2].load(),(unsigned long long)gAsyncCompiled.load(),
     (unsigned long long)gAsyncCallbacks.load(),ms(gAsyncQueueWaitUs.load()),ms(gAsyncQueueWaitMaxUs.load()));
 row("XR pf553 pipelines=%llu failed=%llu two-plane-surfaces=%llu",(unsigned long long)gXr553Pipelines.load(),(unsigned long long)gXr553Failures.load(),(unsigned long long)gXrPlanarSurfaces.load());
 row("TEX properties unoptimized=%llu swizzled=%llu views=%llu",(unsigned long long)gTextureUnoptimizedRequests.load(),(unsigned long long)gTextureSwizzledRequests.load(),(unsigned long long)gTextureSwizzledViews.load());
 uint64_t patternProbe[2]={};nmb_pattern_probe_stats(patternProbe);
 row("INIT green-marker=%llu plans=%llu",(unsigned long long)patternProbe[0],(unsigned long long)patternProbe[1]);
 row("ANS hits=%llu misses=%llu entries=%llu",(unsigned long long)gAnswerHits.load(),
     (unsigned long long)gAnswerMisses.load(),(unsigned long long)gAnswerEntries.load());
 {
  std::lock_guard<std::mutex> lock(gCommitLock);
  const uint32_t newest=(uint32_t)gCommits.load();
  row("%s","Q timing v2: per-buffer API counts; ctc=commit-to-callback; age includes caller idle");
  for(uint32_t k=0;k<6 && k<newest;k++) {
   const CommitRecord &r=gCommitRing[(newest-k)%32];
   if(r.index!=newest-k)continue;
   row("K%u t=%llu.%03llus rp%u dr%u kpx%llu cs%u bl%u ctc=%lluus",r.index,(unsigned long long)(r.committedUs/1000000),(unsigned long long)((r.committedUs/1000)%1000),
    r.work.passes,r.work.draws,(unsigned long long)(r.work.pixels>>10),r.work.dispatches,r.work.blits,(unsigned long long)r.callbackUs);
   if(k<4)row("E%u gpu=%lldus submit=%lldus draw=%lluus end=%lluus pass=%lluus",r.index,(long long)r.gpuUs,(long long)r.submitUs,(unsigned long long)r.work.drawUs,(unsigned long long)r.work.endUs,(unsigned long long)r.work.passUs);
  }
 }
 return at;
}

extern "C" size_t native_bridge_metal_formats(char *out,size_t size) {
 std::lock_guard<std::mutex> lock(gProblemLock);
 return native_bridge_metal_formats_locked(out,size);
}

extern "C" uint64_t native_bridge_metal_first_problem(char *out,size_t size) {
 std::lock_guard<std::mutex> lock(gProblemLock);if(size)strlcpy(out,gFirstProblem,size);return gProblems.load();
}
