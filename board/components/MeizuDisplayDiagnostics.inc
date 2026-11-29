/* SPDX-License-Identifier: MIT */
extern "C" unsigned meizu_metal_snapshot(char*,unsigned,unsigned);
extern "C" unsigned char iso_font[256*16];
#include "MeizuDiagnosticCanvas.h"
/* Hold VOL+ and VOL- together (about 1 s) to open or close the diagnostic pages. While open, VOL+ shows the next page and
 * VOL- the previous one (4 pages, wrapping); the volume keys are not passed on to the system.
 * Pages 1-3: system snapshot. Page 4: Wi-Fi bring-up (runs once per boot when first opened, every result stays on the page).
 * D111: all display test pages (path test, streak lab, DSC views and knobs) are gone; the PPS sender below stays because the
 * display driver sends the PPS by itself after boot and after every screen-on. */
static unsigned meizuDiagPage;
static char meizuLabDualMsg[128]; /* the last PPS send's result (kept for the log) */
static volatile uint32_t *meizuLabDscRegs;static uint32_t meizuLabDscOrig,meizuLabKnob;static bool meizuLabDscHave;
static bool meizuLabDscMap(void){if(!meizuLabDscRegs){vm_offset_t pg=ml_io_map((vm_offset_t)0xae81000ULL,0x1000);if(pg)meizuLabDscRegs=(volatile uint32_t*)pg;}return meizuLabDscRegs!=nullptr;}

/* ---- D105: resend the panel's PPS, built from the encoder's own registers ----
 * DSC transmits no QP: encoder and panel decoder each run the rate model from their parameter set. The encoder's set is in the DSC
 * registers (they match the Qualcomm driver's values for this panel); the panel's set came from the boot firmware's PPS, which we cannot
 * read. Sending a PPS made from the encoder registers makes both sides equal. Layout: Qualcomm sde_dsc_create_pps_buf_cmd (DSC 1.1).
 * Transport: DSI command DMA from memory (Qualcomm dsi_ctrl_hw_cmn_kickoff_command), embedded mode, one long packet, data type 0x0A,
 * 128 bytes. The buffer is the last row of the framebuffer (the DPU already reads that memory, so the address works for the display DMA);
 * the auto-refresh push is stopped while the command goes out. Runs only when chosen on page 5 (VOL- to K=7). */
