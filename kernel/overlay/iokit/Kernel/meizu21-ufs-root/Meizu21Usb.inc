extern "C" unsigned meizu21_screen_off(void); /* D442 */
#include <stdarg.h>
extern "C" int sync_internal(void);   /* D432 */
extern "C" unsigned meizu21_wifi_cmd(const char *cmd, char *out, unsigned cap, int allowExport);
// SPDX-License-Identifier: BSD-2-Clause-Patent
// USB log serial port for the Meizu 21 (boot argument meizu21_usb=1). A polled USB 2.0 high-speed CDC-ACM device on the Synopsys DWC3 core at
// 0xa600000 (device mode, the bootloader left it powered, clocked and in device mode, stopped). The host (Windows 10+, Linux, macOS) sees a
// serial port and reads the kernel log and the diagnostic pages from it. Register facts: the DWC3 programming model (public Synopsys databook
// behaviour as documented by the Linux dwc3 driver); this code is written fresh for this kernel. No interrupts: a kernel thread polls the event buffer.
// A failure anywhere only ends the USB thread; nothing else depends on it.
extern "C" unsigned meizu_metal_snapshot(char *out,unsigned capacity,unsigned page);
extern "C" unsigned meizu_diag_page_text(char *out,unsigned cap,unsigned page);   /* D138: pages 1-5 as on the screen */
namespace {
enum {U_GCTL=0xc110,U_GSNPSID=0xc120,U_GHWP0=0xc140,U_GUSB2=0xc200,U_GEVADRLO=0xc400,U_GEVADRHI=0xc404,U_GEVSIZ=0xc408,U_GEVCNT=0xc40c,
      U_DCFG=0xc700,U_DCTL=0xc704,U_DEVTEN=0xc708,U_DSTS=0xc70c,U_DALEPENA=0xc720,U_DEP=0xc800};
enum {EP0O=0,EP0I=1,EPBO=2,EPBI=3,EPNI=5};
enum {BASE_EVT=0x0000,BASE_TRB=0x1000,BASE_SETUP=0x1100,BASE_CTL=0x1200,BASE_TX=0x2000,BASE_RX=0x3000,DMA_BYTES=0x4000,EVT_BYTES=4096,TX_CHUNK=4096};
enum {ST_SETUP=0,ST_DATA=1,ST_STATUS=2};
struct Trb {volatile uint32_t bpl,bph,size,ctrl;};
static struct {
  uintptr_t base,qs;OSSharedPtr<IOMemoryMap> map,qmap;IOBufferMemoryDescriptor *dma;uint8_t *v;uint64_t p;
  unsigned arg,stage,err,evPos,ep0State,nextEvent,threeStage,expectIn,configured,bulkBusy,speed,addr,started[8],rsc[8],dtr,haveSetup,pendingOut;
  uint32_t reqType,req,wValue,wIndex,wLength,dsts0,dctl0,gctl0,hs0,smmuOk,cmdErr[4],fifo[3];
  uint64_t events,resets,conns,setups,txBytes,txChunks,ctrlOut;
  const char *smmu;
} us;
static char usbRing[131072];
static volatile unsigned usbWr,usbRd;
static int usbMsgRd=-1;
static volatile bool gUsbLogOn=true;    // D383: serial log on from the start ("log off" stops it)
static uint32_t uR(unsigned o){uint32_t v=*(volatile uint32_t*)(us.base+o);__asm__ volatile("dmb oshld":::"memory");return v;}
static void uW(unsigned o,uint32_t v){*(volatile uint32_t*)(us.base+o)=v;__asm__ volatile("dsb sy":::"memory");}
static void usbPut(const char *s,unsigned n){for(unsigned i=0;i<n;i++){const unsigned w=usbWr;usbRing[w%sizeof usbRing]=s[i];usbWr=w+1;if(usbWr-usbRd>sizeof usbRing)usbRd=usbWr-(unsigned)sizeof usbRing;}}
static void usbText(const char *s){for(;*s;s++){if(*s=='\n')usbPut("\r",1);usbPut(s,1);}}
static void usbPrintf(const char *f,unsigned a=0,unsigned b=0,unsigned c=0){char t[160];snprintf(t,sizeof t,f,a,b,c);usbText(t);}
static void usbSleepUs(unsigned us_){IODelay(us_);}
/* One endpoint command; returns 0, -1 on timeout, or -(100+status). */
static int usbCmd(unsigned ep,uint32_t cmd,uint32_t p0,uint32_t p1,uint32_t p2,uint32_t *out=nullptr){
  const unsigned o=U_DEP+16*ep;
  uW(o+8,p0);uW(o+4,p1);uW(o+0,p2);uW(o+12,cmd|(1u<<10));
  for(unsigned i=0;i<20000;i++){
    const uint32_t v=uR(o+12);
    if(!(v&(1u<<10))){if(out)*out=v;const unsigned st=(v>>12)&0xf;return st?-(int)(100+st):0;}
    usbSleepUs(1);
  }
  return -1;
}
static int usbEpConfig(unsigned ep,unsigned type,unsigned maxp,unsigned interval,uint32_t action){
  uint32_t p0=(type<<1)|(maxp<<3)|action;
  uint32_t p1=(ep<<25);
  if(ep<=1)p1|=(1u<<8)|(1u<<10);                     /* control: transfer complete + not ready events */
  else p1|=(1u<<8)|(1u<<9);                          /* D147: bulk / interrupt: transfer complete and in progress events */
  if(ep&1)p0|=(ep>>1)<<17;                           /* IN endpoints: TX FIFO number */
  if(interval)p1|=((interval-1)&0xff)<<16;
  return usbCmd(ep,0x01,p0,p1,0);
}
static int usbEpEnable(unsigned ep,unsigned type,unsigned maxp,unsigned interval,bool firstTime){
  int r=usbEpConfig(ep,type,maxp,interval,0);if(r)return r;
  r=usbCmd(ep,0x02,1,0,0);if(r)return r;             /* set transfer resource: 1 */
  if(firstTime)uW(U_DALEPENA,uR(U_DALEPENA)|(1u<<ep));
  return 0;
}
static int usbStart(unsigned ep,uint64_t trbPhys){
  uint32_t out=0;
  int r=usbCmd(ep,0x06,(uint32_t)(trbPhys>>32),(uint32_t)trbPhys,0,&out);
  if(!r){us.started[ep]=1;us.rsc[ep]=(out>>16)&0x7f;}
  return r;
}
static void usbEndXfer(unsigned ep){
  if(!us.started[ep])return;
  usbCmd(ep,0x08|(1u<<8)|(us.rsc[ep]<<16),0,0,0);   /* end transfer, with completion */
  us.started[ep]=0;
}
static void usbTrb(unsigned idx,uint64_t buf,uint32_t len,uint32_t type,bool chain){
  Trb *t=(Trb*)(us.v+BASE_TRB+16*idx);
  t->bpl=(uint32_t)buf;t->bph=(uint32_t)(buf>>32);t->size=len;
  t->ctrl=(type<<4)|1u|(1u<<10)|(chain?(1u<<2):((1u<<11)|(1u<<1)));  /* HWO, ISP/IMI, IOC+LST */
  __asm__ volatile("dsb sy":::"memory");
}
static void usbSetupStart(void){
  usbTrb(0,us.p+BASE_SETUP,8,2,false);                 /* control setup */
  if(usbStart(EP0O,us.p+BASE_TRB)){++us.cmdErr[0];}
  us.ep0State=ST_SETUP;
}
static void usbStall(void){
  usbEndXfer(EP0O);usbEndXfer(EP0I);
  usbCmd(EP0O,0x04,0,0,0);usbCmd(EP0I,0x04,0,0,0);
  usbSetupStart();
}
static void usbCtlData(bool in,const uint8_t *data,unsigned len){
  uint8_t *b=us.v+BASE_CTL;
  if(in){if(len)memcpy(b,data,len);usbTrb(0,us.p+BASE_CTL,len,5,false);us.ep0State=ST_DATA;if(usbStart(EP0I,us.p+BASE_TRB))++us.cmdErr[1];}
  else{usbTrb(0,us.p+BASE_CTL,64,5,false);us.ep0State=ST_DATA;if(usbStart(EP0O,us.p+BASE_TRB))++us.cmdErr[1];}
}
static void usbStatus(unsigned ep){
  usbTrb(0,us.p+BASE_SETUP,0,us.threeStage?4:3,false);
  us.ep0State=ST_STATUS;
  if(usbStart(ep,us.p+BASE_TRB))++us.cmdErr[2];
}
/* ---- descriptors: CDC-ACM, one control interface (notification endpoint) and one data interface (bulk in/out) ---- */
static const uint8_t kDev[18]={18,1,0x00,0x02,2,0,0,64,0x09,0x12,0x01,0x00,0x00,0x01,1,2,3,1};  /* VID 0x1209 PID 0x0001 (pid.codes test) */
static const uint8_t kQual[10]={10,6,0x00,0x02,2,0,0,64,1,0};
static const uint8_t kCfg[75]={
  9,2,75,0,2,1,0,0x80,250,
  8,11,0,2,2,2,0,0,                    /* interface association: CDC */
  9,4,0,0,1,2,2,0,0,                   /* control interface, one endpoint */
  5,0x24,0,0x10,0x01,                  /* header */
  5,0x24,1,0,1,                        /* call management */
  4,0x24,2,2,                          /* abstract control */
  5,0x24,6,0,1,                        /* union */
  7,5,0x82,3,16,0,11,                  /* notification endpoint: interrupt IN 2 (physical endpoint 5) */
  9,4,1,0,2,10,0,0,0,                  /* data interface */
  7,5,0x01,2,0,2,0,                    /* bulk OUT */
  7,5,0x81,2,0,2,0};                   /* bulk IN */
static unsigned usbStr(uint8_t *out,unsigned idx){
  if(idx==0){out[0]=4;out[1]=3;out[2]=9;out[3]=4;return 4;}
  const char *s=idx==1?"Meizu21":idx==2?"Meizu21 kernel log":"M21LOG0001";
  unsigned n=0;out[1]=3;for(const char *c=s;*c&&n<60;c++){out[2+2*n]=(uint8_t)*c;out[3+2*n]=0;++n;}
  out[0]=(uint8_t)(2+2*n);return out[0];
}
/* D148: commands from the PC on the bulk OUT endpoint (TRB 2, 512-byte buffer at BASE_RX), one per line */
static char gCmdLine[128],gCmd[128];static unsigned gCmdLen;static volatile unsigned gCmdReady;static bool gPagesNow;
static void usbRxStart(void){
  if(us.started[EPBO])return;
  usbTrb(2,us.p+BASE_RX,512,1,false);
  if(usbStart(EPBO,us.p+BASE_TRB+32))++us.cmdErr[3];
}
static void usbRxDone(void){
  const Trb *t=(const Trb*)(us.v+BASE_TRB+32);
  if(t->ctrl&1u)return;
  const unsigned n=512u-(t->size&0xffffffu);us.started[EPBO]=0;
  for(unsigned i=0;i<n && i<512u;i++){const char c=(char)us.v[BASE_RX+i];
    if(c=='\r'||c=='\n'){if(gCmdLen && !gCmdReady){memcpy(gCmd,gCmdLine,gCmdLen);gCmd[gCmdLen]=0;gCmdReady=1;}gCmdLen=0;}
    else if(gCmdLen<sizeof gCmdLine-1)gCmdLine[gCmdLen++]=c;}
  usbRxStart();
}
static void usbConfigure(void){
  if(us.configured)return;
  usbCmd(EP0O,0x09|(2u<<16),0,0,0);                    /* start configuration, resource index 2 */
  int a=usbEpEnable(EPBO,2,512,0,true);
  int b=usbEpEnable(EPBI,2,512,0,true);
  int c=usbEpEnable(EPNI,3,16,11,true);
  if(!a)usbRxStart();                                   /* D148 */
  us.cmdErr[3]=(uint32_t)((a?1:0)|(b?2:0)|(c?4:0));
  us.configured=1;
}
static void usbSetup(void){
  uint8_t *s=us.v+BASE_SETUP;
  us.reqType=s[0];us.req=s[1];us.wValue=s[2]|(s[3]<<8);us.wIndex=s[4]|(s[5]<<8);us.wLength=s[6]|(s[7]<<8);++us.setups;
  us.threeStage=us.wLength!=0;us.expectIn=(us.reqType&0x80)!=0;
  us.nextEvent=us.threeStage?1:2;
  uint8_t resp[96];unsigned n=0;bool handled=true,data=false;
  const unsigned type=(us.reqType>>5)&3;
  if(type==0){
    switch(us.req){
    case 0:{resp[0]=0;resp[1]=0;n=2;data=true;break;}                                 /* GET_STATUS */
    case 1:case 3:break;                                                               /* CLEAR/SET_FEATURE */
    case 5:{us.addr=us.wValue&0x7f;uW(U_DCFG,(uR(U_DCFG)&~(0x7fu<<3))|(us.addr<<3));break;}
    case 6:{
      const unsigned t=us.wValue>>8,i=us.wValue&0xff;
      if(t==1){memcpy(resp,kDev,18);n=18;data=true;}
      else if(t==2 && i==0){data=true;n=0;                                              /* configuration: sent from the constant table below */
        const unsigned len=us.wLength<75?us.wLength:75;usbCtlData(true,kCfg,len);return;}
      else if(t==3){n=usbStr(resp,i);data=true;}
      else if(t==6){memcpy(resp,kQual,10);n=10;data=true;}
      else handled=false;
      break;}
    case 8:{resp[0]=us.configured?1:0;n=1;data=true;break;}
    case 9:{if((us.wValue&0xff)==1)usbConfigure();else us.configured=0;break;}
    case 10:{resp[0]=0;n=1;data=true;break;}
    case 11:break;
    default:handled=false;
    }
  }else if(type==1){
    switch(us.req){
    case 0x20:{                                                                         /* SET_LINE_CODING: 7 bytes follow */
      usbCtlData(false,nullptr,0);us.pendingOut=1;return;}
    case 0x21:{resp[0]=0x00;resp[1]=0xc2;resp[2]=0;resp[3]=0;resp[4]=0;resp[5]=0;resp[6]=8;n=7;data=true;break;}
    case 0x22:{us.dtr=(us.wValue&1)?1:0;break;}
    default:handled=false;
    }
  }else handled=false;
  if(!handled){usbStall();return;}
  if(data){const unsigned len=n<us.wLength?n:us.wLength;usbCtlData(true,resp,len);}
  else if(us.threeStage){usbStall();}
}
static void usbBulkPump(void){
  if(us.bulkBusy){const Trb *t=(const Trb*)(us.v+BASE_TRB+16);if(!(t->ctrl&1u)){us.bulkBusy=0;us.started[EPBI]=0;}}   /* D147 */
  if(!us.configured||us.bulkBusy)return;
  unsigned avail=usbWr-usbRd;if(!avail)return;
  if(avail>TX_CHUNK)avail=TX_CHUNK;
  uint8_t *tx=us.v+BASE_TX;
  for(unsigned i=0;i<avail;i++)tx[i]=(uint8_t)usbRing[(usbRd+i)%sizeof usbRing];
  usbTrb(1,us.p+BASE_TX,avail,1,false);
  if(usbStart(EPBI,us.p+BASE_TRB+16)){++us.cmdErr[3];return;}
  usbRd+=avail;us.bulkBusy=1;us.txBytes+=avail;++us.txChunks;
}
static void usbDevEvent(unsigned code){
  switch(code){
  case 0:us.configured=0;us.bulkBusy=0;us.started[EPBI]=0;us.started[EPBO]=0;us.addr=0;break;            /* disconnect */
  case 1:{                                                                              /* USB reset */
    ++us.resets;us.configured=0;
    usbEndXfer(EPBI);usbEndXfer(EPBO);us.bulkBusy=0;us.started[EPBI]=0;
    uW(U_DCFG,uR(U_DCFG)&~(0x7fu<<3));us.addr=0;
    if(us.ep0State!=ST_SETUP){usbEndXfer(EP0O);usbEndXfer(EP0I);usbSetupStart();}
    break;}
  case 2:{                                                                              /* connect done: set ep0 packet size */
    ++us.conns;us.speed=uR(U_DSTS)&7;
    const unsigned mp=us.speed==0?64:us.speed==1?64:64;
    usbEpConfig(EP0O,0,mp,0,2u<<30);usbEpConfig(EP0I,0,mp,0,2u<<30);
    break;}
  default:break;
  }
}
static void usbEpEvent(unsigned ep,unsigned ev,unsigned status){
  if(ep<=1){
    if(ev==1){
      us.started[ep]=0;
      if(us.ep0State==ST_SETUP)usbSetup();
      else if(us.ep0State==ST_DATA){us.nextEvent=2;if(us.pendingOut){us.pendingOut=0;++us.ctrlOut;}}
      else if(us.ep0State==ST_STATUS){usbSetupStart();}
    }else if(ev==3){
      if(status==2 && us.nextEvent==2){us.nextEvent=0;usbStatus(ep);}
    }
  }else if(ep==EPBO){
    if(ev==1 || ev==2)usbRxDone();
  }else if(ep==EPBI){
    if(ev==1 || ev==2){const Trb *t=(const Trb*)(us.v+BASE_TRB+16);if(!(t->ctrl&1u)){us.started[EPBI]=0;us.bulkBusy=0;}}
  }
}
/* D145: event trace. The first 96 raw events, counts per endpoint and event type, and for the first 16 endpoint-0/1 events the
 * ep0 TRB (as the controller left it) and the setup buffer at that moment. */
static uint32_t gEvRaw[96];static unsigned gEvN;
static uint32_t gEvDev[16],gEvEp[8][16];
struct UsbEp0Snap{uint32_t ev,size,ctrl,bpl;uint8_t setup[8];};
static UsbEp0Snap gEp0Snap[16];static unsigned gEp0N;
static void usbTrace(uint32_t e){
  if(gEvN<96)gEvRaw[gEvN]=e;++gEvN;
  if(e&1)++gEvDev[(e>>8)&0xf];
  else{const unsigned ep=(e>>1)&0x1f,t=(e>>6)&0xf;if(ep<8)++gEvEp[ep][t];
    if(ep<=1 && gEp0N<16){UsbEp0Snap &z=gEp0Snap[gEp0N++];const Trb *t0=(const Trb*)(us.v+BASE_TRB);
      z.ev=e;z.size=t0->size;z.ctrl=t0->ctrl;z.bpl=t0->bpl;for(unsigned i=0;i<8;i++)z.setup[i]=us.v[BASE_SETUP+i];}}
}
static void usbPoll(void){
  unsigned cnt=uR(U_GEVCNT)&0xfffc;
  while(cnt){
    const uint32_t e=*(volatile uint32_t*)(us.v+BASE_EVT+us.evPos);
    us.evPos=(us.evPos+4)%EVT_BYTES;++us.events;usbTrace(e);
    if(e&1)usbDevEvent((e>>8)&0xf);
    else usbEpEvent((e>>1)&0x1f,(e>>6)&0xf,(e>>12)&0xf);
    uW(U_GEVCNT,4);cnt-=4;
  }
}
static void usbFeedLog(void){
  struct msgbuf *m=msgbufp;
  if(!m||!m->msg_bufc||m->msg_size<=0)return;
  const int size=m->msg_size,wr=m->msg_bufx;
  if(!gUsbLogOn){usbMsgRd=wr;return;}                 // D370: nothing is sent; the read pointer follows the writer
  if(!us.configured)return;                          // D383: keep the early log until the host has configured the port
  if(usbMsgRd<0)usbMsgRd=(wr+1)%size;               /* the oldest data after the write pointer, then up to it */
  unsigned guard=0;
  while(usbMsgRd!=wr && guard++<(unsigned)size){
    const char c=m->msg_bufc[usbMsgRd];
    if(c){if(c=='\n')usbPut("\r",1);usbPut(&c,1);}
    usbMsgRd=(usbMsgRd+1)%size;
  }
}
static void usbFeedPages(void){
  static uint64_t last;uint64_t now=mach_absolute_time(),ns=0;absolutetime_to_nanoseconds(now-last,&ns);
  (void)ns;if(!gPagesNow)return;   /* D239: the diagnostic pages are printed on request ("pages"), not every 5 s */
  gPagesNow=false;
  last=now;
  static char page[8192];
  usbText("\n===== diagnostic pages =====\n");
  for(unsigned p=0;p<6;p++){unsigned n=meizu_diag_page_text(page,sizeof page,p);if(n>=sizeof page)n=sizeof page-1;page[n]=0;
   char h[40];snprintf(h,sizeof h,"----- page %u -----\n",p+1);usbText(h);usbText(page);usbText("\n");}
}
/* D139: USB bring-up by hand, ONE stage per POWER press on diagnostic page 6 (D138's all-at-once start panicked). The stages are those of
 * usbInit; the page shows the next stage before it runs, so a panic names the stage. */
/* D141: USB stream 0x40 through a translating SMMU context. Stage 7 (D140) powered the phone off as soon as the core started DMA through
 * the bypass route, like Wi-Fi before D126. Now the 16 KB DMA buffer is mapped page by page at I/O address 0x10000000 (4 KB granule,
 * 32-bit input, stage 1) and the core only ever gets that address; anything else is terminated by the SMMU and shown as a fault. */
static OSSharedPtr<IOMemoryMap> gUsSmKeep;static uintptr_t gUsSm;static unsigned gUsSmPages,gUsSmBank;static bool gUsSmOn;
static IOBufferMemoryDescriptor *gUsTab;static uint64_t gUsPhys,gUsTabP;static uint32_t gUsFsr;static uint64_t gUsFar;static unsigned gUsFaults;
static const uint64_t kUsIova=0x10000000ull;
static inline uint32_t usSmR(unsigned o){return *(volatile uint32_t*)(gUsSm+o);}
static inline void usSmW(unsigned o,uint32_t v){*(volatile uint32_t*)(gUsSm+o)=v;__asm__ volatile("dsb sy":::"memory");}
static inline unsigned usSmCb(unsigned o){return (gUsSmPages+gUsSmBank)*4096u+o;}
static void usSmTlbi(void){usSmW(usSmCb(0x610),gUsSmBank);usSmW(usSmCb(0x7f0),0);for(unsigned i=0;i<10000 && (usSmR(usSmCb(0x7f4))&1);i++)IODelay(1);}
/* tables: page 0 level 1, page 1 level 2 (0-1 GB), page 2 level 3 (the 2 MB block at 0x10000000) */
static const char *usSmTables(void){
  if(gUsTab)return nullptr;
  IOBufferMemoryDescriptor *m=IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,(IOOptionBits)kIODirectionInOut|(IOOptionBits)kIOMemoryPhysicallyContiguous|(IOOptionBits)kIOMapWriteCombineCache,
                                                                              3*4096u,0x0000000ffffff000ULL);
  if(!m)return "no table memory";
  uint8_t *v=(uint8_t*)m->getBytesNoCopy();IOByteCount c=0;const uint64_t pa=m->getPhysicalSegment(0,&c,kIOMemoryMapperNone);
  if(!v||!pa||(pa&4095)||c<3*4096u){m->release();return "table memory not contiguous";}
  volatile uint64_t *z=(volatile uint64_t*)v;for(unsigned i=0;i<3*512u;i++)z[i]=0;
  z[0]=(pa+4096)|3ull;                                              /* L1[0] -> L2 */
  z[512+((kUsIova>>21)&511)]=(pa+8192)|3ull;                        /* L2[0x80] -> L3 */
  for(unsigned k=0;k<DMA_BYTES/4096u;k++)                           /* L3: page, AttrIndx 0 normal NC, AP RW, outer shareable, AF */
    z[1024+((kUsIova>>12)&511)+k]=((gUsPhys+4096ull*k)&~0xfffull)|(1ull<<10)|(2ull<<8)|(1ull<<6)|3ull;
  __asm__ volatile("dsb sy":::"memory");
  gUsTab=m;gUsTabP=pa;return nullptr;
}
static const char *usSmTranslate(void){
  if(usSmR(usSmCb(0)))return "bank not in bypass";
  usSmW(usSmCb(0x10),1);                                             /* TCR2: PASize 36 bits */
  *(volatile uint64_t*)(gUsSm+usSmCb(0x20))=gUsTabP|((uint64_t)gUsSmBank<<48);__asm__ volatile("dsb sy":::"memory");
  *(volatile uint64_t*)(gUsSm+usSmCb(0x28))=0;__asm__ volatile("dsb sy":::"memory");
  usSmW(usSmCb(0x30),32u|(2u<<12)|(1u<<23));                         /* TCR: T0SZ 32, walks NC outer shareable, TG0 4K, EPD1 */
  usSmW(usSmCb(0x38),0x0000ff44u);usSmW(usSmCb(0x3c),0);             /* MAIR */
  usSmW(usSmCb(0x58),usSmR(usSmCb(0x58)));
  const uint64_t t=(uint64_t)usSmR(usSmCb(0x20))|((uint64_t)usSmR(usSmCb(0x24))<<32);
  if(t!=(gUsTabP|((uint64_t)gUsSmBank<<48)))return "TTBR0 readback";
  usSmTlbi();
  usSmW(usSmCb(0),1u|2u|4u|0x20u|(1u<<12));                           /* M, TRE, AFE, CFRE, ASIDPNE; faults terminate */
  if(!(usSmR(usSmCb(0))&1))return "SCTLR readback";
  usSmTlbi();gUsSmOn=true;return nullptr;
}
static void usSmCheck(void){
  if(!gUsSmOn)return;
  const uint32_t f=usSmR(usSmCb(0x58));if(!(f&0xc00001feu))return;
  gUsFsr=f;gUsFar=(uint64_t)usSmR(usSmCb(0x60))|((uint64_t)usSmR(usSmCb(0x64))<<32);gUsFaults++;usSmW(usSmCb(0x58),f);
}
static unsigned gUsbStep;static char gUsbLog[5000];static size_t gUsbLogLen;static bool gUsbRunning;
static void usbLog(const char *fmt,...) __attribute__((format(printf,1,2)));
static void usbLog(const char *fmt,...){
  if(gUsbLogLen+200>sizeof gUsbLog){gUsbLogLen=0;gUsbLog[0]=0;}
  va_list ap;va_start(ap,fmt);const int w=vsnprintf(gUsbLog+gUsbLogLen,sizeof gUsbLog-gUsbLogLen,fmt,ap);va_end(ap);
  if(w>0){IOLog("MEIZU21 USB: %s",gUsbLog+gUsbLogLen);gUsbLogLen+=(size_t)w<sizeof gUsbLog-gUsbLogLen?(size_t)w:sizeof gUsbLog-gUsbLogLen-1;}
}
static const char *const kUsbSteps[10]={"maps; what the boot loader left (clocks, repeater)","DMA memory for events and transfers",
  "power (RPMh L1I L3I L15B L5B), GDSC, clocks, reference clocks","controller BCR reset, UTMI as PIPE clock, VBUS override",
  "eUSB2 repeater (PMIC) and eUSB2 PHY reset + init","core soft reset (TIMEOUT: press again to retry)",
  "SMMU: stream 0x40 to a translating bank, buffer at I/O 0x10000000","event buffer and control endpoint setup","run: connect and start sending","done"};
