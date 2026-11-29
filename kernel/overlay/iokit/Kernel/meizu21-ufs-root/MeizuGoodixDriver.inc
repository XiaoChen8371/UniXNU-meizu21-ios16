extern "C" unsigned meizu21_screen_off(void); /* D442 */
/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Native Meizu Berlin-D adapter; GPIO ownership/idle preparation derived from
 * lonzzi/UniXNU-houji 99beb109d66d24d3a1780901cb8958ec3fb24b06.
 * Native IOHID event delivery, no user-space event injection daemon.
 * UEFI must retain ldob9=2960mV, ldob12=1800mV and SPI clock votes.
 */
#include <kern/sched_prim.h>
#include "Meizu21TouchGpio.h"
#include "MeizuGoodix.h"
extern "C" void sweet_hid_touch(int,int,int,int);
static struct {
  uintptr_t pin[6],gpi;
  OSSharedPtr<IOMemoryMap> maps[6],gpiMap;
  uint32_t cfg[6],io[6];
  bool changed,started;
  unsigned stage,error,frames,events,irqPolls,workerPhase,loops,irqLevel;
} ht;
static struct mg_touch meizuGoodix;
static int htWaitChannel;
static uint32_t htRead(uintptr_t base,unsigned off) {
  uint32_t v=*(volatile uint32_t *)(base+off);
  __asm__ volatile("dmb oshld" ::: "memory");return v;
}
static void htPinWrite(unsigned index,unsigned offset,uint32_t value) {
  if(index>=6 || (offset!=0 && offset!=4))panic("MEIZU21 touch write boundary");
  *(volatile uint32_t *)(ht.pin[index]+offset)=value;
  __asm__ volatile("dsb osh" ::: "memory");
}
static void htWait(unsigned ms) {
  uint64_t deadline;clock_interval_to_deadline(ms,NSEC_PER_MSEC,&deadline);
  (void)assert_wait_deadline(&htWaitChannel,THREAD_UNINT,deadline);
  thread_block(THREAD_CONTINUE_NULL);
}
static void htWaitUs(unsigned us) {
  uint64_t deadline;clock_interval_to_deadline(us,NSEC_PER_USEC,&deadline);
  (void)assert_wait_deadline(&htWaitChannel,THREAD_UNINT,deadline);
  thread_block(THREAD_CONTINUE_NULL);
}
static void htSet(unsigned pin,unsigned high) {
  // Only the four board-confirmed outputs are ever driven.
  if(pin!=1 && pin!=2 && pin!=3 && pin!=4)panic("MEIZU21 touch output boundary");
  htPinWrite(pin,4,(htRead(ht.pin[pin],4)&~2u)|(high?2u:0));
}
static unsigned htSample(void) {return htRead(ht.pin[0],4)&1;}
static void htPause(void) {IODelay(1);}
static const struct gg_bus htGpioBus={htSet,htSample,htPause};
static void htStage(unsigned stage) {
  __atomic_store_n(&ht.stage,stage,__ATOMIC_RELEASE);
  IOLog("MEIZU GOODIX: stage=%u\n",stage);
}
static void htRestore(void) {
  if(!ht.changed)return;
  htSet(3,1);htSet(2,0);
  for(unsigned i=0;i<6;i++) {htPinWrite(i,4,ht.io[i]);htPinWrite(i,0,ht.cfg[i]);}
  ht.changed=false;
}
static int htPrepare(void) {
  if(!gTouchProbeEnabled || gTouchProbe.result!=0)return 20;
  if(((gTouchProbe.firmware>>8)&255)!=1 || (gTouchProbe.status&0x1001) ||
      (gTouchProbe.dma_interface&3) || (gTouchProbe.tx_fifo&0xfffffff) ||
      (gTouchProbe.rx_fifo&0x1ffffff))return 21;
  ht.gpi=mapPhys(0xa00000,0x60000,ht.gpiMap);if(!ht.gpi)return 22;
  IOLog("MEIZU GOODIX: checking AP GPI ownership\n");
  // Live DT explicitly assigns dynamic GPI instances 2/3 to the AP.
  for(unsigned n=2;n<=3;n++)for(unsigned channel=0;channel<2;channel++) {
    unsigned off=0x10000+0x4000*n+0x80*channel;
    uint32_t cfg=htRead(ht.gpi,off),scratch=htRead(ht.gpi,off+0x60);
    unsigned state=(cfg>>20)&15;
    IOLog("MEIZU GOODIX: GPI%u ch%u cfg=%x scratch=%x\n",n,channel,cfg,scratch);
    if(cfg==0xffffffffu || scratch==0xffffffffu)return 23;
    if((scratch&15)==4 && state!=0 && state!=1 && state!=3)return 24;
  }
  for(unsigned i=0;i<6;i++) {
    ht.pin[i]=mapPhys(0xf100000+ht_gpio[i]*0x1000,0x1000,ht.maps[i]);
    if(!ht.pin[i])return 25;
    ht.cfg[i]=htRead(ht.pin[i],0);ht.io[i]=htRead(ht.pin[i],4);
    if(ht.cfg[i]==0xffffffffu || !gg_pin_owned(ht.cfg[i]))return 26;
  }
  htStage(2);ht.changed=true;
  htSet(1,1);htSet(2,0);htSet(3,1);htSet(4,1);
  for(unsigned i=0;i<6;i++) {
    bool output=i!=0 && i!=5;
    uint32_t cfg=(ht.cfg[i]&~0x3ffu)|(i<4?2u<<6:0)|(output?1u<<9:0);
    htPinWrite(i,0,cfg);
    if(htRead(ht.pin[i],0)!=cfg)return 27;
  }
  htWait(50);htSet(4,0);htWait(10);htSet(4,1);htWait(200);
  return 0;
}

