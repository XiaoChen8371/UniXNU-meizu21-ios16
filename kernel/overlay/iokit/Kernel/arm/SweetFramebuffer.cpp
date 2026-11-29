/*
 * Built-in IOMobileFramebuffer for houji on the SWEET kernel target: the
 * ABL's continuous-splash framebuffer (1080x2340 in RAM) remains scanout.
 * Completed compositor surfaces are copied into it by a separate worker.
 *
 * IOMobileFramebuffer.framework (iOS 16.7) counts /arm-io children with
 * device_type "display-subsystem", waits for that many services matching
 * IOServiceMatching("IOMobileFramebuffer"), opens each with type 0 and
 * reads canvas-width/canvas-height from the service's provider. The class
 * here (AppleCLCD, an IOMobileFramebuffer) matches the /arm-io/disp0 nub.
 *
 * User client selectors used by CoreAnimation:
 *   3  GetLayerDefaultSurface [layer, ?] -> [IOSurface port name]
 *   4  SwapBegin -> [swap id]
 *   5  SwapEnd, struct 0x46c: +0x50 swap id, +0x54 IOSurface id per layer
 *      (4 layers), +0x64 rect a / +0xc4 rect b per layer (int x,y,w,h),
 *      +0x104 enabled layer mask
 *   6  SwapWait, 7 GetID, 8 GetDisplaySize -> [w, h], 18 IsMainDisplay,
 *   28 GetDotPitch, 72 Enable/DisableNotifications [func, refcon, type, 0]
 * Everything else is accepted and logged once.
 *
 * SwapEnd retains the enabled layers for a fenced CPU copy (no scaling).
 * Vsync (notification type 5) is a configurable 60/120 Hz software timer that
 * sends (count, mach_absolute_time, 0) as 32-bit halves to clients that
 * enabled it, through the port they registered (IOConnectSetNotificationPort).
 *
 * The panel memory itself is published as an IOSurface and returned as the
 * default framebuffer surface. The kernel text console keeps drawing over
 * the GUI by default: pausing it (boot-arg sweetfb_noconsole=1, on the
 * first swap) switches the console to serial, which also hides panics.
 */
#include "SweetSurface.h"
extern "C" void meizu21_surface_use_report(void);
#include "Meizu21SurfaceAcquire.h"
#include <IOKit/IOBufferMemoryDescriptor.h>

extern "C" int meizu21_console_muted;

#if defined(SWEET)
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOInterruptEventSource.h>
#include <libkern/c++/OSCollectionIterator.h>
#include <IOKit/system.h>
#include <pexpert/pexpert.h>
#include <kern/clock.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include "Meizu21FrameQueue.h"
#include <sys/proc.h>
#include "MeizuBacklight.inc"
#include "Meizu21DisplayTiming.inc"

enum {
	kSweetFBGetLayerDefaultSurface  = 3,
	kSweetFBSwapBegin               = 4,
	kSweetFBSwapEnd                 = 5,
	kSweetFBSwapWait                = 6,
	kSweetFBGetID                   = 7,
	kSweetFBGetDisplaySize          = 8,
	kSweetFBIsMainDisplay           = 18,
	kSweetFBGetDotPitch             = 28,
	kSweetFBNotifications           = 72,
};

#define SWEET_FB_SWAP_REC_SIZE          0x46c
#define SWEET_FB_LAYERS                 4
#define SWEET_FB_NOTIFY_TYPES           8
#define SWEET_FB_NOTIFY_VSYNC           5
#define SWEET_FB_VSYNC_US               16667
#define SWEET_FB_DOT_PITCH              458     /* iPhone X logical canvas */
#define MEIZU21_LOGICAL_W 1080
#define MEIZU21_LOGICAL_H 2340
static uint64_t meizu21_fb_copy_bytes, meizu21_fb_present_ticks, meizu21_fb_max_present_ticks;
static uint64_t meizu21_fb_missed_timer_ticks;
static uint64_t meizu21_fb_callbacks,meizu21_fb_due_ticks;
static uint64_t meizu21_fb_copy_wakes,meizu21_fb_copy_worker_ticks,meizu21_fb_copy_worker_max_ticks;
static uint64_t meizu21_fb_started_at,meizu21_fb_last_notify_at,meizu21_fb_max_notify_gap;
static uint32_t meizu21_fb_hz_arg_found,meizu21_fb_config_hz,meizu21_fb_flush_every;
static size_t meizu21_fb_command_line_bytes;
static uint64_t sweet_fb_swap_count,meizu21_fb_present_count;
/* D183: wake without the stale frame. The panel keeps its own memory (command mode) and its push is stopped while off; the backlight used to come up
 * at once, so the last frame from before the lock showed until the first push after the wake landed. The backlight now waits for a push made after
 * the wake and for the UI to have drawn since the display went off (or 120 ms), and never longer than 300 ms. */
static volatile uint32_t gHoldPanel;static uint64_t gHoldT0,gHoldPresent,gHoldOffSwaps,gHoldSwaps;
#include "MeizuDisplayBeam.inc"
#include "MeizuGopHandoff.inc"
struct GopCookie {uint32_t id;SweetSurface *surfaces[SWEET_FB_LAYERS];};
extern "C" volatile uint64_t native_gop_rej[6],native_gop_ns,native_gop_nsmax;
#define gGopFrames native_gop_frames
#include <stdarg.h>
#include <kern/clock.h>
/* D131: time between frames handed to the display: [0] <=10 ms [1] <=18 [2] <=26 [3] <=100 (longer = still screen, not counted),
 * [4] summed microseconds of the counted gaps, [5] counted gaps. moving fps = [5] / [4]. */
extern "C" {volatile uint64_t native_gop_iv[6];}
static void meizuGopInterval(void){static uint64_t last;const uint64_t now=mach_absolute_time();
 if(last){uint64_t ns=0;absolutetime_to_nanoseconds(now-last,&ns);const uint64_t us=ns/1000;
  if(us<=100000){const unsigned b=us<=10000?0:us<=18000?1:us<=26000?2:3;native_gop_iv[b]=native_gop_iv[b]+1;native_gop_iv[4]=native_gop_iv[4]+us;native_gop_iv[5]=native_gop_iv[5]+1;}}
 last=now;}
/* D132: [0] summed us from a frame queued to its copy start, [1] count, [2] summed us from a copy done to the next frame queued, [3] count */
extern "C" {volatile uint64_t native_gop_cyc[4];volatile uint64_t native_gop_eq2;}
/* D134 zero-copy probe, READ ONLY, once at the first GPU-handed frame: the source pipe VIG0 and CTL0 (both read safely in D100), the apps
 * SMMU route of the display's stream 0x1c00 (mask 2, Linux sm8650.dtsi), and how the compositor's surfaces lie in physical memory. */
extern "C" {char native_zc_text[4][112];}
static bool gZcProbed;static unsigned gZcSurfN;static IOMemoryDescriptor *gZcSeen[3];
static void meizuZcProbe(void){
 if(gZcProbed)return;gZcProbed=true;
 const vm_offset_t v=ml_io_map(0xae05000ULL,0x1000),c=ml_io_map(0xae16000ULL,0x1000);
 if(v){auto r=[v](unsigned o){return *(volatile uint32_t*)(v+o);};
  snprintf(native_zc_text[0],sizeof native_zc_text[0],"ZC VIG0 size %x addr %x %x %x %x stride %x %x fmt %x",r(0x00),r(0x14),r(0x18),r(0x1c),r(0x20),r(0x24),r(0x28),r(0x30));}
 if(c){auto r=[c](unsigned o){return *(volatile uint32_t*)(c+o);};const size_t l=strlen(native_zc_text[0]);
  snprintf(native_zc_text[0]+l,sizeof native_zc_text[0]-l," | CTL0 %x fl %x st %x",r(0x00),r(0x18),r(0x1c));}
 const vm_offset_t s=ml_io_map(0x15000000ULL,0xd0000);
 if(s){auto r=[s](unsigned o){return *(volatile uint32_t*)(s+o);};
  const uint32_t idr0=r(0x20),idr1=r(0x24);const unsigned groups=idr0&255u,pages=1u<<(((idr1>>28)&7u)+1u),banks=idr1&255u;unsigned found=0;
  for(unsigned i=0;i<groups && i<128;i++){const uint32_t smr=r(0x800+4*i);if(!(smr&0x80000000u))continue;const uint32_t mask=(smr>>16)&0x7fffu;
   if(((smr^0x1c00u)&0xffffu&~mask)!=0)continue;
   const uint32_t s2=r(0xc00+4*i);const unsigned type=(s2>>16)&3u,cb=s2&255u;
   if(found<2){char *t=native_zc_text[1+found];const int w=snprintf(t,sizeof native_zc_text[0],"ZC SMMU smr[%u]=%x s2cr=%x (%s, bank %u)",i,smr,s2,type==0?"translate":type==1?"bypass":"fault",cb);
    if(type==0 && cb<banks && w>0 && w<100){const unsigned o=(pages+cb)*4096u;
     snprintf(t+w,sizeof native_zc_text[0]-w," cbar %x sctlr %x tcr %x ttbr0 %x%08x",r(0x1000+4*cb),r(o),r(o+0x30),r(o+0x24),r(o+0x20));}}
   ++found;}
  if(!found)snprintf(native_zc_text[1],sizeof native_zc_text[0],"ZC SMMU: no stream match for 1c00 (%u groups, sCR0 %x)",groups,r(0x0));
 }
}
/* ================= D135 ZERO-COPY SCANOUT =================
 * D134 (read only): VIG0 scans the boot splash buffer e3940000 (stride 4320); the display stream 0x1c00 goes to apps SMMU bank 3 with
 * translation off (physical addresses); the compositor's surfaces are ~9.9 MB in 622 physical pieces. So bank 3 gets page tables: the
 * 2-4 GB range (DRAM below 4 GB, the splash buffer with it) identity-mapped in 2 MB blocks, and each compositor surface page by page at
 * 16 MB slots from I/O address 0x10000000. A frame is then shown by pointing VIG0 at its surface and flushing CTL0 (no copy); the frame
 * retires once the flush latched (the panel reads it from then on). Diagnostics, an unsuitable frame or any doubt go back to the splash
 * buffer first. Any SMMU fault or flushes that never latch switch it off for good (bank 3 back to bypass). Boot arg m21zc=0: never on. */
extern "C" {volatile uint64_t native_zc_stat[8];}   /* [0] flips [1] latch timeouts [2] restores [3] faults [4] surfaces mapped [5] frames not flippable [6] state [7] bank */
static char gZcWhy[64];
static uint32_t gZcState;            /* 0 not tried, 1 on, 2 off */
static bool gZcOnSurface;static unsigned gZcTimeoutRun;
static vm_offset_t gZcVig,gZcCtl,gZcS;static unsigned gZcPages,gZcCb;static uint32_t gZcOrigAddr,gZcOrigStride,gZcOrigSctlr,gZcOrigCba2r;
static IOBufferMemoryDescriptor *gZcTab;static uint8_t *gZcTabV;static uint64_t gZcTabP;static unsigned gZcL3Used;
enum{kZcTabPages=64};
struct ZcSlot{IOMemoryDescriptor *m;uint32_t iova;};static ZcSlot gZcSlot[4];static unsigned gZcSlots;
static inline uint32_t zcR(vm_offset_t b,unsigned o){uint32_t v=*(volatile uint32_t*)(b+o);__asm__ volatile("dmb oshld":::"memory");return v;}
static inline void zcW(vm_offset_t b,unsigned o,uint32_t v){__asm__ volatile("dmb oshst":::"memory");*(volatile uint32_t*)(b+o)=v;__asm__ volatile("dsb sy":::"memory");}
static inline unsigned zcCb(unsigned o){return (gZcPages+gZcCb)*4096u+o;}
static void zcTlbi(void){zcW(gZcS,zcCb(0x618),0);zcW(gZcS,zcCb(0x7f0),0);for(unsigned i=0;i<10000 && (zcR(gZcS,zcCb(0x7f4))&1);i++)IODelay(1);}
/* D260 flip sequence: gZcFlipSeq counts the flips (bumped after the flush bit is set), gZcLatchedSeq is the newest flip seen latched. An observer reads the sequence first and the bit
 * second, so a clear bit proves that flip latched even if the next flip set the bit again a moment later (the worker used to wait for that next flip instead, one tick late). */
static volatile uint32_t gZcFlipSeq,gZcLatchedSeq;
static inline void zcNoteLatched(uint32_t seq){if((int32_t)(seq-gZcLatchedSeq)>0)gZcLatchedSeq=seq;}
/* D404: the latch comes on a 120 Hz tick, up to 8.3 ms away; waiting for it in a 10 us busy loop held the display thread on a core for about 40 %
 * of the time while scrolling (kernel samples: zcLatch in machine_delay_until) and heated the phone. The thread sleeps 200 us between looks. */
static uint32_t gZcPauseChan;
static void zcPause(void){uint64_t dl;clock_interval_to_deadline(200,NSEC_PER_USEC,&dl);(void)assert_wait_deadline((event_t)&gZcPauseChan,THREAD_UNINT,dl);(void)thread_block(THREAD_CONTINUE_NULL);}
static bool zcLatch(void){uint64_t lim;nanoseconds_to_absolutetime(25000000ull,&lim);const uint64_t t0=mach_absolute_time();
 for(;;){const uint32_t seq=gZcFlipSeq;if(!(zcR(gZcCtl,0x18)&1u)){zcNoteLatched(seq);return true;}if(mach_absolute_time()-t0>lim)return false;zcPause();}}
static bool zcWaitSeq(uint32_t seq){for(unsigned us=0;us<30000;us+=10){if((int32_t)(gZcLatchedSeq-seq)>=0)return true;const uint32_t cur=gZcFlipSeq;if(!(zcR(gZcCtl,0x18)&1u)){zcNoteLatched(cur);if((int32_t)(gZcLatchedSeq-seq)>=0)return true;}IODelay(10);}return false;}
static void zcPoint(uint32_t addr,uint32_t stride){zcW(gZcVig,0x14,addr);zcW(gZcVig,0x24,(gZcOrigStride&0xffff0000u)|(stride&0xffffu));zcW(gZcCtl,0x18,1u|(1u<<17));}
static void zcOff(const char *why){
 if(gZcState==2)return;
 snprintf(gZcWhy,sizeof gZcWhy,"%s",why);
 if(gZcVig && gZcCtl && gZcOnSurface){zcPoint(gZcOrigAddr,gZcOrigStride);(void)zcLatch();gZcOnSurface=false;gShadowValid=false;}
 if(gZcS && gZcState==1){zcW(gZcS,zcCb(0),gZcOrigSctlr);zcTlbi();zcW(gZcS,0x1800+4*gZcCb,gZcOrigCba2r);}
 gZcState=2;native_zc_stat[6]=2;
}
/* D233 direct scanout: a pool-backed surface (see SweetSurface.cpp) is shown by pointing VIG0 at it. The displayed surface is marked "in use" (u64 at state+0x18, what
 * IOSurfaceIsInUse reads) until the next flip, so the render server does not draw into it. "zc 1|0" on the serial line switches this on and off. */
extern "C" {volatile uint32_t meizu_zc_direct=0;bool meizu_zc_pool_pa(IOMemoryDescriptor *,uint64_t *);void meizu_zc_pool_report(void);bool meizu_zc_pool_free(uint64_t *);}
extern "C" uint64_t meizu_zc_flips(void);
/* D243: SwapWait release at run time (serial "tune eq N"): 0 when the frame is retired, 1 when it is queued (m21eq), 2 when it is queued and the
 * previous one is retired (m21eq2). Retirement itself still waits for the flush latch, so with 1 or 2 the compositor finds both of its
 * framebuffers busy and allocates a third one (QuartzCore acquires a new framebuffer whenever none is free): triple buffering without flicker. */
static volatile uint32_t gEqRt=0;   /* D269: default triple buffering (measured: copy path, early retire off, eq 2 = 97 fps, tear-free) */
static uint64_t gZcDirectStat[5];   /* flips, not pool, latch timeouts, register init failed, restores */
static SweetSurface *gZcHeld;
/* D236 runtime switches (serial "zc wait|delay|refl|sum N"): wait = wait for the flush to latch right after the flip (D234 behaviour), delay = microseconds to wait after the render
 * fence before pointing VIG0, refl = microseconds after which VIG0 is pointed a second time, sum = sample the surface at show time and again at the next flip. */
static volatile uint32_t gZcWait=1,gZcDelay,gZcRefl,gZcSum,gZcAsync,gZcRetireUs;static bool gZcEarlyRetire;   /* D238 defaults: wait for the flush in the presenter (no flicker), no worker */
static uint64_t gZcMut[3];     /* sum: surface content changed while it was on screen: bottom / middle / top band */
static uint64_t gZcSumChecks;
static uint64_t gZcLat[8];   /* flush latch latency: sum us, n, max us, <2 ms, <4 ms, <8.5 ms, >=8.5 ms ; fence wait: sum us at [7], count in gZcFenceN */
static uint64_t gZcFenceN;
/* D259 frame timeline (serial "zc" prints and clears it; the bench prints it too): per frame the time from the swap being accepted to the GPU fence, the flip, the flush latch and the
 * retirement, plus how long the render server waited in SwapWait, the frame period and the gap from a retirement to the next accepted swap. */
struct TlRec{uint32_t id;uint64_t t[6];uint32_t bb0,bb1;};   /* 0 accept, 1 SwapWait released, 2 GPU fence done, 3 flip, 4 latch, 5 retire */
static volatile uint32_t gZcBbSubmits;static uint64_t gTlLateFrames,gTlLateBatches,gTlLateN;
extern "C" {volatile uint64_t meizu21_accepts=0;}
static uint64_t gTlGap[5];
static TlRec gTl[64];static uint32_t gTlId;static uint64_t gTlSum[9],gTlCnt[9],gTlMax[9],gTlLastAcc,gTlLastRet,gTlFrames;
static inline void tlAdd(unsigned k,uint64_t ticks){uint64_t ns=0;absolutetime_to_nanoseconds(ticks,&ns);const uint64_t us=ns/1000;gTlSum[k]+=us;++gTlCnt[k];if(us>gTlMax[k])gTlMax[k]=us;}
static inline void tlMark(uint32_t id,unsigned k){
 TlRec &r=gTl[id&63];const uint64_t now=mach_absolute_time();
 if(k==0){r.id=id;for(unsigned i=0;i<6;i++)r.t[i]=0;r.t[0]=now;r.bb0=gZcBbSubmits;r.bb1=0;
  if(gTlLastAcc&&now>gTlLastAcc){tlAdd(6,now-gTlLastAcc);uint64_t gns=0;absolutetime_to_nanoseconds(now-gTlLastAcc,&gns);const uint64_t gu=gns/1000;
   ++gTlGap[gu<9000?0:gu<12000?1:gu<17000?2:gu<25000?3:4];}gTlLastAcc=now;++meizu21_accepts;
  if(gTlLastRet&&now>gTlLastRet)tlAdd(7,now-gTlLastRet);return;}
 if(r.id==id&&!r.t[k]){r.t[k]=now;if(k==3)r.bb1=gZcBbSubmits;}}
static void tlRetire(uint32_t id){
 TlRec &r=gTl[id&63];if(r.id!=id||!r.t[0]||r.t[5])return;
 r.t[5]=mach_absolute_time();gTlLastRet=r.t[5];++gTlFrames;
 if(r.t[3]){++gTlLateN;if(r.bb1>r.bb0){++gTlLateFrames;gTlLateBatches+=r.bb1-r.bb0;}}
 auto d=[&](unsigned k,unsigned a,unsigned b){if(r.t[a]&&r.t[b]&&r.t[b]>=r.t[a])tlAdd(k,r.t[b]-r.t[a]);};
 d(0,0,2);d(1,2,3);d(2,3,4);d(3,4,5);d(4,0,5);d(5,0,1);d(8,2,5);}
static void tlReport(const char *why){
 const char *nm[9]={"accept>fence","fence>flip","flip>latch","latch>retire","accept>retire","accept>release","period","retire>accept","fence>retire"};
 char l[250];unsigned u=(unsigned)snprintf(l,sizeof l,"MEIZU TIMELINE (%s) frames=%llu avg/max us:",why,(unsigned long long)gTlFrames);
 for(unsigned k=0;k<9&&u+36<sizeof l;k++)if(gTlCnt[k])u+=(unsigned)snprintf(l+u,sizeof l-u," %s %llu/%llu",nm[k],(unsigned long long)(gTlSum[k]/gTlCnt[k]),(unsigned long long)gTlMax[k]);
 IOLog("%s\n",l);
 IOLog("MEIZU TIMELINE (%s) render-server batches submitted between accept and flip: frames %llu of %llu, batches %llu\n",why,(unsigned long long)gTlLateFrames,(unsigned long long)gTlLateN,(unsigned long long)gTlLateBatches);
 IOLog("MEIZU TIMELINE (%s) frame gaps accept to accept: <9ms %llu, <12ms %llu, <17ms %llu, <25ms %llu, >=25ms %llu\n",why,(unsigned long long)gTlGap[0],(unsigned long long)gTlGap[1],(unsigned long long)gTlGap[2],(unsigned long long)gTlGap[3],(unsigned long long)gTlGap[4]);
 memset(gTlGap,0,sizeof gTlGap);
 gTlLateFrames=gTlLateBatches=gTlLateN=0;
 memset(gTlSum,0,sizeof gTlSum);memset(gTlCnt,0,sizeof gTlCnt);memset(gTlMax,0,sizeof gTlMax);gTlFrames=0;gTlLastAcc=gTlLastRet=0;}
