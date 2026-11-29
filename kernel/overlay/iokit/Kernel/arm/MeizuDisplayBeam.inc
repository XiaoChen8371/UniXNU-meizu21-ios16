/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Tear-free panel writes and gamma-table colour correction for the software IOMobileFramebuffer.
 *
 * Beam writes: the panel scans the very memory the CPU writes (one buffer). The display interface's own line counter says which
 * line is being read; each chunk of rows is written only after the scan has passed it, in time for the next scan to read all of the
 * new frame. The idea and the DPU INTF counters (INTF_TIMING_ENGINE_EN 0x000, INTF_FRAME_COUNT 0x0ac, INTF_LINE_COUNT 0x0b0, as in
 * Linux dpu_hw_intf.c) follow fb_beam of the hakios MiniIOMobileFramebuffer.cpp; the interface addresses are this phone's device tree
 * (mdp_phys 0xae00000, qcom,sde-intf-off 0x35000 0x36000 0x37000 0x38000). Reads only. If no interface counts like a line counter,
 * frames are written as before.
 *
 * Gamma: IOMobileFramebuffer selector 17 (SetGammaTable, 3084 bytes) is what the system's colour temperature (Night Shift) ends in;
 * the table is kept, answered on selector 27, and applied per colour channel while the pixels are copied (only when it is not the
 * identity). The layout of the 3084 bytes is detected, not assumed: see meizuGammaSet.
 */
extern "C" vm_offset_t ml_io_map(vm_offset_t,vm_size_t);
#define MZ_INTF_EN    0x000
#define MZ_INTF_FRAME 0x0ac
#define MZ_INTF_LINE  0x0b0
#define MZ_CHUNK_ROWS 64
static struct MeizuBeam {
 vm_offset_t intf;
 uint32_t lines,height,blank,state,hz;
 uint64_t period,lastScan;
 uint64_t frames,missed,chunks,torn,close,nolock;
 uint32_t probe[4];
 uint32_t hw[2],cfg[4],sspp[10],ctl[6][4];
 uint32_t tear[4][14],status[4],te[6];
 uint32_t pp[6][5]; /* per pingpong block: tear-check enable, sync height, auto-refresh config, max out-line count, max line count */
} gBeam;
static inline uint32_t meizuRd32(vm_offset_t at){return *(volatile uint32_t*)at;}
/* Panel write pointer: this phone's panel is a DSI command-mode panel whose frames the display controller pushes by itself every TE (120 Hz): D51 read
 * INTF_TEAR_AUTOREFRESH_CONFIG = 0x80000001 (auto-refresh every frame), tear check on, and INTF_TEAR_LINE_COUNT (+0x2b0, "wr_ptr_line_count" in Linux
 * dpu_hw_intf_get_vsync_info) counting while a frame is pushed. That counter is how far the controller has read the panel memory in the current push: a chunk
 * of rows is written only after it has passed them (it then belongs to the next push, which reads it whole). */
#define MZ_PTR_MARGIN 24
static struct {vm_offset_t reg;uint32_t want,valid,ok,frames,min,max,pushUs,holdPm,giveUp,failedFrames;uint64_t late,waits,timeouts,chunks;} gPtr;
static uint64_t gPresents;static uint32_t gArFrames=1,gArDone; /* m21ar: DPU auto-refresh frame count */static uint64_t gPresRate,gPresPeak,gSwapPeak,gPresLast,gSwapLast;static uint64_t gSwapRate,gWaitN,gBlockN,gQFull,gQPeak; /* client swaps per second and waitSwap/queue statistics, copied once a second from SweetFramebuffer.cpp */
extern "C" unsigned char iso_font[256*16];
/* FPS overlay: frames presented per second, stamped into the top-left corner of the scanout after every present and once a second while the screen is static */
static uint32_t gFpsOn=0;   // D370 release: no FPS overlay unless the boot argument meizu21_fps=1
static uint64_t gFpsCount,gFpsLastT;static unsigned gFpsVal;
static void meizuFpsFrame(uint32_t *pixels,uint32_t rowBytes,uint32_t width,bool counted){
 if(!gFpsOn||!pixels||width<200)return;
 const uint64_t now=mach_absolute_time();if(counted)++gFpsCount;
 if(!gFpsLastT)gFpsLastT=now;
 uint64_t ns=0;absolutetime_to_nanoseconds(now-gFpsLastT,&ns);
 if(ns>=1000000000ULL){gFpsVal=(unsigned)(gFpsCount*1000000000ULL/ns);gFpsCount=0;gFpsLastT=now;}
 char t[12];snprintf(t,sizeof t,"FPS %3u",gFpsVal);
 const unsigned sc=2,x0=4,y0=4,w=8*sc*7+8,h=16*sc+4;
 for(unsigned y=0;y<h;y++){uint32_t *row=(uint32_t*)((uintptr_t)pixels+(uintptr_t)(y0+y)*rowBytes);for(unsigned x=0;x<w;x++)row[x0+x]=0x00000000u;}
 unsigned x=x0+4;
 for(const char *c=t;*c;c++){
  for(unsigned gy=0;gy<16;gy++)for(unsigned gx=0;gx<8;gx++)if(iso_font[(unsigned)(unsigned char)*c*16+gy]&(1u<<gx))
   for(unsigned dy=0;dy<sc;dy++){uint32_t *row=(uint32_t*)((uintptr_t)pixels+(uintptr_t)(y0+2+gy*sc+dy)*rowBytes);for(unsigned dx=0;dx<sc;dx++)row[x+gx*sc+dx]=0x0000ff00u;}
  x+=8*sc;
 }
 __asm__ volatile("dsb sy":::"memory");
}
static uint32_t gDispDiag=0; /* m21dd=1: read the DSI controller and DSC encoder registers (not run on the phone yet; a read of a gated block hangs the bus) */
static volatile uint32_t *gDsi,*gDsc0,*gDsc1;static uint64_t gDscN[2],gDsiTimeN;static uint32_t gDscBit[2][16];static uint32_t gDscOr[2],gDscLast[2];static uint64_t gDsiN,gDsiFrames;static uint32_t gDsiOr,gDsiFifo,gDsiPe,gDsiAck,gDsiTo;
static uint64_t gTopN,gTopUnd,gTopFrames;static uint32_t gTopOr,gTopEn,gTopLast;static volatile uint32_t *gTop;
static uint64_t gVerChecked,gVerBad,gVerTick,gUndN,gUndFirst;static uint32_t gVerFirstRow=0xffffffffu,gUndOr,gUndEn,gUndTear,gVerHeal=1;
static void meizuPtrCalibrate(vm_offset_t intf,uint32_t height){
 const vm_offset_t reg=intf+0x2b0;
 uint64_t until;nanoseconds_to_absolutetime(160*NSEC_PER_MSEC,&until);const uint64_t began=mach_absolute_time();until+=began;
 uint32_t prev=meizuRd32(reg)&0xffff,mn=~0u,mx=0,frames=0,pushN=0;
 uint64_t firstT=0,lastInc=0,pushSum=0,holdTicks=0,totalTicks=0,lastT=began;bool counting=false;
 for(;;){
  const uint64_t t=mach_absolute_time();if(t>=until)break;
  const uint32_t v=meizuRd32(reg)&0xffff;
  if(v<mn)mn=v;if(v>mx)mx=v;
  if(v+800<prev){++frames;if(counting && lastInc>firstT){pushSum+=lastInc-firstT;++pushN;}counting=false;}
  if(v>prev && v<prev+600){if(!counting){counting=true;firstT=t;}lastInc=t;}
  if(v==prev)holdTicks+=t-lastT;
  totalTicks+=t-lastT;lastT=t;prev=v;
 }
 uint64_t pushNs=0;if(pushN){absolutetime_to_nanoseconds(pushSum/pushN,&pushNs);}
 gPtr.frames=frames;gPtr.min=mn;gPtr.max=mx;gPtr.pushUs=(uint32_t)(pushNs/1000);gPtr.holdPm=totalTicks?(uint32_t)(holdTicks*1000/totalTicks):0;
 if(frames>=10 && pushN>=5 && mx>=height*9/10 && mx<=height+16 && mn<height/2){gPtr.reg=reg;gPtr.valid=1;if(gPtr.want){__atomic_thread_fence(__ATOMIC_RELEASE);gPtr.ok=1;}}
}
/* Wait until the controller has read past lastRow (plus a margin). A frame that begins while we wait (the pointer wraps) or a pointer that stops: give up for this frame. */
static void meizuPtrWait(int32_t lastRow){
 if(!gPtr.ok || gPtr.giveUp)return;
 uint32_t need=(uint32_t)lastRow+1+MZ_PTR_MARGIN;if(need>gPtr.max)need=gPtr.max;
 uint32_t p=meizuRd32(gPtr.reg)&0xffff,prev=p;
 ++gPtr.chunks;
 if(p>=need)return;
 ++gPtr.waits;
 uint64_t until;nanoseconds_to_absolutetime(12*NSEC_PER_MSEC,&until);until+=mach_absolute_time();
 for(;;){
  p=meizuRd32(gPtr.reg)&0xffff;
  if(p>=need)return;
  if(p+800<prev){++gPtr.late;gPtr.giveUp=1;return;}
  prev=p;
  if(mach_absolute_time()>=until){++gPtr.timeouts;gPtr.giveUp=1;++gPtr.failedFrames;return;}
  /* D286: sleep for most of the remaining rows (push time / rows per frame) instead of polling every 8 us; the last ~40 us are polled */
  {const uint32_t rows=need-p,us=gPtr.max?(uint32_t)((uint64_t)rows*gPtr.pushUs/gPtr.max):0;IODelay(us>70?us-40:8);}
 }
}
/* D57: a frame's writes start only while the controller is pushing (counter strictly between 0 and the end of the frame), never in the idle gap after a push:
 * rows written in the gap would be read by the next push before the rest of the frame is written (frame halves from two different frames). Inside a push the writes
 * trail the counter, so the push in progress still shows the old frame whole and the next push shows the new frame whole. */