extern "C" void meizu_wifi_serial_start(unsigned variant);
extern "C" void meizu_wifi_set(const char *args);
extern "C" void meizu_bt_cmd(const char *rest);   /* D243 */
extern "C" void meizu_bt_boot(void);   /* D247 */
extern "C" void meizu_swipe(const char *dir);extern "C" void meizu_tap(int x,int y);extern "C" void meizu_open(const char *app);extern "C" void meizu_zc_cmd(const char *rest);extern "C" unsigned meizu_ram_memmap(const void **map);extern "C" unsigned meizu_ram_bank(unsigned i,uint64_t *base,uint64_t *bytes);extern "C" uint64_t meizu_ram_bytes(void);extern "C" unsigned meizu_ram_enabled;extern "C" void meizu_bench(unsigned secs,const char *label);extern "C" void meizu_tune(const char *what,unsigned v);
extern "C" int meizu_wifi_join(const char *ssid,const char *pass);
extern "C" void meizu_wifi_rejoin(void);extern "C" void meizu_wifi_leave(void);
extern "C" int meizu21_spmi_write(unsigned ppid,unsigned reg,uint8_t value);
extern "C" bool meizu21_spmi_read(unsigned ppid,unsigned reg,uint8_t *value);
static void usbDrain(unsigned ms){for(unsigned i=0;i<ms;i++){usbPoll();usbFeedLog();usbBulkPump();IOSleep(1);}}
/* D148: wifi (bring-up in the background, lines to the log), pages (all diagnostic pages now), fastboot / reboot (PMK8550 SDAM2 0x48
 * bits 7:1 = reboot reason as Linux nvmem-reboot-mode: 2 bootloader, 0 normal; then PSCI SYSTEM_RESET) */