/* D240 predicted early retire: the flush latches on a 120 Hz tick, so the tick is predicted from the last observed latch and the frame is retired "margin" before it (the render
 * server needs several ms to submit and render its next frame, so it cannot touch the old surface before the latch). The margin adapts: +50 us per clean frame, halved when the
 * server submitted its next frame before the flip latched (hazard), when the prediction was more than 1 ms off, or when the latch never came. "zc margin N" sets the largest margin. */
/* D242 release fence (Android's design): the frame is retired at the flip, so the render server prepares its next frame at once, but the GPU batches of the render server wait in the
 * kernel (meizu_zc_gate, called from the GPU submit) until this flip's flush has latched, i.e. until the panel no longer shows the surface that frame is about to be drawn into. */
static volatile uint32_t gZcFence=0,gZcGate;static IOLock *gZcGateLock;static uint64_t gZcGateWaits,gZcGateUs,gZcGateMax,gZcGateTimeouts,gZcFlipT,gZcSlotFlips[3];static uint8_t gZcSlotSeq[40];static unsigned gZcSlotN;
static uint64_t gZcPushT,gZcTickT,gZcPeriod,gZcPredT,gZcRetireT;
static volatile uint32_t gZcMarginMax=0;static uint32_t gZcMarginNow=500;
static uint64_t gZcHaz,gZcEarlyN,gZcErrSum,gZcErrN,gZcErrMax,gZcGap[6];
struct ZcHash{SweetSurface *s;uint32_t h[3];};
static ZcHash gZcShown;
static uint32_t zcSampleBand(volatile uint32_t *base,uint32_t rowStridePx,uint32_t r0){
 uint32_t h=2166136261u;
 for(uint32_t r=r0;r<r0+48;r+=2)for(uint32_t x=0;x<1080;x+=16)h=(h^base[(size_t)r*rowStridePx+x])*16777619u;
 return h;}
static bool zcSample(SweetSurface *g,uint32_t out[3]){
 const uintptr_t kv=g?g->kernelAddress():0;if(!kv)return false;
 volatile uint32_t *base=(volatile uint32_t *)kv;const uint32_t px=g->bytesPerRow/4;
 out[0]=zcSampleBand(base,px,2290);out[1]=zcSampleBand(base,px,1100);out[2]=zcSampleBand(base,px,0);return true;}
static void zcUse(SweetSurface *s,bool up){if(!s||!s->state)return;volatile uint64_t *c=(volatile uint64_t *)((uint8_t *)s->state->getBytesNoCopy()+0x18);
 if(up)__atomic_fetch_add(c,1ull,__ATOMIC_RELAXED);else if(__atomic_load_n(c,__ATOMIC_RELAXED))__atomic_fetch_sub(c,1ull,__ATOMIC_RELAXED);}
/* D235: the flush of a flip is not waited for (that wait, up to a panel refresh, serialised every frame: 74 fps against 89 with the copy). It is checked at the start of the
 * next flip; only then is the surface that was on screen before released. gZcPrev = on screen until the pending flush latches. */
static SweetSurface *gZcPrev;static bool gZcPending;
/* D403: the surface ids the panel shows (low) and showed before the flip that has not latched yet (high), for the render server's guard: it
 * does not submit GPU work into a surface the panel still reads (sysctl kern.meizu_zc_screen). */
static volatile uint32_t gZcOnId,gZcPrevId;static uint32_t gZcAutoDone;
extern "C" uint64_t meizu_zc_screen_ids(void){if(!gZcOnSurface)return 0;return ((uint64_t)gZcPrevId<<32)|gZcOnId;}
static void zcPrevDrop(void){gZcPrevId=0;SweetSurface *p=__atomic_exchange_n(&gZcPrev,(SweetSurface *)nullptr,__ATOMIC_ACQ_REL);if(p){zcUse(p,false);p->release();}}
static void zcGateRelease(void);
static void zcHeldDrop(void){
 gZcTickT=0;gZcRetireT=0;gZcOnId=0;gZcPrevId=0;zcGateRelease();
 if(gZcPending){(void)zcLatch();gZcPending=false;}
 zcPrevDrop();
 if(gZcHeld){zcUse(gZcHeld,false);gZcHeld->release();gZcHeld=nullptr;}}
static bool zcRegsInit(void){
 if(!gZcVig)gZcVig=ml_io_map(0xae05000ULL,0x1000);if(!gZcCtl)gZcCtl=ml_io_map(0xae16000ULL,0x1000);if(!gZcVig||!gZcCtl)return false;
 if(!gZcOrigAddr){const uint32_t a=zcR(gZcVig,0x14),st=zcR(gZcVig,0x24);if(a!=0xe3940000u||((st&0xffffu)!=4320u&&(st&0xffffu)!=4352u))return false;gZcOrigAddr=a;gZcOrigStride=st;}
 return true;}
extern "C" void meizu_zc_gate(void){
 char nm[32];proc_selfname(nm,sizeof nm);const bool bb=!strcmp(nm,"backboardd");if(bb)__atomic_fetch_add(&gZcBbSubmits,1u,__ATOMIC_RELAXED);
 if(!bb||!gZcGate||!gZcGateLock)return;
 const uint64_t t0=mach_absolute_time();uint64_t lim=0;nanoseconds_to_absolutetime(20000000ull,&lim);
 IOLockLock(gZcGateLock);
 while(gZcGate){
  const uint64_t now=mach_absolute_time();if(now-t0>=lim){++gZcGateTimeouts;gZcGate=0;break;}   /* self-heal: a gate nothing opened is opened by the first waiter that times out */
  AbsoluteTime dl;clock_interval_to_deadline(1,kMillisecondScale,(uint64_t*)&dl);   /* re-check every ms in case a wakeup is missed */
  IOLockSleepDeadline(gZcGateLock,(void *)&gZcGate,dl,THREAD_UNINT);
 }
 IOLockUnlock(gZcGateLock);
 uint64_t ns=0;absolutetime_to_nanoseconds(mach_absolute_time()-t0,&ns);const uint64_t us=ns/1000;++gZcGateWaits;gZcGateUs+=us;if(us>gZcGateMax)gZcGateMax=us;
}
static void zcGateRelease(void){if(!gZcGateLock)return;IOLockLock(gZcGateLock);gZcGate=0;IOLockWakeup(gZcGateLock,(void *)&gZcGate,true);IOLockUnlock(gZcGateLock);}
/* D259 "zc fence 2": the gate closes when a frame is accepted (before the render server is released from SwapWait), so its GPU batches for the next frame, which draws
 * into the surface still on screen, cannot start before this frame's flip has latched; it opens when a frame retires (after the latch in the worker path, after the copy
 * in the copy path). Its CPU work (building the next frame) overlaps the latch wait. D242's fence 1 closed the gate only when the flip ran, too late for a batch that
 * was already submitted. */
static volatile uint32_t gZcGateId;
static void zcGateClose(uint32_t id){
 if(!gZcGateLock){IOLock *l=IOLockAlloc();if(l&&!OSCompareAndSwapPtr(nullptr,l,(void *volatile *)&gZcGateLock))IOLockFree(l);}
 if(!gZcGateLock)return;IOLockLock(gZcGateLock);gZcGateId=id;gZcGate=1;IOLockUnlock(gZcGateLock);}
/* D261: only the retirement of the frame that closed the gate, or of a later one, opens it. With several frames in flight an earlier frame's retirement used to open it while the
 * newest frame had not latched, and the render server's next batches drew into the surface still on screen (D260: 7.5 percent of the shown surfaces changed). */
static void zcGateRetire(uint32_t id){if(gZcFence==2&&(int32_t)(id-gZcGateId)>=0)zcGateRelease();}
static void zcFinishLatch(void){
 if(!gZcEarlyRetire)return;gZcEarlyRetire=false;
 const bool ok=zcLatch();if(!ok)++gZcDirectStat[2];
 const uint64_t tL=mach_absolute_time();gZcPending=false;zcPrevDrop();zcGateRelease();
 if(gZcFence&&gZcFlipT){uint64_t lns=0;absolutetime_to_nanoseconds(tL-gZcFlipT,&lns);const uint64_t us=lns/1000;gZcLat[0]+=us;++gZcLat[1];if(us>gZcLat[2])gZcLat[2]=us;gZcLat[us<2000?3:us<4000?4:us<8500?5:6]++;}
 uint64_t ns=0;absolutetime_to_nanoseconds(tL>gZcPredT?tL-gZcPredT:gZcPredT-tL,&ns);const uint64_t eus=ns/1000;
 gZcErrSum+=eus;++gZcErrN;if(eus>gZcErrMax)gZcErrMax=eus;
 const bool hazard=gZcPushT>gZcRetireT&&gZcPushT<tL;   /* the next frame was submitted before this flip latched */
 if(hazard)++gZcHaz;
 if(hazard||eus>1000||!ok)gZcMarginNow/=2;else if(gZcMarginNow<gZcMarginMax)gZcMarginNow+=50;
 gZcTickT=ok?tL:0;}
/* D419: the surfaces that fell outside the zero-copy pool, summed every 5 s. */
static void zcNoteMiss(SweetSurface *g){
 static struct{uint32_t id,w,h,row,fmt,n;char who[16];}seen[16];static unsigned used=0,spoken=0;static uint64_t since=0,said=0;
 uint64_t ns=0;const uint64_t now=mach_absolute_time();
 unsigned i=0;while(i<used&&seen[i].id!=g->id)i++;
 if(i==used){
  if(used==16){unsigned low=0;for(unsigned k=1;k<16;k++)if(seen[k].n<seen[low].n)low=k;i=low;}else i=used++;
  seen[i].id=g->id;seen[i].w=g->width;seen[i].h=g->height;seen[i].row=g->bytesPerRow;seen[i].fmt=g->pixelFormat;seen[i].n=0;strlcpy(seen[i].who,g->creator,sizeof seen[i].who);
  absolutetime_to_nanoseconds(now-said,&ns);if(ns>1000000000ull){said=now;spoken=0;}
  if(spoken++<10){IOLog("MEIZU ZC D419 not in pool: new surface %u %ux%u row %u fmt %x of %s\n",g->id,g->width,g->height,g->bytesPerRow,g->pixelFormat,g->creator);meizu_zc_pool_report();}
 }
 seen[i].n++;
 if(!since)since=now;absolutetime_to_nanoseconds(now-since,&ns);
 if(ns<5000000000ull)return;
 for(unsigned k=0;k<used;k++)if(seen[k].n){IOLog("MEIZU ZC D419 summary %llu ms: surface %u %ux%u row %u fmt %x of %s swapped outside the pool %u times (direct flips so far %llu)\n",
   (unsigned long long)(ns/1000000),seen[k].id,seen[k].w,seen[k].h,seen[k].row,seen[k].fmt,seen[k].who,seen[k].n,(unsigned long long)gZcDirectStat[0]);seen[k].n=0;}
 since=now;
}
static bool zcDirectFlip(SweetSurface *g){
 /* D419: record every swapped surface outside the pool (who made it, what it is, how often); the 2 s hold of D417 on the copy path is gone. */
 uint64_t pa=0;
 if(!g||!meizu_zc_pool_pa(g->memory,&pa)){++gZcDirectStat[1];if(g)zcNoteMiss(g);return false;}
 if(!zcRegsInit()){++gZcDirectStat[3];return false;}
 if(gZcRetireT&&gZcPushT>gZcRetireT){uint64_t ns=0;absolutetime_to_nanoseconds(gZcPushT-gZcRetireT,&ns);const uint64_t us=ns/1000;gZcGap[us<1000?0:us<2000?1:us<3000?2:us<4000?3:us<6000?4:5]++;gZcRetireT=0;}
 if(gZcPending){if(!zcLatch())++gZcDirectStat[2];gZcPending=false;}
 zcPrevDrop();
 if(gZcSum&&gZcShown.s){uint32_t now[3];if(zcSample(gZcShown.s,now)){++gZcSumChecks;for(unsigned i=0;i<3;i++)if(now[i]!=gZcShown.h[i])++gZcMut[i];}gZcShown.s=nullptr;}
 if(gZcDelay)IODelay(gZcDelay);
 if(gFpsOn){const uintptr_t kv=g->kernelAddress();if(kv)meizuFpsFrame((uint32_t *)kv,g->bytesPerRow,1080,true);}   /* the FPS overlay is stamped into the surface being shown (the splash buffer is not on screen) */
 const uint64_t tPoint=mach_absolute_time();
 zcPoint((uint32_t)pa,g->bytesPerRow);++gZcFlipSeq;gZcOnSurface=true;gZcPending=true;tlMark(gTlId,3);
 zcUse(g,true);g->retain();{SweetSurface *old=gZcHeld;gZcHeld=g;gZcPrevId=old&&old!=g?old->id:0;gZcOnId=g->id;__atomic_store_n(&gZcPrev,old,__ATOMIC_RELEASE);}
 if(gZcFence==1){
  if(!gZcGateLock)gZcGateLock=IOLockAlloc();
  const unsigned slot=(unsigned)((pa-0xe4440000ull)/0xA00000ull);if(slot<3){++gZcSlotFlips[slot];gZcSlotSeq[gZcSlotN++%40]=(uint8_t)slot;}
  gZcFlipT=tPoint;gZcGate=1;gZcEarlyRetire=true;gZcPredT=tPoint;gZcRetireT=tPoint;++gZcEarlyN;++gZcDirectStat[0];return true;   /* the caller retires, then zcFinishLatch() waits for the latch and opens the gate */
 }
 if(gZcWait){
  bool latched=false;
  if(gZcMarginMax&&gZcTickT){
   if(!gZcPeriod)nanoseconds_to_absolutetime(8333333ull,&gZcPeriod);
   uint64_t m=0,tMin=0,limit=0;nanoseconds_to_absolutetime((uint64_t)gZcMarginNow*1000ull,&m);nanoseconds_to_absolutetime(300000ull,&tMin);nanoseconds_to_absolutetime(25000000ull,&limit);
   const uint64_t now0=mach_absolute_time();const uint64_t tPred=gZcTickT+((now0-gZcTickT)/gZcPeriod+1)*gZcPeriod;
   const uint64_t tRet=tPred>m?tPred-m:0;const bool eligible=tPred>now0+tMin&&gZcMarginNow>=200;
   for(;;){
    if(!(zcR(gZcCtl,0x18)&1u)){latched=true;break;}
    const uint64_t t=mach_absolute_time();
    if(eligible&&t>=tRet){gZcEarlyRetire=true;gZcPredT=tPred;gZcRetireT=t;++gZcEarlyN;++gZcDirectStat[0];return true;}   /* the caller retires, then zcFinishLatch() */
    if(t-now0>limit)break;
    IODelay(10);
   }
  }else if(gZcRetireUs){for(uint32_t us=0;us<gZcRetireUs;us+=10){if(!(zcR(gZcCtl,0x18)&1u)){latched=true;break;}IODelay(10);}   /* D239 "zc rdelay N": fixed time */
   if(!latched){gZcEarlyRetire=true;gZcPredT=mach_absolute_time();gZcRetireT=gZcPredT;++gZcDirectStat[4];++gZcDirectStat[0];return true;}}
  else latched=zcLatch();
  if(!latched)++gZcDirectStat[2];else gZcTickT=mach_absolute_time();
  gZcPending=false;zcPrevDrop();tlMark(gTlId,4);
  uint64_t ns=0;absolutetime_to_nanoseconds(mach_absolute_time()-tPoint,&ns);const uint64_t us=ns/1000;gZcLat[0]+=us;++gZcLat[1];if(us>gZcLat[2])gZcLat[2]=us;gZcLat[us<2000?3:us<4000?4:us<8500?5:6]++;}
 if(gZcRefl){IODelay(gZcRefl);zcPoint((uint32_t)pa,g->bytesPerRow);gZcPending=true;}
 if(gZcSum&&zcSample(g,gZcShown.h))gZcShown.s=g;
 ++gZcDirectStat[0];return true;}