static void meizuPtrFrameBegin(void){
 ++gPresents;
 if(gPtr.giveUp && !gPtr.failedFrames)gPtr.failedFrames=0;
 gPtr.giveUp=0;
 if(!gPtr.ok)return;
 uint64_t until;nanoseconds_to_absolutetime(12*NSEC_PER_MSEC,&until);until+=mach_absolute_time();
 for(;;){
  const uint32_t p=meizuRd32(gPtr.reg)&0xffff;
  if(p>0 && p+16<gPtr.max)return;
  if(mach_absolute_time()>=until){++gPtr.timeouts;++gPtr.failedFrames;gPtr.giveUp=1;return;}
  IODelay(40);   /* D286: the gap before a push lasts milliseconds; 40 us steps (one timer each) instead of 8 us */
 }
}
/* D104: DSC encoder 0 RC_MODEL_SIZE (0xae81000 + 0x100 + 0x60). The boot firmware leaves 0x20000 in it; the Qualcomm driver writes
 * rc_model_size & 0xffff = 8192 (0x2000), the value of the panel's PPS (and the one the other encoder registers, e.g. initial scale 32, were
 * computed from). QP is not transmitted in DSC: encoder and panel decoder each run the rate model, so a different model size makes them
 * pick different QPs once a line gets busy, and the panel decodes the rest of that line wrong (the streaks to the right of text).
 * Checked at every frame end, written only when it differs. */
/* D106: the PPS resend (D105 cured the streaks) runs by itself: once after boot when the desktop draws, and after every screen-on. */
/* D107: driven by the 1 Hz tick of the vsync timer (desktop frames go the GPU path and never reach the CPU present, D106's hook point);
 * gPpsWait counts seconds. */
