// SPDX-License-Identifier: BSD-2-Clause-Patent
// ICS RT6010 haptic driver (Meizu 21: i2c 0x5f on QUP1 SE6, reset/enable GPIO6, irq GPIO14 unused).
// The I2C bus is bit-banged on the TLMM pins (SDA GPIO56, SCL GPIO57) like the touch SPI, no GENI/DMA involved.
// The register sequence was read from the stock Android module's register accesses (init, RTP stream); no vendor code is copied.
// The waveform and chip configuration come from the phone's own firmware files (MeizuHapticData.h, generated, not published).
#include "MeizuHapticData.h"
static struct {
  uintptr_t pin[3];OSSharedPtr<IOMemoryMap> map[3];uint32_t orig[3],origIo[3],run[3];
  unsigned stage,err,chipId,efuse,efs,irq,plays,fails,nacks,request,busy,started,boot,stopReq,reqs,plug,dbg;
  uint8_t last[8];
} hp;
static int hpWaitChannel;
static const unsigned hpGpio[3]={6,56,57};
enum {HP_EN=0,HP_SDA=1,HP_SCL=2};
static uint32_t hpRd(uintptr_t b,unsigned o){uint32_t v=*(volatile uint32_t*)(b+o);__asm__ volatile("dmb oshld":::"memory");return v;}
static void hpWr(uintptr_t b,unsigned o,uint32_t v){*(volatile uint32_t*)(b+o)=v;__asm__ volatile("dsb osh":::"memory");}
static void hpWait(unsigned ms){uint64_t d;clock_interval_to_deadline(ms,NSEC_PER_MSEC,&d);(void)assert_wait_deadline(&hpWaitChannel,THREAD_UNINT,d);thread_block(THREAD_CONTINUE_NULL);}
static void hpLow(unsigned i){hpWr(hp.pin[i],4,hpRd(hp.pin[i],4)&~2u);hpWr(hp.pin[i],0,hp.run[i]|(1u<<9));}
static void hpRelease(unsigned i){hpWr(hp.pin[i],0,hp.run[i]&~(1u<<9));}
static unsigned hpSample(unsigned i){return hpRd(hp.pin[i],4)&1;}
static inline void hpDelay(void){IODelay(3);}
static void hpSclHigh(void){hpRelease(HP_SCL);for(unsigned n=0;n<100 && !hpSample(HP_SCL);n++)IODelay(1);}
static void hpStart(void){hpRelease(HP_SDA);hpSclHigh();hpDelay();hpLow(HP_SDA);hpDelay();hpLow(HP_SCL);hpDelay();}
static void hpStop(void){hpLow(HP_SDA);hpDelay();hpSclHigh();hpDelay();hpRelease(HP_SDA);hpDelay();}
static bool hpByte(uint8_t b){
  for(unsigned i=0;i<8;i++){if(b&0x80)hpRelease(HP_SDA);else hpLow(HP_SDA);b=(uint8_t)(b<<1);hpDelay();hpSclHigh();hpDelay();hpLow(HP_SCL);}
  hpRelease(HP_SDA);hpDelay();hpSclHigh();hpDelay();bool ack=!hpSample(HP_SDA);hpLow(HP_SCL);hpDelay();return ack;
}
static uint8_t hpRecv(bool ack){
  uint8_t v=0;hpRelease(HP_SDA);
  for(unsigned i=0;i<8;i++){hpDelay();hpSclHigh();hpDelay();v=(uint8_t)((v<<1)|hpSample(HP_SDA));hpLow(HP_SCL);}
  if(ack)hpLow(HP_SDA);else hpRelease(HP_SDA);
  hpDelay();hpSclHigh();hpDelay();hpLow(HP_SCL);hpRelease(HP_SDA);return v;
}
#define HP_ADDR 0x5f
static int hpWriteBulk(uint8_t reg,const uint8_t *d,unsigned n){
  hpStart();
  if(!hpByte((HP_ADDR<<1)|0) || !hpByte(reg)){hpStop();++hp.nacks;return -1;}
  for(unsigned i=0;i<n;i++)if(!hpByte(d[i])){hpStop();++hp.nacks;return -2;}
  hpStop();return 0;
}
static int hpW(uint8_t reg,uint8_t v){return hpWriteBulk(reg,&v,1);}
static int hpR(uint8_t reg,uint8_t *v){
  hpStart();
  if(!hpByte((HP_ADDR<<1)|0) || !hpByte(reg)){hpStop();++hp.nacks;return -1;}
  hpStart();
  if(!hpByte((HP_ADDR<<1)|1)){hpStop();++hp.nacks;return -2;}
  *v=hpRecv(false);hpStop();return 0;
}
#define HPCHK(x) do{int e_=(x);if(e_){hp.err=(unsigned)(-e_)+__LINE__*16;return e_;}}while(0)
static int hpRam(unsigned addr,const uint8_t *d,unsigned n){
  if(addr+n>0x600)return -9;
  HPCHK(hpW(9,(uint8_t)(addr>>8)));HPCHK(hpW(8,(uint8_t)addr));
  for(unsigned i=0;i<n;i+=64){unsigned c=n-i<64?n-i:64;HPCHK(hpWriteBulk(0x0a,d+i,c));}
  return 0;
}
static unsigned hpDword(const unsigned char *p,unsigned off){return p[off]|(unsigned)p[off+1]<<8|(unsigned)p[off+2]<<16|(unsigned)p[off+3]<<24;}
/* Chip bring-up. Registers: 0 id, 0x02/0x28/0x29 setup, 0x67..0x69 efuse window, 0x5e..0x60 trim, 0x07 stream fifo, 0x08/0x09/0x0a ram window,
 * 0x11 play mode, 0x12 go, 0x20 gain, 0x57 boost voltage. The numbers follow the stock driver's rt6010 init for this config file. */