extern "C" void meizu_zc_pool_report(void);
extern "C" void meizu_zc_cmd(const char *rest){
 while(rest&&*rest==' ')++rest;
 if(rest&&*rest){
  if(*rest>='0'&&*rest<='9'){meizu_zc_direct=(*rest!='0')?1:0;gZcAutoDone=1;}
  else{char w[12]={};unsigned n=0;while(*rest&&*rest!=' '&&n<sizeof w-1)w[n++]=*rest++;while(*rest==' ')++rest;unsigned v=0;while(*rest>='0'&&*rest<='9')v=v*10+(unsigned)(*rest++-'0');
   if(!strcmp(w,"wait"))gZcWait=v;else if(!strcmp(w,"delay"))gZcDelay=v;else if(!strcmp(w,"refl"))gZcRefl=v;else if(!strcmp(w,"async"))gZcAsync=v;else if(!strcmp(w,"rdelay"))gZcRetireUs=v;else if(!strcmp(w,"fence"))gZcFence=v;else if(!strcmp(w,"margin")){gZcMarginMax=v;gZcMarginNow=v<500?v:500;gZcTickT=0;}else if(!strcmp(w,"sum")){gZcSum=v;gZcShown.s=nullptr;}}
 }
 meizu_zc_pool_report();
 {char sq[96];unsigned k=0;for(unsigned i=0;i<24&&k<sizeof sq-2;i++){const unsigned n=gZcSlotN>24?gZcSlotN-24+i:i;if(n>=gZcSlotN)break;sq[k++]=(char)('0'+gZcSlotSeq[n%40]);}sq[k]=0;
  IOLog("MEIZU ZC: D242 gate waits=%llu avg=%lluus max=%lluus timeouts=%llu | slot flips %llu/%llu/%llu last: %s\n",(unsigned long long)gZcGateWaits,(unsigned long long)(gZcGateWaits?gZcGateUs/gZcGateWaits:0),(unsigned long long)gZcGateMax,(unsigned long long)gZcGateTimeouts,(unsigned long long)gZcSlotFlips[0],(unsigned long long)gZcSlotFlips[1],(unsigned long long)gZcSlotFlips[2],sq);}
 IOLog("MEIZU ZC: D258 accept gate fence=%u (zc fence 2)\n",(unsigned)gZcFence);
 tlReport("zc");
 IOLog("MEIZU ZC: D240 margin max=%uus now=%uus early=%llu hazards=%llu prediction-error avg=%lluus max=%lluus | retire-to-next-submit <1ms=%llu <2ms=%llu <3ms=%llu <4ms=%llu <6ms=%llu more=%llu\n",(unsigned)gZcMarginMax,(unsigned)gZcMarginNow,(unsigned long long)gZcEarlyN,(unsigned long long)gZcHaz,(unsigned long long)(gZcErrN?gZcErrSum/gZcErrN:0),(unsigned long long)gZcErrMax,(unsigned long long)gZcGap[0],(unsigned long long)gZcGap[1],(unsigned long long)gZcGap[2],(unsigned long long)gZcGap[3],(unsigned long long)gZcGap[4],(unsigned long long)gZcGap[5]);
 IOLog("MEIZU ZC D421 swaps off the GPU path so far: not-one-layer %llu, surface %llu, format %llu, rect %llu\n",
   (unsigned long long)native_gop_rej[0],(unsigned long long)native_gop_rej[1],(unsigned long long)native_gop_rej[2],(unsigned long long)native_gop_rej[3]);
 IOLog("MEIZU ZC: D233 direct=%u flips=%llu notpool=%llu latch-timeouts=%llu reg-fail=%llu restores=%llu | D236 wait=%u delay=%u refl=%u async=%u rdelay=%u fence=%u sum=%u checks=%llu changed-while-shown bottom=%llu middle=%llu top=%llu | latch avg=%lluus max=%lluus <2ms=%llu <4ms=%llu <8.5ms=%llu more=%llu | fence-wait avg=%lluus\n",(unsigned)meizu_zc_direct,(unsigned long long)gZcDirectStat[0],(unsigned long long)gZcDirectStat[1],(unsigned long long)gZcDirectStat[2],(unsigned long long)gZcDirectStat[3],(unsigned long long)gZcDirectStat[4],(unsigned)gZcWait,(unsigned)gZcDelay,(unsigned)gZcRefl,(unsigned)gZcAsync,(unsigned)gZcRetireUs,(unsigned)gZcFence,(unsigned)gZcSum,(unsigned long long)gZcSumChecks,(unsigned long long)gZcMut[0],(unsigned long long)gZcMut[1],(unsigned long long)gZcMut[2],(unsigned long long)(gZcLat[1]?gZcLat[0]/gZcLat[1]:0),(unsigned long long)gZcLat[2],(unsigned long long)gZcLat[3],(unsigned long long)gZcLat[4],(unsigned long long)gZcLat[5],(unsigned long long)gZcLat[6],(unsigned long long)(gZcFenceN?gZcLat[7]/gZcFenceN:0));
}
/* back to the splash buffer (diagnostics, CPU or GPU copy path): the content there is stale, so the next copy is a full one */
static void zcRestore(void){
 if(!gZcOnSurface)return;
 zcPoint(gZcOrigAddr,gZcOrigStride);(void)zcLatch();gZcOnSurface=false;gShadowValid=false;native_zc_stat[2]=native_zc_stat[2]+1;++gZcDirectStat[4];zcHeldDrop();
}
static bool zcMapPage(uint64_t iova,uint64_t pa){
 volatile uint64_t *l2=(volatile uint64_t*)(gZcTabV+4096u*(1+(unsigned)(iova>>30)))+((iova>>21)&511);
 if(!(*l2&1)){if(gZcL3Used>=kZcTabPages)return false;*l2=(gZcTabP+4096ull*gZcL3Used)|3ull;gZcL3Used++;}
 if((*l2&3)!=3)return false;
 volatile uint64_t *l3=(volatile uint64_t*)(gZcTabV+((*l2&0x0000fffffffff000ull)-gZcTabP))+((iova>>12)&511);
 *l3=(pa&~0xfffull)|(1ull<<10)|(2ull<<8)|(1ull<<6)|3ull;return true;
}
static bool gZcNoEnable;   /* D137: program the bank but leave translation off */
static bool zcEnable(void){
 if(gZcState)return gZcState==1;
 gZcState=2;native_zc_stat[6]=2;
 gZcVig=ml_io_map(0xae05000ULL,0x1000);gZcCtl=ml_io_map(0xae16000ULL,0x1000);gZcS=ml_io_map(0x15000000ULL,0xd0000);
 if(!gZcVig||!gZcCtl||!gZcS){snprintf(gZcWhy,sizeof gZcWhy,"map failed");return false;}
 gZcOrigAddr=zcR(gZcVig,0x14);gZcOrigStride=zcR(gZcVig,0x24);
 if(gZcOrigAddr!=0xe3940000u || ((gZcOrigStride&0xffffu)!=4320u && (gZcOrigStride&0xffffu)!=4352u)){snprintf(gZcWhy,sizeof gZcWhy,"VIG0 not as in D134 (%x %x)",gZcOrigAddr,gZcOrigStride);return false;}
 const uint32_t idr0=zcR(gZcS,0x20),idr1=zcR(gZcS,0x24);const unsigned groups=idr0&255u,banks=idr1&255u;gZcPages=1u<<(((idr1>>28)&7u)+1u);
 bool found=false;
 for(unsigned i=0;i<groups && i<128 && !found;i++){const uint32_t smr=zcR(gZcS,0x800+4*i);if(!(smr&0x80000000u))continue;
  if(((smr^0x1c00u)&0xffffu&~((smr>>16)&0x7fffu))!=0)continue;const uint32_t s2=zcR(gZcS,0xc00+4*i);
  if(((s2>>16)&3u)!=0){snprintf(gZcWhy,sizeof gZcWhy,"stream 1c00 not to a bank (s2cr %x)",s2);return false;}
  gZcCb=s2&255u;found=true;}
 if(!found || gZcCb>=banks){snprintf(gZcWhy,sizeof gZcWhy,"no bank for stream 1c00");return false;}
 native_zc_stat[7]=gZcCb;
 gZcOrigSctlr=zcR(gZcS,zcCb(0));gZcOrigCba2r=zcR(gZcS,0x1800+4*gZcCb);
 if(gZcOrigSctlr&1u){snprintf(gZcWhy,sizeof gZcWhy,"bank %u already translating",gZcCb);return false;}
 if(((zcR(gZcS,0x1000+4*gZcCb)>>16)&3u)!=1u){snprintf(gZcWhy,sizeof gZcWhy,"bank %u type not S1 (cbar %x)",gZcCb,zcR(gZcS,0x1000+4*gZcCb));return false;}
 if(!gZcTab){
 gZcTab=IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,(IOOptionBits)kIODirectionInOut|(IOOptionBits)kIOMemoryPhysicallyContiguous|(IOOptionBits)kIOMapWriteCombineCache,
                                                          kZcTabPages*4096u,0x0000000ffffff000ULL);
 if(!gZcTab){snprintf(gZcWhy,sizeof gZcWhy,"no table memory");return false;}
 gZcTabV=(uint8_t*)gZcTab->getBytesNoCopy();IOByteCount c=0;gZcTabP=gZcTab->getPhysicalSegment(0,&c,kIOMemoryMapperNone);
 if(!gZcTabV||!gZcTabP||c<kZcTabPages*4096u){gZcTab->release();gZcTab=nullptr;snprintf(gZcWhy,sizeof gZcWhy,"table memory not contiguous");return false;}
 volatile uint64_t *z=(volatile uint64_t*)gZcTabV;for(unsigned i=0;i<kZcTabPages*512u;i++)z[i]=0;
 for(unsigned g=0;g<4;g++)z[g]=(gZcTabP+4096ull*(1+g))|3ull;                         /* level 1: four 1 GB tables */
 for(unsigned g=2;g<4;g++)for(unsigned i=0;i<512;i++)                                    /* 2-4 GB identity in 2 MB blocks */
  z[512u*(1+g)+i]=(((uint64_t)g<<30)|((uint64_t)i<<21))|(1ull<<10)|(2ull<<8)|(1ull<<6)|1ull;
 gZcL3Used=5;__asm__ volatile("dsb sy":::"memory");
 }
 /* program the bank while translation is still off, then switch it on */
 zcW(gZcS,0x1800+4*gZcCb,gZcOrigCba2r|1u);                                             /* AArch64 format */
 zcW(gZcS,zcCb(0x10),1u);                                                                /* TCR2: 36-bit PA */
 *(volatile uint64_t*)(gZcS+zcCb(0x20))=gZcTabP|((uint64_t)gZcCb<<48);__asm__ volatile("dsb sy":::"memory");
 *(volatile uint64_t*)(gZcS+zcCb(0x28))=0;__asm__ volatile("dsb sy":::"memory");
 zcW(gZcS,zcCb(0x30),32u|(2u<<12)|(1u<<23));                                            /* T0SZ 32, NC walks, EPD1 */
 zcW(gZcS,zcCb(0x38),0x0000ff44u);zcW(gZcS,zcCb(0x3c),0);
 zcW(gZcS,zcCb(0x58),zcR(gZcS,zcCb(0x58)));
 if(((uint64_t)zcR(gZcS,zcCb(0x20))|((uint64_t)zcR(gZcS,zcCb(0x24))<<32))!=(gZcTabP|((uint64_t)gZcCb<<48))){
  zcW(gZcS,0x1800+4*gZcCb,gZcOrigCba2r);snprintf(gZcWhy,sizeof gZcWhy,"TTBR0 readback");return false;}
 zcTlbi();
 if(gZcNoEnable){gZcState=0;native_zc_stat[6]=0;snprintf(gZcWhy,sizeof gZcWhy,"programmed, translation still off");return true;}
 zcW(gZcS,zcCb(0),(gZcOrigSctlr&~0xc0u)|0x21u);                                         /* M + fault report, terminate, no IRQ */
 zcTlbi();
 gZcState=1;native_zc_stat[6]=1;
 IODelay(20000);                                                                         /* a few panel frames through the identity map */
 const uint32_t fsr=zcR(gZcS,zcCb(0x58));
 if(fsr&0xc00001feu){native_zc_stat[3]=native_zc_stat[3]+1;char w[64];snprintf(w,sizeof w,"fault at switch-on fsr %x far %x",fsr,zcR(gZcS,zcCb(0x60)));zcOff(w);return false;}
 snprintf(gZcWhy,sizeof gZcWhy,"on (bank %u)",gZcCb);
 return true;
}
static uint32_t zcSlotFor(IOMemoryDescriptor *m){
 for(unsigned i=0;i<gZcSlots;i++)if(gZcSlot[i].m==m)return gZcSlot[i].iova;
 if(gZcSlots>=4 || !m)return 0;
 const IOByteCount len=m->getLength();if(!len || len>0x1000000)return 0;
 const uint64_t base=0x10000000ull+0x1000000ull*gZcSlots;
 for(IOByteCount off=0;off<len;){IOByteCount sl=0;const uint64_t pa=m->getPhysicalSegment(off,&sl,kIOMemoryMapperNone);if(!pa||!sl||(pa&0xfff))return 0;
  for(IOByteCount k=0;k<sl && off+k<len;k+=4096)if(!zcMapPage(base+off+k,pa+k))return 0;off+=sl;}
 __asm__ volatile("dsb sy":::"memory");zcTlbi();
 m->retain();gZcSlot[gZcSlots].m=m;gZcSlot[gZcSlots].iova=(uint32_t)base;gZcSlots++;native_zc_stat[4]=native_zc_stat[4]+1;
 return (uint32_t)base;
}
static bool zcFlip(SweetSurface *g){
 if(gZcState!=1 || !g)return false;
 const uint32_t fsr=zcR(gZcS,zcCb(0x58));
 if(fsr&0xc00001feu){native_zc_stat[3]=native_zc_stat[3]+1;char w[64];snprintf(w,sizeof w,"fault fsr %x far %x",fsr,zcR(gZcS,zcCb(0x60)));zcOff(w);return false;}
 const uint32_t iova=zcSlotFor(g->memory);
 if(!iova){native_zc_stat[5]=native_zc_stat[5]+1;return false;}
 zcPoint(iova,g->bytesPerRow);gZcOnSurface=true;
 if(!zcLatch()){native_zc_stat[1]=native_zc_stat[1]+1;if(++gZcTimeoutRun>=3){zcOff("flush never latched");return false;}}
 else gZcTimeoutRun=0;
 native_zc_stat[0]=native_zc_stat[0]+1;
 return true;
}
extern "C" void meizu_zc_restore(void){zcRestore();}
extern "C" const char *meizu_zc_why(void){return gZcWhy;}
/* D136: zero-copy is tested by hand on diagnostic page 5 (POWER = next step) instead of being switched on by the desktop (D135: black screen). */
static uint32_t gZcAuto=0xffffffffu;
static bool zcAuto(void){if(gZcAuto==0xffffffffu){int a=0;PE_parse_boot_argn("m21zc",&a,sizeof a);gZcAuto=a?1u:0u;}return gZcAuto!=0;}
static IOMemoryDescriptor *gZcLast;static uint32_t gZcLastStride;
static unsigned gZcStep;static char gZcLog[1500];static size_t gZcLogLen;
static void zcLog(const char *fmt,...) __attribute__((format(printf,1,2)));
static void zcLog(const char *fmt,...){
 if(gZcLogLen+200>sizeof gZcLog){gZcLogLen=0;gZcLog[0]=0;}
 va_list ap;va_start(ap,fmt);const int w=vsnprintf(gZcLog+gZcLogLen,sizeof gZcLog-gZcLogLen,fmt,ap);va_end(ap);
 if(w>0)gZcLogLen+=(size_t)w<sizeof gZcLog-gZcLogLen?(size_t)w:sizeof gZcLog-gZcLogLen-1;
}
/* SMMU address translation operation (ATS1PR -> PAR): what the bank really translates an address to, seen from the CPU side */
static uint64_t zcAts(uint64_t va){
 if(zcR(gZcS,0x20)&(1u<<26))return ~0ull;                                      /* IDR0.ATOSNS: no translation operations */
 *(volatile uint64_t*)(gZcS+zcCb(0x800))=va&~0xfffull;__asm__ volatile("dsb sy":::"memory");
 for(unsigned i=0;i<1000 && (zcR(gZcS,zcCb(0x8f0))&1u);i++)IODelay(1);
 return (uint64_t)zcR(gZcS,zcCb(0x50))|((uint64_t)zcR(gZcS,zcCb(0x54))<<32);
}
static void zcBankOff(void){
 if(gZcState==1){zcW(gZcS,zcCb(0),gZcOrigSctlr);zcTlbi();zcW(gZcS,0x1800+4*gZcCb,gZcOrigCba2r);}
 gZcState=0;native_zc_stat[6]=0;
}
static bool zcFindBank(void){
 if(!gZcS){gZcVig=ml_io_map(0xae05000ULL,0x1000);gZcCtl=ml_io_map(0xae16000ULL,0x1000);gZcS=ml_io_map(0x15000000ULL,0xd0000);}
 if(!gZcS)return false;
 const uint32_t idr0=zcR(gZcS,0x20),idr1=zcR(gZcS,0x24);const unsigned groups=idr0&255u,banks=idr1&255u;gZcPages=1u<<(((idr1>>28)&7u)+1u);
 for(unsigned i=0;i<groups && i<128;i++){const uint32_t smr=zcR(gZcS,0x800+4*i);if(!(smr&0x80000000u))continue;
  if(((smr^0x1c00u)&0xffffu&~((smr>>16)&0x7fffu))!=0)continue;const uint32_t s2=zcR(gZcS,0xc00+4*i);
  if(((s2>>16)&3u)!=0 || (s2&255u)>=banks)return false;gZcCb=s2&255u;return true;}
 return false;
}
static const char *const kZcSteps[10]={"read only: list bank and stream registers","write MAIR1 back unchanged","write CBA2R back unchanged",
 "write TCR2, TCR, MAIR0 back unchanged","write TTBR0 back unchanged","write SCTLR back unchanged","program our tables (translation stays off)",
 "translation ON (D136's step 1)","translation off again","-"};
static void zcTestStep(void){
 if(!zcFindBank()){zcLog("no bank for stream 1c00 (or SMMU not mapped)\n");return;}
 const unsigned b=gZcCb;
 switch(gZcStep){
 case 0:{
  zcLog("1 bank %u: cbar %x cba2r %x sctlr %x actlr %x tcr2 %x tcr %x\n  ttbr0 %x%08x ttbr1 %x%08x contextidr %x mair %x %x fsr %x | sCR0 %x idr0 %x\n",
   b,zcR(gZcS,0x1000+4*b),zcR(gZcS,0x1800+4*b),zcR(gZcS,zcCb(0)),zcR(gZcS,zcCb(4)),zcR(gZcS,zcCb(0x10)),zcR(gZcS,zcCb(0x30)),
   zcR(gZcS,zcCb(0x24)),zcR(gZcS,zcCb(0x20)),zcR(gZcS,zcCb(0x2c)),zcR(gZcS,zcCb(0x28)),zcR(gZcS,zcCb(0x34)),zcR(gZcS,zcCb(0x38)),zcR(gZcS,zcCb(0x3c)),
   zcR(gZcS,zcCb(0x58)),zcR(gZcS,0x0),zcR(gZcS,0x20));
  char l[160];size_t u=0;l[0]=0;const unsigned groups=zcR(gZcS,0x20)&255u;
  for(unsigned i=0;i<groups && i<128 && u+24<sizeof l;i++){const uint32_t smr=zcR(gZcS,0x800+4*i);if(!(smr&0x80000000u))continue;
   if((smr&0xffe0u)!=0x1c00u)continue;const int w=snprintf(l+u,sizeof l-u,"[%u]%x>%x ",i,smr,zcR(gZcS,0xc00+4*i));if(w>0)u+=(size_t)w;}
  zcLog("  streams 1c00-1c1f: %s\n",l);
  break;}
 case 1:zcW(gZcS,zcCb(0x3c),zcR(gZcS,zcCb(0x3c)));zcLog("2 MAIR1 written back: survived\n");break;
 case 2:zcW(gZcS,0x1800+4*b,zcR(gZcS,0x1800+4*b));zcLog("3 CBA2R written back: survived\n");break;
 case 3:zcW(gZcS,zcCb(0x10),zcR(gZcS,zcCb(0x10)));zcW(gZcS,zcCb(0x30),zcR(gZcS,zcCb(0x30)));zcW(gZcS,zcCb(0x38),zcR(gZcS,zcCb(0x38)));
  zcLog("4 TCR2 TCR MAIR0 written back: survived\n");break;
 case 4:{const uint64_t t=(uint64_t)zcR(gZcS,zcCb(0x20))|((uint64_t)zcR(gZcS,zcCb(0x24))<<32);
  *(volatile uint64_t*)(gZcS+zcCb(0x20))=t;__asm__ volatile("dsb sy":::"memory");zcLog("5 TTBR0 written back: survived\n");break;}
 case 5:zcW(gZcS,zcCb(0),zcR(gZcS,zcCb(0)));zcLog("6 SCTLR written back: survived\n");break;
 case 6:{gZcState=0;gZcNoEnable=true;const bool ok=zcEnable();gZcNoEnable=false;
  zcLog("7 tables programmed (translation off): %s | cba2r %x tcr %x ttbr0 %x%08x\n",ok?gZcWhy:gZcWhy,zcR(gZcS,0x1800+4*b),zcR(gZcS,zcCb(0x30)),zcR(gZcS,zcCb(0x24)),zcR(gZcS,zcCb(0x20)));
  if(!ok){gZcStep=9;return;}
  break;}
 case 7:{gZcState=0;const bool ok=zcEnable();
  zcLog("8 translation ON: %s, fsr %x; splash e3940000 -> PAR %llx\n",gZcWhy,zcR(gZcS,zcCb(0x58)),ok?(unsigned long long)zcAts(0xe3940000ull):0ull);break;}
 default:zcBankOff();zcLog("9 translation off, bank as at boot\n");gZcStep=0;return;
 }
 ++gZcStep;
}
/* leaving the diagnostics undoes a test */
static void zcTestReset(void){
 if(gZcOnSurface){zcPoint(gZcOrigAddr,gZcOrigStride);(void)zcLatch();gZcOnSurface=false;gShadowValid=false;}
 if(!zcAuto())zcBankOff();
 gZcStep=0;
}
static void zcTestText(char *out,size_t cap){
 snprintf(out,cap,"DISPLAY SMMU WRITE TEST (page 5)\nPOWER runs ONE step. If the phone powers off, tell me the NEXT STEP shown below.\n"
  "Steps: 1 read only, 2-6 write a bank register back unchanged, 7 program our tables, 8 translation on, 9 off again.\n"
  "Leaving the diagnostics (hold VOL+ and VOL-) also switches translation off.\n\nNEXT STEP: %u = %s\n\n%s",gZcStep+1,kZcSteps[gZcStep<9?gZcStep:9],gZcLog);
}
static void meizuZcSurface(IOMemoryDescriptor *m){
 if(!m || gZcSurfN>=3)return;for(unsigned i=0;i<gZcSurfN;i++)if(gZcSeen[i]==m)return;
 gZcSeen[gZcSurfN]=m;
 const IOByteCount len=m->getLength();unsigned runs=0;uint64_t first=0,prevEnd=0;IOByteCount off=0;
 while(off<len && runs<100000){IOByteCount sl=0;const uint64_t pa=m->getPhysicalSegment(off,&sl,kIOMemoryMapperNone);if(!pa||!sl)break;
  if(!first)first=pa;if(pa!=prevEnd)++runs;prevEnd=pa+sl;off+=sl;}
 char *t=native_zc_text[3];const size_t l=strlen(t);
 snprintf(t+l,sizeof native_zc_text[0]-l,"%sS%u %llx %lluKB %u runs",l?" | ":"ZC surfaces: ",gZcSurfN,(unsigned long long)first,(unsigned long long)(len>>10),runs);
 ++gZcSurfN;
}
static uint64_t gGopPushAt,gGopDoneAt;
static uint64_t meizuGopUs(uint64_t a,uint64_t b){uint64_t ns=0;absolutetime_to_nanoseconds(b-a,&ns);return ns/1000;}
static void meizuGopPushed(void){const uint64_t now=mach_absolute_time();gZcPushT=now;
 if(gGopDoneAt){const uint64_t us=meizuGopUs(gGopDoneAt,now);if(us<100000){native_gop_cyc[2]=native_gop_cyc[2]+us;native_gop_cyc[3]=native_gop_cyc[3]+1;}}
 gGopPushAt=now;}
static void meizuGopStarted(void){const uint64_t now=mach_absolute_time();
 if(gGopPushAt){const uint64_t us=meizuGopUs(gGopPushAt,now);if(us<100000){native_gop_cyc[0]=native_gop_cyc[0]+us;native_gop_cyc[1]=native_gop_cyc[1]+1;}gGopPushAt=0;}}