static int meizuSpi(void *,const uint8_t *tx,uint8_t *rx,unsigned bytes) {
  return gg_transfer(&htGpioBus,tx,rx,bytes);
}
static void meizuEvent(void *,const struct mg_event *e) {
  if(meizuGoodix.events<8 || e->down!=!!(meizuGoodix.active&(1u<<e->id)))
    IOLog("MEIZU GOODIX: finger=%u down=%u x=%u y=%u\n",e->id,e->down,e->x,e->y);
  sweet_hid_touch(e->id,e->down,e->x,e->y);
}
static void htBadFrame(int error) {
  const uint8_t *p=meizuGoodix.last_frame;
  IOLog("MEIZU GOODIX: reject=%d bad=%u head=%02x %02x %02x %02x %02x %02x %02x %02x point=%02x %02x %02x %02x %02x %02x %02x %02x raw=%u,%u irq=%u\n",
    error,meizuGoodix.bad,p[0],p[1],p[2],p[3],p[4],p[5],p[6],p[7],
    p[8],p[9],p[10],p[11],p[12],p[13],p[14],p[15],mg_u16(p+10),mg_u16(p+12),ht.irqLevel);
}
static int htRun(void) {
  htStage(1);int error=htPrepare();if(error)return error;
  meizuGoodix.bus={nullptr,meizuSpi,meizuEvent};
  htStage(3);error=mg_probe(&meizuGoodix);
  IOLog("MEIZU GOODIX: D400 idle poll 24 ms\n");
  IOLog("MEIZU GOODIX: probe=%d report=%x command=%x panel=1080x2340\n",error,meizuGoodix.report_address,meizuGoodix.command_address);
  IOLog("MEIZU GOODIX: touch-fix=2 sensor=%ux%u header=%u point=%u\n",
    meizuGoodix.max_x,meizuGoodix.max_y,meizuGoodix.head_len,meizuGoodix.point_len);
  IOLog("MEIZU GOODIX: raw-range=%ux%u scale=10 (Meizu OEM)\n",
    meizuGoodix.max_x*MG_COORDINATE_SCALE,meizuGoodix.max_y*MG_COORDINATE_SCALE);
  if(error)return 100+error;
  htStage(4);
  IOLog("MEIZU: touch ready\n");

  unsigned failures=0;
  for(;;) {
    {static unsigned lastFrames=0,quiet=0;
     if(meizuGoodix.frames!=lastFrames){lastFrames=meizuGoodix.frames;quiet=0;}
     if(meizuGoodix.active && quiet<5000){++quiet;htWaitUs(1000);   /* D404: sleep, not a 400 us busy wait, while a finger is down (it held about a quarter of a core) */}else htWaitUs(!meizuGoodix.active && meizu21_screen_off()?25000:6000);}
    ht.loops++;ht.irqLevel=htRead(ht.pin[5],4)&1;
    if(!ht.irqLevel)ht.irqPolls++;
    /* D400: with no finger down and the interrupt line high the status byte is read every fourth wake only (24 ms): reading it every 6 ms over
     * bit-banged GPIO held about 7 % of a core all the time. A low line or a finger down is read at once, as before. */
    {static unsigned skipped=0;
     if(!meizuGoodix.active && ht.irqLevel && ++skipped<4)continue;
     skipped=0;}
    error=mg_poll(&meizuGoodix);
    if(error) {
      if(meizuGoodix.bad<=3 || error!=(int)meizuGoodix.last_error)htBadFrame(error);
      meizuGoodix.last_error=(unsigned)error;
      // A rejected report is not a failed bus. Continue polling after ACK.
      if(error==MG_BUS_READ || error==MG_BUS_ACK){if(++failures==16)return 200+error;}
      else failures=0;
    }else failures=0;
  }
}
static void htThread(void *,wait_result_t) {
  htWait(1000);touchProbeOnce();int error=htRun();ht.error=unsigned(error);ht.workerPhase=7;
  for(unsigned i=0;i<MG_CONTACTS;i++)if(meizuGoodix.active&(1u<<i))
    sweet_hid_touch(i,0,meizuGoodix.x[i],meizuGoodix.y[i]);
  htRestore();IOLog("MEIZU GOODIX: stopped=%d; GUI continues\n",error);
  thread_terminate(current_thread());
}
extern "C" void meizu_goodix_start(void) {
  int enabled=0;PE_parse_boot_argn("meizu_goodix",&enabled,sizeof(enabled));
  if(enabled!=1 || ht.started)return;ht.started=true;
  thread_t thread;kern_return_t kr=kernel_thread_start(htThread,nullptr,&thread);
  if(kr==KERN_SUCCESS)thread_deallocate(thread);else ht.error=unsigned(kr);
}
extern "C" void meizu_goodix_report(void) {
  if(ht.started)IOLog("MEIZU GOODIX: stage=%u error=%u frames=%u events=%u bad=%u polls=%u\n",
    ht.stage,ht.error,meizuGoodix.frames,meizuGoodix.events,meizuGoodix.bad,ht.loops);
}

extern "C" unsigned meizu21_touch_row(char *out,unsigned capacity) {
  if(!out || !capacity)return 0;
  int n=snprintf(out,capacity,"TCH st=%u fr=%u ev=%u bad=%u polls=%u loops=%u poll=1ms sleep while touching D404\n",ht.stage,meizuGoodix.frames,meizuGoodix.events,meizuGoodix.bad,ht.irqPolls,ht.loops);
  if(n<0)return 0;return (unsigned)n<capacity?(unsigned)n:capacity-1;
}