static bool usbHas(const char *h,const char *n){const size_t l=strlen(n);for(;*h;h++)if(!strncmp(h,n,l))return true;return false;}
static void usbMemDump(void);
extern "C" int meizu21_gpt_dump(void);
extern "C" int meizu21_screen_test(int on);extern "C" void meizu21_panel_read_mode(void);
extern "C" volatile uint32_t meizu21_panel_sleep_s,meizu21_panel_mode_packet,meizu21_panel_mode_seq,meizu21_panel_asleep,meizu21_panel_lit,meizu21_panel_sleeps,meizu21_panel_wakes,meizu21_gx_samples,meizu21_gx_off,meizu21_gx_last; /* D443 */
extern "C" int meizu21_gpu_ifpc_set(int on);extern "C" volatile uint32_t meizu21_ifpc_enable,meizu21_ifpc_releases,meizu21_ifpc_acquires,meizu21_ifpc_fails; /* D444 */
extern "C" unsigned meizu21_power_row(unsigned i,char *out,unsigned cap);extern "C" volatile uint32_t meizu21_panel_off_enabled; /* D442 */
static void usbCommand(const char *c){
  char r[200];
  if(!strcmp(c,"gpt")){usbText(meizu21_gpt_dump()?"> gpt: dumped to the log (log true to see it)\n":"> gpt: failed, see the log\n");return;}   /* D371: read-only GPT dump */
  if(!strncmp(c,"ring",4) && (c[4]==0 || c[4]==' ')){char out[320];meizu21_ring_cmd(c[4]?c+5:"",out,sizeof out);usbText("> ring: ");usbText(out);usbText("\n");return;}
  if(!strncmp(c,"mback",5) && (c[5]==0 || c[5]==' ')){char out[360];meizu21_mback_cmd(c[5]?c+6:"",out,sizeof out);usbText("> mback: ");usbText(out);usbText("\n");return;}
  if(!strncmp(c,"wifiauto",8) && (c[8]==0 || c[8]==' ')){char out[512];meizu21_wifi_cmd(c[8]?c+9:"",out,sizeof out,0);usbText("> wifiauto: ");usbText(out);usbText("\n");return;}
  if(!strncmp(c,"log",3) && (c[3]==0 || c[3]==' ')){                   /* D370: log true | log off | log (state) */
    const char *a=c+3;while(*a==' ')++a;
    if(!strcmp(a,"true") || !strcmp(a,"on") || !strcmp(a,"1")){usbMsgRd=-1;gUsbLogOn=true;usbText("> log on (kernel log from the oldest data in the buffer, then live)\n");}
    else if(!strcmp(a,"off") || !strcmp(a,"false") || !strcmp(a,"0")){gUsbLogOn=false;usbText("> log off\n");}
    else usbText(gUsbLogOn?"> log is on (log off to stop)\n":"> log is off (log true to start)\n");
    return;
  }
  if(!strcmp(c,"screen off")||!strcmp(c,"screen on")){const int on=c[8]=='n';snprintf(r,sizeof r,"> screen %s: %s (kernel only, no key press, no sound)\n",on?"on":"off",meizu21_screen_test(on)?"ok":"refused");usbText(r);return;}
  if(!strncmp(c,"panelsleep ",11)){unsigned v=0;for(const char *p=c+11;*p>='0'&&*p<='9';p++)v=v*10+(unsigned)(*p-'0');meizu21_panel_sleep_s=v;snprintf(r,sizeof r,"> panel sleep-in after %u s off (0 = never)\n",v);usbText(r);return;}
  if(!strcmp(c,"panel")){const uint32_t q=meizu21_panel_mode_seq;meizu21_panel_read_mode();for(unsigned i=0;i<200 && meizu21_panel_mode_seq==q;i++)usbDrain(2);
    snprintf(r,sizeof r,"> panel: mode packet %08x (%s) | driver asleep=%u lit=%u sleeps=%u wakes=%u after=%us\n",meizu21_panel_mode_packet,meizu21_panel_mode_seq==q?"no new read":"read",meizu21_panel_asleep,meizu21_panel_lit,meizu21_panel_sleeps,meizu21_panel_wakes,meizu21_panel_sleep_s);usbText(r);return;}
  if(!strcmp(c,"gpupower")){snprintf(r,sizeof r,"> gpu: samples %u gx-off %u last status %08x | ifpc %u releases %u acquires %u fails %u\n",meizu21_gx_samples,meizu21_gx_off,meizu21_gx_last,meizu21_ifpc_enable,meizu21_ifpc_releases,meizu21_ifpc_acquires,meizu21_ifpc_fails);usbText(r);return;}
  if(!strcmp(c,"ifpc on")||!strcmp(c,"ifpc off")){const int on=c[6]=='n';snprintf(r,sizeof r,"> ifpc %s: %s\n",on?"on":"off",meizu21_gpu_ifpc_set(on)?"ok":"refused");usbText(r);return;}
  if(!strcmp(c,"power")){static char row[480];for(unsigned i=0;i<97 && meizu21_power_row(i,row,sizeof row);i++){usbText(row);usbDrain(4);}return;}   /* D442 */
  if(!strcmp(c,"paneloff on")||!strcmp(c,"paneloff off")){meizu21_panel_off_enabled=c[10]=='n';usbText(meizu21_panel_off_enabled?"> panel display-off enabled\n":"> panel display-off disabled\n");return;}
  if(!strcmp(c,"rejoin")){meizu_wifi_rejoin();usbText("> rejoin: asked (uses the join kept in RAM since the last join from the phone)\n");return;}
  if(!strcmp(c,"wifileave")){meizu_wifi_leave();usbText("> wifileave: asked\n");return;}
  if(!strncmp(c,"join ",5)){   /* join <ssid> <password>: nothing of the line is echoed or logged, the buffer is wiped */
    char ssid[40],pass[72];ssid[0]=pass[0]=0;const char *p=c+5;unsigned n=0;
    if(*p=='"'){++p;while(*p&&*p!='"'&&n<sizeof ssid-1)ssid[n++]=*p++;ssid[n]=0;if(*p=='"')++p;}   /* D219: join "name with spaces" password */
    else{while(*p&&*p!=' '&&n<sizeof ssid-1)ssid[n++]=*p++;ssid[n]=0;}
    if(*p==' ')++p;
    n=0;while(*p&&n<sizeof pass-1)pass[n++]=*p++;pass[n]=0;
    const int jr=meizu_wifi_join(ssid,pass);usbText(jr?"> join: bad ssid or password length\n":"> join: request queued (password not logged)\n");
    volatile char *w=(volatile char*)const_cast<char*>(c);while(*w)*w++=0;volatile char *w2=(volatile char*)pass;for(unsigned i=0;i<sizeof pass;i++)w2[i]=0;
    volatile char *w3=(volatile char*)gCmd;for(unsigned i=0;i<128;i++)w3[i]=0;
    return;}
  if(!strncmp(c,"wifi set",8) || !strncmp(c,"wifi clear",10)){usbText("> wifi: INIT overrides; result in the log\n");meizu_wifi_set(c+5);return;}   /* D151 */
  if(!strncmp(c,"wifi",4) && (c[4]==0 || c[4]==' ')){                    /* D149: "wifi", "wifi abi", "wifi hwmode", "wifi abi hwmode" */
    unsigned v=0;if(usbHas(c+4,"abi"))v|=1u;if(usbHas(c+4,"hwmode"))v|=2u;if(usbHas(c+4,"mlo"))v|=4u;if(usbHas(c+4,"a12"))v|=8u;if(usbHas(c+4,"cal"))v|=16u;if(usbHas(c+4,"ce7"))v|=32u;if(usbHas(c+4,"cesz"))v|=64u;if(usbHas(c+4,"ce5"))v|=128u;if(usbHas(c+4,"ceall"))v|=224u;if(usbHas(c+4,"c7"))v|=256u;if(usbHas(c+4,"msi"))v|=512u;if(usbHas(c+4,"c7ref"))v|=1024u|256u;if(usbHas(c+4,"phyerr"))v|=2048u;if(usbHas(c+4,"nocbc"))v|=4096u;if(usbHas(c+4,"nosw"))v|=8192u;if(usbHas(c+4,"active"))v|=16384u;
    if(usbHas(c+4,"antenna"))v|=32768u;
    if(usbHas(c+4,"rxrings"))v|=65536u;
    if(usbHas(c+4,"ath12k"))v|=131072u;
    if(usbHas(c+4,"ath12kdbg"))v|=262144u;
    snprintf(r,sizeof r,"> wifi: bring-up started, variant %u; WIFI: lines follow\n",v);usbText(r);meizu_wifi_serial_start(v);return;}
  if(!strncmp(c,"swipe ",6)){usbText("> swipe\n");meizu_swipe(c+6);return;}   /* D228 */
  if(!strncmp(c,"bench ",6)){unsigned secs=0;const char *p=c+6;while(*p>='0'&&*p<='9')secs=secs*10+(unsigned)(*p++-'0');while(*p==' ')++p;usbText("> bench started\n");meizu_bench(secs,p);return;}
  if(!strncmp(c,"open ",5)){usbText("> open\n");meizu_open(c+5);return;}
  if(!strncmp(c,"zc",2)&&(c[2]==0||c[2]==' ')){usbText("> zc\n");meizu_zc_cmd(c+2);return;}
  if(!strcmp(c,"home")){usbText("> home\n");meizu_swipe("home");return;}
  if(!strcmp(c,"mem")){usbMemDump();return;}
  if(!strncmp(c,"bt",2)&&(c[2]==0||c[2]==' ')){usbText("> bt\n");meizu_bt_cmd(c+2);return;}   /* D243: bt | bt off */
  if(!strncmp(c,"tap ",4)){int x=0,y=0;const char *q=c+4;while(*q>='0'&&*q<='9')x=x*10+(*q++-'0');while(*q==' ')++q;while(*q>='0'&&*q<='9')y=y*10+(*q++-'0');usbText("> tap\n");meizu_tap(x,y);return;}
  if(!strncmp(c,"tune ",5)){char what[16];unsigned n=0,v=0;const char *p=c+5;while(*p&&*p!=' '&&n<sizeof what-1)what[n++]=*p++;what[n]=0;while(*p==' ')++p;while(*p>='0'&&*p<='9')v=v*10+(unsigned)(*p++-'0');usbText("> tune\n");meizu_tune(what,v);return;}
  if(!strcmp(c,"pages")){usbText("> pages\n");gPagesNow=true;return;}
  if(!strcmp(c,"fastboot") || !strcmp(c,"reboot")){
    const bool fb=c[0]=='f';uint8_t v=0;
    if(!meizu21_spmi_read(0x071,0x48,&v)){usbText("> SDAM2 0x48 not readable: not restarting\n");return;}
    const uint8_t nv=(uint8_t)((v&1u)|(fb?(2u<<1):0u));
    const int e=meizu21_spmi_write(0x071,0x48,nv);uint8_t rb=0xff;(void)meizu21_spmi_read(0x071,0x48,&rb);
    snprintf(r,sizeof r,"> %s: reboot reason %02x -> %02x (write %d, read back %02x)\n",c,v,nv,e,rb);usbText(r);
    if(e || rb!=nv){usbText("> reason not written: not restarting\n");return;}
    usbText("> D432 syncing before the restart\n");(void)sync_internal();if(gDataLock)(void)nativeDataSynchronize(nullptr);
    usbText("> restarting now\n");usbDrain(300);
    PEHaltRestart(kPERestartCPU);return;}
  snprintf(r,sizeof r,"> unknown command '%s' (wifi [c7|c7ref|msi|abi|hwmode|mlo|a12|cal|ce7|cesz|ce5|ceall|phyerr|nocbc|nosw|active], wifi set k=v, wifi clear, pages, fastboot, reboot)\n",c);usbText(r);
}
static void usbMemDump(void){
  const void *m=nullptr;unsigned n=meizu_ram_memmap(&m);
  {uint64_t b,l;unsigned c=meizu_ram_bank(0,&b,&l);for(unsigned i=0;i<c;i++){meizu_ram_bank(i,&b,&l);usbLog("MEIZU MEM BANK %2u %010llx +%llu MiB\n",i,(unsigned long long)b,(unsigned long long)(l>>20));}}
  usbLog("MEIZU MEM: owned-ram enabled=%u total=%llu MiB\n",meizu_ram_enabled,(unsigned long long)(meizu_ram_enabled?meizu_ram_bytes()>>20:0));
  if(!n){usbLog("MEIZU MEM: no EFI memory map record\n");return;}
  const uint8_t *p=(const uint8_t*)m;uint32_t magic,count,seen;memcpy(&magic,p,4);memcpy(&count,p+4,4);memcpy(&seen,p+8,4);
  if(magic!=0x50414d4d||count>(n-16)/24){usbLog("MEIZU MEM: bad record magic %08x count %u\n",magic,count);return;}
  static const char *const nm[]={"Reserved","LoaderCode","LoaderData","BSCode","BSData","RTCode","RTData","Conventional","Unusable","ACPIReclaim","ACPINVS","MMIO","MMIOPort","PalCode","Persistent"};
  uint64_t sum[16]={};
  for(uint32_t i=0;i<count;i++){const uint8_t *e=p+16+i*24;uint32_t t,a;uint64_t st,pg;memcpy(&t,e,4);memcpy(&a,e+4,4);memcpy(&st,e+8,8);memcpy(&pg,e+16,8);
    if(t<15)sum[t]+=pg*4096;
    usbLog("MEIZU MEMMAP %3u %-12s %010llx +%llu KiB attr %x\n",i,t<15?nm[t]:"?",(unsigned long long)st,(unsigned long long)(pg*4),a);}
  for(unsigned t=0;t<15;t++)if(sum[t])usbLog("MEIZU MEM SUM %-12s %llu MiB\n",nm[t],(unsigned long long)(sum[t]>>20));
  usbLog("MEIZU MEM: %u merged entries of %u firmware descriptors\n",count,seen);
}
static void usbRunThread(void*,wait_result_t){
  {int release=0;if(PE_parse_boot_argn("meizu_release",&release,sizeof release) && release==1)gUsbLogOn=false;} /* D439: release boot, no serial log unless "log true" asks for it */
  usbMemDump();
  usbText("meizu21 usb: connected, kernel log is ON (\"log off\" stops it, \"log true\" replays it from the oldest data) (commands: join \"ssid\" password, wifi, pages, mem, swipe up|down|left|right|home, open settings|safari, tap x y, bench secs label, tune what N, zc [0|1|wait|delay|refl|async|rdelay|sum N], fastboot, reboot)\n");
  for(;;){usbPoll();usSmCheck();
    if(gCmdReady){char c[128];memcpy(c,gCmd,sizeof c);gCmdReady=0;usbCommand(c);}
    if(us.configured && !us.started[EPBO])usbRxStart();
    usbFeedLog();usbFeedPages();usbBulkPump();IOSleep(meizu21_screen_off()?(us.configured&&gUsbLogOn?5:40):1);}
}
}
static bool usbOld(unsigned which){
  switch(which){
  case 0:{
    us.base=mapPhys(0xa600000ULL,0x10000,us.map);us.qs=mapPhys(0xa6f8000ULL,0x1000,us.qmap);
    if(!us.base){usbLog("1 core map failed\n");return false;}
    us.arg=2;us.stage=1;us.dsts0=uR(U_DSTS);us.dctl0=uR(U_DCTL);us.gctl0=uR(U_GCTL);us.hs0=uR(U_GHWP0);
    usbLog("1 core: id %x gctl %x dctl %x dsts %x ghwp0 %x | glue map %s\n",uR(U_GSNPSID),us.gctl0,us.dctl0,us.dsts0,us.hs0,us.qs?"ok":"FAILED");
    if(((us.gctl0>>12)&3)!=2){usbLog("  not in device mode: stop\n");return false;}
    break;}
  case 1:{
    us.dma=IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,(IOOptionBits)kIODirectionInOut|(IOOptionBits)kIOMemoryPhysicallyContiguous|(IOOptionBits)kIOMemoryMapperNone|(IOOptionBits)kIOMapWriteCombineCache,DMA_BYTES,4096);   /* D140: normal non-cacheable, not Device memory */
    if(!us.dma){usbLog("2 no DMA memory\n");return false;}
    us.v=(uint8_t*)us.dma->getBytesNoCopy();IOByteCount contig=0;us.p=us.dma->getPhysicalSegment(0,&contig,kIOMemoryMapperNone);
    if(!us.v||!us.p||(us.p&4095)||contig<DMA_BYTES){usbLog("2 DMA memory unusable (%llx)\n",(unsigned long long)us.p);return false;}
    {volatile uint32_t *z=(volatile uint32_t*)us.v;for(unsigned i=0;i<DMA_BYTES/4;i++)z[i]=0;__asm__ volatile("dsb sy":::"memory");}   /* D140: bzero's block stores fault */us.stage=2;usbLog("2 DMA memory at %llx\n",(unsigned long long)us.p);break;}
  case 2:{
    gUsSm=mapPhys(0x15000000ULL,0xd0000,gUsSmKeep);
    if(!gUsSm){usbLog("7 SMMU map failed\n");return false;}
    gUsSmPages=1u<<(((usSmR(0x24)>>28)&7)+1);
    auto rd=[](unsigned o){return usSmR(o);};auto wr=[](unsigned o,uint32_t v){usSmW(o,v);};
    UfsSmmuPlan pl=planUfsSmmu(0x40,kUsIova,DMA_BYTES,rd);
    const char *e=pl.error?pl.error:configureUfsSmmu(pl,0x40,rd,wr);
    if(e){us.smmu=e;usbLog("7 SMMU route: %s (slot %u bank %u smr %x s2cr %x)\n",e,pl.slot,pl.bank,pl.smr,pl.s2cr);return false;}
    gUsSmBank=pl.bank;gUsPhys=us.p;
    usbLog("7 SMMU route: group %u bank %u%s\n",pl.slot,pl.bank,pl.reuse?" (reused)":"");
    {const uint32_t lo=uR(U_GEVADRLO),hi=uR(U_GEVADRHI),sz=uR(U_GEVSIZ);
     uW(U_GEVSIZ,EVT_BYTES|(1u<<31));uW(U_GEVADRLO,(uint32_t)(kUsIova+BASE_EVT));uW(U_GEVADRHI,0);uW(U_GEVCNT,uR(U_GEVCNT));
     usbLog("  boot loader event buffer %x%08x size %x -> I/O %llx\n",hi,lo,sz,(unsigned long long)(kUsIova+BASE_EVT));}
    e=usSmTables();if(!e)e=usSmTranslate();
    if(e){us.smmu=e;usbLog("  translation: %s\n",e);return false;}
    us.p=kUsIova;us.smmu="ok";us.smmuOk=1;us.stage=3;
    usbLog("  translation ON: memory %llx -> I/O %llx (16 KB), tables %llx, sctlr %x fsr %x\n",(unsigned long long)gUsPhys,(unsigned long long)kUsIova,
           (unsigned long long)gUsTabP,usSmR(usSmCb(0)),usSmR(usSmCb(0x58)));
    break;}
  case 3:{
    if(!us.qs){usbLog("3 no glue map: skipped\n");break;}
    volatile uint32_t *q=(volatile uint32_t*)(us.qs+0x800);
    const uint32_t a=q[0x10/4],b=q[0x30/4];
    usbLog("3 glue: general_cfg %x hs_phy_ctrl %x ss_phy_ctrl %x (read ok)\n",q[0x08/4],a,b);
    q[0x10/4]=a|(1u<<20)|(1u<<28);q[0x30/4]=b|(1u<<24);__asm__ volatile("dsb sy":::"memory");
    usbLog("  after override: %x %x\n",q[0x10/4],q[0x30/4]);us.stage=4;break;}
  case 4:{
    /* D143: attempt 1 as D140; from attempt 2 on, the core takes its PIPE clock from the UTMI clock (no SuperSpeed PHY clock needed:
     * Qualcomm glue GENERAL_CFG PIPE_UTMI_CLK_SEL / PIPE3_PHYSTATUS_SW, as Linux dwc3-qcom select-utmi-as-pipe-clk) and neither PHY may suspend */
    static unsigned attempt;++attempt;
    volatile uint32_t *q=us.qs?(volatile uint32_t*)(us.qs+0x800):nullptr;
    auto regs=[q](const char *when){
      usbLog("  %s: gsts %x ver %x gusb2 %x gusb3pipe %x gctl %x dctl %x | glue cfg %x hs %x ss %x\n",when,uR(0xc118),uR(0xc1a0),uR(U_GUSB2),uR(0xc2c0),
             uR(U_GCTL),uR(U_DCTL),q?q[0x08/4]:0,q?q[0x10/4]:0,q?q[0x30/4]:0);};
    if(attempt>=2){
      if(q){q[0x08/4]=q[0x08/4]|(1u<<8);__asm__ volatile("dsb sy":::"memory");IODelay(100);
            q[0x08/4]=q[0x08/4]|1u|(1u<<3);__asm__ volatile("dsb sy":::"memory");IODelay(100);
            q[0x08/4]=q[0x08/4]&~(1u<<8);__asm__ volatile("dsb sy":::"memory");IODelay(100);}
      uW(U_GUSB2,uR(U_GUSB2)&~((1u<<6)|(1u<<8)));uW(0xc2c0,uR(0xc2c0)&~(1u<<17));
    }
    regs("before");
    uW(U_DCTL,uR(U_DCTL)&~(1u<<31));
    for(unsigned i=0;i<500 && !(uR(U_DSTS)&(1u<<22));i++)IOSleep(1);
    uW(U_DCTL,uR(U_DCTL)|(1u<<30));
    unsigned t=0;for(;t<1000 && (uR(U_DCTL)&(1u<<30));t++)IOSleep(1);
    usbLog("4.%u %s: core reset %s after %ums, dsts %x\n",attempt,attempt==1?"as D140":"UTMI clock as PIPE clock, no PHY suspend",
           t<1000?"done":"TIMEOUT",t,uR(U_DSTS));
    regs("after");
    if(t>=1000)return false;
    us.stage=4;break;}
  case 5:{
    for(unsigned i=0;i<3;i++)us.fifo[i]=uR(0xc300+4*i);
    uW(U_GCTL,uR(U_GCTL)|1u);uW(U_GUSB2,uR(U_GUSB2)&~((1u<<6)|(1u<<8)));uW(U_DCFG,(uR(U_DCFG)&~(7u|(0x7fu<<3)))|0);
    uW(U_GEVADRLO,(uint32_t)(us.p+BASE_EVT));uW(U_GEVADRHI,(uint32_t)((us.p+BASE_EVT)>>32));uW(U_GEVSIZ,EVT_BYTES|(1u<<31));uW(U_GEVCNT,0);us.evPos=0;
    uW(U_DEVTEN,(1u<<0)|(1u<<1)|(1u<<2)|(1u<<3)|(1u<<4)|(1u<<9)|(1u<<11));
    int r=usbCmd(EP0O,0x09,0,0,0);
    if(!r)r=usbEpEnable(EP0O,0,512,0,true);
    if(!r)r=usbEpEnable(EP0I,0,512,0,true);
    if(r){us.err=(unsigned)(-r);usbLog("8 endpoint command failed (%d)\n",r);return false;}
    usbSetupStart();us.stage=6;usbLog("8 event buffer and ep0 ready, fifo %x %x %x\n",us.fifo[0],us.fifo[1],us.fifo[2]);break;}
  case 6:{
    uW(U_DCTL,uR(U_DCTL)|(1u<<31));
    for(unsigned i=0;i<500 && (uR(U_DSTS)&(1u<<22));i++)IOSleep(1);
    us.stage=7;usbLog("9 running, dsts %x; the PC should see a new serial port\n",uR(U_DSTS));
    IOSleep(100);usSmCheck();usbLog("  after 100 ms: dsts %x events %llu resets %llu conns %llu setups %llu, smmu faults %u\n",uR(U_DSTS),
           (unsigned long long)us.events,(unsigned long long)us.resets,(unsigned long long)us.conns,(unsigned long long)us.setups,gUsFaults);
    if(!gUsbRunning){gUsbRunning=true;thread_t t=THREAD_NULL;if(kernel_thread_start(usbRunThread,nullptr,&t)==KERN_SUCCESS)thread_deallocate(t);}
    break;}
  default:return false;
  }
  return true;
}