#define gGopLate native_gop_late

/* D228: tuning harness driven from the serial line. "swipe up|down|left|right" injects one gesture; "bench N label" swipes the home screen pages left and right for N seconds and
 * prints the frame statistics of that window (MEIZU BENCH ...); "tune gpufix L | gpuload P | early M | cpuf P" change the GPU level (0 = governor), the GPU governor's target
 * busy (per mille), the early-retire mode and the CPU frame floor (percent) at run time, so one boot can measure several settings. */
extern "C" void sweet_hid_touch(int,int,int,int);
extern "C" {extern volatile unsigned meizu21_gpu_target,meizu21_gpu_fix,meizu_gop_early_mode;extern volatile uint32_t meizu21_dvfs_frame_pct;}
static void benchStroke(int x0,int y0,int x1,int y1,unsigned steps,unsigned stepMs){
 sweet_hid_touch(0,1,x0,y0);
 for(unsigned i=1;i<=steps;i++){IOSleep(stepMs);sweet_hid_touch(0,1,x0+(x1-x0)*(int)i/(int)steps,y0+(y1-y0)*(int)i/(int)steps);}
 sweet_hid_touch(0,0,x1,y1);
}
/* D229: "bench" can run a launcher workload (tune mode 1): unlock, then Settings -> home -> Safari -> wait 1 s -> home, repeated. Icon positions: tune sx sy fx fy (screen pixels). */
static volatile unsigned gBenchMode,gSetX=945,gSetY=1500,gSafX=405,gSafY=2150;
extern "C" int meizu_ui_cmd;
static void benchOpen(int which){meizu_ui_cmd=which;}
static void benchTap(int x,int y){sweet_hid_touch(0,1,x,y);IOSleep(70);sweet_hid_touch(0,0,x,y);}
static void benchHome(void){benchStroke(540,2380,540,1250,8,8);}
struct BenchJob{unsigned secs;char label[24];};
static volatile bool gBenchRunning;
extern "C" {uint64_t meizu21_gpu_submits(void);void meizu21_gpu_residency(uint64_t at[13]);unsigned meizu21_gpu_level_mhz(unsigned l);int meizu21_thermal_max_deciC(void);void meizu21_gpu_deadline_stats(unsigned*,uint64_t*,uint64_t*,uint64_t*);extern int meizu_tu_mode;extern int meizu_gpu_order;extern volatile unsigned meizu21_gpu_sleep_us;extern volatile unsigned meizu21_gpu_deadline;}
static void benchThread(void *arg,wait_result_t){
 BenchJob job=*static_cast<BenchJob*>(arg);IOFreeData(arg,sizeof(BenchJob));
 uint64_t res0[13],res1[13];meizu21_gpu_residency(res0);const uint64_t zf0=meizu_zc_flips();memset(gTlSum,0,sizeof gTlSum);memset(gTlCnt,0,sizeof gTlCnt);memset(gTlMax,0,sizeof gTlMax);gTlFrames=0;gTlLastAcc=gTlLastRet=0;const uint64_t sub0=meizu21_gpu_submits();const int temp0=meizu21_thermal_max_deciC();int tempMax=temp0;
 if(gBenchMode>=1){benchStroke(540,2300,540,700,14,12);IOSleep(1800);}
 const uint64_t iv4=native_gop_iv[4],iv5=native_gop_iv[5],c0=native_gop_cyc[0],c1=native_gop_cyc[1],c2=native_gop_cyc[2],c3=native_gop_cyc[3],ns=native_gop_ns,comp=native_gop_gpu_completions,off=native_gop_gpu_offers,fail=native_gop_gpu_failures;
 uint64_t t0=mach_absolute_time(),now=t0,limit=0;nanoseconds_to_absolutetime((uint64_t)job.secs*1000000000ull,&limit);
 bool left=true;
 while(now-t0<limit){
  if(gBenchMode>=1){
   if(gBenchMode==1)benchOpen(1);else benchTap((int)gSetX,(int)gSetY);
   IOSleep(900);benchHome();IOSleep(900);
   if(gBenchMode==1)benchOpen(2);else benchTap((int)gSafX,(int)gSafY);
   IOSleep(1000);benchHome();IOSleep(900);
  }else{
  if(left)benchStroke(920,1300,160,1300,14,10);else benchStroke(160,1300,920,1300,14,10);
  left=!left;IOSleep(650);}
  now=mach_absolute_time();{const int t=meizu21_thermal_max_deciC();if(t>tempMax)tempMax=t;}
 }
 uint64_t wall=0;absolutetime_to_nanoseconds(now-t0,&wall);
 const uint64_t di4=native_gop_iv[4]-iv4,di5=native_gop_iv[5]-iv5,dc1=native_gop_cyc[1]-c1,dc3=native_gop_cyc[3]-c3,dcomp=native_gop_gpu_completions-comp;
 IOLog("MEIZU BENCH %s: mode=%u %us frames=%llu failed=%llu moving_fps=%llu.%llu render_wait_us=%llu compositor_prep_us=%llu copy_us=%llu gpufix=%u gpuload=%u early=%u cpuf=%u\n",job.label,gBenchMode,job.secs,
  (unsigned long long)(native_gop_gpu_offers-off),(unsigned long long)(native_gop_gpu_failures-fail),(unsigned long long)(di4?di5*1000000/di4:0),(unsigned long long)(di4?(di5*10000000/di4)%10:0),
  (unsigned long long)(dc1?(native_gop_cyc[0]-c0)/dc1:0),(unsigned long long)(dc3?(native_gop_cyc[2]-c2)/dc3:0),(unsigned long long)(dcomp?(native_gop_ns-ns)/1000/dcomp:0),
  meizu21_gpu_fix,meizu21_gpu_target,meizu_gop_early_mode,(unsigned)meizu21_dvfs_frame_pct);
 {meizu21_gpu_residency(res1);uint64_t tot=0,wsum=0;char lv[160];unsigned u=0;
  for(unsigned i=1;i<=12;i++){const uint64_t d=res1[i]-res0[i];tot+=d;wsum+=d/1000*meizu21_gpu_level_mhz(i);if(d>=50000000ull && u+16<sizeof lv)u+=(unsigned)snprintf(lv+u,sizeof lv-u," L%u:%llums",i,(unsigned long long)(d/1000000));}
  lv[u]=0;unsigned dfps=0;uint64_t db=0,dh=0,dt=0;meizu21_gpu_deadline_stats(&dfps,&db,&dh,&dt);
  IOLog("MEIZU BENCH %s: D247 gpu-submits=%llu zc-flips=%llu zc-fps=%llu.%llu gpu-avg-MHz=%llu residency%s temp deciC %d->%d (max %d) gov=%u boosts=%llu holds=%llu hot=%llu tu=%d order=%d gpusleep=%u\n",job.label,
   (unsigned long long)(meizu21_gpu_submits()-sub0),(unsigned long long)(meizu_zc_flips()-zf0),(unsigned long long)(wall?(meizu_zc_flips()-zf0)*1000000000ull/wall:0),(unsigned long long)(wall?((meizu_zc_flips()-zf0)*10000000000ull/wall)%10:0),
   (unsigned long long)(tot/1000?wsum/(tot/1000):0),u?lv:" -",temp0,meizu21_thermal_max_deciC(),tempMax,meizu21_gpu_deadline,(unsigned long long)db,(unsigned long long)dh,(unsigned long long)dt,meizu_tu_mode,meizu_gpu_order,meizu21_gpu_sleep_us);}
 tlReport(job.label);
 IOLog("BENCH-DONE %s\n",job.label);
 gBenchRunning=false;
 thread_terminate(current_thread());
}
extern "C" void meizu_bench(unsigned secs,const char *label){
 if(gBenchRunning||!secs||secs>120){IOLog("MEIZU BENCH refused (running %d, secs %u)\n",(int)gBenchRunning,secs);return;}
 BenchJob *job=static_cast<BenchJob*>(IOMallocZeroData(sizeof(BenchJob)));if(!job)return;
 job->secs=secs;strlcpy(job->label,label&&*label?label:"run",sizeof job->label);
 gBenchRunning=true;
 thread_t t=THREAD_NULL;if(kernel_thread_start(benchThread,job,&t)==KERN_SUCCESS)thread_deallocate(t);else{gBenchRunning=false;IOFreeData(job,sizeof(BenchJob));}
}

extern "C" void meizu_open(const char *app){int w=!strcmp(app,"settings")?1:!strcmp(app,"safari")?2:0;if(w)benchOpen(w);IOLog("MEIZU OPEN request %s (%d)\n",app,w);}
extern "C" void meizu_tap(int x,int y){benchTap(x,y);IOLog("MEIZU TAP %d %d done\n",x,y);}
extern "C" void meizu_swipe(const char *dir){
 if(!strcmp(dir,"up"))benchStroke(540,2250,540,700,14,12);
 else if(!strcmp(dir,"down"))benchStroke(540,300,540,1800,14,12);
 else if(!strcmp(dir,"home"))benchHome();
 else if(!strcmp(dir,"left"))benchStroke(920,1300,160,1300,14,10);
 else if(!strcmp(dir,"right"))benchStroke(160,1300,920,1300,14,10);
 IOLog("MEIZU SWIPE %s done\n",dir);
}
extern "C" uint64_t meizu_zc_flips(void){return __atomic_load_n(&gZcDirectStat[0],__ATOMIC_RELAXED);}   /* D243 */
extern "C" {extern int meizu_tu_mode;extern int meizu_sync_commit;extern int meizu_gpu_prof;extern volatile unsigned meizu21_gpu_deadline,meizu21_gpu_dl_temp,meizu21_gpu_smart,meizu21_gpu_hold_fps,meizu21_gpu_down_fps,meizu21_gpu_hi_target;extern int meizu_gpu_order;extern volatile unsigned meizu21_gpu_sleep_us;}
extern "C" void meizu21_audio_stage(unsigned);   /* D330 */
extern "C" void meizu_tune(const char *what,unsigned v){
 if(!strcmp(what,"gpufix")){meizu21_gpu_fix=v;}
 else if(!strcmp(what,"gpuload")&&v>=300&&v<=1000){meizu21_gpu_target=v;}
 else if(!strcmp(what,"early")&&v<=2){meizu_gop_early_mode=v;}
 else if(!strcmp(what,"cpuf")&&v>=0&&v<=100){meizu21_dvfs_frame_pct=v;}
 else if(!strcmp(what,"mode")&&v<=2){gBenchMode=v;}
 else if(!strcmp(what,"sx")){gSetX=v;}
 else if(!strcmp(what,"sy")){gSetY=v;}
 else if(!strcmp(what,"fx")){gSafX=v;}
 else if(!strcmp(what,"fy")){gSafY=v;}
 else if(!strcmp(what,"tu")&&v<=6){meizu_tu_mode=(int)v;}
 else if(!strcmp(what,"eq")&&v<=2){gEqRt=v;}
 else if(!strcmp(what,"order")&&v<=1){meizu_gpu_order=(int)v;}
 else if(!strcmp(what,"synccommit")&&v<=1){meizu_sync_commit=(int)v;IOLog("MEIZU TUNE D262 synccommit=%d\n",(int)v);}
 else if(!strcmp(what,"prof")&&v<=1){meizu_gpu_prof=(int)v;IOLog("MEIZU TUNE D245 prof=%d (GPU per-command-buffer profile rows, MEIZU UI LOG PROF)\n",(int)v);}
 else if(!strcmp(what,"gpusleep")&&v<=1000){meizu21_gpu_sleep_us=v;}
 else if(!strcmp(what,"respring")){IOLog("MEIZU TUNE respring removed in D244 (it froze the display in D243)\n");return;}
 else if(!strcmp(what,"gov")&&v<=1){meizu21_gpu_deadline=v;} else if(!strcmp(what,"smart")&&v<=1){meizu21_gpu_smart=v;} else if(!strcmp(what,"hold")&&v>=30&&v<=130){meizu21_gpu_hold_fps=v;} else if(!strcmp(what,"down")&&v>=30&&v<=140){meizu21_gpu_down_fps=v;} else if(!strcmp(what,"hitarget")&&v>=500&&v<=990){meizu21_gpu_hi_target=v;}
 else if(!strcmp(what,"audio")&&v>=1&&v<=66){meizu21_audio_stage(v);}
 else if(!strcmp(what,"dltemp")&&v>=500&&v<=950){meizu21_gpu_dl_temp=v;}
 else{IOLog("MEIZU TUNE refused: %s %u\n",what,v);return;}
 IOLog("MEIZU TUNE %s=%u (gpufix=%u gpuload=%u early=%u cpuf=%u tu=%d gov=%u dltemp=%u eq=%u order=%d gpusleep=%u)\n",what,v,meizu21_gpu_fix,meizu21_gpu_target,meizu_gop_early_mode,(unsigned)meizu21_dvfs_frame_pct,meizu_tu_mode,meizu21_gpu_deadline,meizu21_gpu_dl_temp,gEqRt,meizu_gpu_order,meizu21_gpu_sleep_us);
}
static uint64_t meizu21_fb_sync_deferred,meizu21_fb_cache_bytes,meizu21_fb_cache_ticks,meizu21_fb_cache_denied;
static uint64_t meizu21_fb_retired,meizu21_fb_waits,meizu21_fb_wait_blocked,meizu21_fb_wait_timeout,meizu21_fb_queue_full,meizu21_fb_queue_peak;
struct Meizu21DisplayHistory {uint32_t sequence;uint64_t values[7];};
static Meizu21DisplayHistory meizu21_fb_history[40];
static uint32_t meizu21_fb_history_count;
struct Meizu21RectObservation { uint32_t sequence,values[15]; };
static Meizu21RectObservation meizu21_fb_rects[8];
static uint32_t meizu21_fb_rect_count;
struct Meizu21ColourObservation {uint32_t sequence,values[12];};
static Meizu21ColourObservation meizu21_fb_colours[12];
static uint32_t meizu21_fb_colour_count;
static Meizu21ColourObservation meizu21_fb_colour_peaks[SWEET_FB_LAYERS];
static uint64_t meizu21_fb_colour_frames,meizu21_fb_colour_purple,meizu21_fb_colour_zero_alpha;
static void meizu21SaveColour(Meizu21ColourObservation &slot,uint32_t n,const uint32_t *values){
 __atomic_store_n(&slot.sequence,0u,__ATOMIC_RELEASE);
 __atomic_thread_fence(__ATOMIC_RELEASE);
 for(unsigned i=0;i<12;i++)__atomic_store_n(&slot.values[i],values[i],__ATOMIC_RELAXED);
 __atomic_store_n(&slot.sequence,n,__ATOMIC_RELEASE);
}
/* Read 64 points from the already acquired render surface, with the existing
 * GPU fence/issuer guard held. Store only colour counts, never pixels/text. */
static void meizu21ObserveColours(uint32_t frame,uint32_t layer,SweetSurface*s,uintptr_t src,
 int32_t sx,int32_t sy,int32_t w,int32_t h,int32_t dx,int32_t dy){
 if(w<8 || h<8)return;
 uint32_t opaqueBlack=0,transparentBlack=0,magenta=0,zeroAlpha=0;
 for(unsigned y=0;y<8;y++)for(unsigned x=0;x<8;x++){
  uint32_t ix=(uint64_t(2*x+1)*w)/16,iy=(uint64_t(2*y+1)*h)/16;
  uintptr_t at=src+s->offset+uint64_t(sy+iy)*s->bytesPerRow+uint64_t(sx+ix)*4;
  uint32_t value=*(const volatile uint32_t*)at,alpha=value>>24;
  if(!(value&0xffffffu)){if(!alpha)++transparentBlack;else if(alpha==255)++opaqueBlack;}
  if(!alpha)++zeroAlpha;
  uint32_t blue=value&255,green=(value>>8)&255,red=(value>>16)&255;
  // Broad hue observation includes the owner's pale/dark purple shadows. It
  // can also count intentional wallpaper colours, so is not a corruption test.
  uint32_t low=red<blue?red:blue,high=red>blue?red:blue;
  if(low>=24 && low>green+green/2+8 && high<=low*3)++magenta;
 }
 __atomic_add_fetch(&meizu21_fb_colour_frames,1ull,__ATOMIC_RELAXED);
 __atomic_add_fetch(&meizu21_fb_colour_purple,(uint64_t)magenta,__ATOMIC_RELAXED);
 __atomic_add_fetch(&meizu21_fb_colour_zero_alpha,(uint64_t)zeroAlpha,__ATOMIC_RELAXED);
 if((frame&15) && !magenta)return;
 uint32_t n=__atomic_add_fetch(&meizu21_fb_colour_count,1u,__ATOMIC_RELAXED);
 auto &slot=meizu21_fb_colours[(n-1)%12];
 uint32_t values[12]={frame,layer,s->pixelFormat,(uint32_t)w,(uint32_t)h,(uint32_t)dx,(uint32_t)dy,64,opaqueBlack,transparentBlack,magenta,zeroAlpha};
 meizu21SaveColour(slot,n,values);
 // The copy workloop is the sole writer. Keep each layer's strongest hue
 // observation for the whole boot, even after the owner changes applications.
 if(layer<SWEET_FB_LAYERS && magenta>__atomic_load_n(&meizu21_fb_colour_peaks[layer].values[10],__ATOMIC_RELAXED))
  meizu21SaveColour(meizu21_fb_colour_peaks[layer],n,values);
}
static void meizu21ReportColours(void){
 IOLog("MEIZU21 COLOUR LIFETIME: surfaces=%llu sampled-points=%llu purple-candidates=%llu alpha-zero=%llu; aggregate only, intentional colours included\n",__atomic_load_n(&meizu21_fb_colour_frames,__ATOMIC_RELAXED),__atomic_load_n(&meizu21_fb_colour_frames,__ATOMIC_RELAXED)*64,__atomic_load_n(&meizu21_fb_colour_purple,__ATOMIC_RELAXED),__atomic_load_n(&meizu21_fb_colour_zero_alpha,__ATOMIC_RELAXED));
 for(auto &slot:meizu21_fb_colour_peaks){
  uint32_t n=__atomic_load_n(&slot.sequence,__ATOMIC_ACQUIRE),v[12];if(!n)continue;
  for(unsigned i=0;i<12;i++)v[i]=__atomic_load_n(&slot.values[i],__ATOMIC_RELAXED);
  __atomic_thread_fence(__ATOMIC_ACQUIRE);
  if(n!=__atomic_load_n(&slot.sequence,__ATOMIC_ACQUIRE))continue;
  IOLog("MEIZU21 COLOUR PEAK: n=%u frame=%u layer=%u fmt=%x rect=%ux%u dst=%u,%u samples=%u opaque-black=%u transparent-black=%u purple-candidates=%u alpha-zero=%u; retained across scene changes\n",n,v[0],v[1],v[2],v[3],v[4],v[5],v[6],v[7],v[8],v[9],v[10],v[11]);
 }
 for(auto &slot:meizu21_fb_colours){
  uint32_t n=__atomic_load_n(&slot.sequence,__ATOMIC_ACQUIRE),v[12];if(!n)continue;
  for(unsigned i=0;i<12;i++)v[i]=__atomic_load_n(&slot.values[i],__ATOMIC_RELAXED);
  __atomic_thread_fence(__ATOMIC_ACQUIRE);
  if(n!=__atomic_load_n(&slot.sequence,__ATOMIC_ACQUIRE))continue;
  IOLog("MEIZU21 COLOUR SOURCE: n=%u frame=%u layer=%u fmt=%x rect=%ux%u dst=%u,%u samples=%u opaque-black=%u transparent-black=%u purple-candidates=%u alpha-zero=%u; completed source samples, packed-word counts only\n",n,v[0],v[1],v[2],v[3],v[4],v[5],v[6],v[7],v[8],v[9],v[10],v[11]);
 }
 uint64_t now=mach_absolute_time(),elapsedNs=0,gapNs=0,workerNs=0;
 absolutetime_to_nanoseconds(now-meizu21_fb_started_at,&elapsedNs);
 absolutetime_to_nanoseconds(__atomic_load_n(&meizu21_fb_max_notify_gap,__ATOMIC_RELAXED),&gapNs);
 absolutetime_to_nanoseconds(__atomic_load_n(&meizu21_fb_copy_worker_max_ticks,__ATOMIC_RELAXED),&workerNs);
 IOLog("MEIZU21 DISPLAY FINAL: configured-hz=%u callbacks=%llu elapsed-ms=%llu max-notify-gap-us=%llu copy-wakes=%llu max-worker-us=%llu missed=%llu; notification delivery, not measured panel frames\n",meizu21_fb_config_hz,__atomic_load_n(&meizu21_fb_callbacks,__ATOMIC_RELAXED),elapsedNs/1000000,gapNs/1000,__atomic_load_n(&meizu21_fb_copy_wakes,__ATOMIC_RELAXED),workerNs/1000,__atomic_load_n(&meizu21_fb_missed_timer_ticks,__ATOMIC_RELAXED));
}
static void meizu21ObserveRect(uint32_t frame,uint32_t layer,uint32_t id,uint32_t width,uint32_t height,uint32_t format,const uint8_t *a,const uint8_t *b) {
 uint32_t v[15]={frame,layer,id,width,height,format};memcpy(&v[6],a,16);memcpy(&v[10],b,16);
 bool scale=v[8]&&v[9]&&v[12]&&v[13]&&(v[8]!=v[12]||v[9]!=v[13]);
 bool crop=int32_t(v[6])<0||int32_t(v[7])<0||int32_t(v[10])<0||int32_t(v[11])<0;
 if(!scale&&!crop)return;v[14]=(scale?1u:0u)|(crop?2u:0u);
 uint32_t n=__atomic_add_fetch(&meizu21_fb_rect_count,1u,__ATOMIC_RELAXED);auto &slot=meizu21_fb_rects[(n-1)%8];
 __atomic_store_n(&slot.sequence,0u,__ATOMIC_RELEASE);
 __atomic_thread_fence(__ATOMIC_RELEASE);
 for(unsigned i=0;i<15;i++)__atomic_store_n(&slot.values[i],v[i],__ATOMIC_RELAXED);
 __atomic_store_n(&slot.sequence,n,__ATOMIC_RELEASE);
}
static void meizu21ReportRects(void) {
 for(unsigned slot=0;slot<8;slot++){
  auto &s=meizu21_fb_rects[slot];uint32_t n=__atomic_load_n(&s.sequence,__ATOMIC_ACQUIRE),v[15];if(!n)continue;
  for(unsigned i=0;i<15;i++)v[i]=__atomic_load_n(&s.values[i],__ATOMIC_RELAXED);
  __atomic_thread_fence(__ATOMIC_ACQUIRE);
  if(n!=__atomic_load_n(&s.sequence,__ATOMIC_ACQUIRE))continue;
  IOLog("MEIZU21 DISPLAY RECT: n=%u frame=%u layer=%u surface=%u %ux%u fmt=%x src=%d,%d,%u,%u dst=%d,%d,%u,%u flags=%u; observed record only\n",n,v[0],v[1],v[2],v[3],v[4],v[5],int32_t(v[6]),int32_t(v[7]),v[8],v[9],int32_t(v[10]),int32_t(v[11]),v[12],v[13],v[14]);
 }
}