static uint8_t meizuPpsBuf[128];
static void meizuPpsBuild(const volatile uint32_t *e){
 uint8_t *b=meizuPpsBuf;for(unsigned i=0;i<128;i++)b[i]=0;
 const uint32_t mc=e[0x30/4],pic=e[0x34/4],slc=e[0x38/4],misc=e[0x3c/4],hrd=e[0x40/4],scl=e[0x44/4],id=e[0x48/4],o1=e[0x4c/4],o2=e[0x50/4],o3=e[0x54/4],fl=e[0x5c/4],rcm=e[0x60/4]&0xffffu,rcc=e[0x64/4];
 const uint32_t minor=(mc>>28)&0xfu,bpc=mc&0xfu,lbd=(mc>>6)&0xfu,rgb=(mc>>4)&1u,bpe=(mc>>20)&1u,bpp=(mc>>10)&0x3ffu;
 b[0]=(uint8_t)(0x10u|minor);b[3]=(uint8_t)((bpc<<4)|lbd);b[4]=(uint8_t)(((bpp>>8)&3u)|(bpe<<5)|(rgb<<4));b[5]=(uint8_t)bpp;
 const uint32_t ph=pic>>16,pw=pic&0xffffu,sh=slc>>16,sw=slc&0xffffu,ch=misc&0xffffu;
 b[6]=(uint8_t)(ph>>8);b[7]=(uint8_t)ph;b[8]=(uint8_t)(pw>>8);b[9]=(uint8_t)pw;
 b[10]=(uint8_t)(sh>>8);b[11]=(uint8_t)sh;b[12]=(uint8_t)(sw>>8);b[13]=(uint8_t)sw;b[14]=(uint8_t)(ch>>8);b[15]=(uint8_t)ch;
 const uint32_t xd=hrd&0xffffu,dd=hrd>>16;b[16]=(uint8_t)((xd>>8)&3u);b[17]=(uint8_t)xd;b[18]=(uint8_t)(dd>>8);b[19]=(uint8_t)dd;
 b[21]=(uint8_t)(scl&0x3fu);
 const uint32_t inc=id&0xffffu,dec=(id>>16)&0x7ffu;b[22]=(uint8_t)(inc>>8);b[23]=(uint8_t)inc;b[24]=(uint8_t)((dec>>8)&0xfu);b[25]=(uint8_t)dec;
 b[27]=(uint8_t)(o1&0x1fu);
 const uint32_t nfl=o2&0xffffu,sb=o2>>16,io=o3&0xffffu,fo=o3>>16;
 b[28]=(uint8_t)(nfl>>8);b[29]=(uint8_t)nfl;b[30]=(uint8_t)(sb>>8);b[31]=(uint8_t)sb;b[32]=(uint8_t)(io>>8);b[33]=(uint8_t)io;b[34]=(uint8_t)(fo>>8);b[35]=(uint8_t)fo;
 b[36]=(uint8_t)(fl&0x1fu);b[37]=(uint8_t)((fl>>5)&0x1fu);b[38]=(uint8_t)(rcm>>8);b[39]=(uint8_t)rcm;
 b[40]=(uint8_t)(rcc&0xfu);b[41]=(uint8_t)((rcc>>8)&0x1fu);b[42]=(uint8_t)((rcc>>13)&0x1fu);b[43]=(uint8_t)((((rcc>>20)&0xfu)<<4)|((rcc>>24)&0xfu));
 for(unsigned i=0;i<14;i++)b[44+i]=(uint8_t)(e[(0x68u+4u*(i/4))/4]>>(8*(i%4)));
 for(unsigned i=0;i<15;i++){
  const uint32_t mn=(e[(0x78u+4u*(i/5))/4]>>(5*(i%5)))&0x1fu,mx=(e[(0x84u+4u*(i/5))/4]>>(5*(i%5)))&0x1fu,bg=(e[(0x90u+4u*(i/5))/4]>>(6*(i%5)))&0x3fu;
  b[58+2*i]=(uint8_t)((mn<<3)|((mx>>2)&7u));b[59+2*i]=(uint8_t)(((mx&3u)<<6)|bg);
 }
}
static int meizuLabPps(AppleCLCD *fb,const char *tag){
 static volatile uint32_t *dsi;
 if(!dsi){vm_offset_t pg=ml_io_map((vm_offset_t)0xae94000ULL,0x1000);if(pg)dsi=(volatile uint32_t*)pg;}
 if(!dsi||!meizuLabDscMap()){snprintf(meizuLabDualMsg,sizeof meizuLabDualMsg,"PPS %s: MAP FAIL",tag);return -1;}
 const volatile uint32_t *e=&meizuLabDscRegs[0x100/4];
 meizuPpsBuild(e);
 const uint8_t *b=meizuPpsBuf;
 const unsigned xd=((b[16]&3u)<<8)|b[17],dd=(b[18]<<8)|b[19],inc=(b[22]<<8)|b[23],dec=((b[24]&0xfu)<<8)|b[25],nfl=(b[28]<<8)|b[29],sb=(b[30]<<8)|b[31],io=(b[32]<<8)|b[33],fo=(b[34]<<8)|b[35],rm=(b[38]<<8)|b[39];
 const uint64_t off=(uint64_t)(fb->fHeight-1)*fb->fRowBytes,phys=fb->fPhys+off;
 if(phys>0xffffff00ULL){snprintf(meizuLabDualMsg,sizeof meizuLabDualMsg,"PPS %s: BUFFER ABOVE 4G",tag);return -1;}
 #define DR(o) (dsi[(o)/4])
 if((DR(4)&5u)!=5u||(DR(8)&2u)||DR(0x15c)){snprintf(meizuLabDualMsg,sizeof meizuLabDualMsg,"PPS %s: DSI BUSY ctl=%x st=%x tpg=%x",tag,DR(4),DR(8),DR(0x15c));return 0;}
 volatile uint32_t *buf=(volatile uint32_t*)(fb->fPixels+off);
 uint32_t keep[33];for(unsigned i=0;i<33;i++)keep[i]=buf[i];
 buf[0]=0xc00a0080u; /* last command, long packet, data type 0x0A (PPS), 128 bytes */
 for(unsigned i=0;i<32;i++)buf[1+i]=(uint32_t)b[4*i]|((uint32_t)b[4*i+1]<<8)|((uint32_t)b[4*i+2]<<16)|((uint32_t)b[4*i+3]<<24);
 __asm__ volatile("dsb sy":::"memory");
 meizuAutorefresh(false);IOSleep(25);
 if((DR(8)&2u)||DR(0x15c)){for(unsigned i=0;i<33;i++)buf[i]=keep[i];__asm__ volatile("dsb sy":::"memory");meizuAutorefresh(true);
  snprintf(meizuLabDualMsg,sizeof meizuLabDualMsg,"PPS %s: DSI BUSY after pause",tag);return 0;}
 const uint32_t dma=DR(0x3c),sch=DR(0x390),o48=DR(0x48),len=DR(0x4c);
 DR(0x110)=(DR(0x110)&~0x55115501u)|1u;
 DR(0x3c)=(dma&0x2bffffffu)|0x10000000u;DR(0x390)=sch&~2u;DR(0x48)=(uint32_t)phys;DR(0x4c)=132u;
 __asm__ volatile("dsb sy":::"memory");
 DR(0x90)=1u;
 uint32_t st=0;unsigned t=0;
 for(;t<500;t++){st=DR(0x110);if((st&1u)||(st&(1u<<24)))break;IODelay(100);}
 const uint32_t ack=DR(0x68);
 DR(0x110)=(st&~0x55115501u)|1u;
 DR(0x3c)=dma;DR(0x390)=sch;DR(0x48)=o48;DR(0x4c)=len;
 for(unsigned i=0;i<33;i++)buf[i]=keep[i];
 __asm__ volatile("dsb sy":::"memory");
 meizuAutorefresh(true);
 #undef DR
 snprintf(meizuLabDualMsg,sizeof meizuLabDualMsg,"PPS %s %s st=%x ack=%x x%u d%u i%u/%u n%u b%u o%u/%u m%u",
  tag,(st&(1u<<24))?"DSI-ERR":((st&1u)?"SENT":"TIMEOUT"),st,ack,xd,dd,inc,dec,nfl,sb,io,fo,rm);
 return (st&1u)&&!(st&(1u<<24))?1:-1;
}
#include "MeizuWifi.inc"
extern "C" unsigned meizu21_usb_test_text(char *out,unsigned cap);
static void meizuDiagRender(AppleCLCD *fb){
 static char text[6144];   /* D121: longer Wi-Fi page; one caller at a time (present lock) */
 if(meizuDiagPage==3){text[0]='\n';meizuWifiText(text+1,sizeof(text)-1);}
 else if(meizuDiagPage==4)zcTestText(text,sizeof(text));
 else if(meizuDiagPage==5)meizu21_usb_test_text(text,sizeof(text));
 else meizu_metal_snapshot(text,sizeof(text),meizuDiagPage);
 meizuDiagnosticCanvas((uint32_t*)fb->fPixels,fb->fWidth,fb->fHeight,fb->fRowBytes,iso_font,text);
}
static AppleCLCD *gMzwFb;
static void meizuWifiRedraw(void){if(gMzwFb){meizuDiagRender(gMzwFb);__asm__ volatile("dsb sy":::"memory");}}
/* D148: the same bring-up started from the USB serial command "wifi" (no screen redraw; every line goes to the kernel log) */
static void meizuWifiNoRedraw(void){}
static void meizuWifiSerialThread(void*,wait_result_t){
 if(!gWifiState)meizuWifiRunAll(meizuWifiNoRedraw);else meizuWifiRetry(meizuWifiNoRedraw);   /* D151 */
 static char t[6144];meizuWifiText(t,sizeof t);
 IOLog("WIFI: ===== page 4 at the end of the bring-up (state %u) =====\n",gWifiState);
 for(char *x=t;*x;){char *e=strchr(x,'\n');if(e)*e=0;IOLog("WIFI| %s\n",x);if(!e)break;x=e+1;}
 thread_terminate(current_thread());
}
extern "C" void meizu_wifi_serial_start(unsigned variant){
 if(gWifiState==1){IOLog("WIFI: a run is in progress\n");return;}   /* D151: later runs reset the chip */
 if(gWifiState && !gMzwBaseUp){IOLog("WIFI: the first run stopped before step 9: reboot needed\n");return;}
 /* Firmware bytes and BHIe vectors are prepared only in step 8. Changing the
  * flag here would combine the previous AMSS with the next firmware's M3/BDF. */
 if(gWifiState && ((gWifiVariant^variant)&256u)){
  IOLog("WIFI: firmware family change requires reboot; prepared image remains %s, requested variant %u NOT started\n",gMzwImage,variant);return;
 }
 gWifiVariant=variant;
 thread_t t=THREAD_NULL;if(kernel_thread_start(meizuWifiSerialThread,nullptr,&t)==KERN_SUCCESS)thread_deallocate(t);
}
/* D201: the Wi-Fi module starts by itself shortly after boot (boot argument meizu_wifi_auto=0 turns it off) */
static void meizuWifiAutoThread(void*,wait_result_t){IOSleep(6000);meizu_wifi_serial_start(131072u);thread_terminate(current_thread());}
extern "C" void meizu_wifi_autostart(void){
 uint32_t v=1;if(PE_parse_boot_argn("meizu_wifi_auto",&v,sizeof v)&&v==0)return;
 thread_t t=THREAD_NULL;if(kernel_thread_start(meizuWifiAutoThread,nullptr,&t)==KERN_SUCCESS)thread_deallocate(t);
}
extern "C" int meizu_display_diag_active(void){
 AppleCLCD *fb=meizuDiagnosticDisplay;return fb && __atomic_load_n(&fb->fDiagnostics,__ATOMIC_ACQUIRE);
}
extern "C" void meizu_display_diagnostics(void){
 AppleCLCD *fb=meizuDiagnosticDisplay;if(!fb)return;
 bool enabled=!__atomic_load_n(&fb->fDiagnostics,__ATOMIC_ACQUIRE);
 const size_t bytes=(size_t)fb->fRowBytes*fb->fHeight;
 if(enabled && !fb->fDiagnosticsSaved){fb->fDiagnosticsSaved=IOMalloc(bytes);if(!fb->fDiagnosticsSaved)return;}
 IOLockLock(fb->fPresentLock);
 // Keep ordinary logs muted; console output would scroll the snapshot away.
 meizu21_console_muted=1;
 if(enabled){
  zcRestore();   /* D135: the pages are drawn into the splash buffer, so the panel must show it */
  __atomic_store_n(&fb->fDiagnostics,true,__ATOMIC_RELEASE);
  memcpy(fb->fDiagnosticsSaved,(const void*)fb->fPixels,bytes);
  meizuDiagPage=0;
  meizuDiagRender(fb);
 }else{
  zcTestReset();
  memcpy((void*)fb->fPixels,fb->fDiagnosticsSaved,bytes);
  __atomic_store_n(&fb->fDiagnostics,false,__ATOMIC_RELEASE);
 }
 __asm__ volatile("dsb sy":::"memory");
 IOLockUnlock(fb->fPresentLock);
}
extern "C" void meizu_display_diag_turn(int delta){
 AppleCLCD *fb=meizuDiagnosticDisplay;if(!fb || !__atomic_load_n(&fb->fDiagnostics,__ATOMIC_ACQUIRE))return;
 IOLockLock(fb->fPresentLock);
 meizuDiagPage=(meizuDiagPage+(delta<0?5u:1u))%6u;   /* D136: page 5 = zero-copy test, D139: page 6 = USB test */
 meizuDiagRender(fb);
 __asm__ volatile("dsb sy":::"memory");
 if(meizuDiagPage==3 && !gWifiState){gMzwFb=fb;meizuWifiRunAll(meizuWifiRedraw);}
 IOLockUnlock(fb->fPresentLock);
}
/* D136: POWER on the diagnostics runs the next zero-copy test step on page 5 (other pages ignore it) */
extern "C" void meizu21_usb_step(void);
extern "C" unsigned meizu21_usb_test_text(char *out,unsigned cap);
extern "C" unsigned meizu_diag_page_text(char *out,unsigned cap,unsigned page){
 if(!out || cap<2)return 0;
 if(page==3){out[0]='\n';return 1+meizuWifiText(out+1,cap-1);}
 if(page==4){zcTestText(out,cap);return (unsigned)strlen(out);}
 if(page==5)return meizu21_usb_test_text(out,cap);
 return meizu_metal_snapshot(out,cap,page);
}
extern "C" void meizu_display_diag_power(void){
 AppleCLCD *fb=meizuDiagnosticDisplay;if(!fb || !__atomic_load_n(&fb->fDiagnostics,__ATOMIC_ACQUIRE))return;
 if(meizuDiagPage==5){meizu21_usb_step();IOLockLock(fb->fPresentLock);meizuDiagRender(fb);__asm__ volatile("dsb sy":::"memory");IOLockUnlock(fb->fPresentLock);return;}   /* D139: USB test page */
 if(meizuDiagPage!=4)return;
 IOLockLock(fb->fPresentLock);
 zcTestStep();
 meizuDiagRender(fb);
 __asm__ volatile("dsb sy":::"memory");
 IOLockUnlock(fb->fPresentLock);
}