static int hpChipInit(void){
  const unsigned char *c=kHapticConfig;uint8_t v=0;
  HPCHK(hpR(0,&v));hp.chipId=v;if(v!=c[0]){hp.err=900+v;return -20;}
  HPCHK(hpW(0x28,3));HPCHK(hpW(0x29,0x1f));HPCHK(hpW(2,1));
  uint32_t E=0;
  for(unsigned i=0;i<4;i++){
    HPCHK(hpW(0x68,(uint8_t)i));HPCHK(hpW(0x69,2));
    for(unsigned n=0;n<100;n++){IODelay(20);HPCHK(hpR(0x69,&v));if(!(v&2))break;}
    HPCHK(hpR(0x67,&v));E|=(uint32_t)v<<(8*i);
  }
  hp.efuse=E;hp.efs=E>>30;
  HPCHK(hpR(0x5e,&v));HPCHK(hpW(0x5e,(uint8_t)((v&0x4f)|((E>>2)&0x80)|((E>>4)&0x10))));
  HPCHK(hpW(0x5f,(uint8_t)(((E>>4)&0xf)|((E&0xf)<<4))));
  HPCHK(hpW(0x60,(uint8_t)(((E>>10)&0xff)^0x80)));
  HPCHK(hpW(0x51,3));HPCHK(hpW(0x51,1));HPCHK(hpW(0x55,1));HPCHK(hpW(0x56,5));HPCHK(hpW(0x57,0xa));
  if(hp.efs==1){HPCHK(hpW(0x2a,0xf));HPCHK(hpW(0x50,0));HPCHK(hpW(0x58,0x50));}
  else{HPCHK(hpW(0x2a,0xb));HPCHK(hpW(0x50,6));HPCHK(hpW(0x58,0x58));}
  HPCHK(hpW(0x59,0x1c));HPCHK(hpW(0x5a,0x2c));HPCHK(hpW(0x5b,3));HPCHK(hpW(0x5d,0x1c));
  HPCHK(hpW(7,8));
  HPCHK(hpW(0x1f,c[0x11]));HPCHK(hpW(0x1e,c[0x10]));
  HPCHK(hpW(0x1d,c[0x15]));HPCHK(hpW(0x1c,c[0x14]));
  HPCHK(hpW(0x0d,c[0x19]));HPCHK(hpW(0x0c,c[0x18]));
  HPCHK(hpW(0x0f,c[0x1d]));HPCHK(hpW(0x0e,c[0x1c]));
  HPCHK(hpR(0x57,&v));HPCHK(hpW(0x57,(uint8_t)((v&0xf0)|(c[0x28]&0xf))));
  HPCHK(hpW(0x20,c[0x24]));
  HPCHK(hpW(0x2e,(uint8_t)((hpDword(c,0xc)>>8)&0x3f)));HPCHK(hpW(0x2d,c[0xc]));
  HPCHK(hpRam(hpDword(c,0x14),c+0x30,hpDword(c,0x2c)));
  /* clear protection flags (reads 0x26/0x27, pulses bit 1 of 0x51) */
  HPCHK(hpR(0x26,&v));HPCHK(hpR(0x27,&v));HPCHK(hpR(0x51,&v));HPCHK(hpW(0x51,v|2));HPCHK(hpR(0x51,&v));HPCHK(hpW(0x51,v&0xfd));
  return 0;
}
/* Real-time-playback stream: the firmware effect files are signed 8-bit samples written to the stream fifo (reg 0x0b). */
static int hpPlay(const unsigned char *d,unsigned n){
  uint8_t v=0;
  HPCHK(hpW(0x12,0));HPCHK(hpW(7,1));HPCHK(hpW(0x11,2));
  unsigned first=n<0x100?n:0x100,off=0; /* a shorter preload: the bit-banged bus took about 25 ms to write 0x280 bytes before the motor started */
  for(unsigned i=0;i<first;i+=64){unsigned c=first-i<64?first-i:64;HPCHK(hpWriteBulk(0x0b,d+i,c));}
  off=first;
  HPCHK(hpW(0x12,1));
  uint64_t deadline;clock_interval_to_deadline(2500,NSEC_PER_MSEC,&deadline);
  for(;;){
    HPCHK(hpR(5,&v));hp.irq=v;
    if(__atomic_exchange_n(&hp.stopReq,0u,__ATOMIC_ACQ_REL)){(void)hpW(0x12,0);return 0;}
    if(v&1){hp.err=700+v;(void)hpW(0x12,0);return -30;}
    if(off<n && (v&4)){unsigned c=n-off<0x100?n-off:0x100;for(unsigned i=0;i<c;i+=64){unsigned k=c-i<64?c-i:64;HPCHK(hpWriteBulk(0x0b,d+off+i,k));}off+=c;continue;}
    if(off>=n && (v&8))break;
    if(mach_absolute_time()>=deadline){hp.err=800;hp.dbg=(off&0xffff)|((unsigned)v<<16);(void)hpW(0x12,0);return -31;}
    hpWait(1);
  }
  (void)hpW(0x12,0);
  return 0;
}
static int hpSetup(void){
  for(unsigned i=0;i<3;i++){
    hp.pin[i]=mapPhys(0xf100000+hpGpio[i]*0x1000,0x1000,hp.map[i]);if(!hp.pin[i])return 1;
    hp.orig[i]=hpRd(hp.pin[i],0);hp.origIo[i]=hpRd(hp.pin[i],4);
    if(hp.orig[i]==0xffffffffu || !gg_pin_owned(hp.orig[i]))return 2;
  }
  hp.run[HP_EN]=(hp.orig[HP_EN]&~0x3ffu)|(2u<<6)|(1u<<9);
  hp.run[HP_SDA]=(hp.orig[HP_SDA]&~0x3ffu)|(2u<<6)|3u;
  hp.run[HP_SCL]=(hp.orig[HP_SCL]&~0x3ffu)|(2u<<6)|3u;
  hpWr(hp.pin[HP_EN],4,hpRd(hp.pin[HP_EN],4)&~2u);hpWr(hp.pin[HP_EN],0,hp.run[HP_EN]);
  hpWait(3);
  hpWr(hp.pin[HP_EN],4,hpRd(hp.pin[HP_EN],4)|2u);
  hpWait(5);
  hpRelease(HP_SDA);hpRelease(HP_SCL);hpWait(1);
  return 0;
}
static unsigned hpGain=100,hpFx=0,hpVar=0,hpLevel=10; /* D108: Android's tap (fx 0) by default; hpLevel 1..10 from iOS */ /* variant 4 (very short and sharp, two 10-sample half cycles) chosen on the phone */
static void hpThread(void*,wait_result_t){
  hp.stage=1;int e=hpSetup();if(e){hp.err=e;hp.stage=90;goto done;}
  hp.stage=2;e=hpChipInit();if(e){hp.stage=91;IOLog("MEIZU21 HAPTIC: init failed stage=%u err=%u id=%x nacks=%u\n",hp.stage,hp.err,hp.chipId,hp.nacks);}
  else{hp.stage=3;IOLog("MEIZU21 HAPTIC: RT6010 ready id=%x efuse=%x efs=%u\n",hp.chipId,hp.efuse,hp.efs);
    if(hp.boot){e=hpPlay(kHapticShort,sizeof kHapticShort);if(e){++hp.fails;}else ++hp.plays;}
  }
  while(hp.stage==3){
    unsigned r=__atomic_exchange_n(&hp.request,0u,__ATOMIC_ACQ_REL);
    if(r){
      hp.busy=1;
      if(r==2)e=hpPlay(kHapticLong,sizeof kHapticLong);
      else{
        /* the tap (keyboard clicks, UI feedback): the stock effect is a 3-cycle resonant thud ("muffled"). fx 1..3 are short synthesized pulses
         * (a push and an opposite brake, so the motor stops at once); fx 0 keeps the stock effect, scaled by hpGain percent. */
        static unsigned char tap[220];unsigned n=0;
        /* half-sine of len samples (integer Bhaskara approximation), amp 0..127, positive or opposite polarity */
        auto half=[&](unsigned len,unsigned amp,bool neg){
          for(unsigned k=0;k<len;k++){int v=(int)(amp*16u*k*(len-k)/(5u*len*len-4u*k*(len-k)));v=v*(int)hpGain/100;tap[n++]=(unsigned char)(signed char)(neg?-v:v);}
        };
        unsigned var=hpFx;
        if(hpFx==9)var=(hp.plays/8)%5;      /* test mode: every 8 taps the next variant */
        hpVar=var;
        if(var==0){static unsigned char scaled[sizeof kHapticShort];
          /* strength: level 1 = 35 %, level 10 = 100 % of the stock amplitude (below about a third the motor barely moves) */
          const int pct=(int)hpGain*(35+(int)(hpLevel>10?10:hpLevel)*65/10)/100;
          for(unsigned i=0;i<sizeof kHapticShort;i++){int v=(int)(signed char)kHapticShort[i]*pct/100;if(v>127)v=127;if(v<-127)v=-127;scaled[i]=(unsigned char)(signed char)v;}
          e=hpPlay(scaled,sizeof scaled);}
        else{
          /* sample rate about 8 kHz, motor resonance about 175 Hz (a 46-sample period): 1 = one resonant cycle, 2 = shorter and higher,
           * 3 = one cycle and a half, 4 = very short and sharp */
          if(var==1){half(23,127,false);half(23,115,true);}
          else if(var==2){half(16,127,false);half(16,110,true);}
          else if(var==3){half(23,127,false);half(23,127,true);half(12,80,false);}
          else{half(10,127,false);half(10,127,true);}
          for(unsigned k=0;k<4;k++)tap[n++]=0;
          e=hpPlay(tap,n);
        }
      }
      if(e)++hp.fails;else ++hp.plays;
      hp.busy=0;
    }else hpWait(15);
  }
  done:
  thread_terminate(current_thread());
}
extern "C" void meizu21_haptic_play(unsigned effect){__atomic_store_n(&hp.request,effect?2u:1u,__ATOMIC_RELEASE);thread_wakeup((event_t)&hpWaitChannel);}
extern "C" void meizu21_haptic_request(unsigned code){
  __atomic_add_fetch(&hp.reqs,1u,__ATOMIC_RELAXED);
  if(code==100){hp.plug=1;return;}
  if(code==3){__atomic_store_n(&hp.stopReq,1u,__ATOMIC_RELEASE);return;}
  if(code>=11 && code<=20){hpLevel=code-10;__atomic_store_n(&hp.request,1u,__ATOMIC_RELEASE);thread_wakeup((event_t)&hpWaitChannel);return;}
  if(code==1 || code==2){if(code==1)hpLevel=10;__atomic_store_n(&hp.request,code,__ATOMIC_RELEASE);thread_wakeup((event_t)&hpWaitChannel);}
}
extern "C" unsigned meizu21_haptic_row(char *out,unsigned cap){
  if(!out || !cap)return 0;
  int n=snprintf(out,cap,"HAP st=%u err=%u plays=%u fail=%u fx=%u/%u lvl=%u reqs=%u\n",hp.stage,hp.err,hp.plays,hp.fails,hpFx,hpVar,hpLevel,hp.reqs);
  if(n<0)return 0;return (unsigned)n<cap?(unsigned)n:cap-1;
}
static void meizu21HapticStart(void){
  int mode=0;PE_parse_boot_argn("meizu21_haptic",&mode,sizeof(mode));
  if(mode<1 || __atomic_exchange_n(&hp.started,1u,__ATOMIC_ACQ_REL))return;
  hp.boot=mode==1;
  {int g=50;if(PE_parse_boot_argn("meizu21_haptic_gain",&g,sizeof(g)) && g>=10 && g<=100)hpGain=(unsigned)g;}
  {int f=1;if(PE_parse_boot_argn("meizu21_haptic_fx",&f,sizeof(f)) && f>=0 && f<=9)hpFx=(unsigned)f;}
  thread_t t=THREAD_NULL;if(kernel_thread_start(hpThread,nullptr,&t)==KERN_SUCCESS)thread_deallocate(t);
}