static volatile uint32_t gPpsWant=1,gPpsWait=3,gPpsTries;static uint32_t gPpsSent;
static void (*gGopDoneHook)(void); /* D107: called after every finished GPU frame copy (FPS overlay restamp) */
static volatile uint32_t *gRcmDsc;static uint32_t gRcmBefore=0xffffffffu,gRcmAfter,gRcmWrites;
static void meizuRcmFix(void){
 if(!gRcmDsc){vm_offset_t pg=ml_io_map((vm_offset_t)0xae81000ULL,0x1000);if(!pg)return;gRcmDsc=(volatile uint32_t*)pg;}
 volatile uint32_t *r=&gRcmDsc[(0x100u+0x60u)/4];const uint32_t v=*r;
 if(gRcmBefore==0xffffffffu)gRcmBefore=v;
 if(v!=0x2000u){*r=0x2000u;__asm__ volatile("dsb sy":::"memory");++gRcmWrites;}
 gRcmAfter=*r;
}
static void meizuPtrFrameEnd(bool timedOut){
 if(gArFrames>1 && !gArDone && gPtr.valid && gPtr.reg){
  /* the firmware pushes the frame at every TE (auto-refresh frame count 1); m21ar=2 pushes at every second TE: half the DDR reads and half the load on the DSC encoder and the DSI link */
  volatile uint32_t *r=(volatile uint32_t*)(gPtr.reg+4);const uint32_t v=*r;
  if(v&0x80000000u){*r=(v&~0xffffu)|(gArFrames&0xffffu);__asm__ volatile("dsb sy":::"memory");}
  gArDone=1;
 }
 if(gPtr.valid && gPtr.reg){
  if(!gTop){vm_offset_t pg=ml_io_map((vm_offset_t)0xae00000ULL,0x4000);if(pg)gTop=(volatile uint32_t*)(pg+0x1000);}
  meizuRcmFix();
  if(gDispDiag && !gDsi){vm_offset_t pg=ml_io_map((vm_offset_t)0xae94000ULL,0x1000);if(pg)gDsi=(volatile uint32_t*)pg;
   vm_offset_t d0=ml_io_map((vm_offset_t)0xae81000ULL,0x1000),d1=ml_io_map((vm_offset_t)0xae82000ULL,0x1000);if(d0)gDsc0=(volatile uint32_t*)d0;if(d1)gDsc1=(volatile uint32_t*)d1;}
  if(gDsi){
   /* DSI controller: FIFO under/overflow flags (command-mode MDP fifo underflow bit 7, data lane HS fifo overflow/underflow bits 18,19,22,23), PHY errors, ack and timeout errors */
   const uint32_t fs=gDsi[0x08/4],m=(1u<<7)|(1u<<10)|(1u<<14)|(1u<<18)|(1u<<19)|(1u<<22)|(1u<<23);++gDsiFrames;gDsiFifo=fs;
   const uint32_t pe=gDsi[0xb0/4],ak=gDsi[0x64/4],to=gDsi[0xbc/4];
   if((fs&m)||pe||ak||to){++gDsiN;gDsiOr|=fs&m;gDsiPe|=pe;gDsiAck|=ak;gDsiTo|=to;
    /* the Linux DSI driver writes the status back to clear it; the timeout word read 0x4ea60 in every frame since boot, so it is cleared here and counted when it comes back */
    if(to){++gDsiTimeN;gDsi[0xbc/4]=to;}if(ak){gDsi[0x64/4]=ak;gDsi[0x64/4]=0;}if(pe)gDsi[0xb0/4]=pe;if(fs&m)gDsi[0x08/4]=fs&m;
    __asm__ volatile("dsb sy":::"memory");}
  }
  if(gDsc0){
   for(unsigned e=0;e<2;e++){const unsigned eb=(0x100u+0x100u*e)/4;const uint32_t st=gDsc0[eb+0x10/4];gDscLast[e]=st;
    if(st){gDscOr[e]|=st;++gDscN[e];for(unsigned k=0;k<16;k++)if(st&(1u<<k))++gDscBit[e][k];gDsc0[eb+0x14/4]=st;__asm__ volatile("dsb sy":::"memory");}}
  }
  if(gTop){
   /* DPU top-level interrupt status: INTF1 (DSI) underrun is bit 26, vsync bit 27 */
   if(!(gTop[0x10/4]&(1u<<26))){gTop[0x10/4]|=(1u<<26);__asm__ volatile("dsb sy":::"memory");}
   uint32_t ts=gTop[0x14/4];gTopEn=gTop[0x10/4];++gTopFrames;
   if(ts){gTopLast=ts;gTopOr|=ts;if(ts&(1u<<26))++gTopUnd;++gTopN;gTop[0x18/4]=ts;__asm__ volatile("dsb sy":::"memory");}
  }
  /* INTF interrupt block (underrun etc.) and tear interrupt status: read, accumulate, clear */
  const vm_offset_t base=gPtr.reg-0x2b0;
  uint32_t st=meizuRd32(base+0x1c4),tr=meizuRd32(base+0x804);gUndEn=meizuRd32(base+0x1c0);
  if(st||tr){if(!gUndN)gUndFirst=st;++gUndN;gUndOr|=st;gUndTear|=tr;*(volatile uint32_t*)(base+0x1c8)=st;*(volatile uint32_t*)(base+0x808)=tr;__asm__ volatile("dsb sy":::"memory");}
 }
 if(!timedOut)gPtr.failedFrames=0;
 else if(gPtr.failedFrames>=3){gPtr.ok=0;} /* the pointer does not move any more (display off, auto-refresh stopped): stop waiting for it */
}
/* state: 0 not probed, 1 beam on, 2 no interface has its timing engine on, 3 counters do not count, 4 mapping failed */
static void meizuBeamProbe(void*,wait_result_t){
 for(unsigned i=0;i<1200 && !__atomic_load_n(&meizu21_fb_present_count,__ATOMIC_RELAXED);i++)IOSleep(100);
 IOSleep(5000);
 {vm_offset_t page=ml_io_map(0xae00000ULL&~0x3fffULL,0x4000);if(page){gBeam.hw[0]=meizuRd32(page+0x0);gBeam.hw[1]=meizuRd32(page+0x1000);}}
 /* The command-mode view of the same panel: pingpong blocks (qcom,sde-pp-off 0x6a000..0x6f000): tear-check, auto-refresh and their line counters. Reads only. */
 for(unsigned k=0;k<6;k++){
  uint64_t phys=0xae6a000ULL+0x1000ULL*k;
  vm_offset_t page=ml_io_map((vm_offset_t)(phys&~0x3fffULL),0x4000);
  if(!page)continue;
  vm_offset_t pp=page+(vm_offset_t)(phys&0x3fffULL);
  gBeam.pp[k][0]=meizuRd32(pp+0x000);gBeam.pp[k][1]=meizuRd32(pp+0x008);gBeam.pp[k][2]=meizuRd32(pp+0x030);
  uint64_t until;uint32_t outMax=0,lineMax=0;
  nanoseconds_to_absolutetime(30*NSEC_PER_MSEC,&until);until+=mach_absolute_time();
  while(mach_absolute_time()<until){
   uint32_t o=meizuRd32(pp+0x028)&0xffff,l=meizuRd32(pp+0x02c)&0xffff;
   outMax=o>outMax?o:outMax;lineMax=l>lineMax?l:lineMax;
  }
  gBeam.pp[k][3]=outMax;gBeam.pp[k][4]=lineMax;
 }
 /* The panel's TE line (tearing effect = panel vsync) on GPIO86: level sampled for 120 ms; the pad level is readable whatever function the pin has. */
 {vm_offset_t page=ml_io_map((vm_offset_t)(0xf156000ULL&~0x3fffULL),0x4000);
  if(page){
   vm_offset_t pin=page+(vm_offset_t)(0xf156000ULL&0x3fffULL);
   gBeam.te[0]=meizuRd32(pin+0);
   uint64_t until,lastEdge=0,minP=~0ULL,maxP=0;nanoseconds_to_absolutetime(120*NSEC_PER_MSEC,&until);until+=mach_absolute_time();
   uint32_t prev=meizuRd32(pin+4)&1,edges=0,high=0,total=0;
   for(;;){
    const uint64_t t=mach_absolute_time();if(t>=until)break;
    const uint32_t v=meizuRd32(pin+4)&1;++total;high+=v;
    if(v && !prev){if(lastEdge){const uint64_t p=t-lastEdge;if(p<minP)minP=p;if(p>maxP)maxP=p;}lastEdge=t;++edges;}
    prev=v;
   }
   uint64_t minNs=0,maxNs=0;if(minP!=~0ULL){absolutetime_to_nanoseconds(minP,&minNs);absolutetime_to_nanoseconds(maxP,&maxNs);}
   gBeam.te[1]=edges;gBeam.te[2]=total?(uint32_t)((uint64_t)high*1000/total):0;gBeam.te[3]=(uint32_t)(minNs/1000);gBeam.te[4]=(uint32_t)(maxNs/1000);gBeam.te[5]=total;
  }}
 static const uint64_t bases[4]={0xae36000ULL,0xae37000ULL,0xae35000ULL,0xae38000ULL};
 const uint32_t height=gBeam.height;
 bool anyOn=false,anyBad=false;
 for(unsigned k=0;k<4;k++){
  vm_offset_t page=ml_io_map((vm_offset_t)(bases[k]&~0x3fffULL),0x4000);
  if(!page){gBeam.state=4;continue;}
  vm_offset_t intf=page+(vm_offset_t)(bases[k]&0x3fffULL);
  gBeam.cfg[k]=meizuRd32(intf+0x004);
  gBeam.status[k]=meizuRd32(intf+0x26c);
  for(unsigned w=0;w<14;w++)gBeam.tear[k][w]=meizuRd32(intf+0x280+4*w);
  if(!gPtr.ok && (gBeam.tear[k][1]&1) && (gBeam.tear[k][13]&0x80000000u))meizuPtrCalibrate(intf,height);
  if(!(meizuRd32(intf+MZ_INTF_EN)&1)){gBeam.probe[k]=1u<<24;continue;}
  anyOn=true;
  uint64_t until;
  uint32_t first=meizuRd32(intf+MZ_INTF_FRAME),lines=0,smallest=~0u,line;
  nanoseconds_to_absolutetime(100*NSEC_PER_MSEC,&until);until+=mach_absolute_time();
  while(meizuRd32(intf+MZ_INTF_FRAME)==first && mach_absolute_time()<until){}
  uint64_t began=mach_absolute_time();
  first=meizuRd32(intf+MZ_INTF_FRAME);
  nanoseconds_to_absolutetime(50*NSEC_PER_MSEC,&until);until+=began;
  while(mach_absolute_time()<until){
   line=meizuRd32(intf+MZ_INTF_LINE);
   lines=line>lines?line:lines;smallest=line<smallest?line:smallest;
  }
  IOSleep(450);
  uint32_t frames=meizuRd32(intf+MZ_INTF_FRAME);
  nanoseconds_to_absolutetime(100*NSEC_PER_MSEC,&until);until+=mach_absolute_time();
  while(meizuRd32(intf+MZ_INTF_FRAME)==frames && mach_absolute_time()<until){}
  uint64_t ended=mach_absolute_time();
  frames=meizuRd32(intf+MZ_INTF_FRAME)-first;
  gBeam.probe[k]=(2u<<24)|(lines&0xffffu);
  if(frames==0 || lines<height || lines>height*2 || smallest>height/4){anyBad=true;continue;}
  gBeam.lines=lines+1;gBeam.blank=gBeam.lines-height;gBeam.period=(ended-began)/frames;
  gBeam.probe[k]=(3u<<24)|(lines&0xffffu);
  uint64_t ns=0;absolutetime_to_nanoseconds(gBeam.period,&ns);
  IOLog("MEIZU21 FB BEAM: interface %llx scans %u lines in %llu us: panel rows are written behind the scan\n",bases[k],gBeam.lines,ns/1000);
  __atomic_thread_fence(__ATOMIC_RELEASE);
  gBeam.intf=intf;gBeam.state=1;
  return;
 }
 if(gBeam.state!=4)gBeam.state=anyBad?3:(anyOn?3:2);
 IOLog("MEIZU21 FB BEAM: not usable (state %u): frames stay on their beat\n",gBeam.state);
}
static void meizuBeamStart(uint32_t height,uint32_t hz){
 int enable=1;PE_parse_boot_argn("meizu21_fb_beam",&enable,sizeof(enable));
 {int ptr=1;PE_parse_boot_argn("meizu21_fb_ptr",&ptr,sizeof(ptr));gPtr.want=ptr!=0;}
 gBeam.height=height;gBeam.hz=hz;
 if(!enable)return;
 thread_t thread=THREAD_NULL;
 if(kernel_thread_start(meizuBeamProbe,nullptr,&thread)==KERN_SUCCESS)thread_deallocate(thread);
}
/* When the next scan that can show a whole frame begins (0: write at once). */
static uint64_t meizuBeamNextScan(uint64_t now){
 if(__atomic_load_n(&gBeam.state,__ATOMIC_ACQUIRE)!=1)return 0;
 uint32_t line=meizuRd32(gBeam.intf+MZ_INTF_LINE);
 const uint64_t T=gBeam.period,L=gBeam.lines;
 uint64_t scan=now-T*(line<L?line:L-1)/L+T;
 /* the first chunk is written from the top about as fast as the scan reads it: it may begin a little before the scan does */
 bool missed=false;
 if(now+T/16>scan){scan+=T;missed=true;}
 while(gBeam.lastScan!=0 && scan<gBeam.lastScan+T/2)scan+=T;
 gBeam.lastScan=scan;++gBeam.frames;gBeam.missed+=missed;
 return scan;
}
/* A chunk of rows ending at lastRow waits for the scan before the frame's own to have passed it. */
static void meizuBeamWait(uint64_t scan,int32_t lastRow){
 const uint64_t T=gBeam.period,L=gBeam.lines;
 uint64_t passed=scan-T+T*((uint64_t)lastRow+gBeam.blank)/L;
 if(mach_absolute_time()<passed)clock_delay_until(passed);
}
static void meizuBeamChunkDone(uint64_t scan,int32_t firstRow,int32_t lastRow,uint64_t began){
 const uint64_t T=gBeam.period,L=gBeam.lines,now=mach_absolute_time();
 uint64_t top=scan+T*((uint64_t)firstRow+gBeam.blank)/L,bottom=scan+T*((uint64_t)lastRow+gBeam.blank)/L;
 ++gBeam.chunks;
 if(began>top || now>bottom)++gBeam.torn;else if(now>top)++gBeam.close;
}