// Copy cached facts into the reserved log prefix. IOLog-only observations can
// disappear from the ring before recovery; this path never reads pixels/MMIO.
extern "C" unsigned meizu21_framebuffer_snapshot(char *out,unsigned capacity) {
 if(!out || !capacity)return 0;
 unsigned used=0;out[0]=0;
 auto append=[&](const char *format,auto... args){
  if(used>=capacity-1)return;
  int n=snprintf(out+used,capacity-used,format,args...);
  if(n>0 && (unsigned)n<capacity-used)used+=(unsigned)n;
  else out[used]=0; // retain only complete rows in the fixed log prefix
 };
 auto load=[](const uint64_t *v){return __atomic_load_n(v,__ATOMIC_RELAXED);};
 auto us=[](uint64_t ticks){uint64_t ns=0;absolutetime_to_nanoseconds(ticks,&ns);return ns/1000;};
 uint64_t now=mach_absolute_time(),began=load(&meizu21_fb_started_at);
 append("MEIZU21 DISPLAY TIMING: configured-hz=%u elapsed-ms=%llu callbacks=%llu due=%llu max-gap-us=%llu missed=%llu; software notifications, not panel vblank\n",
  meizu21_fb_config_hz,began && now>=began?us(now-began)/1000:0,load(&meizu21_fb_callbacks),load(&meizu21_fb_due_ticks),us(load(&meizu21_fb_max_notify_gap)),load(&meizu21_fb_missed_timer_ticks));
 append("MEIZU21 DISPLAY COPY: swaps=%llu completed=%llu bytes=%llu copy-us=%llu max-us=%llu worker-us=%llu max-worker-us=%llu; CPU copy and store barrier\n",
  load(&sweet_fb_swap_count),load(&meizu21_fb_present_count),load(&meizu21_fb_copy_bytes),us(load(&meizu21_fb_present_ticks)),us(load(&meizu21_fb_max_present_ticks)),us(load(&meizu21_fb_copy_worker_ticks)),us(load(&meizu21_fb_copy_worker_max_ticks)));
 append("MEIZU21 DISPLAY QUEUE: retired=%llu waits=%llu blocked=%llu timeouts=%llu full=%llu peak=%llu deferred=%llu cache-bytes=%llu cache-us=%llu denied=%llu\n",
  load(&meizu21_fb_retired),load(&meizu21_fb_waits),load(&meizu21_fb_wait_blocked),load(&meizu21_fb_wait_timeout),load(&meizu21_fb_queue_full),load(&meizu21_fb_queue_peak),load(&meizu21_fb_sync_deferred),load(&meizu21_fb_cache_bytes),us(load(&meizu21_fb_cache_ticks)),load(&meizu21_fb_cache_denied));
 const uint32_t end=__atomic_load_n(&meizu21_fb_history_count,__ATOMIC_ACQUIRE);
 // Reserve room for colour/crop facts too. Four recent windows survive even
 // when the IOLog tail has wrapped during a long interactive test.
 for(uint32_t offset=0;offset<4 && offset<end;offset++){
  uint32_t n=end-offset;auto &slot=meizu21_fb_history[(n-1)%40];uint64_t v[7];
  if(__atomic_load_n(&slot.sequence,__ATOMIC_ACQUIRE)!=n)continue;
  for(unsigned i=0;i<7;i++)v[i]=__atomic_load_n(&slot.values[i],__ATOMIC_RELAXED);
  __atomic_thread_fence(__ATOMIC_ACQUIRE);
  if(__atomic_load_n(&slot.sequence,__ATOMIC_ACQUIRE)!=n)continue;
  append("MEIZU21 DISPLAY HISTORY: sample=%u up-ms=%llu window-ms=%llu swaps=%llu presents=%llu copy-us=%llu max-us=%llu missed=%llu; CPU copy, not panel FPS\n",n,v[0],v[1],v[2],v[3],v[4],v[5],v[6]);
 }
 append("MEIZU21 DISPLAY SOURCE: surfaces=%llu purple-candidates=%llu alpha-zero=%llu; cached samples, intentional colours included\n",
  __atomic_load_n(&meizu21_fb_colour_frames,__ATOMIC_RELAXED),
  __atomic_load_n(&meizu21_fb_colour_purple,__ATOMIC_RELAXED),
  __atomic_load_n(&meizu21_fb_colour_zero_alpha,__ATOMIC_RELAXED));
 for(auto &slot:meizu21_fb_colour_peaks){
  uint32_t n=__atomic_load_n(&slot.sequence,__ATOMIC_ACQUIRE),v[12];if(!n)continue;
  for(unsigned i=0;i<12;i++)v[i]=__atomic_load_n(&slot.values[i],__ATOMIC_RELAXED);
  __atomic_thread_fence(__ATOMIC_ACQUIRE);
  if(n!=__atomic_load_n(&slot.sequence,__ATOMIC_ACQUIRE))continue;
  append("MEIZU21 DISPLAY SOURCE PEAK: frame=%u layer=%u fmt=%x rect=%ux%u dst=%d,%d samples=%u black=%u transparent-black=%u purple=%u alpha-zero=%u\n",
   v[0],v[1],v[2],v[3],v[4],int32_t(v[5]),int32_t(v[6]),v[7],v[8],v[9],v[10],v[11]);
 }
 for(auto &slot:meizu21_fb_rects){
  uint32_t n=__atomic_load_n(&slot.sequence,__ATOMIC_ACQUIRE),v[15];if(!n)continue;
  for(unsigned i=0;i<15;i++)v[i]=__atomic_load_n(&slot.values[i],__ATOMIC_RELAXED);
  __atomic_thread_fence(__ATOMIC_ACQUIRE);
  if(n!=__atomic_load_n(&slot.sequence,__ATOMIC_ACQUIRE))continue;
  append("MEIZU21 DISPLAY SOURCE RECT: frame=%u layer=%u fmt=%x src=%d,%d,%u,%u dst=%d,%d,%u,%u flags=%u\n",
   v[0],v[1],v[5],int32_t(v[6]),int32_t(v[7]),v[8],v[9],int32_t(v[10]),int32_t(v[11]),v[12],v[13],v[14]);
 }
 return used;
}

extern "C" int native_adreno_present_begin_frame(uint32_t);
extern "C" uint32_t native_adreno_present_capture_fence(void);
static uint64_t meizu21_fb_last_wait_id,meizu21_fb_last_wait_mode,meizu21_fb_last_wait_ns;
struct Meizu21DisplayFrame {
 uint8_t rec[SWEET_FB_SWAP_REC_SIZE]{};
 SweetSurface *surfaces[SWEET_FB_LAYERS]{};
 uint32_t id=0,fence=0;
};
extern "C" void native_adreno_present_end(void);
static bool meizu21FramebufferAcquire(SweetSurface*s,uintptr_t src,int32_t sx,int32_t sy,int32_t w,int32_t h,unsigned line){
 if(OSDynamicCast(IOBufferMemoryDescriptor,s->memory)==nullptr)return true; /* other kernel views are already WC */
 uint64_t began=mach_absolute_time();
 for(int32_t y=0;y<h;y++){
  uintptr_t row=src+s->offset+(uint64_t)(sy+y)*s->bytesPerRow+(uint64_t)sx*4;Meizu21SurfaceCacheRange range;
  if(!meizu21_surface_cache_range(src,(size_t)s->memory->getLength(),row,(size_t)w*4,line,&range)){
   __atomic_fetch_add(&meizu21_fb_cache_denied,1ull,__ATOMIC_RELAXED);return false;
  }
  for(uintptr_t address=range.begin;address<range.end;address+=line)__asm__ volatile("dc civac, %0"::"r"(address):"memory");
 }
 __asm__ volatile("dsb sy":::"memory");
 __atomic_fetch_add(&meizu21_fb_cache_bytes,(uint64_t)w*h*4,__ATOMIC_RELAXED);
 __atomic_fetch_add(&meizu21_fb_cache_ticks,mach_absolute_time()-began,__ATOMIC_RELAXED);return true;
}

#define SWEET_FB_FORMAT_BGRA            0x42475241

class IOMobileFramebuffer : public IOService {
	OSDeclareDefaultStructors(IOMobileFramebuffer);
};

OSDefineMetaClassAndStructors(IOMobileFramebuffer, IOService);

class IOMobileFramebufferUserClient;

class AppleCLCD : public IOMobileFramebuffer {
	OSDeclareDefaultStructors(AppleCLCD);

	IOWorkLoop         *fWorkLoop;
	IOTimerEventSource *fVsync;
	IOWorkLoop         *fCopyWorkLoop;
	IOInterruptEventSource *fCopyEvent;
	uint64_t            fVsyncCount;
	uint64_t            fVsyncPeriod, fNextVsync;

	static void vsyncFired(OSObject *owner, IOTimerEventSource *sender);
	static void copyFired(OSObject *owner, IOInterruptEventSource *sender, int count);

public:
	uint64_t      fPhys;
	uint32_t      fWidth, fHeight, fRowBytes;
	int32_t       fOffX, fOffY;
	uintptr_t     fPixels;          /* kernel mapping of the panel memory */
	IOMemoryMap  *fMap;
	SweetSurface *fSurface;         /* the panel memory as an IOSurface */
	IOLock       *fLock;            /* swaps and client list */
	OSArray      *fClients;
	uint32_t      fSwapID;
	bool          fConsolePaused;
	Meizu21FrameQueue<Meizu21DisplayFrame,8> fFrames;
	int           fGpuSync=0,fGpuCache=0,fNoLock=1; /* default 1 since D78B (the command line had meizu21_fb_nolock=1 in every package; its length is limited) */
	bool          fDisplayOn=true;
	bool          fDiagnostics=false;
	IOLock *fPresentLock;
	void *fDiagnosticsSaved=nullptr;
	uint32_t      fCacheLine=64;
	uint32_t      fFlushTicks;    /* vsync ticks between panel copies */
	uint32_t      fEq2 = 0; uint32_t fQueuedPrev = 0; bool fQueuedPrevValid = false; /* D133 m21eq2 (default 1): see waitSwap */
	uint32_t      fEarlyQueue = 0; uint32_t fQueuedId = 0; bool fQueuedValid = false; /* m21eq=1: a swap counts as complete for waitSwap as soon as it is queued */
	uint32_t      fEarly = 1;     /* retire a frame (let the producer go on) when its panel copy starts, not when it ends */
	bool          fEarlyDone = false;
	uint32_t      fGopTaken = 0;   /* frames at the head of the queue that are at the GPU (retired when its copy completes) */
	bool          fGopDeferred = false;
	uint32_t      fGopEarly = 0;   /* fb-gpu-early=1: retire at the offer instead (the old D86/D87 behaviour, may tear) */
	void          gopCompleted(void *cookie);
	void          gopSettle();
	SweetSurface *fScanout;

	bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	void addClient(IOMobileFramebufferUserClient *client);
	void removeClient(IOMobileFramebufferUserClient *client);
	IOReturn swap(const uint8_t *rec);
	IOReturn waitSwap(uint32_t id,uint64_t timeoutRaw);
	bool present(const Meizu21DisplayFrame &frame);
	void kickVsync(){fNextVsync=mach_absolute_time();if(fVsync)fVsync->wakeAtTime(fNextVsync);}
	/* D443: the body of iOS's power request (method 12), also used by the silent serial screen test */
	bool meizuPower(bool want){
	 if(want)meizuAutorefresh(true); /* the push must run again before the backlight comes up */
	 if(want && __atomic_load_n(&meizu21_display_off,__ATOMIC_ACQUIRE)){
	  /* waking from off: the backlight is released from vsyncFired once the first new frame is on the panel */
	  gHoldT0=mach_absolute_time();gHoldPresent=__atomic_load_n(&meizu21_fb_present_count,__ATOMIC_RELAXED);gHoldSwaps=__atomic_load_n(&sweet_fb_swap_count,__ATOMIC_RELAXED);
	  __atomic_store_n(&gHoldPanel,1u,__ATOMIC_RELEASE);
	  meizu_panel_prepare_wake();
	 }else{
	  __atomic_store_n(&gHoldPanel,0u,__ATOMIC_RELEASE);
	  if(!meizu_panel_power(want))return false;
	 }
	 __atomic_store_n(&fDisplayOn,want,__ATOMIC_RELEASE);
	 if(want){meizuOffEnd();gPpsTries=0;gPpsWait=1;gPpsWant=gPpsSent?0u:1u;kickVsync();}
	 else{meizuOffBegin();gHoldOffSwaps=__atomic_load_n(&sweet_fb_swap_count,__ATOMIC_RELAXED);}
	 return true;
	}
	IOReturn setProperties(OSObject *properties) APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(AppleCLCD, IOMobileFramebuffer);
static AppleCLCD *meizuDiagnosticDisplay;
extern "C" int meizu21_screen_test(int on){AppleCLCD *fb=meizuDiagnosticDisplay;return fb && fb->meizuPower(on!=0);} /* D443 */
static int meizuLabPps(AppleCLCD *fb,const char *tag);
static void meizuGopStampFps(void);

class IOMobileFramebufferUserClient : public IOUserClient {
	OSDeclareDefaultStructors(IOMobileFramebufferUserClient);

public:
	AppleCLCD          *fFB;
	task_t              fTask;
	mach_port_t         fPort;
	io_user_reference_t fFunc[SWEET_FB_NOTIFY_TYPES];
	io_user_reference_t fRefcon[SWEET_FB_NOTIFY_TYPES];

	bool initWithTask(task_t owningTask, void *securityID, UInt32 type) APPLE_KEXT_OVERRIDE;
	bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	IOReturn clientClose(void) APPLE_KEXT_OVERRIDE;
	IOReturn registerNotificationPort(mach_port_t port, UInt32 type,
	    io_user_reference_t refCon) APPLE_KEXT_OVERRIDE;
	IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args,
	    IOExternalMethodDispatch *dispatch, OSObject *target,
	    void *reference) APPLE_KEXT_OVERRIDE;
	void notify(uint32_t type, const uint64_t *values, uint32_t count);
};

OSDefineMetaClassAndStructors(IOMobileFramebufferUserClient, IOUserClient);