/* ---- D144: SM8650 USB bring-up as Linux does it (sm8650.dtsi / sm8650-qrd.dts, dwc3-qcom.c, dwc3 core.c, phy-snps-eusb2.c,
 * phy-qcom-eusb2-repeater.c, gcc-sm8650.c, tcsrcc-sm8650.c). D139-D143 never powered or initialised the eUSB2 PHY: without its UTMI
 * clock the DWC_usb31 1.90a soft reset cannot finish (core.c: CSFTRST clears only after all PHY clocks are synchronised). ---- */
extern "C" int meizu21_rpmh_rails(const char *const *names,const uint32_t *mv,unsigned n,char *why,unsigned cap);
extern "C" int meizu21_spmi_write(unsigned ppid,unsigned reg,uint8_t value);
extern "C" int meizu21_spmi_owner(unsigned ppid);
extern "C" bool meizu21_spmi_read(unsigned ppid,unsigned reg,uint8_t *value);
static OSSharedPtr<IOMemoryMap> gUgMap,gUtMap,gUpMap;static uintptr_t gUg,gUt,gUp;
static inline uint32_t ugR(unsigned o){return *(volatile uint32_t*)(gUg+o);}
static inline void ugW(unsigned o,uint32_t v){*(volatile uint32_t*)(gUg+o)=v;__asm__ volatile("dsb sy":::"memory");}
static inline uint32_t upR(unsigned o){uint32_t v=*(volatile uint32_t*)(gUp+o);__asm__ volatile("dmb oshld":::"memory");return v;}
static void upM(unsigned o,uint32_t mask,uint32_t val){*(volatile uint32_t*)(gUp+o)=(upR(o)&~mask)|(val&mask);__asm__ volatile("dsb sy":::"memory");(void)upR(o);}
enum {RPTR=0x7fd};                                         /* PM8550B (SID 7) eUSB2 repeater at 0xfd00 */
static const unsigned kUsbCbcr[6]={0x39088,0x39018,0x3908c,0x39024,0x39028,0x39068};   /* cfg_noc, master, aggre, sleep, mock_utmi, pipe */
static void usbClockRow(const char *when){
  char l[160];size_t u=0;l[0]=0;
  for(unsigned i=0;i<6;i++){const uint32_t c=ugR(kUsbCbcr[i]);const int w=snprintf(l+u,sizeof l-u,"%s%s",i?" ":"",(c>>31)?"OFF":(c&1u)?"on":"hw");if(w>0)u+=(size_t)w;}
  usbLog("  %s: gdsc %x | cfg_noc master aggre sleep mock pipe: %s | pipe mux %x mock rcg %x/%x | tcsr usb2 %x usb3 %x\n",when,ugR(0x39004),l,
         ugR(0x3906c),ugR(0x39044),ugR(0x39048),gUt?*(volatile uint32_t*)(gUt+0x118):0,gUt?*(volatile uint32_t*)(gUt+0x108):0);
}
static void usbRptrRow(const char *when){
  uint8_t st=0,en=0,f5=0;const bool ok=meizu21_spmi_read(RPTR,0x08,&st)&&meizu21_spmi_read(RPTR,0x46,&en);(void)meizu21_spmi_read(RPTR,0xe8,&f5);
  usbLog("  repeater %s: %s status %x en_ctl1 %x force_en5 %x, owner EE %d\n",when,ok?"read":"NOT READABLE",st,en,f5,meizu21_spmi_owner(RPTR));
}
static void usbPhyRow(const char *when){
  usbLog("  eUSB2 PHY %s: utmi_ctrl0 %x ctrl5 %x common0 %x cfg2 %x cfg3 %x ctrl2 %x cfg0 %x fsel_sel %x\n",when,upR(0x3c),upR(0x50),upR(0x54),
         upR(0x5c),upR(0x60),upR(0x64),upR(0x94),upR(0xb8));
}
static void usbCoreRow(const char *when){
  usbLog("  core %s: gctl %x dctl %x dsts %x gsts %x gusb2 %x gusb3pipe %x | glue cfg %x hs %x ss %x\n",when,uR(U_GCTL),uR(U_DCTL),uR(U_DSTS),
         uR(0xc118),uR(U_GUSB2),uR(0xc2c0),us.qs?((volatile uint32_t*)(us.qs+0x800))[2]:0,us.qs?((volatile uint32_t*)(us.qs+0x800))[4]:0,
         us.qs?((volatile uint32_t*)(us.qs+0x800))[12]:0);
}
static unsigned gUsbResetTries;
static bool usbStage(unsigned st){
  switch(st){
  case 0:{                                                                   /* 1 maps and what the boot loader left */
    us.base=mapPhys(0xa600000ULL,0x10000,us.map);us.qs=mapPhys(0xa6f8000ULL,0x1000,us.qmap);
    gUg=mapPhys(0x100000ULL,0x40000,gUgMap);gUt=mapPhys(0x1ff1000ULL,0x1000,gUtMap);
    if(!us.base||!us.qs||!gUg||!gUt){usbLog("1 map failed: core %d glue %d gcc %d tcsr %d\n",!!us.base,!!us.qs,!!gUg,!!gUt);return false;}
    us.arg=2;us.stage=1;us.dsts0=uR(U_DSTS);us.dctl0=uR(U_DCTL);us.gctl0=uR(U_GCTL);us.hs0=uR(U_GHWP0);
    usbLog("1 core id %x ver %x gctl %x dctl %x dsts %x ghwp0 %x\n",uR(U_GSNPSID),uR(0xc1a0),us.gctl0,us.dctl0,us.dsts0,us.hs0);
    usbClockRow("boot");usbRptrRow("boot");
    return true;}
  case 1:return usbOld(1);                                                   /* 2 DMA memory */
  case 2:{                                                                   /* 3 power and clocks */
    static const char *const kRail[4]={"ldoi1","ldoi3","ldob15","ldob5"};static const uint32_t kMv[4]={912,1200,1800,3104};
    char why[200];const int e=meizu21_rpmh_rails(kRail,kMv,4,why,sizeof why);
    usbLog("3 rails (PHY L1I L3I, repeater L15B L5B): %s%s\n",e?"FAILED ":"",why);
    if(e)return false;
    if(!(ugR(0x39004)>>31)){ugW(0x39004,ugR(0x39004)&~1u);unsigned t=0;for(;t<1000 && !(ugR(0x39004)>>31);t++)IODelay(10);
      usbLog("  USB30_PRIM GDSC switched on: %s\n",t<1000?"ok":"TIMEOUT");}
    if(ugR(0x39044)>>31){ugW(0x39048,0);ugW(0x39044,ugR(0x39044)|1u);for(unsigned t=0;t<100 && (ugR(0x39044)&1u);t++)IODelay(10);}   /* mock_utmi 19.2 MHz from XO */
    ugW(0x3906c,2u);                                                         /* pipe clock mux on XO: no SuperSpeed PHY */
    for(unsigned i=0;i<6;i++)ugW(kUsbCbcr[i],ugR(kUsbCbcr[i])|1u);
    *(volatile uint32_t*)(gUt+0x118)|=1u;*(volatile uint32_t*)(gUt+0x108)|=1u;__asm__ volatile("dsb sy":::"memory");
    IODelay(200);usbClockRow("after");
    us.stage=3;return true;}
  case 3:{                                                                   /* 4 controller reset (GCC_USB30_PRIM_BCR) and glue */
    ugW(0x39000,ugR(0x39000)|1u);IODelay(1000);ugW(0x39000,ugR(0x39000)&~1u);IODelay(1000);
    volatile uint32_t *q=(volatile uint32_t*)(us.qs+0x800);
    q[0x08/4]|=(1u<<8);__asm__ volatile("dsb sy":::"memory");IODelay(500);                   /* dwc3_qcom_select_utmi_clk */
    q[0x08/4]|=1u|(1u<<3);__asm__ volatile("dsb sy":::"memory");IODelay(500);
    q[0x08/4]&=~(1u<<8);__asm__ volatile("dsb sy":::"memory");IODelay(500);
    q[0x10/4]|=(1u<<20)|(1u<<28);q[0x30/4]|=(1u<<24);__asm__ volatile("dsb sy":::"memory");     /* VBUS valid / session / lane power overrides */
    usbLog("4 controller BCR reset, UTMI clock as PIPE clock, VBUS override\n");usbCoreRow("after");
    us.stage=4;return true;}
  case 4:{                                                                   /* 5 repeater, then the eUSB2 PHY */
    usbRptrRow("before");
    {auto tune=[](const char *when){char l[80];size_t u=0;l[0]=0;
       for(unsigned r=0x50;r<=0x5b;r++){uint8_t v=0;const bool ok=meizu21_spmi_read(RPTR,r,&v);const int w=ok?snprintf(l+u,sizeof l-u,"%02x ",v):snprintf(l+u,sizeof l-u,"-- ");if(w>0)u+=(size_t)w;}
       usbLog("  repeater tune 50-5b %s: %s\n",when,l);};
     tune("before");
     uint8_t st=0,en=0;const bool rd=meizu21_spmi_read(RPTR,0x08,&st)&&meizu21_spmi_read(RPTR,0x46,&en);
     const bool keep=rd && (st&0x80) && (en&0x80);       /* D146: already enabled and OK by UEFI: keep its board tuning, device mode only */
     int e=0;
     if(keep){e=meizu21_spmi_write(RPTR,0xe8,0);if(!e)e=meizu21_spmi_write(RPTR,0xed,0);}
     else{const uint8_t tbl[][2]={{0x46,0x80},{0x51,0x08},{0x54,0x03},{0x57,0x05},{0xe8,0x00},{0xed,0x00}};for(unsigned i=0;i<6 && !e;i++)e=meizu21_spmi_write(RPTR,tbl[i][0],tbl[i][1]);}
     unsigned t=0;if(!e)for(;t<50;t++){if(meizu21_spmi_read(RPTR,0x08,&st) && (st&0x80))break;IODelay(100);}
     usbLog("5 repeater: %s, %s%d, status %x after %u00us\n",keep?"kept UEFI tuning (device mode only)":"enabled with pm8550b table",e?"WRITE FAILED ":"written ",e,st,t);
     tune("after");}
    if(!gUp)gUp=mapPhys(0x88e3000ULL,0x1000,gUpMap);
    if(!gUp){usbLog("  PHY map failed\n");return false;}
    usbPhyRow("before");
    ugW(0x12000,ugR(0x12000)|1u);IODelay(150);ugW(0x12000,ugR(0x12000)&~1u);IODelay(100);      /* GCC_QUSB2PHY_PRIM_BCR */
    upM(0x94,2u,2u);upM(0x50,2u,2u);upM(0x54,9u,9u);upM(0x130,4u,4u);upM(0x98,0x40u,0);upM(0xb8,1u,1u);
    upM(0x54,0x70u,4u<<4);upM(0x5c,0xffu,0xc8u);upM(0x60,0x0fu,0);upM(0x60,0xf0u,0);         /* D146: 38.4 MHz reference (D144: 19.2, wrong) */
    upM(0x58,0xfeu,0);upM(0x68,0xfcu,0x8u<<2);upM(0x68,0x3u,1u);upM(0x6c,0x1fu,0x10u);upM(0x70,0x7u,0);upM(0x6c,0xc0u,1u<<6);
    upM(0x64,0x10u,0x10u);
    upM(0x7c,0x7u,0);upM(0x7c,0x60u,2u<<5);upM(0x7c,0x18u,1u<<3);upM(0x78,0x38u,3u<<3);upM(0x78,0xc0u,0);   /* default tuning */
    upM(0x64,0xcu,0xcu);upM(0x3c,1u,1u);upM(0x54,2u,2u);upM(0x54,4u,0);upM(0x50,2u,0);upM(0x64,8u,0);upM(0x94,2u,0);
    IODelay(1000);
    usbLog("  eUSB2 PHY reset and initialised (38.4 MHz reference)\n");usbPhyRow("after");
    us.stage=5;return true;}
  case 5:{                                                                   /* 6 core soft reset */
    ++gUsbResetTries;
    uW(0xc2c0,uR(0xc2c0)&~(1u<<17));uW(U_GUSB2,uR(U_GUSB2)&~((1u<<6)|(1u<<8)));
    uW(U_DCTL,(uR(U_DCTL)&~(1u<<31))|(1u<<30));
    unsigned t=0;for(;t<1000 && (uR(U_DCTL)&(1u<<30));t++)IOSleep(1);
    usbLog("6.%u core soft reset %s after %ums\n",gUsbResetTries,t<1000?"DONE":"TIMEOUT",t);
    if(t<1000){IOSleep(50);uW(U_GCTL,(uR(U_GCTL)&~(3u<<12))|(2u<<12));}                     /* port capability: device */
    usbCoreRow("after");
    if(t>=1000)return false;
    us.stage=6;return true;}
  case 6:return usbOld(2);                                                   /* 7 SMMU */
  case 7:return usbOld(5);                                                   /* 8 event buffer and ep0 */
  case 8:return usbOld(6);                                                   /* 9 run */
  default:return false;
  }
}
static bool gUsbAuto;
extern "C" void meizu21_usb_step(void){
  if(gUsbAuto)return;                                   /* D147: started at boot */
  if(gUsbStep<9 && usbStage(gUsbStep))++gUsbStep;
}
static volatile bool gUsbSettled;   /* D379: set once the thread has finished or given up; root attach waits for the SMMU stage */
static void usbAutoThread(void*,wait_result_t){
  usbLog("USB serial: automatic start (D379: from touch registration, before root attach)\n");
  while(gUsbStep<9){
    unsigned tries=0;
    while(!usbStage(gUsbStep)){
      if(gUsbStep!=5 || ++tries>=3){usbLog("USB serial: stage %u failed, stopped\n",gUsbStep+1);gUsbSettled=true;thread_terminate(current_thread());return;}
      IOSleep(100);
    }
    ++gUsbStep;
  }
  usbLog("USB serial: running\n");gUsbSettled=true;
  thread_terminate(current_thread());
}
extern "C" unsigned meizu21_usb_row(char *out,unsigned cap);
static unsigned gUsbSmBankShow(void){return gUsSmBank;}
static char *gUtOut;static unsigned gUtCap;static size_t *gUtU;
static void put(const char *fmt,...) __attribute__((format(printf,1,2)));
static void put(const char *fmt,...){size_t &u=*gUtU;if(u+2>=gUtCap)return;va_list ap;va_start(ap,fmt);const int w=vsnprintf(gUtOut+u,gUtCap-u,fmt,ap);va_end(ap);if(w>0)u+=(size_t)w<gUtCap-u?(size_t)w:gUtCap-u-1;}
static unsigned usbTraceText(char *out,unsigned cap){
  size_t u=0;gUtOut=out;gUtCap=cap;gUtU=&u;
  const Trb *t0=(const Trb*)(us.v+BASE_TRB);const uint8_t *su=us.v+BASE_SETUP;
  put("NOW: dcfg %x devten %x dalepena %x dsts %x gevcnt %x depcmd0 %x depcmd1 %x grxfifo0 %x\n",uR(U_DCFG),uR(U_DEVTEN),uR(U_DALEPENA),
      uR(U_DSTS),uR(U_GEVCNT),uR(U_DEP+12),uR(U_DEP+16+12),uR(0xc380));
  put("  ep0 TRB: bp %x%08x size %x ctrl %x | setup buf %02x %02x %02x %02x %02x %02x %02x %02x | state %u next %u rsc %u/%u\n",t0->bph,t0->bpl,t0->size,t0->ctrl,
      su[0],su[1],su[2],su[3],su[4],su[5],su[6],su[7],us.ep0State,us.nextEvent,us.rsc[0],us.rsc[1]);
  put("DEVICE EVENTS by type:");for(unsigned i=0;i<16;i++)if(gEvDev[i])put(" t%u=%u",i,gEvDev[i]);put("\n");
  for(unsigned ep=0;ep<8;ep++){bool any=false;for(unsigned t=0;t<16;t++)if(gEvEp[ep][t]){if(!any)put("EP%u events:",ep);any=true;put(" t%u=%u",t,gEvEp[ep][t]);}if(any)put("\n");}
  put("(dev t0 disconnect 1 reset 2 conndone 3 linkstate 4 wakeup | ep t1 complete 2 inprogress 3 notready 7 cmdcomplete)\n");
  put("FIRST %u EVENTS:",gEvN<64?gEvN:64u);for(unsigned i=0;i<gEvN && i<64;i++)put("%s%x",(i%8)?" ":"\n ",gEvRaw[i]);put("\n");
  put("EP0/1 EVENTS with TRB and setup buffer:\n");
  for(unsigned i=0;i<gEp0N && i<10;i++){const UsbEp0Snap &z=gEp0Snap[i];
    put(" %x: sz %x c %x bp %x | %02x %02x %02x %02x %02x %02x %02x %02x\n",z.ev,z.size,z.ctrl,z.bpl,z.setup[0],z.setup[1],z.setup[2],z.setup[3],z.setup[4],z.setup[5],z.setup[6],z.setup[7]);}
  return (unsigned)u;
}
extern "C" unsigned meizu21_usb_test_text(char *out,unsigned cap){
  if(!out||cap<2)return 0;
  char row[256];meizu21_usb_row(row,sizeof row);usSmCheck();
  if(gUsbStep>=9 && us.v){int h=snprintf(out,cap,"USB TEST (page 6) - running, EVENT TRACE (D145)\n%s\nSMMU bank %u %s, faults %u (fsr %x far %llx)\n",row,gUsbSmBankShow(),gUsSmOn?"translating":"off",gUsFaults,gUsFsr,(unsigned long long)gUsFar);
    if(h<0)h=0;if((unsigned)h>=cap)return cap-1;return (unsigned)h+usbTraceText(out+h,cap-(unsigned)h);}
  const int n=snprintf(out,cap,"USB TEST (page 6)\nPOWER runs ONE stage. If the phone panics, tell me the NEXT STAGE shown below.\n"
    "Connect the phone to the PC with the USB cable first.\n\nNEXT STAGE: %u = %s\n\n%s\nSMMU bank %u %s, faults %u (last fsr %x far %llx)\n%s",gUsbStep+1,kUsbSteps[gUsbStep<9?gUsbStep:9],row,
    gUsSmBank,gUsSmOn?"translating":"off",gUsFaults,gUsFsr,(unsigned long long)gUsFar,gUsbLog);
  return n<0?0:((unsigned)n<cap?(unsigned)n:cap-1);
}
namespace {
#define USTAGE(n) do{us.stage=(n);IOLog("MEIZU21 USB: stage %u\n",(unsigned)(n));}while(0)
static int usbInit(void){
  USTAGE(1);
  us.base=mapPhys(0xa600000ULL,0x10000,us.map);if(!us.base)return 1;
  us.qs=mapPhys(0xa6f8000ULL,0x1000,us.qmap);
  us.dsts0=uR(U_DSTS);us.dctl0=uR(U_DCTL);us.gctl0=uR(U_GCTL);us.hs0=uR(U_GHWP0);
  if(((us.gctl0>>12)&3)!=2)return 2;                                                   /* not in device mode */
  USTAGE(2);
  us.dma=IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,(IOOptionBits)kIODirectionInOut|(IOOptionBits)kIOMemoryPhysicallyContiguous|(IOOptionBits)kIOMemoryMapperNone|(IOOptionBits)kIOMapWriteCombineCache,DMA_BYTES,4096);   /* D140: normal non-cacheable, not Device memory */
  if(!us.dma)return 3;
  us.v=(uint8_t*)us.dma->getBytesNoCopy();IOByteCount contig=0;us.p=us.dma->getPhysicalSegment(0,&contig,kIOMemoryMapperNone);
  if(!us.v||!us.p||(us.p&4095)||contig<DMA_BYTES||us.p+DMA_BYTES>0x1000000000ULL)return 4;
  {volatile uint32_t *z=(volatile uint32_t*)us.v;for(unsigned i=0;i<DMA_BYTES/4;i++)z[i]=0;__asm__ volatile("dsb sy":::"memory");}   /* D140: bzero's block stores fault */
  USTAGE(3);
  {OSSharedPtr<IOMemoryMap> keep;uintptr_t smmu=mapPhys(0x15000000ULL,0xd0000,keep);
   if(smmu){auto rd=[smmu](unsigned o){return read32(smmu,o);};auto wr=[smmu](unsigned o,uint32_t v){write32(smmu,o,v);__asm__ volatile("dsb sy":::"memory");};
     UfsSmmuPlan pl=planUfsSmmu(0x40,us.p,DMA_BYTES,rd);
     if(pl.error){us.smmu=pl.error;IOLog("MEIZU21 USB: smmu plan %s\n",pl.error);}
     else{const char *e=configureUfsSmmu(pl,0x40,rd,wr);us.smmu=e?e:"ok";IOLog("MEIZU21 USB: smmu %s\n",us.smmu);us.smmuOk=e?0:1;}
   }else us.smmu="smmu map";}
  /* VBUS valid override so the core sees a session without the stock extcon */
  if(us.qs){volatile uint32_t *q=(volatile uint32_t*)(us.qs+0x800);q[0x10/4]|=(1u<<20)|(1u<<28);q[0x30/4]|=(1u<<24);__asm__ volatile("dsb sy":::"memory");}
  USTAGE(4);
  /* stop, reset the device core */
  uW(U_DCTL,uR(U_DCTL)&~(1u<<31));
  for(unsigned i=0;i<500 && !(uR(U_DSTS)&(1u<<22));i++)IOSleep(1);
  uW(U_DCTL,uR(U_DCTL)|(1u<<30));
  unsigned t=0;for(;t<1000 && (uR(U_DCTL)&(1u<<30));t++)IOSleep(1);
  if(t>=1000)return 5;
  USTAGE(5);
  for(unsigned i=0;i<3;i++)us.fifo[i]=uR(0xc300+4*i);
  uW(U_GCTL,uR(U_GCTL)|1u);                                                              /* no clock gating (stock device tree) */
  uW(U_GUSB2,uR(U_GUSB2)&~((1u<<6)|(1u<<8)));                                            /* no suspend / LPM for the UTMI PHY */
  uW(U_DCFG,(uR(U_DCFG)&~(7u|(0x7fu<<3)))|0);                                            /* high speed, address 0 */
  uW(U_GEVADRLO,(uint32_t)(us.p+BASE_EVT));uW(U_GEVADRHI,(uint32_t)((us.p+BASE_EVT)>>32));
  uW(U_GEVSIZ,EVT_BYTES|(1u<<31));uW(U_GEVCNT,0);
  us.evPos=0;
  uW(U_DEVTEN,(1u<<0)|(1u<<1)|(1u<<2)|(1u<<3)|(1u<<4)|(1u<<9)|(1u<<11));
  /* ep0 */
  int r=usbCmd(EP0O,0x09,0,0,0);if(r){us.err=(unsigned)(-r);return 6;}
  r=usbEpEnable(EP0O,0,512,0,true);if(r){us.err=(unsigned)(-r);return 7;}
  r=usbEpEnable(EP0I,0,512,0,true);if(r){us.err=(unsigned)(-r);return 8;}
  usbSetupStart();
  USTAGE(6);
  /* run */
  uW(U_DCTL,uR(U_DCTL)|(1u<<31));
  for(unsigned i=0;i<500 && (uR(U_DSTS)&(1u<<22));i++)IOSleep(1);
  USTAGE(7);
  return 0;
}
static void usbThread(void*,wait_result_t){
  if(us.arg!=2)IOSleep(15000);                      /* boot argument: after the root file system and the other drivers are up; by hand (2): at once */
  int e=usbInit();
  if(e){us.err=us.err?us.err:(unsigned)e;us.stage=90+e;thread_terminate(current_thread());return;}
  usbText("meizu21 usb log: connected\n");
  unsigned idle=0;
  for(;;){
    usbPoll();usbFeedLog();usbFeedPages();usbBulkPump();
    if(++idle>1000000)idle=0;
    IOSleep(meizu21_screen_off()?(us.configured&&gUsbLogOn?5:40):1);
  }
}
}
extern "C" unsigned meizu21_usb_row(char *out,unsigned cap){
  if(!out||!cap)return 0;
  if(!us.arg)return snprintf(out,cap,"USBL off (boot arg meizu21_usb=1)\n");
  int n=snprintf(out,cap,"USBL st=%u err=%u ev=%llu rst=%llu conn=%llu spd=%u setup=%llu cfg=%u tx=%llu/%llu smmu=%s cmd=%u,%u,%u,%x fifo=%x,%x,%x\n",us.stage,us.err,(unsigned long long)us.events,
    (unsigned long long)us.resets,(unsigned long long)us.conns,us.speed,(unsigned long long)us.setups,us.configured,(unsigned long long)us.txBytes,(unsigned long long)us.txChunks,
    us.smmu?us.smmu:"-",us.cmdErr[0],us.cmdErr[1],us.cmdErr[2],us.cmdErr[3],us.fifo[0],us.fifo[1],us.fifo[2]);
  if(n<0)return 0;return (unsigned)n<cap?(unsigned)n:cap-1;
}
/* D138: POWER on diagnostic pages 1-4 starts the port; a hang then is the USB start itself, not the boot (D68 never got past the boot text) */
extern "C" void meizu21_usb_manual_start(void){
  if(us.arg)return;
  us.arg=2;
  thread_t t=THREAD_NULL;if(kernel_thread_start(usbThread,nullptr,&t)==KERN_SUCCESS)thread_deallocate(t);
}
static bool gUsbThreadStarted;
static void meizu21UsbSerialStart(void){   /* D379: idempotent; first call comes from touch registration, long before root attach */
  if(gUsbThreadStarted)return;
  gUsbThreadStarted=true;
  int mode=1;PE_parse_boot_argn("meizu21_usb",&mode,sizeof(mode));   /* D147: on unless meizu21_usb=0 */
  if(mode<1){gUsbSettled=true;return;}
  gUsbAuto=true;us.arg=2;
  thread_t t=THREAD_NULL;if(kernel_thread_start(usbAutoThread,nullptr,&t)==KERN_SUCCESS)thread_deallocate(t);else{gUsbAuto=false;gUsbSettled=true;}
}
static void meizu21UsbStart(void){
  meizu_bt_boot();   /* D247: boot-arg meizu21_bt=1 brings the Bluetooth controller up and exposes it to BlueTool */
  meizu21UsbSerialStart();
}