#define MZ_GAMMA_BYTES 3084
static struct MeizuGamma {
 uint8_t raw[MZ_GAMMA_BYTES];
 uint8_t lut[3][256];
 uint32_t sets,gets,bad,fmt,active,have,off,scale,mx[3],end[3],hdr[3];
} gGamma;
static uint32_t gSelCount[128];
static struct {uint32_t n;char key[3][28];uint32_t next;} gProp;
/* Changed-rows copy: a shadow of what was written to the panel; unchanged rows are not written again (less time in which the display controller can read a half-written frame). */
static uint64_t gVfySampled,gVfyPanelBad,gVfySrcChanged;extern "C" {volatile uint32_t meizu21_display_off=0;volatile uint64_t meizu21_off_core[8];volatile uint64_t meizu21_off_stat[12];extern volatile int32_t meizu21_battery_stats[16];}
static uint32_t gArOrig,gArStopped;static uint64_t gOffStartAbs;
extern "C" void proc_iterate(unsigned int flags,int (*callout)(proc_t,void*),void *arg,int (*filterfn)(proc_t,void*),void *filterarg);
struct MzOffProc{int pid;char name[18];uint64_t t0,dt;};
static MzOffProc gOp[96];static unsigned gOpN,gOpMode;static char gOpTop[3][18];static uint64_t gOpTopMs[3];
static int meizuOffProcCb(proc_t p,void *){
 task_t t=proc_task(p);if(!t)return 0;
 task_absolutetime_info_data_t ti;mach_msg_type_number_t c=TASK_ABSOLUTETIME_INFO_COUNT;
 if(task_info(t,TASK_ABSOLUTETIME_INFO,(task_info_t)&ti,&c)!=KERN_SUCCESS)return 0;
 const uint64_t tot=ti.total_user+ti.total_system;const int pid=proc_pid(p);
 if(gOpMode==0){if(gOpN<96){MzOffProc &o=gOp[gOpN++];o.pid=pid;o.t0=tot;o.dt=0;o.name[0]=0;proc_name(pid,o.name,sizeof o.name);}}
 else for(unsigned i=0;i<gOpN;i++)if(gOp[i].pid==pid){gOp[i].dt=tot>gOp[i].t0?tot-gOp[i].t0:0;break;}
 return 0;
}
struct MzKt{uint64_t id;char name[20];uint64_t t0,dt;};
static MzKt gKt[160];static unsigned gKtN;static char gKtTop[3][20];static uint64_t gKtTopMs[3];static uint64_t gKtTopId[3];
extern "C" void meizu21_kernel_threads(void (*cb)(uint64_t,const char*,uint64_t,void*),void *arg);
static void meizuKtCb(uint64_t id,const char *name,uint64_t us,void *){
 if(!gOpMode){if(gKtN<160){MzKt &k=gKt[gKtN++];k.id=id;k.t0=us;k.dt=0;strlcpy(k.name,name,sizeof k.name);}}
 else if(strncmp(name,"idle",4))for(unsigned i=0;i<gKtN;i++)if(gKt[i].id==id){gKt[i].dt=us>gKt[i].t0?us-gKt[i].t0:0;break;}
}
static void meizuOffKernel(unsigned mode){
 if(!mode)gKtN=0;
 gOpMode=mode;meizu21_kernel_threads(meizuKtCb,nullptr);
 if(mode)for(unsigned k=0;k<3;k++){unsigned b=0;uint64_t m=0;for(unsigned i=0;i<gKtN;i++)if(gKt[i].dt>m){m=gKt[i].dt;b=i;}
  gKtTopMs[k]=m/1000;gKtTopId[k]=m?gKt[b].id:0;strlcpy(gKtTop[k],m?gKt[b].name:"-",20);if(m)gKt[b].dt=0;}
}
static void meizuOffProcs(unsigned mode){gOpMode=mode;if(!mode)gOpN=0;proc_iterate(1u,meizuOffProcCb,nullptr,nullptr,nullptr);
 if(mode){for(unsigned k=0;k<3;k++){unsigned b=0;uint64_t m=0;for(unsigned i=0;i<gOpN;i++)if(gOp[i].dt>m){m=gOp[i].dt;b=i;}
   uint64_t ns=0;absolutetime_to_nanoseconds(m,&ns);gOpTopMs[k]=ns/1000000;strlcpy(gOpTop[k],m?gOp[b].name:"-",18);if(m)gOp[b].dt=0;}}}