bool
AppleCLCD::start(IOService *provider)
{
	PE_Video video;

	if (!IOService::start(provider)) {
		return false;
	}
	PE_current_console(&video);
	fPhys = video.v_baseAddr;
	fWidth = (uint32_t)video.v_width;
	fHeight = (uint32_t)video.v_height;
	fRowBytes = (uint32_t)video.v_rowBytes;
	/* Physical Meizu GOP; development VM uses its own GOP aperture. */
 int desktop_test=0;
#if DEVELOPMENT || DEBUG
 PE_parse_boot_argn("meizu_qemu_roots",&desktop_test,sizeof(desktop_test));
#endif
	if (desktop_test!=1 && (fPhys != 0xe3940000ULL || fWidth != 1080 || fHeight != 2340 || fRowBytes != 4320)) {
		IOLog("MEIZU21 FB: geometry guard refused\n");
		return false;
	}
	IOLog("MEIZU21 FB: geometry guard PASS\n");
	/* D292: the compositor's surfaces have 4352-byte rows (GPU render-target alignment) and the scanout 4320, so every GPU copy was a
	 * texture-to-buffer copy with a pitch change (about 7.6 ms a frame through the Metal->Vulkan runtime). With the scanout at 4352 too the
	 * copy is one linear buffer copy. The boot picture is moved to the new pitch row by row (bottom up, 32-bit accesses: device memory),
	 * then VIG0's stride follows; zero-copy restores go back to the new pitch. Boot-arg m21pitch=0 keeps 4320. */
	/* D382: off by default: the kernel console keeps the boot pitch, as upstream does; a mid-boot change slants its text. */
	{int pitch=0;PE_parse_boot_argn("m21pitch",&pitch,sizeof pitch);
	 if(pitch && desktop_test!=1 && fRowBytes==4320 && zcRegsInit()){
	  const uint32_t np=4352;IOMemoryDescriptor *md=IOMemoryDescriptor::withPhysicalAddress(fPhys,(IOByteCount)np*fHeight,kIODirectionInOut);
	  IOMemoryMap *mp=md?md->map():nullptr;
	  if(mp && mp->getVirtualAddress()){
	   volatile uint32_t *b=(volatile uint32_t*)mp->getVirtualAddress();
	   for(int y=(int)fHeight-1;y>0;y--){volatile uint32_t *d=b+(size_t)y*(np/4),*sr=b+(size_t)y*(4320/4);for(int x=(int)(4320/4)-1;x>=0;x--)d[x]=sr[x];for(uint32_t x=4320/4;x<np/4;x++)d[x]=0;}
	   for(uint32_t x=4320/4;x<np/4;x++)b[x]=0;
	   zcPoint(gZcOrigAddr,np);const bool l=zcLatch();
	   gZcOrigStride=(gZcOrigStride&0xffff0000u)|np;fRowBytes=np;
	   IOLog("MEIZU21 FB: D292 scanout pitch 4352 (VIG0 %x, latched %d)\n",zcR(gZcVig,0x24),(int)l);
	  }else IOLog("MEIZU21 FB: D292 pitch change skipped (no mapping)\n");
	  OSSafeReleaseNULL(mp);OSSafeReleaseNULL(md);
	 }}
	IOLog("MEIZU21 FB: D382 scanout pitch %u, console pitch %u\n",fRowBytes,(unsigned)video.v_rowBytes);
	if (fPhys == 0 || fWidth == 0 || fHeight == 0 || fRowBytes < fWidth * 4) {
		IOLog("SWEET FB: no boot framebuffer\n");
		return false;
	}
	/* Native pixel canvas; owned render target is separate from scanout. */
	fOffX = fOffY = 0;
	fLock = IOLockAlloc();
	fPresentLock=IOLockAlloc();
	fClients = OSArray::withCapacity(4);
	fScanout = sweet_surface_create_physical(fPhys, fWidth, fHeight, fRowBytes, SWEET_FB_FORMAT_BGRA);
	if(fScanout && fScanout->memory)meizuGopStart(fScanout->memory,fWidth,fHeight,fRowBytes);
	fSurface = sweet_surface_create_buffer(MEIZU21_LOGICAL_W,MEIZU21_LOGICAL_H,(MEIZU21_LOGICAL_W*4+63)&~63u,SWEET_FB_FORMAT_BGRA);
	fPixels = fScanout != NULL ? fScanout->kernelAddress() : 0;
	{int dd = 0; if (PE_parse_boot_argn("m21dd", &dd, sizeof(dd))) gDispDiag = dd ? 1u : 0u;}
	{int eq = 0; if (PE_parse_boot_argn("m21eq", &eq, sizeof(eq))) fEarlyQueue = eq ? 1u : 0u;}
	{int e2 = 0; if (PE_parse_boot_argn("m21eq2", &e2, sizeof(e2))) fEq2 = e2 ? 1u : 0u;}
	{int ar = 1; if (PE_parse_boot_argn("m21ar", &ar, sizeof(ar)) && ar >= 1 && ar <= 8) gArFrames = (uint32_t)ar;}
	{unsigned ge = 0; if (PE_parse_boot_argn("fb-gpu-early", &ge, sizeof(ge))) fGopEarly = ge ? 1u : 0u;}
	{int early = 1; if (PE_parse_boot_argn("meizu21_fb_early", &early, sizeof(early))) fEarly = early ? 1u : 0u;}
	{int fps = 0; if (PE_parse_boot_argn("meizu21_fps", &fps, sizeof(fps))) gFpsOn = fps ? 1u : 0u;}
	{int inv = 1; if (PE_parse_boot_argn("meizu21_fb_inval", &inv, sizeof(inv))) gInval = inv ? 1u : 0u;}
	{int diff = 1; PE_parse_boot_argn("meizu21_fb_diff", &diff, sizeof(diff));
	 if (diff && fPixels != 0) {gShadowBytes = (size_t)fRowBytes * fHeight; gShadow = (uint32_t *)IOMallocAligned(gShadowBytes, 4096); if (gShadow == NULL) gShadowBytes = 0;}}
	fWorkLoop = IOWorkLoop::workLoop();
	if (fPresentLock == NULL || fLock == NULL || fClients == NULL || fPixels == 0 || fWorkLoop == NULL || !fSurface) {
		IOLog("SWEET FB: setup failed\n");
		OSSafeReleaseNULL(fSurface);    /* stays published: also held by the table */
		OSSafeReleaseNULL(fWorkLoop);
		return false;
	}
	fVsync = IOTimerEventSource::timerEventSource(this, &AppleCLCD::vsyncFired);
	if (fVsync == NULL || fWorkLoop->addEventSource(fVsync) != kIOReturnSuccess) {
		IOLog("SWEET FB: no vsync timer\n");
		return false;
	}
	/* The notification timer must never wait for the GPU issuer mutex or the
	 * framebuffer copy. One event-driven consumer owns queue retirement; idle
	 * display periods do not wake a second polling thread. */
	fCopyWorkLoop = IOWorkLoop::workLoop();
	fCopyEvent = IOInterruptEventSource::interruptEventSource(this, &AppleCLCD::copyFired);
	if (!fCopyWorkLoop || !fCopyEvent || fCopyWorkLoop->addEventSource(fCopyEvent) != kIOReturnSuccess) {
		IOLog("MEIZU21 FB: asynchronous copy event setup failed\n");
		return false;
	}
	fCopyEvent->enable();
	PE_parse_boot_argn("meizu21_fb_gpu_sync",&fGpuSync,sizeof(fGpuSync));
	PE_parse_boot_argn("meizu21_fb_gpu_cache",&fGpuCache,sizeof(fGpuCache));
	PE_parse_boot_argn("meizu21_fb_nolock",&fNoLock,sizeof(fNoLock));
	uint64_t ctr=0;__asm__ volatile("mrs %0, ctr_el0":"=r"(ctr));
	fCacheLine=4u<<((ctr>>16)&15);
	if(fCacheLine<16 || fCacheLine>2048)fGpuCache=0;
	uint32_t hz = 60;
	meizu21_fb_hz_arg_found=PE_parse_boot_argn("sweetfb_hz", &hz, sizeof(hz));
	meizu21_fb_config_hz=hz;
	meizu21_fb_command_line_bytes=PE_boot_args()?strnlen(PE_boot_args(),608):0;
	fFlushTicks = (hz == 0 || hz >= 60) ? 1 : 60 / hz;
	meizu21_fb_flush_every=fFlushTicks;
	const uint32_t notifyHz = hz == 120 ? 120 : 60;
	nanoseconds_to_absolutetime(NSEC_PER_SEC / notifyHz, &fVsyncPeriod);
	fNextVsync = mach_absolute_time() + fVsyncPeriod;
	meizu21_fb_started_at=mach_absolute_time();
	fVsyncCount = 0;
	fVsync->wakeAtTime(fNextVsync);
	{int gam=1;PE_parse_boot_argn("meizu21_fb_gamma",&gam,sizeof(gam));gGamma.off=!gam;}
	meizuBeamStart(fHeight,notifyHz);

	setProperty(kIOUserClientClassKey, "IOMobileFramebufferUserClient");
	setProperty("external", false);
	setProperty("DisplayPipePlaneBaseAlignment", 64ULL, 32);
	/* Fixed software notification mode. Units match the IOMFB contracts used
	 * by the reference port: TimingElements rates are 16.16 Hz and refresh
	 * intervals are 32.32 seconds, not mach ticks. The panel remains in its
	 * inherited firmware mode; this property does not measure or switch it. */
	OSDictionary *horizontal=OSDictionary::withCapacity(1),*vertical=OSDictionary::withCapacity(3);
	OSDictionary *timing=OSDictionary::withCapacity(5),*refresh=OSDictionary::withCapacity(6);
	OSArray *timings=OSArray::withCapacity(1);
	if(!horizontal || !vertical || !timing || !refresh || !timings){
		OSSafeReleaseNULL(horizontal);OSSafeReleaseNULL(vertical);OSSafeReleaseNULL(timing);OSSafeReleaseNULL(refresh);OSSafeReleaseNULL(timings);
		return false;
	}
	struct NumberProperty {OSDictionary *dictionary;const char *key;uint64_t value;};
	uint64_t intervalMach=0;nanoseconds_to_absolutetime(NSEC_PER_SEC/notifyHz,&intervalMach);
	const NumberProperty modeNumbers[]={
		{horizontal,"Active",MEIZU21_LOGICAL_W},{vertical,"Active",MEIZU21_LOGICAL_H},
		{vertical,"SyncRate",(uint64_t)notifyHz<<16},{vertical,"PreciseSyncRate",(uint64_t)notifyHz<<16},
		{timing,"ID",0},{timing,"Score",100},
		{refresh,"displayMinRefreshInterval",(1ull<<32)/notifyHz},
		{refresh,"displayMaxRefreshInterval",(1ull<<32)/notifyHz},
		{refresh,"displayMinRefreshIntervalMachTime",intervalMach},
		{refresh,"displayMaxRefreshIntervalMachTime",intervalMach},
		{refresh,"displayRefreshStep",0},{refresh,"displayRefreshStepMachTime",0},
	};
	bool modeOK=true;
	for(const auto &v:modeNumbers){OSNumber*n=OSNumber::withNumber(v.value,v.dictionary==refresh?64:32);if(!n){modeOK=false;break;}modeOK=v.dictionary->setObject(v.key,n)&&modeOK;n->release();}
	modeOK=timing->setObject("IsVirtual",kOSBooleanFalse)&&modeOK;
	modeOK=timing->setObject("HorizontalAttributes",horizontal)&&modeOK;
	modeOK=timing->setObject("VerticalAttributes",vertical)&&modeOK;
	modeOK=timings->setObject(timing)&&modeOK;
	if(modeOK){modeOK=setProperty("TimingElements",timings)&&setProperty("IOMFBDisplayRefresh",refresh);}
	OSSafeReleaseNULL(horizontal);OSSafeReleaseNULL(vertical);OSSafeReleaseNULL(timing);OSSafeReleaseNULL(refresh);OSSafeReleaseNULL(timings);
	if(!modeOK)return false;
	registerService();
	meizu21_backlight_start(this);
	meizuDiagnosticDisplay=this;
	gGopDoneHook=meizuGopStampFps;
	IOLog("SWEET FB: AppleCLCD %ux%u stride %u at 0x%llx, default surface %u\n",
	    fWidth, fHeight, fRowBytes, fPhys, fSurface->id);
	IOLog("MEIZU21 FB: native 1080x2340 canvas, owned render target, exact pixel copy; no resampling; touch stays normalized\n");
	IOLog("MEIZU21 FB: notification timer=%u Hz, asynchronous queued copy; inherited panel timing is not measured\n",notifyHz);
	return true;
}

static void meizuGopStampFps(void){
	AppleCLCD *fb=meizuDiagnosticDisplay;
	if(!fb || !fb->fConsolePaused || __atomic_load_n(&meizu21_display_off,__ATOMIC_ACQUIRE))return;
	if(!__atomic_load_n(&fb->fDisplayOn,__ATOMIC_ACQUIRE) || __atomic_load_n(&fb->fDiagnostics,__ATOMIC_ACQUIRE))return;
	meizuFpsFrame((uint32_t*)fb->fPixels,fb->fRowBytes,fb->fWidth,true);
}

static volatile unsigned gWakeWatch;static uint64_t gWakeWatchT0;static uint32_t gWakeWatchPresent;   /* D393 */
void
AppleCLCD::vsyncFired(OSObject *owner, IOTimerEventSource *sender)
{
	AppleCLCD *fb = (AppleCLCD *)owner;
	uint64_t now = mach_absolute_time();
	uint64_t last=__atomic_exchange_n(&meizu21_fb_last_notify_at,now,__ATOMIC_RELAXED);
	if(last){uint64_t gap=now-last,maximum=__atomic_load_n(&meizu21_fb_max_notify_gap,__ATOMIC_RELAXED);
	 while(gap>maximum && !__atomic_compare_exchange_n(&meizu21_fb_max_notify_gap,&maximum,gap,false,__ATOMIC_RELAXED,__ATOMIC_RELAXED)){}
	}
	const bool screenOff=__atomic_load_n(&meizu21_display_off,__ATOMIC_ACQUIRE)!=0;
	static uint64_t secT;uint64_t secNs=0;absolutetime_to_nanoseconds(now-secT,&secNs);const bool secTick=secNs>=1000000000ULL;if(secTick){secT=now;meizuPowerTick(now);}
	if(secTick){
		static uint64_t lastSwaps,lastPres;const uint64_t sw=__atomic_load_n(&sweet_fb_swap_count,__ATOMIC_RELAXED),pn=__atomic_load_n(&meizu21_fb_present_count,__ATOMIC_RELAXED);
		gSwapRate=sw-lastSwaps;lastSwaps=sw;gPresRate=pn-lastPres;lastPres=pn;
		if(gPresRate>gPresPeak)gPresPeak=gPresRate;if(gSwapRate>gSwapPeak)gSwapPeak=gSwapRate;if(gPresRate)gPresLast=gPresRate;if(gSwapRate)gSwapLast=gSwapRate;
		gWaitN=__atomic_load_n(&meizu21_fb_waits,__ATOMIC_RELAXED);gBlockN=__atomic_load_n(&meizu21_fb_wait_blocked,__ATOMIC_RELAXED);
		gQFull=__atomic_load_n(&meizu21_fb_queue_full,__ATOMIC_RELAXED);gQPeak=__atomic_load_n(&meizu21_fb_queue_peak,__ATOMIC_RELAXED);
	}
	if(!screenOff && gFpsOn && secTick && fb->fConsolePaused && IOLockTryLock(fb->fPresentLock)){
		if(__atomic_load_n(&fb->fDisplayOn,__ATOMIC_ACQUIRE) && !__atomic_load_n(&fb->fDiagnostics,__ATOMIC_ACQUIRE))meizuFpsFrame((uint32_t*)fb->fPixels,fb->fRowBytes,fb->fWidth,false);
		IOLockUnlock(fb->fPresentLock);
	}
	if(secTick && !screenOff && meizu21_panel_pps_resend){meizu21_panel_pps_resend=0;gPpsWant=1;gPpsWait=0;gPpsTries=0;} /* D443: after sleep-out */
	if(secTick && gPpsWant && !screenOff && fb->fConsolePaused){
		if(gPpsWait)--gPpsWait;
		else if(IOLockTryLock(fb->fPresentLock)){
			int r=0;
			if(!__atomic_load_n(&fb->fDiagnostics,__ATOMIC_ACQUIRE)){meizuGopDrain();r=meizuLabPps(fb,"AUTO");}
			IOLockUnlock(fb->fPresentLock);
			if(r>0){gPpsWant=0;++gPpsSent;IOLog("MEIZU21 PPS: sent (%u, tries %u)\n",gPpsSent,gPpsTries);}
			else if(r<0||++gPpsTries>60){gPpsWant=0;IOLog("MEIZU21 PPS: not sent (r=%d tries=%u)\n",r,gPpsTries);}
		}else ++gPpsTries;
	}
	if(screenOff){++meizu21_off_stat[7];if(meizuOffLong())meizuAutorefresh(false);}
	if(!screenOff && gWakeWatch){   /* D393: how long after the wake the first frame really reaches the panel */
		uint64_t ns=0;absolutetime_to_nanoseconds(now-gWakeWatchT0,&ns);
		if(__atomic_load_n(&meizu21_fb_present_count,__ATOMIC_RELAXED)>gWakeWatchPresent){gWakeWatch=0;IOLog("MEIZU PANEL: first frame pushed %llu ms after the wake request\n",ns/1000000);}
		else if(ns>3000000000ULL){gWakeWatch=0;IOLog("MEIZU PANEL: no frame pushed within 3 s of the wake request\n");}
	}
	if(!screenOff && __atomic_load_n(&gHoldPanel,__ATOMIC_ACQUIRE)){
		uint64_t heldNs=0;absolutetime_to_nanoseconds(now-gHoldT0,&heldNs);const uint64_t heldMs=heldNs/1000000;
		const bool pushed=__atomic_load_n(&meizu21_fb_present_count,__ATOMIC_RELAXED)>gHoldPresent;
		const bool drawn=__atomic_load_n(&sweet_fb_swap_count,__ATOMIC_RELAXED)>gHoldOffSwaps;
		if((pushed && (drawn || heldMs>=120)) || heldMs>=500){   /* D393: 300 -> 500: at 300 ms no frame had been pushed yet (pushed=0), so the old panel content showed */
			__atomic_store_n(&gHoldPanel,0u,__ATOMIC_RELEASE);
			meizu_panel_power(true);
			IOLog("MEIZU PANEL: backlight held %llu ms for the first new frame (pushed=%u drawn=%u swaps-since-wake=%llu)\n",heldMs,pushed,drawn,__atomic_load_n(&sweet_fb_swap_count,__ATOMIC_RELAXED)-gHoldSwaps);
			if(!pushed){gWakeWatch=1;gWakeWatchT0=gHoldT0;gWakeWatchPresent=gHoldPresent;}
		}
	}
	const uint64_t period=fb->fVsyncPeriod*(screenOff?(meizuOffVeryLong()?120:8):1); /* screen off: 15 Hz, after 2 s 1 Hz (the lock screen kept rendering at 15 Hz) */
	uint64_t count = ++fb->fVsyncCount;
	__atomic_add_fetch(&meizu21_fb_callbacks,1ull,__ATOMIC_RELAXED);
	if(count%fb->fFlushTicks==0)__atomic_add_fetch(&meizu21_fb_due_ticks,1ull,__ATOMIC_RELAXED);
	uint64_t values[6] = {
		(uint32_t)count, (uint32_t)(count >> 32),
		(uint32_t)now, (uint32_t)(now >> 32),
		0, 0,
	};

	IOLockLock(fb->fLock);
	for (unsigned int i = 0; i < fb->fClients->getCount(); i++) {
		IOMobileFramebufferUserClient *client =
		    (IOMobileFramebufferUserClient *)fb->fClients->getObject(i);
		client->notify(SWEET_FB_NOTIFY_VSYNC, values, 6);
	}
 bool flush=fb->fFrames.count()>fb->fGopTaken && (count%fb->fFlushTicks)==0;
 IOLockUnlock(fb->fLock);
 if(flush)fb->fCopyEvent->interruptOccurred(nullptr,nullptr,0);

	// Absolute deadlines avoid adding the copy duration to every timer period.
	// Skip expired deadlines rather than emitting a burst of stale frames.
	now = mach_absolute_time();
	uint64_t next = fb->fNextVsync + period;
	if (next <= now) {
		uint64_t skipped = (now - next) / period + 1;
		next += skipped * period;
		fb->fVsyncCount += skipped;
		__atomic_add_fetch(&meizu21_fb_missed_timer_ticks, skipped, __ATOMIC_RELAXED);
	}
	fb->fNextVsync = next;
	sender->wakeAtTime(next);
}

/* A CPU copy (or a skipped frame) retires the head of the queue: frames at the GPU go first. */
void AppleCLCD::gopSettle()
{
	if(!__atomic_load_n(&fGopTaken,__ATOMIC_ACQUIRE))return;
	meizuGopDrain();
	for(unsigned i=0;i<400 && __atomic_load_n(&fGopTaken,__ATOMIC_ACQUIRE);++i)IODelay(50);
}
void AppleCLCD::gopCompleted(void *cookie_)
{
	GopCookie *cookie=(GopCookie *)cookie_;
	if(!cookie)return;
	IOLockLock(fLock);
	const bool r=fFrames.finish(cookie->id);
	if(fGopTaken)--fGopTaken;
	if(r)gGopDoneAt=mach_absolute_time();
	if(r){__atomic_fetch_add(&meizu21_fb_retired,1ull,__ATOMIC_RELAXED);IOLockWakeup(fLock,&fFrames,false);}
	const bool more=fFrames.count()>fGopTaken && fFlushTicks==1;
	IOLockUnlock(fLock);
	if(r){zcGateRetire(cookie->id);tlRetire(cookie->id);for(auto *surface:cookie->surfaces)if(surface)surface->release();}
	IOFreeData(cookie,sizeof(GopCookie));
	if(more)fCopyEvent->interruptOccurred(nullptr,nullptr,0);
}
/* D237 flip completion worker: the frame is retired (and the surface that was on screen released) only once the flush of its flip has latched, i.e. the panel no longer shows
 * the previous surface; the presenting thread does not wait. D235 retired at once and the render server reused the old surface too early (bottom flicker). */
struct ZcQItem{AppleCLCD *d;GopCookie *c;uint32_t seq;};
static ZcQItem gZcQ[4];static unsigned gZcQHead,gZcQTail;static IOLock *gZcQLock;static bool gZcWorkerOn;
static void zcWorker(void*,wait_result_t){
 for(;;){
  IOLockLock(gZcQLock);
  while(gZcQHead==gZcQTail)IOLockSleep(gZcQLock,&gZcQHead,THREAD_UNINT);
  ZcQItem it=gZcQ[gZcQHead%4];++gZcQHead;
  IOLockUnlock(gZcQLock);
  (void)zcWaitSeq(it.seq);tlMark(it.c->id,4);
  zcPrevDrop();
  it.d->gopCompleted(it.c);
 }
}
static bool zcQueue(AppleCLCD *d,GopCookie *c){
 if(!gZcQLock){gZcQLock=IOLockAlloc();if(!gZcQLock)return false;}
 IOLockLock(gZcQLock);
 if(gZcQTail-gZcQHead>=4){IOLockUnlock(gZcQLock);return false;}
 if(!gZcWorkerOn){thread_t t=THREAD_NULL;if(kernel_thread_start(zcWorker,nullptr,&t)!=KERN_SUCCESS){IOLockUnlock(gZcQLock);return false;}thread_deallocate(t);gZcWorkerOn=true;}
 gZcQ[gZcQTail%4]={d,c,gZcFlipSeq};++gZcQTail;IOLockWakeup(gZcQLock,&gZcQHead,true);IOLockUnlock(gZcQLock);return true;
}
extern "C" void native_legacy_gpu_complete(void *display,void *cookie,int status){(void)status;if(display && cookie)((AppleCLCD *)display)->gopCompleted(cookie);}