/* Screen off: stop the DPU auto-refresh (the panel keeps its own memory in command mode) so the DDR/DPU/DSI do not push 10 MB every 8.3 ms into a black panel. */
static void meizuAutorefresh(bool on){
 if(!gPtr.valid || !gPtr.reg)return;
 volatile uint32_t *r=(volatile uint32_t*)(gPtr.reg+4);
 if(!on){
  if(gArStopped)return;
  uint32_t v=*r;if(!(v&0x80000000u))return;
  gArOrig=v;*r=0;gArStopped=1;++meizu21_off_stat[6];
 }else{
  if(!gArStopped)return;
  *r=gArOrig;gArStopped=0;
 }
 __asm__ volatile("dsb sy":::"memory");
}
static void meizuOffBegin(void){
 if(meizu21_display_off)return;
 gOffStartAbs=mach_absolute_time();
 ++meizu21_off_stat[0];meizu21_off_stat[3]=0;meizu21_off_stat[4]=0;meizu21_off_stat[7]=0;meizu21_off_stat[8]=(uint64_t)(uint32_t)meizu21_battery_stats[1];for(unsigned i=0;i<8;i++)meizu21_off_core[i]=0;meizuOffProcs(0);meizuOffKernel(0);
 __atomic_store_n(&meizu21_display_off,1u,__ATOMIC_RELEASE);
}
static void meizuOffEnd(void){
 if(!meizu21_display_off)return;
 uint64_t ns=0;absolutetime_to_nanoseconds(mach_absolute_time()-gOffStartAbs,&ns);
 meizu21_off_stat[1]=ns/1000000;meizu21_off_stat[2]+=ns/1000000;
 meizu21_off_stat[5]=meizu21_off_stat[4]?meizu21_off_stat[3]/(10*meizu21_off_stat[4]):0;
 meizu21_off_stat[9]=(uint64_t)(uint32_t)meizu21_battery_stats[1];
 meizuOffProcs(1);meizuOffKernel(1);
 __atomic_store_n(&meizu21_display_off,0u,__ATOMIC_RELEASE);
}
static bool meizuOffVeryLong(void){uint64_t ns=0;absolutetime_to_nanoseconds(mach_absolute_time()-gOffStartAbs,&ns);return ns>2000000000ULL;}
extern "C" uint64_t meizu21_off_since_ms(void){if(!meizu21_display_off)return 0;uint64_t ns=0;absolutetime_to_nanoseconds(mach_absolute_time()-gOffStartAbs,&ns);return ns/1000000ULL;}
extern "C" unsigned meizu21_screen_off(void){return __atomic_load_n(&meizu21_display_off,__ATOMIC_ACQUIRE);}
/* D442: ring of 10-minute entries, printed by the serial command "power" */
extern "C" {extern uint32_t meizu21_crash_count;extern char meizu21_crash_last[20];uint64_t meizu21_cpu_idle_mach(int);
 extern uint64_t meizu21_smp_timer_irqs[8],meizu21_smp_ipi_irqs[8];int meizu21_thermal_max_deciC(void);
 extern volatile uint32_t meizu21_gx_samples,meizu21_gx_off,meizu21_ifpc_releases,meizu21_ifpc_fails,meizu21_panel_sleeps,meizu21_panel_asleep;} /* D445 */
struct MzPw{uint32_t gxPct,collapses,gxFails,sleeps,up,dur,off,busy,timerHz,ipiHz,crashes;int32_t bat0,bat1,usb,maxT;char proc[3][14];uint32_t procMs[3];char kt[3][14];uint32_t ktId[3],ktMs[3];};
static MzPw gPw[96];static volatile uint32_t gPwCount;
struct MzPwP{int pid;char name[14];uint64_t last,d;};static MzPwP gPwP[192];static unsigned gPwPN;
struct MzPwK{uint64_t id;char name[14];uint64_t last,d;};static MzPwK gPwK[192];static unsigned gPwKN;
static int meizuPwProc(proc_t p,void *){
 task_t t=proc_task(p);if(!t)return 0;
 task_absolutetime_info_data_t ti;mach_msg_type_number_t c=TASK_ABSOLUTETIME_INFO_COUNT;
 if(task_info(t,TASK_ABSOLUTETIME_INFO,(task_info_t)&ti,&c)!=KERN_SUCCESS)return 0;
 const uint64_t tot=ti.total_user+ti.total_system;const int pid=proc_pid(p);
 for(unsigned i=0;i<gPwPN;i++)if(gPwP[i].pid==pid){gPwP[i].d=tot>gPwP[i].last?tot-gPwP[i].last:0;gPwP[i].last=tot;return 0;}
 unsigned s=gPwPN;if(s<192)++gPwPN;else{for(s=0;s<192 && gPwP[s].d;s++){}if(s==192)return 0;}
 gPwP[s].pid=pid;gPwP[s].last=tot;gPwP[s].d=tot;gPwP[s].name[0]=0;proc_name(pid,gPwP[s].name,sizeof gPwP[s].name);return 0;
}
static void meizuPwKt(uint64_t id,const char *name,uint64_t us,void *){
 if(name && !strncmp(name,"idle",4))return;
 for(unsigned i=0;i<gPwKN;i++)if(gPwK[i].id==id){gPwK[i].d=us>gPwK[i].last?us-gPwK[i].last:0;gPwK[i].last=us;return;}
 if(gPwKN<192){MzPwK &k=gPwK[gPwKN++];k.id=id;k.last=us;k.d=us;strlcpy(k.name,name&&*name?name:"?",sizeof k.name);}
}
static unsigned meizuPwFormat(const MzPw &e,char *out,unsigned cap){
 int n=snprintf(out,cap,"MEIZU POWER gxoff=%u%% collapses=%u gxfails=%u sleeps=%u up=%us dur=%us off=%us bat=%d.%02d>%d.%02d usb=%d busy=%u.%02ucores timer=%u/s ipi=%u/s maxC=%d.%d crashes=%u | %s=%ums %s=%ums %s=%ums | %s#%u=%ums %s#%u=%ums %s#%u=%ums\n",
  e.gxPct,e.collapses,e.gxFails,e.sleeps,e.up,e.dur,e.off,e.bat0/100,e.bat0%100,e.bat1/100,e.bat1%100,e.usb,e.busy/100,e.busy%100,e.timerHz,e.ipiHz,e.maxT/10,e.maxT%10,e.crashes,
  e.proc[0],e.procMs[0],e.proc[1],e.procMs[1],e.proc[2],e.procMs[2],e.kt[0],e.ktId[0],e.ktMs[0],e.kt[1],e.ktId[1],e.ktMs[1],e.kt[2],e.ktId[2],e.ktMs[2]);
 return n<0?0:((unsigned)n<cap?(unsigned)n:cap-1);
}
static void meizuPowerTick(uint64_t now){
 static uint64_t start,prev,offNs,idle0[8],tmr0,ipi0;static uint32_t gxS0,gxO0,rel0,slp0;static uint32_t crash0;static int32_t bat0;static int maxT;
 uint64_t ns=0;
 if(start){absolutetime_to_nanoseconds(now-prev,&ns);if(meizu21_display_off)offNs+=ns;}
 prev=now;
 const int t=meizu21_thermal_max_deciC();if(t>maxT)maxT=t;
 if(!bat0)bat0=meizu21_battery_stats[1];
 if(start){absolutetime_to_nanoseconds(now-start,&ns);if(ns<600000000000ULL)return;}
 uint64_t tmr=0,ipi=0,idle[8];
 for(unsigned c=0;c<8;c++){tmr+=__atomic_load_n(&meizu21_smp_timer_irqs[c],__ATOMIC_RELAXED);ipi+=__atomic_load_n(&meizu21_smp_ipi_irqs[c],__ATOMIC_RELAXED);idle[c]=meizu21_cpu_idle_mach((int)c);}
 for(unsigned i=0;i<gPwPN;i++)gPwP[i].d=0;
 for(unsigned i=0;i<gPwKN;i++)gPwK[i].d=0;
 proc_iterate(1u,meizuPwProc,nullptr,nullptr,nullptr);meizu21_kernel_threads(meizuPwKt,nullptr);
 if(start && ns>=1000000000ULL){
  MzPw e;memset(&e,0,sizeof e);
  uint64_t up=0,off=0;absolutetime_to_nanoseconds(now,&up);off=offNs/1000000000ULL;
  e.up=(uint32_t)(up/1000000000ULL);e.dur=(uint32_t)(ns/1000000000ULL);e.off=(uint32_t)off;
  const uint64_t dt=now-start;
  {const uint32_t s=meizu21_gx_samples-gxS0;e.gxPct=s?(uint32_t)((uint64_t)(meizu21_gx_off-gxO0)*100/s):0;e.collapses=meizu21_ifpc_releases-rel0;e.gxFails=meizu21_ifpc_fails;e.sleeps=meizu21_panel_sleeps-slp0;}
  for(unsigned c=0;c<8;c++){if(idle[c]==UINT64_MAX || idle0[c]==UINT64_MAX || idle[c]<idle0[c])continue;const uint64_t di=idle[c]-idle0[c];if(di<dt)e.busy+=(uint32_t)((dt-di)*100/dt);}
  e.timerHz=(uint32_t)((tmr-tmr0)/e.dur);e.ipiHz=(uint32_t)((ipi-ipi0)/e.dur);
  e.crashes=meizu21_crash_count-crash0;e.bat0=bat0;e.bat1=meizu21_battery_stats[1];e.usb=meizu21_battery_stats[3];e.maxT=maxT;
  for(unsigned k=0;k<3;k++){
   unsigned bp=0,bk=0;uint64_t mp=0,mk=0;
   for(unsigned i=0;i<gPwPN;i++)if(gPwP[i].d>mp){mp=gPwP[i].d;bp=i;}
   for(unsigned i=0;i<gPwKN;i++)if(gPwK[i].d>mk){mk=gPwK[i].d;bk=i;}
   uint64_t pns=0;absolutetime_to_nanoseconds(mp,&pns);
   strlcpy(e.proc[k],mp?gPwP[bp].name:"-",14);e.procMs[k]=(uint32_t)(pns/1000000);if(mp)gPwP[bp].d=0;
   strlcpy(e.kt[k],mk?gPwK[bk].name:"-",14);e.ktId[k]=mk?(uint32_t)(gPwK[bk].id&0xffffff):0;e.ktMs[k]=(uint32_t)(mk/1000);if(mk)gPwK[bk].d=0;
  }
  const uint32_t n=gPwCount;gPw[n%96]=e;__atomic_store_n(&gPwCount,n+1,__ATOMIC_RELEASE);
  char line[480];meizuPwFormat(e,line,sizeof line);IOLog("%s",line);
  if(e.crashes)IOLog("MEIZU POWER last crash: %s\n",meizu21_crash_last);
 }
 gxS0=meizu21_gx_samples;gxO0=meizu21_gx_off;rel0=meizu21_ifpc_releases;slp0=meizu21_panel_sleeps;
 start=now;offNs=0;tmr0=tmr;ipi0=ipi;crash0=meizu21_crash_count;bat0=meizu21_battery_stats[1];maxT=t;
 for(unsigned c=0;c<8;c++)idle0[c]=idle[c];
}
/* row 0: totals; rows 1..: entries, oldest first. 0 past the end. */
extern "C" unsigned meizu21_power_row(unsigned i,char *out,unsigned cap){
 const uint32_t n=__atomic_load_n(&gPwCount,__ATOMIC_ACQUIRE),kept=n<96?n:96;
 if(!i){uint64_t up=0;absolutetime_to_nanoseconds(mach_absolute_time(),&up);
  int r=snprintf(out,cap,"MEIZU POWER D442: %u entries of 10 min, up=%llus bat=%d.%02d crashes-total=%u last=%s\n",kept,(unsigned long long)(up/1000000000ULL),meizu21_battery_stats[1]/100,meizu21_battery_stats[1]%100,meizu21_crash_count,meizu21_crash_count?meizu21_crash_last:"-");
  return r<0?0:((unsigned)r<cap?(unsigned)r:cap-1);}
 if(i>kept)return 0;
 return meizuPwFormat(gPw[(n-kept+i-1)%96],out,cap);
}
static bool meizuOffLong(void){uint64_t ns=0;absolutetime_to_nanoseconds(mach_absolute_time()-gOffStartAbs,&ns);return ns>400000000ULL;}
static uint64_t gStaleSampled,gStaleBad,gInvalRows;static uint32_t gInval=0;static uint32_t gStA[1080];
extern "C" {extern volatile uint64_t native_gop_gpu_offers,native_gop_gpu_completions,native_gop_gpu_failures,native_gop_gpu_abandoned,native_gop_wait_calls,native_gop_wait_timeouts;volatile uint64_t native_gop_frames,native_gop_late;extern volatile uint64_t native_gop_iv[6],native_gop_cyc[4],native_gop_eq2;extern char native_zc_text[4][112];extern volatile uint64_t native_zc_stat[8];const char *meizu_zc_why(void);extern volatile uint64_t native_gop_rej[6],native_gop_ns,native_gop_nsmax,native_gop_inflight_peak,native_gop_full;}
#define MZ_INVAL_ROW(ptr,bytes) do{uintptr_t _a=(uintptr_t)(ptr)&~(uintptr_t)63,_e=(uintptr_t)(ptr)+(bytes);for(;_a<_e;_a+=64)__asm__ volatile("dc civac, %0"::"r"(_a):"memory");__asm__ volatile("dsb sy":::"memory");}while(0)
static uint32_t gVfyA[1080],gVfyB[1080];
static uint32_t *gShadow;static size_t gShadowBytes;static bool gShadowValid;static uint64_t gDiffRows,gDiffSkipped,gDiffSnaps;
static struct MeizuSel {uint32_t n,scalars,bytes;uint64_t s[2];uint8_t b[8];} gSel[5];
static inline int meizuSelSlot(uint32_t selector){
 switch(selector){case 50:return 0;case 55:return 1;case 68:return 2;case 79:return 3;case 84:return 4;default:return -1;}
}
static void meizuRebuild(void);
static void meizuGammaSet(const uint8_t *in){
 if(gGamma.off)return;
 uint32_t v[768];memcpy(v,in+12,sizeof(v));
 ++gGamma.sets;memcpy(gGamma.raw,in,MZ_GAMMA_BYTES);gGamma.have=1;
 memcpy(gGamma.hdr,in,12);
 auto monotone=[&](unsigned channel,bool planar){
  uint32_t last=0;
  for(unsigned i=0;i<256;i++){uint32_t x=v[planar?channel*256+i:3*i+channel];if(x<last)return false;last=x;}
  return true;
 };
 bool planar=monotone(0,true)&&monotone(1,true)&&monotone(2,true);
 bool inter=monotone(0,false)&&monotone(1,false)&&monotone(2,false);
 if(!planar && !inter){++gGamma.bad;gGamma.active=0;meizuRebuild();return;}
 const bool usePlanar=planar;gGamma.fmt=usePlanar?1:2;
 uint32_t maxv=0;
 for(unsigned c=0;c<3;c++){
  uint32_t m=0;for(unsigned i=0;i<256;i++){uint32_t x=v[usePlanar?c*256+i:3*i+c];if(x>m)m=x;}
  gGamma.mx[c]=m;if(m>maxv)maxv=m;
 }
 static const uint32_t scales[]={255,1023,4095,16383,65535,262143,1048575,16777215};
 uint32_t scale=maxv;for(auto s:scales)if(s>=maxv){scale=s;break;}
 if(!scale)scale=255;
 gGamma.scale=scale;
 bool identity=true;
 for(unsigned c=0;c<3;c++){
  for(unsigned i=0;i<256;i++){
   uint32_t x=v[usePlanar?c*256+i:3*i+c];
   uint64_t o=((uint64_t)x*255+scale/2)/scale;if(o>255)o=255;
   gGamma.lut[c][i]=(uint8_t)o;
   int d=(int)o-(int)i;if(d>1 || d<-1)identity=false;
  }
  gGamma.end[c]=gGamma.lut[c][255];
 }
 bool plausible=true;
 for(unsigned c=0;c<3;c++)if(gGamma.lut[c][255]<128 || gGamma.lut[c][128]<48 || gGamma.lut[c][128]>208 || gGamma.lut[c][0]>64)plausible=false;
 if(!plausible){++gGamma.bad;gGamma.active=0;meizuRebuild();return;}
 gGamma.active=identity?0:1;
 meizuRebuild();
}