void
AppleCLCD::copyFired(OSObject *owner, __unused IOInterruptEventSource *sender, __unused int count)
{
 AppleCLCD *fb=(AppleCLCD *)owner;
 __atomic_add_fetch(&meizu21_fb_copy_wakes,1ull,__ATOMIC_RELAXED);
 IOLockLock(fb->fLock);
 const Meizu21DisplayFrame *head=fb->fFrames.at(fb->fGopTaken);
 if(!head){IOLockUnlock(fb->fLock);return;}
 Meizu21DisplayFrame frame=*head; /* queue retains every surface until real copy completion */
 IOLockUnlock(fb->fLock);
 const uint64_t began=mach_absolute_time();
 bool more=false;
 if(fb->present(frame)){
  if(fb->fGopDeferred){
   /* at the GPU: the completion retires it and releases its surfaces */
   fb->fGopDeferred=false;
   IOLockLock(fb->fLock);more=fb->fFrames.count()>fb->fGopTaken && fb->fFlushTicks==1;IOLockUnlock(fb->fLock);
   if(more)fb->fCopyEvent->interruptOccurred(nullptr,nullptr,0);
   return;
  }
  const bool early=fb->fEarlyDone;fb->fEarlyDone=false;
  IOLockLock(fb->fLock);
  const bool retired=early?true:fb->fFrames.finish(frame.id);
  if(retired && !early){__atomic_fetch_add(&meizu21_fb_retired,1ull,__ATOMIC_RELAXED);IOLockWakeup(fb->fLock,&fb->fFrames,false);}
  more=retired && fb->fFrames.count() && fb->fFlushTicks==1;
  IOLockUnlock(fb->fLock);
  if(retired){zcGateRetire(frame.id);tlRetire(frame.id);for(auto *surface:frame.surfaces)if(surface)surface->release();}
 }
 const uint64_t elapsed=mach_absolute_time()-began;
 __atomic_fetch_add(&meizu21_fb_copy_worker_ticks,elapsed,__ATOMIC_RELAXED);
 uint64_t maximum=__atomic_load_n(&meizu21_fb_copy_worker_max_ticks,__ATOMIC_RELAXED);
 while(elapsed>maximum && !__atomic_compare_exchange_n(&meizu21_fb_copy_worker_max_ticks,&maximum,elapsed,false,__ATOMIC_RELAXED,__ATOMIC_RELAXED)){}
 // Interrupt events coalesce. Do not strand the next accepted frame until
 // another notification tick when several swaps arrived during this copy.
 if(more)fb->fCopyEvent->interruptOccurred(nullptr,nullptr,0);
}

void
AppleCLCD::addClient(IOMobileFramebufferUserClient *client)
{
	IOLockLock(fLock);
	fClients->setObject(client);
	IOLockUnlock(fLock);
}

void
AppleCLCD::removeClient(IOMobileFramebufferUserClient *client)
{
	IOLockLock(fLock);
	unsigned int i = fClients->getNextIndexOfObject(client, 0);
	if (i != (unsigned int)-1) {
		fClients->removeObject(i);
	}
	IOLockUnlock(fLock);
}

static uint32_t
get32(const uint8_t *p, uint32_t off)
{
	uint32_t v;
	memcpy(&v, p + off, 4);
	return v;
}

static uint32_t sweet_fb_swaps_logged;
extern "C" void meizu21_framebuffer_history_report(void) {
 meizu21ReportColours();
 const uint32_t end=__atomic_load_n(&meizu21_fb_history_count,__ATOMIC_ACQUIRE);
 const uint32_t first=end>40?end-39:1;
 for(uint32_t n=first;n<=end;n++){
  auto &s=meizu21_fb_history[(n-1)%40];uint64_t v[7];
  if(__atomic_load_n(&s.sequence,__ATOMIC_ACQUIRE)!=n)continue;
  for(unsigned i=0;i<7;i++)v[i]=__atomic_load_n(&s.values[i],__ATOMIC_RELAXED);
  __atomic_thread_fence(__ATOMIC_ACQUIRE);
  if(__atomic_load_n(&s.sequence,__ATOMIC_ACQUIRE)!=n)continue;
  IOLog("MEIZU21 DISPLAY HISTORY: sample=%u up-ms=%llu window-ms=%llu swaps=%llu presents=%llu copy-us=%llu max-us=%llu missed=%llu; CPU copy windows, not panel FPS\n",n,v[0],v[1],v[2],v[3],v[4],v[5],v[6]);
 }
}
extern "C" void meizu21_framebuffer_counts(uint64_t *swaps, uint64_t *presents)
{
	if (swaps) *swaps = __atomic_load_n(&sweet_fb_swap_count, __ATOMIC_RELAXED);
	if (presents) *presents = __atomic_load_n(&meizu21_fb_present_count, __ATOMIC_RELAXED);
}

extern "C" void meizu21_framebuffer_report(void)
{
	static uint64_t previousTime, previousPresents, previousSwaps, previousTicks, previousBytes;
	uint64_t now = mach_absolute_time();
	uint64_t presents = __atomic_load_n(&meizu21_fb_present_count, __ATOMIC_RELAXED);
	uint64_t swaps = __atomic_load_n(&sweet_fb_swap_count, __ATOMIC_RELAXED);
	uint64_t ticks = __atomic_load_n(&meizu21_fb_present_ticks, __ATOMIC_RELAXED);
	uint64_t bytes = __atomic_load_n(&meizu21_fb_copy_bytes, __ATOMIC_RELAXED);
	uint64_t windowNs = 0, presentNs = 0, maximumNs = 0;
	absolutetime_to_nanoseconds(previousTime ? now - previousTime : 0, &windowNs);
	absolutetime_to_nanoseconds(ticks - previousTicks, &presentNs);
	absolutetime_to_nanoseconds(__atomic_load_n(&meizu21_fb_max_present_ticks, __ATOMIC_RELAXED), &maximumNs);
	uint64_t delta = presents - previousPresents;
	if(previousTime && windowNs){
	 uint64_t upNs=0;absolutetime_to_nanoseconds(now,&upNs);
	 const uint64_t v[7]={upNs/NSEC_PER_MSEC,windowNs/NSEC_PER_MSEC,swaps-previousSwaps,delta,delta?presentNs/NSEC_PER_USEC/delta:0,maximumNs/NSEC_PER_USEC,__atomic_load_n(&meizu21_fb_missed_timer_ticks,__ATOMIC_RELAXED)};
	 const uint32_t n=__atomic_add_fetch(&meizu21_fb_history_count,1u,__ATOMIC_RELAXED);auto &slot=meizu21_fb_history[(n-1)%40];
	 __atomic_store_n(&slot.sequence,0u,__ATOMIC_RELEASE);
 __atomic_thread_fence(__ATOMIC_RELEASE);
	 for(unsigned i=0;i<7;i++)__atomic_store_n(&slot.values[i],v[i],__ATOMIC_RELAXED);
	 __atomic_store_n(&slot.sequence,n,__ATOMIC_RELEASE);
	}
	IOLog("MEIZU21 DISPLAY CONFIG: arg-found=%u hz=%u copy-every=%u cmdline-bytes=%llu callbacks=%llu due=%llu; configured timer, not panel vblank\n",meizu21_fb_hz_arg_found,meizu21_fb_config_hz,meizu21_fb_flush_every,(uint64_t)meizu21_fb_command_line_bytes,__atomic_load_n(&meizu21_fb_callbacks,__ATOMIC_RELAXED),__atomic_load_n(&meizu21_fb_due_ticks,__ATOMIC_RELAXED));
	uint64_t workerNs=0,workerMaxNs=0;
	absolutetime_to_nanoseconds(__atomic_load_n(&meizu21_fb_copy_worker_ticks,__ATOMIC_RELAXED),&workerNs);
	absolutetime_to_nanoseconds(__atomic_load_n(&meizu21_fb_copy_worker_max_ticks,__ATOMIC_RELAXED),&workerMaxNs);
	IOLog("MEIZU21 DISPLAY ASYNC: copy-wakes=%llu worker-us=%llu max-worker-us=%llu; GPU gate and copy waits excluded from notification timer\n",__atomic_load_n(&meizu21_fb_copy_wakes,__ATOMIC_RELAXED),workerNs/1000,workerMaxNs/1000);
	IOLog("MEIZU21 DISPLAY PERF: window-ms=%llu swaps=%llu presents=%llu present-fps-milli=%llu bytes=%llu avg-present-us=%llu max-present-us=%llu missed-timer-ticks=%llu; CPU-copy, not GPU or measured panel refresh\n",
	    windowNs / NSEC_PER_MSEC, swaps - previousSwaps, delta,
	    windowNs ? delta * 1000000000000ULL / windowNs : 0,
	    bytes - previousBytes, delta ? presentNs / NSEC_PER_USEC / delta : 0,
	    maximumNs / NSEC_PER_USEC,
	    __atomic_load_n(&meizu21_fb_missed_timer_ticks, __ATOMIC_RELAXED));
	uint64_t cacheNs=0;absolutetime_to_nanoseconds(__atomic_load_n(&meizu21_fb_cache_ticks,__ATOMIC_RELAXED),&cacheNs);
	IOLog("MEIZU21 DISPLAY SYNC: deferred=%llu cache-bytes=%llu cache-us=%llu cache-denied=%llu; completed-GPU surface reads\n",__atomic_load_n(&meizu21_fb_sync_deferred,__ATOMIC_RELAXED),__atomic_load_n(&meizu21_fb_cache_bytes,__ATOMIC_RELAXED),cacheNs/1000,__atomic_load_n(&meizu21_fb_cache_denied,__ATOMIC_RELAXED));
	meizu21_surface_use_report();
	meizu21ReportRects();
	IOLog("MEIZU21 FRAME LIFE: retired=%llu waits=%llu blocked=%llu wait-timeout=%llu queue-full=%llu peak=%llu wait-id=%llu wait-mode=%llu wait-ns=%llu; real CPU copy/store completion, not panel vblank\n",__atomic_load_n(&meizu21_fb_retired,__ATOMIC_RELAXED),__atomic_load_n(&meizu21_fb_waits,__ATOMIC_RELAXED),__atomic_load_n(&meizu21_fb_wait_blocked,__ATOMIC_RELAXED),__atomic_load_n(&meizu21_fb_wait_timeout,__ATOMIC_RELAXED),__atomic_load_n(&meizu21_fb_queue_full,__ATOMIC_RELAXED),__atomic_load_n(&meizu21_fb_queue_peak,__ATOMIC_RELAXED),__atomic_load_n(&meizu21_fb_last_wait_id,__ATOMIC_RELAXED),__atomic_load_n(&meizu21_fb_last_wait_mode,__ATOMIC_RELAXED),__atomic_load_n(&meizu21_fb_last_wait_ns,__ATOMIC_RELAXED));
	previousTime = now; previousPresents = presents; previousSwaps = swaps;
	previousTicks = ticks; previousBytes = bytes;
}


/* Keep each accepted surface alive, and retire only after its actual CPU
 * copy/store barrier. Unlike the old latest-record slot, later SwapEnd calls
 * cannot silently overwrite an earlier request that SwapWait is waiting for. */
IOReturn
AppleCLCD::swap(const uint8_t *rec)
{
 Meizu21DisplayFrame frame{};memcpy(frame.rec,rec,sizeof(frame.rec));
 frame.id=get32(rec,0x50);uint32_t mask=get32(rec,0x104);
 for(unsigned layer=0;layer<SWEET_FB_LAYERS;++layer){
  uint32_t id=get32(rec,0x54+4*layer);
  if((mask&(1u<<layer)) && id){
   frame.surfaces[layer]=sweet_surface_copy(id);
   if(!frame.surfaces[layer]){
    for(auto *surface:frame.surfaces)if(surface)surface->release();
    return kIOReturnBadArgument;
   }
  }
 }
 frame.fence=native_adreno_present_capture_fence(); /* never while holding fLock */
 uint64_t ticks=0;nanoseconds_to_absolutetime(500000000ull,&ticks);uint64_t deadline=mach_absolute_time()+ticks;
 const bool zcGateOn=(gZcFence==2 && meizu_zc_direct);
 if(zcGateOn)zcGateClose(frame.id);
 IOLockLock(fLock);
 while(fFrames.full() && mach_absolute_time()<deadline){
  __atomic_fetch_add(&meizu21_fb_queue_full,1ull,__ATOMIC_RELAXED);
  if(IOLockSleepDeadline(fLock,&fFrames,deadline,THREAD_ABORTSAFE)!=THREAD_AWAKENED)break;
 }
 bool queued=fFrames.push(frame);unsigned depth=fFrames.count();if(queued)meizuGopPushed();
 if(queued){if(fQueuedValid){fQueuedPrev=fQueuedId;fQueuedPrevValid=true;}fQueuedId=frame.id;fQueuedValid=true;tlMark(frame.id,0);}
 if(depth>__atomic_load_n(&meizu21_fb_queue_peak,__ATOMIC_RELAXED))__atomic_store_n(&meizu21_fb_queue_peak,(uint64_t)depth,__ATOMIC_RELAXED);
 IOLockUnlock(fLock);
 if(!queued){if(zcGateOn)zcGateRelease();for(auto *surface:frame.surfaces)if(surface)surface->release();return kIOReturnTimeout;}
 // SwapEnd already supplies the producer's fence. At full copy rate, wake
 // the consumer now instead of adding up to a whole software-vsync interval.
 // The timer still retries GPU-pending heads and paces explicit lower rates.
 if(fFlushTicks==1)fCopyEvent->interruptOccurred(nullptr,nullptr,0);
 __atomic_fetch_add(&sweet_fb_swap_count,1ull,__ATOMIC_RELAXED);return kIOReturnSuccess;
}

IOReturn
AppleCLCD::waitSwap(uint32_t id,uint64_t timeoutRaw)
{
 __atomic_fetch_add(&meizu21_fb_waits,1ull,__ATOMIC_RELAXED);
 /* 20H392 selector6 has three scalars; the timed frontend multiplies its
  * public floating timeout by 1000. Default 0 waits for retirement, bounded
  * here to 500 ms for diagnosis. Nonzero values are treated as milliseconds
  * provisionally and logged raw; no timeout ever reports false completion. */
 uint64_t ms=timeoutRaw && timeoutRaw<500?timeoutRaw:500;uint64_t ns=ms*1000000ull;
 uint64_t ticks=0;nanoseconds_to_absolutetime(ns,&ticks);uint64_t deadline=mach_absolute_time()+ticks;
 IOLockLock(fLock);
 if(!id){if(!fFrames.count()){IOLockUnlock(fLock);return kIOReturnSuccess;}id=fFrames.latest();}
 /* D133: the compositor built frame N+1 only after frame N was copied to the panel (CPU build, GPU render and copy strictly in series,
  * about 14.7 ms). It draws N+1 into the drawable of frame N-1, so the wait can end as soon as N is queued and N-1 is copied. */
 auto ready=[&](bool *eq2)->bool{
  if(fFrames.complete(id))return true;
  if((fEarlyQueue || gEqRt==1) && fQueuedValid && (int32_t)(id-fQueuedId)<=0)return true;
  if((fEq2 || gEqRt==2) && fQueuedValid && id==fQueuedId && (!fQueuedPrevValid || fFrames.complete(fQueuedPrev))){if(eq2)*eq2=true;return true;}
  return false;};
 bool blocked=false;
 while(!ready(nullptr) && mach_absolute_time()<deadline){
  if(!blocked){blocked=true;__atomic_fetch_add(&meizu21_fb_wait_blocked,1ull,__ATOMIC_RELAXED);}
  if(IOLockSleepDeadline(fLock,&fFrames,deadline,THREAD_ABORTSAFE)!=THREAD_AWAKENED)break;
 }
 bool early2=false;bool done=ready(&early2);IOLockUnlock(fLock);
 if(done&&id)tlMark(id,1);
 if(done && early2)native_gop_eq2=native_gop_eq2+1;
 if(!done)__atomic_fetch_add(&meizu21_fb_wait_timeout,1ull,__ATOMIC_RELAXED);
 return done?kIOReturnSuccess:kIOReturnTimeout;
}

/* Property sets on the framebuffer service (what a colour-temperature client may use): the key names are kept for page 3; accepted, not applied. */
IOReturn
AppleCLCD::setProperties(OSObject *properties)
{
	++gProp.n;
	OSDictionary *dict = OSDynamicCast(OSDictionary, properties);
	if (dict != NULL) {
		OSCollectionIterator *it = OSCollectionIterator::withCollection(dict);
		if (it != NULL) {
			while (OSObject *key = it->getNextObject()) {
				OSSymbol *sym = OSDynamicCast(OSSymbol, key);
				OSString *str = sym ? NULL : OSDynamicCast(OSString, key);
				const char *name = sym ? sym->getCStringNoCopy() : (str ? str->getCStringNoCopy() : "?");
				strlcpy(gProp.key[gProp.next % 3], name ? name : "?", sizeof(gProp.key[0]));
				++gProp.next;
			}
			it->release();
		}
	}
	return kIOReturnSuccess;
}