/* Colour matrix (IOMFB selector 55, 72 bytes: read as 3x3 doubles, else floats). No floating point in the kernel: IEEE values become Q12 integers. */
static struct MeizuMat {uint32_t sets,bad,active,general,kind;int32_t q[9];} gMat;
static uint8_t gFinal[3][256];
static uint32_t gFinalActive;
static bool meizuQ12(uint64_t bits,bool wide,int32_t *out){
 uint32_t sign;int32_t e;uint64_t mant;
 if(wide){sign=(uint32_t)(bits>>63);uint32_t x=(uint32_t)((bits>>52)&0x7ff);if(x==0x7ff)return false;if(!x){*out=0;return true;}e=(int32_t)x-1023;mant=(1ULL<<52)|(bits&((1ULL<<52)-1));e-=52;}
 else{uint32_t b=(uint32_t)bits;sign=b>>31;uint32_t x=(b>>23)&0xff;if(x==0xff)return false;if(!x){*out=0;return true;}e=(int32_t)x-127;mant=(1ULL<<23)|(b&0x7fffff);e-=23;}
 int32_t shift=e+12; /* value*4096 = mant * 2^(e+12) */
 uint64_t v;
 if(shift>=0){if(shift>20)return false;v=mant<<shift;}else{if(-shift>63){*out=0;return true;}v=mant>>(-shift);}
 if(v>(8ULL<<12))return false;
 *out=sign?-(int32_t)v:(int32_t)v;return true;
}
static bool meizuMatrixParse(const uint8_t *in,bool wide,int32_t q[9]){
 for(unsigned i=0;i<9;i++){
  uint64_t bits=0;if(wide)memcpy(&bits,in+8*i,8);else{uint32_t b=0;memcpy(&b,in+4*i,4);bits=b;}
  if(!meizuQ12(bits,wide,&q[i]))return false;
 }
 for(unsigned c=0;c<3;c++){
  int32_t d=q[c*4];if(d<205 || d>8192)return false;            /* diagonal 0.05 .. 2.0 */
  int32_t sum=0;for(unsigned k=0;k<3;k++){int32_t x=q[c*3+k];if(k!=c && (x>2458 || x<-2458))return false;sum+=x;}
  if(sum<819 || sum>14336)return false;                        /* row sum 0.2 .. 3.5 */
 }
 return true;
}
static void meizuRebuild(void){
 const bool gam=gGamma.active!=0,diag=gMat.active && !gMat.general;
 for(unsigned c=0;c<3;c++)for(unsigned i=0;i<256;i++){
  uint32_t base=gam?gGamma.lut[c][i]:i;
  if(diag){base=(uint32_t)(((uint64_t)base*(uint32_t)gMat.q[c*4]+2048)>>12);if(base>255)base=255;}
  gFinal[c][i]=(uint8_t)base;
 }
 gFinalActive=(gam||diag)?1:0;
}
static void meizuMatrixSet(const uint8_t *in){
 if(gGamma.off)return;
 ++gMat.sets;
 int32_t q[9];unsigned kind=0;
 if(meizuMatrixParse(in,true,q))kind=1;else if(meizuMatrixParse(in,false,q))kind=2;
 if(!kind){++gMat.bad;gMat.active=0;meizuRebuild();return;}
 gMat.kind=kind;memcpy(gMat.q,q,sizeof(q));
 bool identity=true,general=false;
 for(unsigned r=0;r<3;r++)for(unsigned c=0;c<3;c++){
  int32_t want=r==c?4096:0,d=q[r*3+c]-want;
  if(d>16 || d<-16)identity=false;
  if(r!=c && (q[r*3+c]>123 || q[r*3+c]<-123))general=true;
 }
 gMat.general=general;gMat.active=identity?0:1;
 meizuRebuild();
}
extern "C" unsigned meizu21_display_row(char *out,unsigned capacity){
 if(!out || !capacity)return 0;
 const uint64_t d=meizu21_off_stat[4]?meizu21_off_stat[4]:1;
 unsigned used=0;
 #define ROW(...) do{if(used+4<capacity){int r=snprintf(out+used,capacity-used,__VA_ARGS__);if(r>0)used+=(unsigned)r<capacity-used?(unsigned)r:capacity-used-1;}}while(0)
 ROW("DISP hz=%u beam=%u nolock=%llu | DIFF rows=%llu skip=%llu\n",gBeam.hz,gBeam.state,(unsigned long long)gBeam.nolock,(unsigned long long)gDiffRows,(unsigned long long)gDiffSkipped);
 ROW("OFF n=%llu last=%llus busy=%u.%02ucores tick=%llu ar=%u/%llu bat=%d>%d\n",
  (unsigned long long)meizu21_off_stat[0],(unsigned long long)(meizu21_off_stat[1]/1000),(unsigned)(meizu21_off_stat[5]/100),(unsigned)(meizu21_off_stat[5]%100),
  (unsigned long long)meizu21_off_stat[7],gArStopped,(unsigned long long)meizu21_off_stat[6],(int)meizu21_off_stat[8],(int)meizu21_off_stat[9]);
 ROW("OFFC %u %u %u %u %u %u %u %u %% per core | %s=%llu %s=%llu %s=%llums\n",
  (unsigned)(meizu21_off_core[0]/(10*d)),(unsigned)(meizu21_off_core[1]/(10*d)),(unsigned)(meizu21_off_core[2]/(10*d)),(unsigned)(meizu21_off_core[3]/(10*d)),
  (unsigned)(meizu21_off_core[4]/(10*d)),(unsigned)(meizu21_off_core[5]/(10*d)),(unsigned)(meizu21_off_core[6]/(10*d)),(unsigned)(meizu21_off_core[7]/(10*d)),
  gOpTop[0],(unsigned long long)gOpTopMs[0],gOpTop[1],(unsigned long long)gOpTopMs[1],gOpTop[2],(unsigned long long)gOpTopMs[2]);
 ROW("OFFK %s#%llu=%llums %s#%llu=%llums %s#%llu=%llums\n",gKtTop[0],(unsigned long long)gKtTopId[0],(unsigned long long)gKtTopMs[0],gKtTop[1],(unsigned long long)gKtTopId[1],(unsigned long long)gKtTopMs[1],gKtTop[2],(unsigned long long)gKtTopId[2],(unsigned long long)gKtTopMs[2]);
 {static uint64_t lastN,lastT;const uint64_t now=mach_absolute_time();uint64_t ns=0;absolutetime_to_nanoseconds(now-lastT,&ns);
  const unsigned fps=(lastT&&ns>200000000ULL)?(unsigned)((gPresents-lastN)*1000000000ULL/ns):0;
  if(!lastT||ns>200000000ULL){lastN=gPresents;lastT=now;}
  ROW("FPS now pres=%u swap=%llu | busiest second pres=%llu swap=%llu | last active pres=%llu swap=%llu\n",fps,(unsigned long long)gSwapRate,(unsigned long long)gPresPeak,(unsigned long long)gSwapPeak,(unsigned long long)gPresLast,(unsigned long long)gSwapLast);
  ROW("FPS waits=%llu blocked=%llu qfull=%llu qpeak=%llu total=%llu\n",(unsigned long long)gWaitN,(unsigned long long)gBlockN,(unsigned long long)gQFull,(unsigned long long)gQPeak,(unsigned long long)gPresents);
  ROW("GOP offers=%llu done=%llu fail=%llu aband=%llu waits=%llu tmo=%llu | frames=%llu late=%llu\nGOPT offer>done mean=%lluus max=%lluus inflight-peak=%llu ringfull=%llu\nGOPR mask=%llu surf=%llu fmt=%llu rect=%llu w/bpr=%llx off/bpe/ew/eh=%llx\n",(unsigned long long)native_gop_gpu_offers,(unsigned long long)native_gop_gpu_completions,(unsigned long long)native_gop_gpu_failures,(unsigned long long)native_gop_gpu_abandoned,(unsigned long long)native_gop_wait_calls,(unsigned long long)native_gop_wait_timeouts,(unsigned long long)native_gop_frames,(unsigned long long)native_gop_late,(unsigned long long)(native_gop_gpu_completions?native_gop_ns/native_gop_gpu_completions/1000:0),(unsigned long long)(native_gop_nsmax/1000),(unsigned long long)native_gop_inflight_peak,(unsigned long long)native_gop_full,(unsigned long long)native_gop_rej[0],(unsigned long long)native_gop_rej[1],(unsigned long long)native_gop_rej[2],(unsigned long long)native_gop_rej[3],(unsigned long long)native_gop_rej[4],(unsigned long long)native_gop_rej[5]);
  {const uint64_t n=native_gop_iv[5],us=native_gop_iv[4];
   ROW("GOPI frame gaps <=10ms %llu | 10-18 %llu | 18-26 %llu | 26-100 %llu | moving fps %llu.%llu\n",(unsigned long long)native_gop_iv[0],(unsigned long long)native_gop_iv[1],
       (unsigned long long)native_gop_iv[2],(unsigned long long)native_gop_iv[3],(unsigned long long)(us?n*1000000/us:0),(unsigned long long)(us?(n*10000000/us)%10:0));
   ROW("GOPC frame cycle: queued>copy start %lluus (n %llu) | copy = GOPT mean | copy done>next frame queued %lluus (n %llu) | early swaps %llu\n",
       (unsigned long long)(native_gop_cyc[1]?native_gop_cyc[0]/native_gop_cyc[1]:0),(unsigned long long)native_gop_cyc[1],
       (unsigned long long)(native_gop_cyc[3]?native_gop_cyc[2]/native_gop_cyc[3]:0),(unsigned long long)native_gop_cyc[3],(unsigned long long)native_gop_eq2);
   ROW("ZC zero-copy: state %llu flips %llu latch-timeouts %llu restores %llu faults %llu surfaces %llu not-flippable %llu\n",
       (unsigned long long)native_zc_stat[6],(unsigned long long)native_zc_stat[0],(unsigned long long)native_zc_stat[1],(unsigned long long)native_zc_stat[2],
       (unsigned long long)native_zc_stat[3],(unsigned long long)native_zc_stat[4],(unsigned long long)native_zc_stat[5]);
   ROW("ZC %.100s\n",meizu_zc_why());
   for(unsigned z=0;z<4;z++)if(native_zc_text[z][0])ROW("%.111s\n",native_zc_text[z]);}}
 ROW("PTR ok=%u push=%uus late=%llu tmo=%llu | VER chk=%llu bad=%llu\n",gPtr.ok,gPtr.pushUs,(unsigned long long)gPtr.late,(unsigned long long)gPtr.timeouts,(unsigned long long)gVerChecked,(unsigned long long)gVerBad);
 #undef ROW
 return used<capacity?used:capacity-1;
}
/* Copy rows to the panel: behind the scan when the line counter works, through the gamma table when one is set. */
static void meizuShadowSnapshot(uintptr_t pixels){
 if(!gShadow || !gShadowBytes)return;
 memcpy(gShadow,(const void*)pixels,gShadowBytes);
 gShadowValid=true;++gDiffSnaps;
}
static void meizuCopyRows(uintptr_t pixels,uint32_t rowBytes,int32_t dx,int32_t dy,uintptr_t srcBase,uint64_t srcStride,
 int32_t sx,int32_t sy,int32_t w,int32_t h,uint64_t scan){
 const bool lut=__atomic_load_n(&gFinalActive,__ATOMIC_RELAXED)!=0;
 const bool general=gMat.active && gMat.general;
 const int32_t *m=gMat.q;
 const bool shadow=gShadowValid && gShadow && w>0 && w<=1080 && (uint64_t)(dy+h)*rowBytes<=gShadowBytes;
 uint32_t tmp[1080];
 for(int32_t y0=0;y0<h;y0+=MZ_CHUNK_ROWS){
  int32_t n=h-y0<MZ_CHUNK_ROWS?h-y0:MZ_CHUNK_ROWS;
  uint64_t began=0;
  if(gPtr.ok)meizuPtrWait(dy+y0+n-1);
  else if(scan){meizuBeamWait(scan,dy+y0+n-1);began=mach_absolute_time();}
  for(int32_t y=y0;y<y0+n;y++){
   uint32_t *d=(uint32_t*)(pixels+(uint64_t)(dy+y)*rowBytes+(uint64_t)dx*4);
   uint32_t *sh=shadow?(uint32_t*)((uintptr_t)gShadow+(uint64_t)(dy+y)*rowBytes+(uint64_t)dx*4):nullptr;
   const uint32_t *src=(const uint32_t*)(srcBase+(uint64_t)(sy+y)*srcStride+(uint64_t)sx*4);
   if(w>0 && w<=1080){
    if((((dy+y)&15)==8)){
     /* staleness probe: cached read of the source row versus a read after invalidating its lines (rows of this phase are never invalidated otherwise) */
     memcpy(gStA,src,(size_t)w*4);MZ_INVAL_ROW(src,(size_t)w*4);++gStaleSampled;
     if(memcmp(gStA,src,(size_t)w*4))++gStaleBad;
    }else if(gInval){MZ_INVAL_ROW(src,(size_t)w*4);++gInvalRows;}
   }
   if(lut || general){
    if(w<=1080){
     for(int32_t x=0;x<w;x++){
      uint32_t p=src[x],r=(p>>16)&255,g=(p>>8)&255,b=p&255;
      if(lut){r=gFinal[0][r];g=gFinal[1][g];b=gFinal[2][b];}
      if(general){
       int32_t nr=(m[0]*(int32_t)r+m[1]*(int32_t)g+m[2]*(int32_t)b+2048)>>12;
       int32_t ng=(m[3]*(int32_t)r+m[4]*(int32_t)g+m[5]*(int32_t)b+2048)>>12;
       int32_t nb=(m[6]*(int32_t)r+m[7]*(int32_t)g+m[8]*(int32_t)b+2048)>>12;
       r=nr<0?0:nr>255?255:(uint32_t)nr;g=ng<0?0:ng>255?255:(uint32_t)ng;b=nb<0?0:nb>255?255:(uint32_t)nb;
      }
      tmp[x]=(p&0xff000000u)|(r<<16)|(g<<8)|b;
     }
     src=tmp;
    }
   }
   if(sh){
    if(!memcmp(sh,src,(size_t)w*4)){++gDiffSkipped;continue;}
    memcpy(sh,src,(size_t)w*4);++gDiffRows;
   }
   if(!lut && !general && w<=1080 && ((dy+y)&127)==0){
    /* every 128th row: the source row read once, written, read back from the panel memory, and the source read again */
    memcpy(gVfyA,src,(size_t)w*4);memcpy(d,gVfyA,(size_t)w*4);__asm__ volatile("dsb sy":::"memory");
    memcpy(gVfyB,d,(size_t)w*4);++gVfySampled;
    if(memcmp(gVfyA,gVfyB,(size_t)w*4))++gVfyPanelBad;
    if(memcmp(gVfyA,src,(size_t)w*4))++gVfySrcChanged;
   }else memcpy(d,src,(size_t)w*4);
  }
  if(!lut && !general && w<=1080 && (++gVerTick&7)==0){
   /* every 8th chunk: a quarter of its rows (skipped ones included) are read back from the panel memory and compared with the source; a mismatch is rewritten */
   for(int32_t y=y0;y<y0+n;y++){
    if(((dy+y)&3)!=1 || (dy+y)<48)continue; /* rows under the FPS overlay differ from the source on purpose */
    uint32_t *d=(uint32_t*)(pixels+(uint64_t)(dy+y)*rowBytes+(uint64_t)dx*4);
    const uint32_t *src=(const uint32_t*)(srcBase+(uint64_t)(sy+y)*srcStride+(uint64_t)sx*4);
    memcpy(gVfyB,d,(size_t)w*4);++gVerChecked;
    if(memcmp(gVfyB,src,(size_t)w*4)){
     ++gVerBad;if(gVerFirstRow==0xffffffffu)gVerFirstRow=(uint32_t)(dy+y);
     if(gVerHeal){memcpy(d,src,(size_t)w*4);if(shadow)memcpy((uint32_t*)((uintptr_t)gShadow+(uint64_t)(dy+y)*rowBytes+(uint64_t)dx*4),src,(size_t)w*4);}
    }
   }
  }
  if(scan && !gPtr.ok)meizuBeamChunkDone(scan,dy+y0,dy+y0+n-1,began);
 }
}