bool
AppleCLCD::present(const Meizu21DisplayFrame &frame)
{
 const uint8_t *rec=frame.rec;
 const uint64_t tFence=mach_absolute_time();
 int token=fGpuSync?native_adreno_present_begin_frame(frame.fence):0;
 {uint64_t fns=0;absolutetime_to_nanoseconds(mach_absolute_time()-tFence,&fns);gZcLat[7]+=fns/1000;++gZcFenceN;}
 tlMark(frame.id,2);
 if(token<0){__atomic_fetch_add(&meizu21_fb_sync_deferred,1ull,__ATOMIC_RELAXED);return false;}
 struct UnlockGpu {int token;~UnlockGpu(){if(token>0)native_adreno_present_end();}} unlock{token};
 const bool synced=token>0;
 /* The fence is observed and the sources are coherent: the copy no longer has to hold the GPU issuer lock (a beam-synchronised copy takes up to a whole scan). */
 if(synced && fNoLock){native_adreno_present_end();unlock.token=0;++gBeam.nolock;}
 IOLockLock(fPresentLock);
 struct UnlockPresent {IOLock *lock;~UnlockPresent(){IOLockUnlock(lock);}} presentLock{fPresentLock};
 if(!__atomic_load_n(&fDisplayOn,__ATOMIC_ACQUIRE) || __atomic_load_n(&fDiagnostics,__ATOMIC_ACQUIRE)){zcRestore();gopSettle();gShadowValid=false;return true;}
	uint32_t mask = get32(rec, 0x104);
	/* D421: the layers that carry a surface. CoreAnimation enables layers it has nothing for (D420: mask 80000007 with layers 1 and 2 empty, bit 31 besides);
	 * an empty layer draws nothing on either path, and counting it sent every such swap to the CPU copy into the buffer on screen (Photos, Maps: scan lines). */
	uint32_t carried=0;
	for(unsigned i=0;i<SWEET_FB_LAYERS;i++)if((mask&(1u<<i)) && frame.surfaces[i])carried|=1u<<i;
	/* D423: which layers decide the path. Until the desktop has taken the panel (fConsolePaused, set only by the CPU copy) and the PPS went out it is the
	 * swap's mask, as before D421 (D421 sent the boot frames to the GPU path: black screen, no PPS); then the carried layers. `carried` itself stays the
	 * set of layers that have a surface: the log below reads their surfaces (D422 overwrote it with the mask and read an empty layer: panic at boot). */
	const uint32_t layers=(fConsolePaused && gPpsSent)?carried:mask;
	if(meizuGopReady() && frame.id && layers!=1u){++native_gop_rej[0];
		/* what such swaps carry, the first time each set of carried layers is seen */
		static uint32_t seenSets;const uint32_t bit=1u<<(carried&31u);
		if(!(seenSets&bit)){seenSets|=bit;IOLog("MEIZU ZC D421 swap mask %x carries layers %x\n",mask,carried);
			for(unsigned i=0;i<SWEET_FB_LAYERS;i++){SweetSurface *s=frame.surfaces[i];if(!(carried&(1u<<i)) || !s)continue;const uint8_t *b=rec+0xc4+16*i;
				IOLog("MEIZU ZC D421 layer %u: surface %u %ux%u fmt %x of %s, on screen %d,%d %dx%d\n",i,s->id,s->width,s->height,s->pixelFormat,s->creator,
					(int)get32(b,0),(int)get32(b,4),(int)get32(b,8),(int)get32(b,12));}}}
	if(meizuGopReady() && frame.id && layers==1u){
		/* GPU hand-off: a single full-screen BGRA layer is copied by the render server's GPU client instead of the CPU */
		const uint8_t *a0=rec+0x64,*b0=rec+0xc4;SweetSurface *g=frame.surfaces[0];
		int32_t gw=(int32_t)get32(b0,8),gh=(int32_t)get32(b0,12);
		const bool okSurface=g && g!=fScanout && g->memory;
		const bool okFormat=okSurface && g->offset==0 && g->width==(uint32_t)MEIZU21_LOGICAL_W && g->height==(uint32_t)MEIZU21_LOGICAL_H && g->bytesPerRow>=fWidth*4u &&
		   (g->bytesPerElement?g->bytesPerElement:4)==4 && g->elementWidth==1 && g->elementHeight==1;
		const bool okRect=!get32(a0,0)&&!get32(a0,4)&&!get32(b0,0)&&!get32(b0,4) && (gw<=0||gw==MEIZU21_LOGICAL_W)&&(gh<=0||gh==MEIZU21_LOGICAL_H) && !fOffX && !fOffY && fWidth==MEIZU21_LOGICAL_W && fHeight==MEIZU21_LOGICAL_H;
		if(!okFormat||!okRect){static unsigned said;if(said++<8)IOLog("MEIZU ZC D420 single layer off the GPU path: surface %u %ux%u row %u fmt %x of %s, rect %dx%d format-ok %d rect-ok %d\n",
			g?g->id:0,g?g->width:0,g?g->height:0,g?g->bytesPerRow:0,g?g->pixelFormat:0,g?g->creator:"",gw,gh,(int)okFormat,(int)okRect);}
		if(!okSurface)++native_gop_rej[1];else if(!okFormat){++native_gop_rej[2];if(!native_gop_rej[4])native_gop_rej[4]=((uint64_t)g->width<<32)|g->bytesPerRow,native_gop_rej[5]=((uint64_t)g->offset<<32)|(g->bytesPerElement<<16)|(g->elementWidth<<8)|g->elementHeight;}else if(!okRect)++native_gop_rej[3];
		if(okSurface && okFormat && okRect){
			meizuZcProbe();meizuZcSurface(g->memory);
			if(g->memory!=gZcLast){if(gZcLast)gZcLast->release();gZcLast=g->memory;gZcLast->retain();}gZcLastStride=g->bytesPerRow;
			static bool zcInit;static uint64_t zcWakeTicks;
			if(!zcInit){zcInit=true;int a=1;PE_parse_boot_argn("m21zcdirect",&a,sizeof a);if(!a){meizu_zc_direct=0;gZcAutoDone=1;}nanoseconds_to_absolutetime(1500000000ull,&zcWakeTicks);}
			/* D403: zero-copy comes on by itself 60 s after the desktop's first frame (switching it on during boot restarted the phone, D394, though that
			 * was the other, SMMU, path), with triple buffering (eq 2). Serial "zc 0" turns it off and it stays off. Latches that keep timing out do too. */
			{static uint64_t zcFirst;uint64_t after;nanoseconds_to_absolutetime(60000000000ull,&after);if(!zcFirst)zcFirst=mach_absolute_time();
			 if(!gZcAutoDone && mach_absolute_time()-zcFirst>after){gZcAutoDone=1;meizu_zc_direct=1;gEqRt=0;   /* D404: eq 0: measured on D403 with no commit into a surface on the panel at all, and shorter frame gaps than eq 2 */
			 IOLog("MEIZU21 ZC D403: direct scanout on by default, D404 swap wait eq 0\n");}
			 if(meizu_zc_direct && gZcDirectStat[2]>60){meizu_zc_direct=0;IOLog("MEIZU21 ZC D403: %llu latch timeouts, direct scanout switched off\n",(unsigned long long)gZcDirectStat[2]);}}
			/* D238: for 1.5 s after the screen comes on the copy path draws the frames (the wallpaper fade-in is only right there); then the direct flips take over */
			const bool zcWakeOver=(mach_absolute_time()-gHoldT0)>zcWakeTicks;
			if(meizu_zc_direct && zcWakeOver && (gTlId=frame.id,zcDirectFlip(g))){
				gShadowValid=false;++gGopFrames;meizuGopInterval();
				if(gZcAsync&&!gZcWait){
					GopCookie *ck=(GopCookie *)IOMallocZeroData(sizeof(GopCookie));
					if(ck){ck->id=frame.id;for(unsigned i=0;i<SWEET_FB_LAYERS;i++)ck->surfaces[i]=frame.surfaces[i];
						IOLockLock(fLock);++fGopTaken;IOLockUnlock(fLock);
						if(zcQueue(this,ck)){fGopDeferred=true;return true;}
						IOLockLock(fLock);if(fGopTaken)--fGopTaken;IOLockUnlock(fLock);IOFreeData(ck,sizeof(GopCookie));}
					(void)zcLatch();zcPrevDrop();   /* queue full: settle here, then retire at once */
				}
				bool r=false;IOLockLock(fLock);r=fFrames.finish(frame.id);
				if(r){__atomic_fetch_add(&meizu21_fb_retired,1ull,__ATOMIC_RELAXED);IOLockWakeup(fLock,&fFrames,false);}
				IOLockUnlock(fLock);fEarlyDone=r;if(r){zcGateRetire(frame.id);tlRetire(frame.id);}zcFinishLatch();return true;
			}
			if(zcAuto() && zcEnable() && zcFlip(g)){gShadowValid=false;++gGopFrames;meizuGopInterval();return true;}   /* D135 automatic mode only with m21zc=1 */
			zcRestore();
			/* D227: the frame is retired at the offer (the producer goes on with its next frame while the GPU copies this one) when the copy pipe is idle and the recent copies were
			 * short; otherwise it stays queued until the copy is done (tear-free). The tear-free rule serialises render prep, GPU render and copy: 5.2 + 4.8 + 3.5 ms = 75 fps. */
			const bool gopEarlyNow=fGopEarly||meizuGopEarlyOk();
			uint64_t seq=0;
			GopCookie *cookie=nullptr;
			if(!gopEarlyNow){
				cookie=(GopCookie *)IOMallocZeroData(sizeof(GopCookie));
				if(cookie){cookie->id=frame.id;for(unsigned i=0;i<SWEET_FB_LAYERS;i++)cookie->surfaces[i]=frame.surfaces[i];}
			}
			if((gopEarlyNow || cookie) && meizuGopOffer(this,cookie,g->memory,g->bytesPerRow,g->width,g->height,NGP_BGRX8888,&seq)){
				gShadowValid=false;++gGopFrames;meizuGopInterval();meizuGopStarted();
				if(gopEarlyNow){
					/* retire now (as the CPU copy does at its start): the surfaces stay referenced by the ring; the producer may overwrite a surface the GPU still reads */
					bool r=false;
					IOLockLock(fLock);r=fFrames.finish(frame.id);if(r){zcGateRetire(frame.id);tlRetire(frame.id);}
					if(r){__atomic_fetch_add(&meizu21_fb_retired,1ull,__ATOMIC_RELAXED);IOLockWakeup(fLock,&fFrames,false);}
					IOLockUnlock(fLock);fEarlyDone=r;
				}else{
					/* tear-free: the frame stays queued (the producer keeps its drawable) until the GPU copy completed */
					IOLockLock(fLock);++fGopTaken;IOLockUnlock(fLock);
					fGopDeferred=true;
				}
				return true;
			}
			if(cookie)IOFreeData(cookie,sizeof(GopCookie));
			/* the ring was full or the client is gone: copy on the CPU after the older frames are done */
		}
	}
	zcRestore();
	gopSettle();
	uint64_t started = mach_absolute_time(), copied = 0, beamScan = 0;
	meizuPtrFrameBegin();
	if(fEarly && frame.id){
		/* The surfaces stay referenced until the copy is over (copyFired releases them); the producer renders its next frame into another buffer meanwhile. */
		IOLockLock(fLock);
		const bool r=fFrames.finish(frame.id);if(r){zcGateRetire(frame.id);tlRetire(frame.id);}
		if(r){__atomic_fetch_add(&meizu21_fb_retired,1ull,__ATOMIC_RELAXED);IOLockWakeup(fLock,&fFrames,false);}
		IOLockUnlock(fLock);
		fEarlyDone=r;
	}
	const uint64_t ptrTimeouts = gPtr.timeouts;
	bool beamScanSet = false;



	for (uint32_t layer = 0; layer < SWEET_FB_LAYERS; layer++) {
		uint32_t id = get32(rec, 0x54 + 4 * layer);
		const uint8_t *a = rec + 0x64 + 16 * layer;
		const uint8_t *b = rec + 0xc4 + 16 * layer;
		int32_t sx = (int32_t)get32(a, 0), sy = (int32_t)get32(a, 4);
		int32_t dx = (int32_t)get32(b, 0), dy = (int32_t)get32(b, 4);
		int32_t w = (int32_t)get32(b, 8), h = (int32_t)get32(b, 12);

		if (!(mask & (1u << layer)) || id == 0) {
			continue;
		}
		SweetSurface *s = frame.surfaces[layer];
		if(s)meizu21ObserveRect(frame.id,layer,id,s->width,s->height,s->pixelFormat,a,b);
		if(s)s->retain();
		if (sweet_fb_swaps_logged < 16) {
			sweet_fb_swaps_logged++;
			IOLog("SWEET FB: swap %u layer %u surface %u %ux%u fmt 0x%x bpr %u a %d,%d %ux%u b %d,%d %dx%d\n",
			    get32(rec, 0x50), layer, id, s ? s->width : 0, s ? s->height : 0,
			    s ? s->pixelFormat : 0, s ? s->bytesPerRow : 0, sx, sy, get32(a, 8),
			    get32(a, 12), dx, dy, w, h);
		}
		if (s == NULL || s == fScanout) {
			OSSafeReleaseNULL(s);
			continue;
		}
		uintptr_t src = s->kernelAddress();
		uint32_t bpe = s->bytesPerElement ? s->bytesPerElement : 4;
		if (w <= 0 || h <= 0) {
			w = (int32_t)s->width;
			h = (int32_t)s->height;
		}
		if (sx < 0 || sy < 0) {
			sx = sy = 0;
		}
		if (dx < 0 || dy < 0) {
			dx = dy = 0;
		}
		/* Bound logical coordinates before adding the physical panel origin. */
		if (sx >= (int32_t)s->width || sy >= (int32_t)s->height ||
		    dx >= MEIZU21_LOGICAL_W || dy >= MEIZU21_LOGICAL_H) {
			s->release();
			continue;
		}
		if (w > MEIZU21_LOGICAL_W - dx) {
			w = MEIZU21_LOGICAL_W - dx;
		}
		if (h > MEIZU21_LOGICAL_H - dy) {
			h = MEIZU21_LOGICAL_H - dy;
		}
		dx -= fOffX;
		dy -= fOffY;
		if (dx < 0) { sx -= dx; w += dx; dx = 0; }
		if (dy < 0) { sy -= dy; h += dy; dy = 0; }
		if (w > (int32_t)s->width - sx) {
			w = (int32_t)s->width - sx;
		}
		if (h > (int32_t)s->height - sy) {
			h = (int32_t)s->height - sy;
		}
		if (w > (int32_t)fWidth - dx) {
			w = (int32_t)fWidth - dx;
		}
		if (h > (int32_t)fHeight - dy) {
			h = (int32_t)fHeight - dy;
		}
		uint64_t last = (uint64_t)s->offset + (uint64_t)(sy + h - 1) * s->bytesPerRow +
		    (uint64_t)(sx + w) * 4;
		if (w <= 0 || h <= 0 || s->elementWidth != 1 || s->elementHeight != 1 ||
		    s->memory == NULL || last > s->memory->getLength()) {
			src = 0;
		}
		if (src != 0 && bpe == 4) {
			if(fGpuCache && synced && !meizu21FramebufferAcquire(s,src,sx,sy,w,h,fCacheLine)){s->release();return false;}
			if(synced)meizu21ObserveColours(frame.id,layer,s,src,sx,sy,w,h,dx,dy);
	if (!fConsolePaused) {
		int quiet = 0;
		fConsolePaused = true;
		if (PE_parse_boot_argn("sweetfb_noconsole", &quiet, sizeof(quiet)) && quiet != 0) {
			IOLog("MEIZU FB: valid pixel copy; panel handed to desktop\n");
			meizu21_console_muted = 1;
			bzero((void *)fPixels, (size_t)fRowBytes * fHeight);
		}
	}

			copied += (uint64_t)w * h * 4;
			if(!beamScanSet){beamScan=meizuBeamNextScan(mach_absolute_time());beamScanSet=true;}
			meizuCopyRows(fPixels,fRowBytes,dx,dy,src+s->offset,s->bytesPerRow,sx,sy,w,h,beamScan);
		}
		s->release();
	}
 meizuPtrFrameEnd(gPtr.timeouts != ptrTimeouts);
 meizuFpsFrame((uint32_t*)fPixels,fRowBytes,fWidth,true);
 if(!gShadowValid && fConsolePaused)meizuShadowSnapshot(fPixels); /* first frame, or after the diagnostic page / display off: the panel itself is the reference */
 __asm__ volatile("dsb sy":::"memory"); /* all scanout stores before retirement */
	uint64_t elapsed = mach_absolute_time() - started;
	if(__atomic_add_fetch(&meizu21_fb_present_count,1ull,__ATOMIC_RELAXED)==1)Meizu21DisplayTiming::start();
	__atomic_add_fetch(&meizu21_fb_copy_bytes, copied, __ATOMIC_RELAXED);
	__atomic_add_fetch(&meizu21_fb_present_ticks, elapsed, __ATOMIC_RELAXED);
	uint64_t maximum = __atomic_load_n(&meizu21_fb_max_present_ticks, __ATOMIC_RELAXED);
	while (elapsed > maximum && !__atomic_compare_exchange_n(&meizu21_fb_max_present_ticks,
	    &maximum, elapsed, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}

 return true;
}

bool
IOMobileFramebufferUserClient::initWithTask(task_t owningTask, void *securityID, UInt32 type)
{
	if (!IOUserClient::initWithTask(owningTask, securityID, type)) {
		return false;
	}
	fTask = owningTask;
	return true;
}

bool
IOMobileFramebufferUserClient::start(IOService *provider)
{
	fFB = OSDynamicCast(AppleCLCD, provider);
	if (fFB == NULL || !IOUserClient::start(provider)) {
		return false;
	}
	fFB->addClient(this);
	return true;
}

IOReturn
IOMobileFramebufferUserClient::clientClose(void)
{
	if (fFB != NULL) {
		fFB->removeClient(this);
		IOLockLock(fFB->fLock);
		mach_port_t old = fPort;
		fPort = MACH_PORT_NULL;
		IOLockUnlock(fFB->fLock);
		if (old != MACH_PORT_NULL) {
			releaseNotificationPort(old);
		}
	}
	terminate();
	return kIOReturnSuccess;
}

IOReturn
IOMobileFramebufferUserClient::registerNotificationPort(mach_port_t port, __unused UInt32 type,
    __unused io_user_reference_t refCon)
{
	mach_port_t old;
	IOLockLock(fFB->fLock);
	old = fPort;
	fPort = port;
	IOLockUnlock(fFB->fLock);
	if (old != MACH_PORT_NULL) {
		releaseNotificationPort(old);
	}
	return kIOReturnSuccess;
}

/* Called with the framebuffer lock held. */
void
IOMobileFramebufferUserClient::notify(uint32_t type, const uint64_t *values, uint32_t count)
{
	OSAsyncReference64 ref;

	if (type >= SWEET_FB_NOTIFY_TYPES || fFunc[type] == 0 || fPort == MACH_PORT_NULL) {
		return;
	}
	bzero(ref, sizeof(ref));
	setAsyncReference64(ref, fPort, (mach_vm_address_t)fFunc[type], fRefcon[type], fTask);
	sendAsyncResult64WithOptions(ref, kIOReturnSuccess, (io_user_reference_t *)values, count,
	    kIOUserNotifyOptionCanDrop);
}

#include "MeizuDisplayDiagnostics.inc"

static uint64_t sweet_fb_logged[4]; /* first call per selector */

IOReturn
IOMobileFramebufferUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *args,
    __unused IOExternalMethodDispatch *dispatch, __unused OSObject *target,
    __unused void *reference)
{
	IOReturn ret = kIOReturnSuccess;
	uint64_t out[2] = { 0, 0 };
	uint32_t outCount = 0;

	bool structFilled = false;
	if (selector < 128) {++gSelCount[selector];}
	{int slot=meizuSelSlot(selector);
	 if(slot>=0){auto &e=gSel[slot];++e.n;e.scalars=args->scalarInputCount;e.bytes=args->structureInputSize;
	  e.s[0]=args->scalarInputCount>0?args->scalarInput[0]:0;e.s[1]=args->scalarInputCount>1?args->scalarInput[1]:0;
	  if(args->structureInputDescriptor==NULL && args->structureInput!=NULL){
	   for(unsigned i=0;i<8;i++)e.b[i]=i<args->structureInputSize?((const uint8_t*)args->structureInput)[i]:0;
	  }}}
	switch (selector) {
	case 17: /* SetGammaTable: 12-byte header and 3 x 256 32-bit entries; what the colour temperature setting ends in */
		if (args->structureInputDescriptor == NULL && args->structureInput != NULL && args->structureInputSize == MZ_GAMMA_BYTES) {
			meizuGammaSet((const uint8_t *)args->structureInput);
		}
		break;
	case 55: /* colour matrix, 72 bytes: what the white point (Night Shift) may end in; observed, applied only when it parses as a plausible matrix */
		if (args->structureInputDescriptor == NULL && args->structureInput != NULL && args->structureInputSize == 72) {
			meizuMatrixSet((const uint8_t *)args->structureInput);
		}
		break;
	case 27: /* GetGammaTable */
		++gGamma.gets;
		if (args->structureOutputDescriptor == NULL && args->structureOutput != NULL && args->structureOutputSize >= MZ_GAMMA_BYTES) {
			if (gGamma.have) {
				memcpy(args->structureOutput, gGamma.raw, MZ_GAMMA_BYTES);
			} else {
				uint8_t *table = (uint8_t *)args->structureOutput;
				bzero(table, MZ_GAMMA_BYTES);
				uint32_t *v = (uint32_t *)(table + 12);
				for (unsigned c = 0; c < 3; c++) for (unsigned i = 0; i < 256; i++) v[c * 256 + i] = (i * 1023 + 127) / 255;
			}
			structFilled = true;
		}
		break;
	case kSweetFBGetLayerDefaultSurface:
		out[0] = sweet_surface_port_in_task(fFB->fSurface, fTask);
		outCount = 1;
		break;
	case kSweetFBSwapBegin:
		IOLockLock(fFB->fLock);
		out[0] = ++fFB->fSwapID;
		IOLockUnlock(fFB->fLock);
		outCount = 1;
		break;
	case kSweetFBSwapEnd: {
		uint8_t rec[SWEET_FB_SWAP_REC_SIZE];
		if (args->structureInputDescriptor != NULL ||
		    args->structureInputSize < SWEET_FB_SWAP_REC_SIZE) {
			ret = kIOReturnBadArgument;
			break;
		}
		memcpy(rec, args->structureInput, sizeof(rec));
		ret=fFB->swap(rec);
		break;
	}
    case 12: /* iOS16.5 RequestPowerChange -> scalar method12 */
        if(args->scalarInputCount!=1){ret=kIOReturnBadArgument;break;}
        if(!fFB->meizuPower(args->scalarInput[0]!=0)){ret=kIOReturnNotReady;break;}
        fFB->setProperty("DisplayPowerState",args->scalarInput[0],32);
        break;
	case kSweetFBGetID:
		out[0] = 0;
		outCount = 1;
		break;
	case kSweetFBGetDisplaySize:
		out[0] = MEIZU21_LOGICAL_W;
		out[1] = MEIZU21_LOGICAL_H;
		outCount = 2;
		break;
	case kSweetFBIsMainDisplay:
		out[0] = 1;
		outCount = 1;
		break;
	case kSweetFBGetDotPitch:
		out[0] = SWEET_FB_DOT_PITCH;
		outCount = 1;
		break;
	case kSweetFBNotifications:
		if (args->scalarInputCount >= 3 && args->scalarInput[2] < SWEET_FB_NOTIFY_TYPES) {
			uint32_t type = (uint32_t)args->scalarInput[2];
			IOLockLock(fFB->fLock);
			fFunc[type] = args->scalarInput[0];
			fRefcon[type] = args->scalarInput[1];
			IOLockUnlock(fFB->fLock);

		}
		break;
	case kSweetFBSwapWait:
		if(args->scalarInputCount!=3){ret=kIOReturnBadArgument;break;}
		__atomic_store_n(&meizu21_fb_last_wait_id,args->scalarInput[0],__ATOMIC_RELAXED);
		__atomic_store_n(&meizu21_fb_last_wait_mode,args->scalarInput[1],__ATOMIC_RELAXED);
		__atomic_store_n(&meizu21_fb_last_wait_ns,args->scalarInput[2],__ATOMIC_RELAXED);
		ret=fFB->waitSwap((uint32_t)args->scalarInput[0],args->scalarInput[2]);
		break;
	default:
		break;
	}

	for (uint32_t i = 0; i < args->scalarOutputCount; i++) {
		args->scalarOutput[i] = i < outCount ? out[i] : 0;
	}
	if (!structFilled && args->structureOutputDescriptor == NULL && args->structureOutput != NULL) {
		bzero(args->structureOutput, args->structureOutputSize);
	}
	if (selector < 256 && !(sweet_fb_logged[selector >> 6] & (1ULL << (selector & 63)))) {
		sweet_fb_logged[selector >> 6] |= 1ULL << (selector & 63);
		char name[32];
		proc_selfname(name, sizeof(name));
		IOLog("SWEET FB: %s sel %u in %u/%u out %u/%u -> 0x%x\n", name, selector,
		    args->scalarInputCount, args->structureInputSize,
		    args->scalarOutputCount, args->structureOutputSize, ret);
	}
	return ret;
}
#endif /* SWEET */
