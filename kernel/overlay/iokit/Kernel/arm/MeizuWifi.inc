extern "C" unsigned meizu21_screen_off(void); /* D442 */
/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Meizu 21 Wi-Fi bring-up page (diagnostic page 4): runs every step once when the page is first opened and shows every result on the page,
 * redrawn after each step, so if the phone stops the last line shows where. Nothing runs at boot.
 * Steps: 1 power (W1), 2 clocks, 3 PHY, 4 link, 5 ID (W2), 6 BAR0 and capabilities, 7 MHI/BHI registers and chip version (W4 prerequisites),
 * 8 DMA buffer and SMMU mapping for PCIe0's streams, 9 the firmware's boot loader stage through BHI (W4, first half).
 * Facts used:
 *  - supplies, GPIOs, PCIe0 regions, PHY init table: this phone's device tree (qcom,cnss-kiwi; qcom,pcie@1c00000);
 *  - GCC/TCSR offsets: Linux gcc-sm8650.c / tcsrcc-sm8650.c; PCIe init: Linux pcie-qcom.c 2_7_0; iATU and link-up: DesignWare;
 *  - VRM requests: Linux qcom-rpmh-regulator.c (mV at +0, enable at +4), TCS 2 of the apps RSC DRV2 (TCS 1 is the ADSP proxy's);
 *  - MHI register map and BHI offsets: Linux drivers/bus/mhi; chip version window: Linux ath12k pci.c (TCSR_SOC_HW_VERSION);
 *  - SMMU: ARM SMMUv2 global register space (IDR0, SMR, S2CR). */
#include "MeizuWifiPhy.h"
#include "../meizu21-ufs-root/battery/Meizu21CmdDb.h"
#include "../meizu21-ufs-root/SmmuTakeover.h"
extern "C" int meizu21_fw_read_path(const char *path,uint64_t offset,void *to,size_t length);
extern "C" int meizu21_aop_message(const char *text);
extern "C" volatile int32_t native_adsp_stats[16];
extern "C" volatile uint32_t meizu21_cpu_busy_permille[2];
extern "C" bool meizu21_spmi_read(unsigned ppid,unsigned reg,uint8_t *value);
extern "C" int meizu21_spmi_write(unsigned ppid,unsigned reg,uint8_t value);   /* D155 */
extern "C" int meizu21_spmi_owner(unsigned ppid);
/* D124: what the PMIC kept from the last power-off (this phone's device tree: regulator-ocp-notifier ocp-log at SDAM 0x7000+0x76 and
 * alarm-log at SDAM 0x7100+0x76, pmic-pon-log in SDAM 0x7400/0x7500; SDAM memory starts at register 0x40), and the PON_PBS reason
 * registers 0xc0-0xcf. Read before anything is powered, so after a power-off the next boot shows why. */
static void mzwSay(const char *fmt,...) __attribute__((format(printf,1,2)));
static void mzwHex(char *o,unsigned cap,unsigned ppid,unsigned reg,unsigned n){unsigned u=0;o[0]=0;
 for(unsigned i=0;i<n && u+4<cap;i++){uint8_t v=0;const bool ok=meizu21_spmi_read(ppid,reg+i,&v);const int w=ok?snprintf(o+u,cap-u,"%02x ",v):snprintf(o+u,cap-u,"-- ");if(w>0)u+=(unsigned)w;}}
static void mzwPmicDiag(void){
 char a[64],b[64],c[112];
 mzwHex(a,sizeof a,0x070,0x40+0x76,6);mzwHex(b,sizeof b,0x071,0x40+0x76,6);
 mzwSay("PMIC last off: ocp-log %s| alarm-log %s",a,b);
 mzwHex(c,sizeof c,0x008,0xc0,16);mzwSay("  PON_PBS c0: %s",c);
 mzwHex(c,sizeof c,0x013,0xc0,8);mzwSay("  PON_HLOS c0: %s",c);
 for(unsigned o=0;o<0x40;o+=0x10){mzwHex(c,sizeof c,0x074,0x40+o,16);mzwSay("  PONLOG 7400+%02x: %s",o,c);}
 for(unsigned o=0;o<0x20;o+=0x10){mzwHex(c,sizeof c,0x075,0x40+o,16);mzwSay("  PONLOG 7500+%02x: %s",o,c);}
}
/* the wlan PDC table of this phone's device tree (qcom,cnss-kiwi qcom,pdc_init_table): the voltages the PMIC uses when the chip itself
 * raises or drops its rails through its PDC request lines; vendor cnss2 sends it to the AOP before the chip is powered */
static const char *const kMzwPdc[10]={"{class: wlan_pdc, ss: rf, res: s3c.v, upval: 916}","{class: wlan_pdc, ss: rf, res: s3c.v, dwnval: 612}",
 "{class: wlan_pdc, ss: rf, res: s1c.v, upval: 1316}","{class: wlan_pdc, ss: rf, res: s1c.v, dwnval: 944}",
 "{class: wlan_pdc, ss: rf, res: s6c.v, upval: 1864}","{class: wlan_pdc, ss: rf, res: s6c.v, dwnval: 1820}",
 "{class: wlan_pdc, ss: bb, res: s2c.v, upval: 976}","{class: wlan_pdc, ss: bb, res: s2c.v, dwnval: 512}",
 "{class: wlan_pdc, ss: bb, res: s4i.v, upval: 940}","{class: wlan_pdc, ss: bb, res: s4i.v, dwnval: 420}"};
extern "C" int meizu21_fw_stat(const char *path,uint64_t *size);
/* D153: "raw:..." names a file on the rawdump FAT copy (linux-firmware WCN7850 hw2.0), anything else a modem_a file */
extern "C" int meizu21_raw_stat(const char *path,uint64_t *size);
extern "C" int meizu21_raw_read_path(const char *path,uint64_t offset,void *to,size_t length);
static int mzwFwStat(const char *path,uint64_t *size){return strncmp(path,"raw:",4)?meizu21_fw_stat(path,size):meizu21_raw_stat(path+4,size);}
static int mzwFwRead(const char *path,uint64_t off,void *to,size_t len){return strncmp(path,"raw:",4)?meizu21_fw_read_path(path,off,to,len):meizu21_raw_read_path(path+4,off,to,len);}

#define MZW_LINES 64
static char gWifiLine[MZW_LINES][112];
static unsigned gWifiLines,gWifiState; /* 0 not run, 1 running, 2 done, 3 stopped on an error */
static void mzwSay(const char *fmt,...) __attribute__((format(printf,1,2)));
static void mzwSay(const char *fmt,...){
 if(gWifiLines>=MZW_LINES)return;
 va_list ap;va_start(ap,fmt);vsnprintf(gWifiLine[gWifiLines],sizeof gWifiLine[0],fmt,ap);va_end(ap);
 IOLog("WIFI: %s\n",gWifiLine[gWifiLines]);++gWifiLines;   /* D148: also to the kernel log (USB serial) */
}
static volatile uint32_t *mzwMap(uint64_t pa,uint32_t size){vm_offset_t v=ml_io_map((vm_offset_t)pa,size);return (volatile uint32_t*)v;}
static inline uint32_t mzwRd(volatile uint32_t *b,uint32_t off){uint32_t v=b[off/4];__asm__ volatile("dmb oshld":::"memory");return v;}
static inline void mzwWr(volatile uint32_t *b,uint32_t off,uint32_t v){__asm__ volatile("dmb oshst":::"memory");b[off/4]=v;__asm__ volatile("dsb sy":::"memory");}
static volatile uint32_t *gMzwGcc,*gMzwTcsr,*gMzwParf,*gMzwPhy,*gMzwDbi,*gMzwAtu,*gMzwConf,*gMzwRsc,*gMzwBar;
static uint64_t gMzwBarPhys,gMzwBarSize;
static uint32_t gMzwBhi;
static void mzwMsiReport(const char *when);   /* D153: defined with the MSI sink below */
static unsigned gWifiVariant;   /* serial variants: 1 abi, 2 hwmode, 4 mlo, 8 a12 (ath12k host_cap), 16 cal (cold boot calibration probe),
   D152 Android kiwi CE table (qca-wifi-host-cmn target_ce_config_wlan_kiwi, pineapple_gki_kiwi-v2_defconfig): 32 ce7 (WMI diag on CE7),
   64 cesz (CE2/CE3 3520 bytes), 128 ce5 (CE5 0 entries, REMOVE_PKT_LOG),
   D153 256 c7 (linux-firmware WLAN.HMT.1.1.c7-00108 amss.bin + m3.bin from rawdump), 512 msi (MSI on, sink page), 1024 c7ref (also the reference BDF) */
static const char *gMzwImage="image/kiwi/amss20.bin";

/* ---- GPIO (TLMM 0xf100000, one page per pin: cfg +0, io +4) ---- */
static volatile uint32_t *mzwGpio(unsigned n){static volatile uint32_t *p[200];if(n>=200)return nullptr;if(!p[n])p[n]=mzwMap(0xf100000ULL+n*0x1000ULL,0x1000);return p[n];}
static void mzwGpioOut(unsigned n,bool high){
 volatile uint32_t *g=mzwGpio(n);if(!g)return;
 uint32_t io=mzwRd(g,4);mzwWr(g,4,high?(io|2u):(io&~2u));
 mzwWr(g,0,(mzwRd(g,0)&~0x3ffu)|(1u<<6)|(1u<<9)); /* function 0 (gpio), 4 mA, no pull, output enable */
}
static void mzwGpioCfg(unsigned n,unsigned func,unsigned pull,bool out){
 volatile uint32_t *g=mzwGpio(n);if(!g)return;
 mzwWr(g,0,(mzwRd(g,0)&~0x3ffu)|(pull&3u)|((func&15u)<<2)|(0u<<6)|(out?(1u<<9):0u)); /* 2 mA */
}
static int mzwGpioIn(unsigned n){volatile uint32_t *g=mzwGpio(n);return g?(int)(mzwRd(g,4)&1u):-1;}
/* The phone's cnss_wlan_en_active/sleep states differ from generic GPIOs:
 * active = pull-up, 16 mA; sleep = pull-down, 2 mA. */
static void mzwWlanEnable(bool high){
 volatile uint32_t *g=mzwGpio(16);if(!g)return;
 const uint32_t old=mzwRd(g,0),io=mzwRd(g,4);
 mzwWr(g,4,high?(io|2u):(io&~2u));
 mzwWr(g,0,(old&~0x3ffu)|(high?3u:1u)|((high?7u:0u)<<6)|(1u<<9));
 mzwSay("  WLAN_EN %s: cfg %x -> %x, io %x",high?"active 16mA pull-up":"sleep 2mA pull-down",old,mzwRd(g,0),mzwRd(g,4));
}

/* ---- 1: RPMh VRM votes ---- */
struct MzwRail{const char *res;uint32_t mv;};
static const MzwRail kMzwRails[10]={{"ldoi1",912},{"ldoi3",1200},{"ldob15",1800},{"ldoc3",1200},{"smpc2",976},{"smpc3",916},{"smpi4",940},{"smpc6",1864},{"smpc1",1316},{"ldok6",1800}};
#define MZW_RAILS (sizeof kMzwRails/sizeof kMzwRails[0])
static int mzwCmdWord(void *ctx,uint32_t at,uint32_t *value){*value=((volatile uint32_t*)ctx)[at/4];return 1;}
/* Completion as Linux rpmh-rsc polls it: every command's status word (after its data word) shows COMPLETED (bit 16) and the TCS is idle.
 * (D109 waited for IRQ_STATUS, which this DRV only sets for TCSes whose interrupt is enabled.) */
static uint32_t gMzwDiag[8];
static int mzwTcsSend(const QcomRscLayout &L,const uint32_t *addr,const uint32_t *val,unsigned n){
 const unsigned tcs=2;const uint32_t tb=0xd00,base=tb+tcs*L.tcs_stride;
 gMzwDiag[0]=mzwRd(gMzwRsc,tb+0);gMzwDiag[1]=mzwRd(gMzwRsc,tb+L.irq_status);gMzwDiag[2]=mzwRd(gMzwRsc,base+L.status);gMzwDiag[3]=mzwRd(gMzwRsc,base+L.cmd_enable);
 if(!gMzwDiag[2])return -16;
 if(gMzwDiag[3])return -17;
 QcomRpmhWrite w[24];const unsigned k=qcom_rpmh_active_request(&L,tcs,addr,val,n,w,24);if(!k)return -22;
 for(unsigned i=0;i<k;i++)mzwWr(gMzwRsc,tb+w[i].offset,w[i].value);
 bool done=false;
 for(unsigned t=0;t<2000 && !done;t++){
  IODelay(50);
  if(!mzwRd(gMzwRsc,base+L.status))continue;
  done=true;
  for(unsigned c=0;c<n;c++)if(!(mzwRd(gMzwRsc,base+L.cmd_stride*c+L.cmd_data+4)&(1u<<16))){done=false;break;}
 }
 for(unsigned c=0;c<4;c++)gMzwDiag[4+c]=c<n?mzwRd(gMzwRsc,base+L.cmd_stride*c+L.cmd_data+4):0;
 if(!done)return -60;
 const unsigned m=qcom_rpmh_finish(&L,tcs,w,24);for(unsigned i=0;i<m;i++)mzwWr(gMzwRsc,tb+w[i].offset,w[i].value);
 return 0;
}
static bool mzwStepPower(void){
 volatile uint32_t *db=mzwMap(0x81c60000ULL,0x20000);gMzwRsc=mzwMap(0x17a20000ULL,0x10000);
 if(!db||!gMzwRsc){mzwSay("1 POWER: map failed");return false;}
 const QcomRscLayout L=qcom_rsc_layout(mzwRd(gMzwRsc,0));
 Meizu21CmdDb r={mzwCmdWord,(void*)db,0x20000u,0,0};
 mzwGpioOut(94,false);                              /* PERST# low before the chip is powered */
 mzwWlanEnable(false);IOSleep(5); /* known low state while rails/clock are established */
 /* D155: the WCN7850 PMU's 32 kHz sleep clock comes from PMK8550 gpio3 (SPMI SID 0 peripheral 0xba), function func1 (source 2), output,
  * no pull, power source 0: the device tree's pinctrl@b800 default state alt_sleep_clk_default, applied by Linux pinctrl at boot. Nothing
  * here set it. Written only when it is not already that, the peripheral belongs to EE 0 and it is a LV/MV pin (subtype 0x10-0x13). */
 {static const uint8_t regs[7]={0x04,0x05,0x40,0x41,0x42,0x44,0x46};uint8_t r[7]={0};bool rd=true;const unsigned pp=0x0ba;
  for(unsigned i=0;i<7;i++)if(!meizu21_spmi_read(pp,regs[i],&r[i]))rd=false;
  const int own=meizu21_spmi_owner(pp);
  const bool on=rd && (r[6]&0x80u) && (r[2]&3u)==1u && (r[5]&0xfu)==2u;
  mzwSay("  sleep clock (PMK8550 gpio3): %s, type %02x sub %02x mode %02x vin %02x pull %02x src %02x en %02x, owner EE %d%s",rd?"read":"NOT READABLE",
         r[0],r[1],r[2],r[3],r[4],r[5],r[6],own,on?" -> already on":"");
  if(rd && !on){
   if(own!=0)mzwSay("  sleep clock: not written (owner EE %d)",own);
   else if(r[1]<0x10 || r[1]>0x13)mzwSay("  sleep clock: not written (subtype %02x is not a LV/MV pin)",r[1]);
   else{int e=meizu21_spmi_write(pp,0x42,5);if(!e)e=meizu21_spmi_write(pp,0x41,0);if(!e)e=meizu21_spmi_write(pp,0x44,2);
    if(!e)e=meizu21_spmi_write(pp,0x40,1);if(!e)e=meizu21_spmi_write(pp,0x46,0x80);
    for(unsigned i=0;i<7;i++)(void)meizu21_spmi_read(pp,regs[i],&r[i]);
    mzwSay("  sleep clock: %s (%d), now mode %02x vin %02x pull %02x src %02x en %02x",e?"WRITE FAILED":"switched on",e,r[2],r[3],r[4],r[5],r[6]);}}}
 {unsigned okc=0;int first=0;for(unsigned i=0;i<10;i++){const int e=meizu21_aop_message(kMzwPdc[i]);if(!e)++okc;else if(!first)first=e;}
  mzwSay("  PDC table to AOP: %u of 10 accepted%s",okc,okc==10?"":" (check)");
  if(okc!=10){mzwSay("1 POWER: PDC table not delivered (err %d), chip not powered",first);return false;}}
 uint32_t addr[MZW_RAILS];
 for(unsigned i=0;i<MZW_RAILS;i++){QcomRpmhResource res={};const int e=meizu21_cmd_find(&r,kMzwRails[i].res,&res);
  if(e){mzwSay("1 POWER: cmd-db %s err=%d",kMzwRails[i].res,e);return false;}addr[i]=res.address;}
 unsigned sent=0;int e=0;
 for(unsigned i=0;i<MZW_RAILS && !e;i++){          /* D121: one rail at a time, 2 ms apart (a softer inrush than two at once) */
  /* D122: LDOs also get their mode register (+8) = 7, high power mode, before enable: every Wi-Fi LDO has qcom,init-mode HPM in the device
   * tree and a 30 mA limit in low power mode; the running firmware draws more, and D121 powered off the moment it started */
  const uint32_t a[3]={addr[i],addr[i]+8,addr[i]+4},v[3]={kMzwRails[i].mv,7,1};
  const uint32_t a2[2]={addr[i],addr[i]+4},v2[2]={kMzwRails[i].mv,1};
  (void)a2;(void)v2;e=mzwTcsSend(L,a,v,3);if(!e)sent++;IOSleep(2);     /* D124: SMPS too (7 = PWM) */
 }
 if(e){mzwSay("1 POWER: RPMh err=%d after %u rails (drv %x)",e,sent,mzwRd(gMzwRsc,0));
  mzwSay("  en=%x irq=%x st=%x ce=%x cmd=%x %x %x %x",gMzwDiag[0],gMzwDiag[1],gMzwDiag[2],gMzwDiag[3],gMzwDiag[4],gMzwDiag[5],gMzwDiag[6],gMzwDiag[7]);return false;}
 {QcomRpmhResource rf={};const int re=meizu21_cmd_find(&r,"clka1",&rf);
  if(re)mzwSay("  RF_CLK1: not in cmd-db (%d), left to the hardware request",re);
  else{const uint32_t a[1]={rf.address+4},v[1]={1};const int ce=mzwTcsSend(L,a,v,1);mzwSay("  RF_CLK1 at %x on: %s (%d)",rf.address,ce?"FAILED":"ok",ce);}}
 IOSleep(5);
 mzwWlanEnable(true);
 /* pwrseq_wcn7850_of_data.pwup_delay_ms=100: settle PMU/RF before
  * PCIe reset release and enumeration, not merely before loading AMSS. */
 IOSleep(100);mzwSay("  WLAN_EN PMU settling: 100ms completed before PCIe init");
 int sw=0;unsigned ms=0;for(;ms<200;ms+=5){sw=mzwGpioIn(19);if(sw==1)break;IOSleep(5);}
 mzwSay("1 POWER OK: %u rails (all in high power mode), WLAN_EN high, SW_CTRL=%d after %ums",(unsigned)MZW_RAILS,sw,ms);
 return true;
}

/* D144: RPMh votes for other drivers (USB): each rail mv, high power mode (7), enabled. 0 or the error. */
extern "C" int meizu21_rpmh_rails(const char *const *names,const uint32_t *mv,unsigned n,char *why,unsigned cap){
 volatile uint32_t *db=mzwMap(0x81c60000ULL,0x20000);if(!gMzwRsc)gMzwRsc=mzwMap(0x17a20000ULL,0x10000);
 if(!db||!gMzwRsc){snprintf(why,cap,"map failed");return -1;}
 const QcomRscLayout L=qcom_rsc_layout(mzwRd(gMzwRsc,0));
 Meizu21CmdDb r={mzwCmdWord,(void*)db,0x20000u,0,0};
 size_t u=0;why[0]=0;
 for(unsigned i=0;i<n;i++){QcomRpmhResource res={};const int e=meizu21_cmd_find(&r,names[i],&res);
  if(e){snprintf(why+u,cap-u,"%s: not in cmd-db (%d)",names[i],e);return -2;}
  const uint32_t a[3]={res.address,res.address+8,res.address+4},v[3]={mv[i],7,1};
  const int t=mzwTcsSend(L,a,v,3);
  const int w=snprintf(why+u,cap-u,"%s@%x %umV %s ",names[i],res.address,mv[i],t?"FAILED":"ok");if(w>0 && (size_t)w<cap-u)u+=(size_t)w;
  if(t)return t;IOSleep(2);}
 return 0;
}
extern "C" int meizu21_rpmh_enable_only(const char *name,char *why,unsigned cap){
 volatile uint32_t *db=mzwMap(0x81c60000ULL,0x20000);if(!gMzwRsc)gMzwRsc=mzwMap(0x17a20000ULL,0x10000);
 if(!db||!gMzwRsc){snprintf(why,cap,"map failed");return -1;}
 const QcomRscLayout L=qcom_rsc_layout(mzwRd(gMzwRsc,0));
 Meizu21CmdDb r={mzwCmdWord,(void*)db,0x20000u,0,0};
 QcomRpmhResource res={};const int e=meizu21_cmd_find(&r,name,&res);
 if(e){snprintf(why,cap,"%s: not in cmd-db (%d)",name,e);return -2;}
 const uint32_t a[1]={res.address+4},v[1]={1};
 const int tr=mzwTcsSend(L,a,v,1);
 snprintf(why,cap,"%s@%x en %s",name,res.address,tr?"FAILED":"ok");
 return tr;
}
/* ---- 2: refclk, GDSCs, clocks ---- */
static bool mzwStepClocks(void){
 gMzwGcc=mzwMap(0x100000ULL,0x1f0000);gMzwTcsr=mzwMap(0x1ff1000ULL,0x1000);
 if(!gMzwGcc||!gMzwTcsr){mzwSay("2 CLOCKS: map failed");return false;}
 mzwWr(gMzwTcsr,0x100,mzwRd(gMzwTcsr,0x100)|1u);     /* tcsr_pcie_0_clkref_en */
 mzwWr(gMzwGcc,0x5214c,mzwRd(gMzwGcc,0x5214c)&~0x9u); /* GDSC votes: pcie_0 (bit 0), pcie_0_phy (bit 3) */
 unsigned t=0;for(;t<200;t++){if((mzwRd(gMzwGcc,0x6b008)&(1u<<16)) && (mzwRd(gMzwGcc,0x6c004)&(1u<<16)))break;IODelay(10);}
 const uint32_t g0=mzwRd(gMzwGcc,0x6b004),g1=mzwRd(gMzwGcc,0x6c000);
 if(t>=200){mzwSay("2 CLOCKS: GDSC not on %x %x cfg %x %x",g0,g1,mzwRd(gMzwGcc,0x6b008),mzwRd(gMzwGcc,0x6c004));return false;}
 mzwWr(gMzwGcc,0x6b078,0);mzwWr(gMzwGcc,0x6b074,mzwRd(gMzwGcc,0x6b074)|1u);           /* aux 19.2 MHz from XO */
 mzwWr(gMzwGcc,0x6b05c,(6u<<8)|5u);mzwWr(gMzwGcc,0x6b058,mzwRd(gMzwGcc,0x6b058)|1u); /* rchng 100 MHz = GPLL0 even / 3 */
 for(t=0;t<100 && ((mzwRd(gMzwGcc,0x6b074)|mzwRd(gMzwGcc,0x6b058))&1u);t++)IODelay(10);
 mzwWr(gMzwGcc,0x6b070,2u);                                                          /* pipe mux on XO until the PHY runs */
 mzwWr(gMzwGcc,0x52008,mzwRd(gMzwGcc,0x52008)|0x7fu);
 mzwWr(gMzwGcc,0x52000,mzwRd(gMzwGcc,0x52000)|(1u<<12)|(1u<<19)|(1u<<22));
 IODelay(100);
 const uint32_t ahb=mzwRd(gMzwGcc,0x6b038),aux=mzwRd(gMzwGcc,0x6b03c),slv=mzwRd(gMzwGcc,0x6b020),rch=mzwRd(gMzwGcc,0x6b054);
 const bool off=((ahb|aux|slv)>>31)&1u;
 mzwSay("2 CLOCKS %s: gdsc %x %x",off?"OFF":"OK",g0,g1);
 mzwSay("  ahb %x aux %x slv %x rchng %x",ahb,aux,slv,rch);
 return !off;
}

/* ---- 3: resets, PERST low, controller configuration, PHY init (order and values of the vendor pci-msm.c msm_pcie_enable) ---- */
static bool mzwStepPhy(void){
 mzwGpioOut(94,false);mzwGpioCfg(94,0,1,true);mzwGpioCfg(95,1,3,false);mzwGpioCfg(96,0,3,false);
 mzwWr(gMzwGcc,0x6b000,1);mzwWr(gMzwGcc,0x6c01c,1);IOSleep(2);
 mzwWr(gMzwGcc,0x6c01c,0);mzwWr(gMzwGcc,0x6b000,0);IOSleep(2);
 gMzwPhy=mzwMap(0x1c06000ULL,0x2000);gMzwParf=mzwMap(0x1c00000ULL,0x3000);
 if(!gMzwPhy||!gMzwParf){mzwSay("3 PHY: map failed");return false;}
 volatile uint32_t *P=gMzwParf;
 mzwWr(P,0x1000,4u);                                  /* PARF_DEVICE_TYPE: root complex */
 mzwWr(P,0x20,mzwRd(P,0x20)&~(1u<<5));                /* PARF_PM_CTRL: allow L1 */
 mzwWr(P,0x40,mzwRd(P,0x40)&~1u);                     /* PARF_PHY_CTRL: PHY out of test power down */
 mzwWr(P,0x350,0);                                    /* PARF_DBI_BASE_ADDR: DBI at the start of the slave space (0x60000000) */
 mzwWr(P,0x00,0x365eu);                               /* PARF_SYS_CTRL */
 mzwWr(P,0x174,mzwRd(P,0x174)|(1u<<4));               /* PARF_MHI_CLOCK_RESET_CTRL */
 mzwWr(P,0x22c,0);                                    /* PARF_INT_ALL_MASK */
 mzwWr(P,0x358,0x4000000u);                           /* PARF_SLV_ADDR_SPACE_SIZE: qcom,slv-addr-space-size */
 mzwWr(P,0x1a8,mzwRd(P,0x1a8)|(1u<<31));              /* PARF_AXI_MSTR_WR_ADDR_HALT */
 for(unsigned i=0;i<sizeof kMzPcie0Phy/sizeof kMzPcie0Phy[0];i++){mzwWr(gMzwPhy,kMzPcie0Phy[i][0],kMzPcie0Phy[i][1]);if(kMzPcie0Phy[i][2])IODelay(kMzPcie0Phy[i][2]);}
 unsigned t=0;uint32_t st=0;for(;t<100;t++){st=mzwRd(gMzwPhy,0x214);if(!(st&(1u<<6)))break;IODelay(100);}
 if(st&(1u<<6)){mzwSay("3 PHY NOT READY: st=%x pd=%x",st,mzwRd(gMzwPhy,0x240));return false;}
 mzwWr(gMzwGcc,0x6b070,0u);IODelay(100);
 mzwSay("3 PHY READY: st=%x after %u00us, pipe %x",st,t,mzwRd(gMzwGcc,0x6b048));
 return true;
}

/* ---- 4: endpoint latency, PERST release, link training; link up = ELBI_SYS_STTS bit 10 (vendor msm_pcie_link_train) ---- */
static bool mzwStepLink(void){
 volatile uint32_t *P=gMzwParf;
 gMzwDbi=mzwMap(0x60000000ULL,0x1000);gMzwAtu=mzwMap(0x60001000ULL,0x1000);
 if(!gMzwDbi||!gMzwAtu){mzwSay("4 LINK: map failed");return false;}
 const uint32_t rcid=mzwRd(gMzwDbi,0);
 if(rcid==0xffffffffu){mzwSay("4 LINK: controller registers not reachable (DBI reads %x)",rcid);return false;}
 mzwWr(gMzwDbi,0x18,0x00010100u);mzwWr(gMzwDbi,0x04,mzwRd(gMzwDbi,0x04)|6u);
 IOSleep(10);                                         /* qcom,ep-latency = 10 ms */
 mzwGpioOut(94,true);IOSleep(1);                      /* PERST# released */
 mzwWr(P,0x1b0,mzwRd(P,0x1b0)|(1u<<8));               /* LTSSM enable */
 uint32_t el=0;unsigned ms=0;uint64_t seen=0;unsigned hi=0;
 for(;ms<1000;ms++){el=mzwRd(gMzwDbi,0xf28);const unsigned st=(el>>12)&0x3fu,ps=mzwRd(P,0x1b0)&0x3fu;seen|=(1ULL<<st)|(1ULL<<ps);if(st>hi)hi=st;if(ps>hi)hi=ps;if(el&(1u<<10))break;IODelay(1000);}
 const bool up=(el&(1u<<10))!=0;
 mzwSay("4 LINK %s after %ums: rc %x elbi %x parf %x",up?"UP":"DOWN",ms,rcid,el,mzwRd(P,0x1b0));
 mzwSay("  LTSSM states seen %llx (highest %u; 0/1 detect, 2-3 polling, 4+ config, 0x11 L0)",(unsigned long long)seen,hi);
 if(up)IOSleep(5);
 return up;
}

/* ---- 5: endpoint ID through iATU region 0 (CFG0, bus 1) ---- */
static bool mzwStepId(void){
 volatile uint32_t *A=gMzwAtu;
 mzwWr(A,0x00,4u);mzwWr(A,0x08,0x60100000u);mzwWr(A,0x0c,0);mzwWr(A,0x10,0x601fffffu);mzwWr(A,0x14,1u<<24);mzwWr(A,0x18,0);mzwWr(A,0x04,0x80000000u);
 IODelay(10);
 gMzwConf=mzwMap(0x60100000ULL,0x1000);if(!gMzwConf){mzwSay("5 ID: map failed");return false;}
 const uint32_t id=mzwRd(gMzwConf,0),cls=mzwRd(gMzwConf,8);
 mzwSay("5 ID %04x:%04x class %06x rev %02x%s",id&0xffffu,id>>16,cls>>8,cls&0xffu,(id==0x110717cbu)?"  = KIWI":"");
 return (id&0xffffu)==0x17cbu;
}

/* PCI capability walk in a config space mapping */
static uint32_t mzwCap(volatile uint32_t *cfg,uint8_t want){
 uint32_t p=mzwRd(cfg,0x34)&0xfcu;
 for(unsigned n=0;p && n<48;n++){const uint32_t h=mzwRd(cfg,p);if((h&0xffu)==want)return p;p=(h>>8)&0xfcu;}
 return 0;
}
/* ---- 6: link speed/width, BAR0 size and address, interrupt capabilities ---- */
static bool mzwStepBar(void){
 volatile uint32_t *C=gMzwConf;
 const uint32_t epx=mzwCap(C,0x10),rcx=mzwCap(gMzwDbi,0x10),msi=mzwCap(C,0x05),msix=mzwCap(C,0x11);
 const uint32_t epl=epx?mzwRd(C,epx+0x10)>>16:0,rcl=rcx?mzwRd(gMzwDbi,rcx+0x10)>>16:0,epcap=epx?mzwRd(C,epx+0xc):0;
 mzwSay("6 LINK Gen%u x%u (chip max Gen%u x%u)",rcl&0xfu,(rcl>>4)&0x3fu,epcap&0xfu,(epcap>>4)&0x3fu);
 {const uint32_t e0=epx?mzwRd(C,epx+0x10):0,r0=rcx?mzwRd(gMzwDbi,rcx+0x10):0;
  if(epx)mzwWr(C,epx+0x10,e0&~3u);
  if(rcx)mzwWr(gMzwDbi,rcx+0x10,r0&~3u);
  mzwWr(gMzwParf,0x20,mzwRd(gMzwParf,0x20)|(1u<<5));   /* PARF_PM_CTRL.REQ_NOT_ENTR_L1 */
  mzwSay("  ASPM off: chip lnkctl %x->%x, root %x->%x, PARF pm %x",e0&0xffffu,epx?mzwRd(C,epx+0x10)&0xffffu:0,r0&0xffffu,rcx?mzwRd(gMzwDbi,rcx+0x10)&0xffffu:0,mzwRd(gMzwParf,0x20));}
 (void)epl;
 const uint32_t b0=mzwRd(C,0x10);
 mzwWr(C,0x10,0xffffffffu);const uint32_t s0=mzwRd(C,0x10);
 const bool is64=(b0&6u)==4u;uint32_t s1=0xffffffffu;
 if(is64){mzwWr(C,0x14,0xffffffffu);s1=mzwRd(C,0x14);}
 const uint64_t mask=((uint64_t)(is64?s1:0xffffffffu)<<32)|(s0&~0xfu);
 const uint64_t size=mask?(~mask+1):0;
 uint64_t base=0x60300000ULL;if(size && size<=0x2000000ULL)base=(base+size-1)&~(size-1);
 const bool fits=size && size<=0x2000000ULL && base+size<=0x64000000ULL;
 if(!fits){mzwWr(C,0x10,b0);if(is64)mzwWr(C,0x14,0);mzwSay("  BAR0 raw %x size %llx: does not fit the window",b0,(unsigned long long)size);return false;}
 mzwWr(C,0x10,(uint32_t)base|(b0&0xfu));if(is64)mzwWr(C,0x14,0);
 /* iATU region 1: MEM, 0x60300000..0x63ffffff identity; root port memory window; endpoint memory + bus master */
 volatile uint32_t *A=gMzwAtu;
 mzwWr(A,0x200,0u);mzwWr(A,0x208,0x60300000u);mzwWr(A,0x20c,0);mzwWr(A,0x210,0x63ffffffu);mzwWr(A,0x214,0x60300000u);mzwWr(A,0x218,0);mzwWr(A,0x204,0x80000000u);
 mzwWr(gMzwDbi,0x20,(0x63f0u<<16)|0x6030u);
 mzwWr(C,0x04,mzwRd(C,0x04)|6u);
 gMzwBarPhys=base;gMzwBarSize=size;
 mzwSay("  BAR0 %s size %lluKB at %llx; MSI cap %x MSI-X cap %x",is64?"64-bit":"32-bit",(unsigned long long)(size>>10),(unsigned long long)base,msi,msix);
 if(msi){const uint32_t m=mzwRd(C,msi);mzwSay("  MSI ctl %x (vectors up to %u, 64-bit %u)",m>>16,1u<<((m>>17)&7u),(m>>23)&1u);}
 return true;
}

/* ---- 7: MHI and BHI registers, chip version ---- */
static bool mzwStepMhi(void){
 const uint32_t sz=gMzwBarSize>0x100000ULL?0x100000u:(uint32_t)gMzwBarSize;
 gMzwBar=mzwMap(gMzwBarPhys,sz);if(!gMzwBar){mzwSay("7 MHI: map failed");return false;}
 volatile uint32_t *B=gMzwBar;
 const uint32_t len=mzwRd(B,0x00),ver=mzwRd(B,0x08),cfg=mzwRd(B,0x10),bhi=mzwRd(B,0x28),bhie=mzwRd(B,0x2c),ctl=mzwRd(B,0x38),st=mzwRd(B,0x48);
 mzwSay("7 MHI len %x ver %x cfg %x ctrl %x status %x",len,ver,cfg,ctl,st);
 mzwSay("  BHI at %x, BHIe at %x",bhi,bhie);
 if(bhi && bhi<sz-0x80){
  mzwSay("  BHI version %x.%x env %x status %x err %x serial %x",mzwRd(B,bhi+4),mzwRd(B,bhi),mzwRd(B,bhi+0x28),mzwRd(B,bhi+0x2c),mzwRd(B,bhi+0x30),mzwRd(B,bhi+0x40));
 }
 /* chip version through the register window (ath12k: WINDOW_REG_ADDRESS 0x310c, window at 0x80000, TCSR_SOC_HW_VERSION 0x1b00000) */
 if(sz>=0x100000u){
  const uint32_t a=0x1b00000u;mzwWr(B,0x310c,0x40000000u|((a>>19)&0x3fu));(void)mzwRd(B,0x310c);
  const uint32_t hv=mzwRd(B,0x80000+(a&0x7ffffu));
  gMzwImage=((hv>>8)&0xfu)>=2?"image/kiwi/amss20.bin":"image/kiwi/amss.bin";
  mzwSay("  SOC_HW_VERSION %x (major %u minor %u) -> %s",hv,(hv>>8)&0xfu,(hv>>4)&0xfu,gMzwImage+11);
 }
 return true;
}

/* ---- 8: firmware files on modem_a ---- */
static void mzwStepFiles(void){
 static const char *const names[]={"amss.bin","amss20.bin","m3.bin","m320.bin","Data.msc","Data20.msc","regdb.bin","bdwlan.bin","bdwlan.e01","bdwlan.e02","bdwlan.e03","bdwlan.e04","bdwlan.e05","bdwlan.e06","bdwlan.e07","bdwlan.e08","bdwlan20.e01"};
 char line[112];unsigned n=0;line[0]=0;unsigned found=0;
 for(unsigned i=0;i<sizeof names/sizeof names[0];i++){
  char path[48];snprintf(path,sizeof path,"image/kiwi/%s",names[i]);uint64_t size=0;
  if(mzwFwStat(path,&size)==0){++found;
   const int w=snprintf(line+n,sizeof line-n,"%s%s %lluK",n?", ":"",names[i],(unsigned long long)(size>>10));
   if(w>0)n+=(unsigned)w;if(n>70){mzwSay("  %s",line);n=0;line[0]=0;}}
 }
 if(n)mzwSay("  %s",line);
 /* the first line of this step goes before the list */
 char head[64];snprintf(head,sizeof head,"8 FILES in modem_a image/kiwi: %u found",found);
 (void)head;
}

/* ---- 8: DMA memory and the apps SMMU (stream mapping to a context bank with translation off, the planner and writer the UFS and USB
 * drivers already use on this phone). The controller's own stream 0x1400 and the endpoint's 0x1401 (device tree iommu-map). ---- */
static IOBufferMemoryDescriptor *gMzwDma;static uint64_t gMzwDmaPhys;static uint8_t *gMzwDmaVirt;
static const uint32_t kMzwDmaBytes=0x80000;          /* the first 512 KB of the image: the boot loader stage (ath12k sbl_size) */
/* D126: the Wi-Fi streams go through a translating SMMU context (AArch64 stage 1, 4 KB granule, 32-bit input). Every DMA buffer is
 * allocated anywhere in RAM and mapped page by page into an I/O address window at 0x10000000-0x7fffffff; the chip only ever sees those
 * addresses (below 2 GB, inside ath12k's 32-bit coherent mask). An access outside what was mapped is terminated and shown as SMMU FAULT.
 * (D125 put the buffers themselves below 4 GB and ran out of contiguous low memory at segment 6.) */
static IOBufferMemoryDescriptor *mzwDmaAlloc(uint32_t bytes,uint64_t align,uint64_t *phys,uint8_t **virt);
static void (*gMzwRedraw)(void);
static volatile uint32_t *gSmS;static unsigned gSmPages,gSmBank[2],gSmBanks,gSmFaults,gSmMapped,gSmL3Used;static bool gSmOn;
/* one contiguous table block: page 0 level 1, pages 1-2 level 2 (0-1 GB, 1-2 GB), pages 3.. level 3 (2 MB each) */
enum{kSmTabPages=128};
static IOBufferMemoryDescriptor *gSmTab;static uint8_t *gSmTabV;static uint64_t gSmTabP;
static const uint64_t kSmIovaBase=0x10000000ull,kSmIovaEnd=0x80000000ull;static uint64_t gSmIova=kSmIovaBase;
static inline unsigned mzwSmCb(unsigned b,unsigned o){return (gSmPages+b)*4096u+o;}
static bool mzwSmmuTables(void){
 if(gSmTab)return true;
 IOBufferMemoryDescriptor *m=IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,(IOOptionBits)kIODirectionInOut|(IOOptionBits)kIOMemoryPhysicallyContiguous|(IOOptionBits)kIOMapWriteCombineCache,
                                                                             kSmTabPages*4096u,0x0000000ffffff000ULL);
 if(!m)return false;
 uint8_t *v=(uint8_t*)m->getBytesNoCopy();IOByteCount c=0;const uint64_t pa=m->getPhysicalSegment(0,&c,kIOMemoryMapperNone);
 if(!v||!pa||c<kSmTabPages*4096u){m->release();return false;}
 volatile uint64_t *z=(volatile uint64_t*)v;for(unsigned i=0;i<kSmTabPages*512u;i++)z[i]=0;
 z[0]=(pa+4096)|3ull;z[1]=(pa+8192)|3ull;
 __asm__ volatile("dsb sy":::"memory");
 gSmTab=m;gSmTabV=v;gSmTabP=pa;gSmL3Used=3;return true;
}
static bool mzwSmmuMapPage(uint64_t iova,uint64_t pa){
 volatile uint64_t *l2=(volatile uint64_t*)(gSmTabV+4096u*(1+(unsigned)(iova>>30)))+((iova>>21)&511);
 if(!(*l2&1)){if(gSmL3Used>=kSmTabPages)return false;*l2=(gSmTabP+4096ull*gSmL3Used)|3ull;gSmL3Used++;}
 const uint64_t t=(*l2&0x0000fffffffff000ull)-gSmTabP;
 volatile uint64_t *l3=(volatile uint64_t*)(gSmTabV+t)+((iova>>12)&511);
 *l3=(pa&~0xfffull)|(1ull<<10)|(2ull<<8)|(1ull<<6)|3ull;      /* page, AttrIndx 0 (normal NC), AP=01 (RW any), outer shareable, AF */
 gSmMapped++;return true;
}
static void mzwSmmuTlbi(void){
 for(unsigned k=0;k<gSmBanks;k++){const unsigned b=gSmBank[k];
  mzwWr(gSmS,mzwSmCb(b,0x610),b);mzwWr(gSmS,mzwSmCb(b,0x7f0),0);           /* TLBIASID, TLBSYNC */
  for(unsigned i=0;i<10000 && (mzwRd(gSmS,mzwSmCb(b,0x7f4))&1);i++)IODelay(1);}
}
/* the buffer's pages, in order, at the next free I/O address with the requested alignment */
static bool mzwIovaMap(IOBufferMemoryDescriptor *m,uint32_t bytes,uint64_t align,uint64_t *iova){
 if(!mzwSmmuTables())return false;
 if(align<4096)align=4096;
 {uint64_t p2=4096;while(p2<bytes)p2<<=1;if(p2>align)align=p2;}   /* D155: size rounded up to a power of two, as dma-iommu */
 const uint64_t base=(gSmIova+align-1)&~(align-1),len=((uint64_t)bytes+4095)&~4095ull;
 if(base+len>kSmIovaEnd)return false;
 for(uint64_t o=0;o<len;){IOByteCount c=0;const uint64_t pa=m->getPhysicalSegment(o,&c,kIOMemoryMapperNone);
  if(!pa || c<4096)return false;
  for(uint64_t k=0;k+4096<=c && o<len;k+=4096,o+=4096)if(!mzwSmmuMapPage(base+o,pa+k))return false;}
 __asm__ volatile("dsb sy":::"memory");
 gSmIova=base+len;*iova=base;if(gSmOn)mzwSmmuTlbi();return true;
}
static void mzwSmmuCheck(void){
 if(!gSmOn || gSmFaults>=6)return;
 bool any=false;
 for(unsigned k=0;k<gSmBanks;k++){const unsigned b=gSmBank[k];const uint32_t fsr=mzwRd(gSmS,mzwSmCb(b,0x58));
  if(!(fsr&0xc00001feu))continue;                                   /* D127: TF..UUT, SS, MULTI; bits 9-10 are only FORMAT */
  const uint64_t far=(uint64_t)mzwRd(gSmS,mzwSmCb(b,0x60))|((uint64_t)mzwRd(gSmS,mzwSmCb(b,0x64))<<32);
  const uint32_t syn0=mzwRd(gSmS,mzwSmCb(b,0x68)),sid=mzwRd(gSmS,0x1400+4*b);
  mzwSay("SMMU FAULT bank %u: fsr %x far %llx fsynr0 %x stream %x (%s)",b,fsr,(unsigned long long)far,syn0,sid&0xffff,(syn0&16)?"write":"read");
  mzwWr(gSmS,mzwSmCb(b,0x58),fsr);gSmFaults++;any=true;}
 const uint32_t g=mzwRd(gSmS,0x48);
 if(g){const uint64_t far=(uint64_t)mzwRd(gSmS,0x40)|((uint64_t)mzwRd(gSmS,0x44)<<32);
  mzwSay("SMMU GLOBAL FAULT sgfsr %x far %llx syn0 %x stream %x",g,(unsigned long long)far,mzwRd(gSmS,0x50),mzwRd(gSmS,0x54)&0xffff);
  mzwWr(gSmS,0x48,g);gSmFaults++;any=true;}
 if(any && gMzwRedraw)gMzwRedraw();
}
static const char *mzwSmmuTranslate(void){
 if(!mzwSmmuTables())return "no page tables";
 for(unsigned k=0;k<gSmBanks;k++){const unsigned b=gSmBank[k];
  if(mzwRd(gSmS,mzwSmCb(b,0)))return "bank not in bypass";
  mzwWr(gSmS,mzwSmCb(b,0x10),1);                                    /* TCR2: PASize 36 bits, 8-bit ASID */
  *(volatile uint64_t*)((volatile uint8_t*)gSmS+mzwSmCb(b,0x20))=gSmTabP|((uint64_t)b<<48);__asm__ volatile("dsb sy":::"memory");
  *(volatile uint64_t*)((volatile uint8_t*)gSmS+mzwSmCb(b,0x28))=0;__asm__ volatile("dsb sy":::"memory");
  mzwWr(gSmS,mzwSmCb(b,0x30),32u|(2u<<12)|(1u<<23));                  /* TCR: T0SZ 32, walks NC outer shareable, TG0 4K, EPD1 */
  mzwWr(gSmS,mzwSmCb(b,0x38),0x0000ff44u);mzwWr(gSmS,mzwSmCb(b,0x3c),0);  /* MAIR: 0 normal NC, 1 WB */
  mzwWr(gSmS,mzwSmCb(b,0x58),mzwRd(gSmS,mzwSmCb(b,0x58)));            /* clear old faults */
  const uint64_t t=(uint64_t)mzwRd(gSmS,mzwSmCb(b,0x20))|((uint64_t)mzwRd(gSmS,mzwSmCb(b,0x24))<<32);
  if(t!=(gSmTabP|((uint64_t)b<<48)))return "TTBR0 readback";
 }
 mzwSmmuTlbi();
 for(unsigned k=0;k<gSmBanks;k++){const unsigned b=gSmBank[k];
  mzwWr(gSmS,mzwSmCb(b,0),1u|2u|4u|0x20u|(1u<<12));                    /* M, TRE, AFE, CFRE (no IRQ: polled), ASIDPNE; faults terminate */
  if(!(mzwRd(gSmS,mzwSmCb(b,0))&1))return "SCTLR readback";}
 mzwSmmuTlbi();
 gSmOn=true;return nullptr;
}
static bool mzwPrepareDma(void);
static bool mzwStepSmmu(void){
 gMzwDma=mzwDmaAlloc(kMzwDmaBytes,4096,&gMzwDmaPhys,&gMzwDmaVirt);
 if(!gMzwDma){mzwSay("8 SMMU: no 512 KB DMA buffer (or no page tables)");return false;}
 if(!mzwPrepareDma())return false;
 mzwSay("8 SMMU: programming");--gWifiLines;
 volatile uint32_t *S=mzwMap(0x15000000ULL,0xd0000);if(!S){mzwSay("8 SMMU: map failed");return false;}
 gSmS=S;gSmPages=1u<<(((mzwRd(S,0x24)>>28)&7)+1);
 auto rd=[S](unsigned o){return mzwRd(S,o);};
 auto wr=[S](unsigned o,uint32_t v){mzwWr(S,o,v);};
 const uint16_t sids[2]={0x1400,0x1401};
 for(unsigned k=0;k<2;k++){
  UfsSmmuPlan pl=planUfsSmmu(sids[k],gMzwDmaPhys,kMzwDmaBytes,rd);
  const char *e=pl.error?pl.error:configureUfsSmmu(pl,sids[k],rd,wr);
  if(e){mzwSay("8 SMMU %x: %s (slot %u bank %u smr %x s2cr %x)",sids[k],e,pl.slot,pl.bank,pl.smr,pl.s2cr);return false;}
  mzwSay("8 SMMU %x -> group %u, bank %u%s",sids[k],pl.slot,pl.bank,pl.reuse?" (reused)":"");
  if(!gSmBanks || gSmBank[0]!=pl.bank)gSmBank[gSmBanks++]=pl.bank;
 }
 {const char *te=mzwSmmuTranslate();if(te){mzwSay("8 SMMU translation: %s",te);return false;}}
 mzwSay("8 SMMU translating: %u pages at I/O %llx-%llx, %u tables, faults caught",gSmMapped,(unsigned long long)kSmIovaBase,(unsigned long long)gSmIova,gSmL3Used);
 mzwSay("  DMA buffer at I/O %llx (512 KB, write-combined)",(unsigned long long)gMzwDmaPhys);
 return true;
}

/* ---- 9: the boot loader stage through BHI (Linux mhi boot.c mhi_fw_load_bhi): image address, size, doorbell with a session id,
 * then BHI_STATUS bits 31:30 = 2 success / 3 error, and the execution environment should leave PBL. ---- */
static const char *mzwEe(uint32_t e){static const char *const n[]={"PBL","SBL","AMSS","RDDM","WFW","PTHRU","EDL","FP"};return e<8?n[e]:"?";}
static bool mzwStepBhi(void){
 volatile uint32_t *B=gMzwBar;const uint32_t bhi=mzwRd(B,0x28);
 if(!bhi||bhi>=0x1000){mzwSay("9 BHI: no BHI offset (%x)",bhi);return false;}
 gMzwBhi=bhi;
 const uint32_t ee0=mzwRd(B,bhi+0x28);
 __asm__ volatile("dsb sy":::"memory");
 const uint32_t magic=(uint32_t)gMzwDmaVirt[0]|((uint32_t)gMzwDmaVirt[1]<<8)|((uint32_t)gMzwDmaVirt[2]<<16)|((uint32_t)gMzwDmaVirt[3]<<24);
 mzwSay("9 BHI: %s first 512 KB loaded (head %08x), env before %s",gMzwImage,magic,mzwEe(ee0));
 mzwWr(B,bhi+0x2c,0);                                 /* BHI_STATUS */
 mzwWr(B,bhi+0x0c,(uint32_t)(gMzwDmaPhys>>32));       /* BHI_IMGADDR_HIGH */
 mzwWr(B,bhi+0x08,(uint32_t)gMzwDmaPhys);             /* BHI_IMGADDR_LOW */
 mzwWr(B,bhi+0x10,kMzwDmaBytes);                      /* BHI_IMGSIZE */
 const uint32_t session=(uint32_t)(mach_absolute_time()&0x3fffffffu)|1u;
 mzwWr(B,bhi+0x18,session);                           /* BHI_IMGTXDB */
 uint32_t st=0;unsigned ms=0;
 for(;ms<3000;ms+=5){st=mzwRd(B,bhi+0x2c);if(((st>>30)&3u)>=2u)break;IOSleep(5);}
 const unsigned code=(st>>30)&3u;
 uint32_t ee=mzwRd(B,bhi+0x28);unsigned wait=0;
 if(code==2)for(;wait<3000 && ee==ee0;wait+=10){IOSleep(10);ee=mzwRd(B,bhi+0x28);}
 mzwSay("  BHI status %x (%s) after %ums, err %x dbg %x %x",st,code==2?"SUCCESS":code==3?"ERROR":"no answer",ms,mzwRd(B,bhi+0x30),mzwRd(B,bhi+0x34),mzwRd(B,bhi+0x38));
 mzwSay("  env now %s (%u) after %ums more; MHI status %x",mzwEe(ee),ee,wait,mzwRd(B,0x48));
 return code==2;
}

/* ---- 10-12: MHI to M0 and the full firmware through BHIe (Linux drivers/bus/mhi/host: boot.c mhi_fw_load_handler for a full boot
 * chain download, pm.c mhi_ready_state_transition, init.c mhi_init_mmio / mhi_init_dev_ctxt; ath12k wifi7/mhi.c WCN7850 config:
 * 128 channels, event ring 0 control (32 elements), event ring 1 data (256), IPCR channels 20/21 on ring 1; seg_len 512 KB).
 * No interrupts are set up (MSI stays disabled): everything is polled. ---- */
static IOBufferMemoryDescriptor *mzwDmaAlloc(uint32_t bytes,uint64_t align,uint64_t *phys,uint8_t **virt){
 IOBufferMemoryDescriptor *m=IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,(IOOptionBits)kIODirectionInOut|(IOOptionBits)kIOMemoryPhysicallyContiguous|(IOOptionBits)kIOMapWriteCombineCache,
                                                                             bytes,0x0000000ffffff000ULL);     /* D126: anywhere; the chip sees the I/O address */
 if(!m)return nullptr;
 *virt=(uint8_t*)m->getBytesNoCopy();
 if(!*virt||!mzwIovaMap(m,bytes,align,phys)){m->release();return nullptr;}
 volatile uint32_t *z=(volatile uint32_t*)*virt;for(uint32_t i=0;i<bytes/4;i++)z[i]=0;__asm__ volatile("dsb sy":::"memory");return m;
}
static inline void mzwPut32(uint8_t *p,uint32_t v){p[0]=(uint8_t)v;p[1]=(uint8_t)(v>>8);p[2]=(uint8_t)(v>>16);p[3]=(uint8_t)(v>>24);}
static inline void mzwPut64(uint8_t *p,uint64_t v){mzwPut32(p,(uint32_t)v);mzwPut32(p+4,(uint32_t)(v>>32));}
static inline uint32_t mzwGet32(const volatile uint8_t *p){return (uint32_t)p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);}
static inline uint64_t mzwGet64(const volatile uint8_t *p){return (uint64_t)mzwGet32(p)|((uint64_t)mzwGet32(p+4)<<32);}
/* control block layout (64 KB, 64 KB aligned): channel contexts 128 x 44 at 0, event contexts 2 x 44 at 0x1800, command context at 0x1900,
 * command ring 128 x 16 at 0x2000, event ring 0 32 x 16 at 0x2800, event ring 1 256 x 16 at 0x3000 (each ring aligned to its length) */
static uint8_t *gMhiV;static uint64_t gMhiP;static uint32_t gMhiChdb,gMhiErdb;
enum{MZW_CCTX=0,MZW_ECTX=0x1800,MZW_CMDCTX=0x1900,MZW_CMDR=0x2000,MZW_ER0=0x2800,MZW_ER1=0x3000};
static void mzwDb(uint32_t off,uint64_t v){mzwWr(gMzwBar,off+4,(uint32_t)(v>>32));mzwWr(gMzwBar,off,(uint32_t)v);}
static unsigned gMhiEvSeen,gMhiEeAmss;static char gMhiEvText[96];
static void mzwScanEvents(void){
 /* event ring 0: the device advances rp in the context; list the events between the start and rp */
 const uint64_t rp=mzwGet64(gMhiV+MZW_ECTX+28);
 unsigned n=0,len=0;gMhiEvText[0]=0;
 for(uint64_t a=gMhiP+MZW_ER0;a<rp && a<gMhiP+MZW_ER0+32*16 && n<12;a+=16,n++){
  const uint8_t *e=gMhiV+(a-gMhiP);const uint32_t d0=mzwGet32(e+8),d1=mzwGet32(e+12),type=(d1>>16)&0xffu;
  if(type==0x40 && (d0>>24)==2u)gMhiEeAmss=1;
  const int w=snprintf(gMhiEvText+len,sizeof gMhiEvText-len,"%s%s%u",n?" ":"",type==0x20?"st":type==0x40?"ee":type==0x21?"cc":"t",d0>>24);
  if(w>0 && (unsigned)w<sizeof gMhiEvText-len)len+=(unsigned)w;
 }
 gMhiEvSeen=n;
}
static bool mzwStepMhiReady(void){
 volatile uint32_t *B=gMzwBar;
 if(!gMhiV){mzwSay("10 MHI: no control memory");return false;}
 unsigned t=0;
 for(;t<2000 && (mzwRd(B,0x38)&2u);t+=5)IOSleep(5);          /* MHICTRL.RESET clear */
 uint32_t st=0;unsigned t2=0;
 for(;t2<5000;t2+=5){st=mzwRd(B,0x48);if(st&1u)break;IOSleep(5);} /* MHISTATUS.READY */
 const uint32_t ver=mzwRd(B,0x08),cfg=mzwRd(B,0x10);
 if(!(st&1u)){mzwSay("10 MHI not ready: status %x ctrl %x ver %x cfg %x",st,mzwRd(B,0x38),ver,cfg);return false;}
 /* contexts */
 for(unsigned c=0;c<128;c++){uint8_t *x=gMhiV+MZW_CCTX+44*c;const bool ipcr=(c==20||c==21);
  mzwPut32(x,0);mzwPut32(x+4,ipcr?(c==20?1u:2u):0u);mzwPut32(x+8,ipcr?1u:0u);}
 const uint32_t erl[2]={32*16,256*16},ero[2]={MZW_ER0,MZW_ER1};
 for(unsigned e=0;e<2;e++){uint8_t *x=gMhiV+MZW_ECTX+44*e;
  mzwPut32(x,e==1?(1u<<16):0u);mzwPut32(x+4,1);mzwPut32(x+8,e+1);
  mzwPut64(x+12,gMhiP+ero[e]);mzwPut64(x+20,erl[e]);mzwPut64(x+28,gMhiP+ero[e]);mzwPut64(x+36,gMhiP+ero[e]);}
 {uint8_t *x=gMhiV+MZW_CMDCTX;mzwPut64(x+12,gMhiP+MZW_CMDR);mzwPut64(x+20,128*16);mzwPut64(x+28,gMhiP+MZW_CMDR);mzwPut64(x+36,gMhiP+MZW_CMDR);}
 __asm__ volatile("dsb sy":::"memory");
 /* mhi_init_mmio */
 gMhiChdb=mzwRd(B,0x18);gMhiErdb=mzwRd(B,0x20);
 mzwWr(B,0x5c,(uint32_t)((gMhiP+MZW_CCTX)>>32));mzwWr(B,0x58,(uint32_t)(gMhiP+MZW_CCTX));
 mzwWr(B,0x64,(uint32_t)((gMhiP+MZW_ECTX)>>32));mzwWr(B,0x60,(uint32_t)(gMhiP+MZW_ECTX));
 mzwWr(B,0x6c,(uint32_t)((gMhiP+MZW_CMDCTX)>>32));mzwWr(B,0x68,(uint32_t)(gMhiP+MZW_CMDCTX));
 mzwWr(B,0x84,0);mzwWr(B,0x80,0);mzwWr(B,0x9c,0);mzwWr(B,0x98,0);            /* iova start 0 */
 mzwWr(B,0x8c,0xfu);mzwWr(B,0x88,0xffffffffu);mzwWr(B,0xa4,0xfu);mzwWr(B,0xa0,0xffffffffu); /* iova stop: 36-bit DMA (ath12k mask) */
 mzwWr(B,0x10,(mzwRd(B,0x10)&~0xffff0000u)|(2u<<16)|(0u<<24));             /* MHICFG: 2 event rings, 0 hardware rings */
 /* give the device every event ring element, ring the event doorbells */
 for(unsigned e=0;e<2;e++){const uint64_t wp=gMhiP+ero[e]+erl[e]-16;mzwPut64(gMhiV+MZW_ECTX+44*e+36,wp);__asm__ volatile("dsb sy":::"memory");mzwDb(gMhiErdb+8*e,wp);}
 /* device wake doorbell (channel doorbell 127) and M0 */
 mzwDb(gMhiChdb+8*127,1);
 mzwWr(B,0x38,(mzwRd(B,0x38)&~0xff00u)|(2u<<8));
 uint32_t ms=0;for(;ms<3000;ms+=10){st=mzwRd(B,0x48);if(((st>>8)&0xffu)==2u)break;IOSleep(10);}
 mzwScanEvents();
 mzwSay("10 MHI READY after %ums, %s after %ums more: ver %x cfg %x",t+t2,((st>>8)&0xffu)==2u?"M0":"no M0",ms,ver,mzwRd(B,0x10));
 mzwSay("  status %x chdb %x erdb %x control memory %llx; events: %s",st,gMhiChdb,gMhiErdb,(unsigned long long)gMhiP,gMhiEvSeen?gMhiEvText:"none");
 return ((st>>8)&0xffu)==2u;
}
static uint64_t gBhieVp,gBhieLen,gBhieOff;static unsigned gBhieSegs;
static bool mzwStepBhie(void){
 volatile uint32_t *B=gMzwBar;const uint32_t bhie=mzwRd(B,0x2c);
 if(!gBhieSegs){mzwSay("11 BHIe: firmware not prepared");return false;}
 mzwSay("11 BHIe: %s %lluKB from offset %llu in %u segments, vector table %llx",gMzwImage+11,(unsigned long long)(gBhieLen>>10),(unsigned long long)gBhieOff,gBhieSegs,(unsigned long long)gBhieVp);
 const uint32_t seq=(uint32_t)(mach_absolute_time()&0x3fffffffu)|1u;
 mzwWr(B,bhie+0x30,(uint32_t)(gBhieVp>>32));mzwWr(B,bhie+0x2c,(uint32_t)gBhieVp);mzwWr(B,bhie+0x34,16u*gBhieSegs);
 mzwWr(B,bhie+0x3c,(mzwRd(B,bhie+0x3c)&~0x3fffffffu)|seq);
 uint32_t st=0;unsigned ms=0;
 for(;ms<10000;ms+=10){st=mzwRd(B,bhie+0x44);if((st>>30)&3u)break;IOSleep(10);}
 const unsigned code=(st>>30)&3u;
 mzwSay("  BHIe status %x (%s) after %ums",st,code==2?"COMPLETE":code==3?"ERROR":"no answer",ms);
 return code==2;
}
/* Step 12 without touching the chip while its link may be down: D117 powered the phone off here, most likely a CPU read of a BAR register
 * while the firmware retrained the link (the read never completes and the watchdog resets the SoC). The root port's ELBI status is on our
 * side and always safe; BAR reads only happen while it says link up. Progress is also read from our own event ring in memory. */
/* D120: after the firmware load NOTHING on the chip is read any more: only the root port's own link status (our side) and our event ring
 * in memory. D119 froze within 0.5 s of this step and then powered off (watchdog): this tells a hung chip-register read apart from
 * something the chip does by itself. Progress every 100 ms with the raw event words. */
static bool mzwStepAmss(void){
 unsigned ms=0,downs=0,firstDown=0,downLt=0,upAgain=0,lastShow=0;bool wasUp=true,amss=false;
 mzwSay("12 FIRMWARE: waiting");const unsigned line=gWifiLines-1;
 mzwSay("  ring 0: -");const unsigned line2=gWifiLines-1;
 for(;ms<20000;ms+=10){
  const uint32_t el=mzwRd(gMzwDbi,0xf28);const bool up=(el&(1u<<10))!=0;
  if(!up && wasUp){++downs;if(downs==1){firstDown=ms;downLt=(el>>12)&0x3fu;}}
  if(up && !wasUp && !upAgain)upAgain=ms;
  wasUp=up;
  mzwScanEvents();mzwSmmuCheck();
  if(gMhiEeAmss){amss=true;break;}
  if(ms==0 || ms-lastShow>=100){lastShow=ms;
   snprintf(gWifiLine[line],sizeof gWifiLine[0],"12 FIRMWARE: %ums, link %s (ltssm %u), drops %u (first at %ums ltssm %u)",ms,up?"up":"DOWN",(el>>12)&0x3fu,downs,firstDown,downLt);
   const uint64_t rp=mzwGet64(gMhiV+MZW_ECTX+28);
   const uint8_t *e=gMhiV+MZW_ER0+16*(gMhiEvSeen?gMhiEvSeen-1:0);
   snprintf(gWifiLine[line2],sizeof gWifiLine[0],"  ring 0: %u events [%s], rp +%llx, last %08x %08x",gMhiEvSeen,gMhiEvSeen?gMhiEvText:"",(unsigned long long)(rp-(gMhiP+MZW_ER0)),mzwGet32(e+8),mzwGet32(e+12));
   if(gMzwRedraw)gMzwRedraw();}
  IOSleep(10);
 }
 const uint32_t el=mzwRd(gMzwDbi,0xf28);
 snprintf(gWifiLine[line],sizeof gWifiLine[0],"12 FIRMWARE: %s after %ums, link %s (ltssm %u), drops %u (first at %ums, back at %ums)",amss?"AMSS RUNNING":"no AMSS event",ms,(el&(1u<<10))?"up":"DOWN",(el>>12)&0x3fu,downs,firstDown,upAgain);
 snprintf(gWifiLine[line2],sizeof gWifiLine[0],"  ring 0: %u events [%s]",gMhiEvSeen,gMhiEvSeen?gMhiEvText:"");
 return amss;
}

/* ---- D121 step 8 first half: all DMA memory and all firmware file reads happen here, before the SMMU is written (D120 sometimes hung in
 * step 8; the UFS reads of steps 9/11 then ran while the chip was alive). Progress is shown in place. ---- */
static bool mzwPrepareDma(void){
 mzwSay("8 MEMORY: reading the firmware");const unsigned line=gWifiLines-1;
 if(gMzwRedraw)gMzwRedraw();
 if(mzwFwRead(gMzwImage,0,gMzwDmaVirt,kMzwDmaBytes)){mzwSay("8 MEMORY: cannot read %s",gMzwImage);return false;}
 if(!mzwDmaAlloc(0x10000,0x10000,&gMhiP,&gMhiV)){mzwSay("8 MEMORY: no MHI control memory");return false;}
 uint64_t fsz=0;
 if(mzwFwStat(gMzwImage,&fsz)||fsz<=kMzwDmaBytes){mzwSay("8 MEMORY: image size unknown");return false;}
 /* a second ELF right after the boot loader stage is loaded on its own, else the whole file (mhi_fw_load_handler) */
 uint8_t head[4]={0};uint64_t off=0;
 if(!mzwFwRead(gMzwImage,kMzwDmaBytes,head,4) && head[0]==0x7f && head[1]=='E' && head[2]=='L' && head[3]=='F')off=kMzwDmaBytes;
 const uint64_t len=fsz-off;const unsigned segs=(unsigned)((len+kMzwDmaBytes-1)/kMzwDmaBytes);
 if(segs>64){mzwSay("8 MEMORY: %u segments, too many",segs);return false;}
 uint64_t vp=0;uint8_t *vv=nullptr;
 if(!mzwDmaAlloc(4096,4096,&vp,&vv)){mzwSay("8 MEMORY: no vector table memory");return false;}
 for(unsigned i=0;i<segs;i++){
  uint64_t sp=0;uint8_t *sv=nullptr;const uint32_t n=(uint32_t)((len-(uint64_t)i*kMzwDmaBytes)<kMzwDmaBytes?(len-(uint64_t)i*kMzwDmaBytes):kMzwDmaBytes);
  snprintf(gWifiLine[line],sizeof gWifiLine[0],"8 MEMORY: segment %u of %u",i+1,segs);if(gMzwRedraw)gMzwRedraw();
  if(!mzwDmaAlloc(kMzwDmaBytes,4096,&sp,&sv)){mzwSay("8 MEMORY: no memory for segment %u",i);return false;}
  if(mzwFwRead(gMzwImage,off+(uint64_t)i*kMzwDmaBytes,sv,n)){mzwSay("8 MEMORY: read failed at segment %u",i);return false;}
  mzwPut64(vv+16*i,sp);mzwPut64(vv+16*i+8,n);
 }
 __asm__ volatile("dsb sy":::"memory");
 gBhieVp=vp;gBhieLen=len;gBhieOff=off;gBhieSegs=segs;
 snprintf(gWifiLine[line],sizeof gWifiLine[0],"8 MEMORY: firmware in memory (512 KB + %lluKB in %u segments), MHI control %llx",(unsigned long long)(len>>10),segs,(unsigned long long)gMhiP);
 if(gMzwRedraw)gMzwRedraw();
 return true;
}
/* ---- D121 step 0: instead of a fixed delay after boot, wait until the ADSP start is over (it shares the AOP mailbox and the power
 * requests) and the CPUs have been quiet for a second; 20 s at most, then it runs anyway and says so. ---- */
static void mzwWaitReady(void){
 mzwSay("0 READY: waiting");const unsigned line=gWifiLines-1;
 unsigned ms=0,quiet=0,lastShow=0;int32_t st=0;uint32_t avg=0;bool adsp=false,ready=false;
 for(;ms<20000;ms+=50){
  st=native_adsp_stats[0];adsp=st<0 || st>=11;               /* failed, or ready (11) / glink (12) / channels (13) */
  avg=meizu21_cpu_busy_permille[1];quiet=avg<350?quiet+50:0;
  if(adsp && quiet>=1000){ready=true;break;}
  if(ms-lastShow>=500 || ms==0){lastShow=ms;
   snprintf(gWifiLine[line],sizeof gWifiLine[0],"0 READY: %us, ADSP stage %d%s, CPU %u.%u%% (quiet %ums)",ms/1000,st,adsp?" ok":"",avg/10,avg%10,quiet);
   if(gMzwRedraw)gMzwRedraw();}
  IOSleep(50);
 }
 snprintf(gWifiLine[line],sizeof gWifiLine[0],"0 READY: %s after %ums (ADSP stage %d, CPU %u.%u%%)",ready?"ok":"forced after timeout",ms,st,avg/10,avg%10);
 if(gMzwRedraw)gMzwRedraw();
}
/* ---- 13: MHI channels 20/21 (IPCR = QRTR over MHI, ath12k WCN7850 config: 64 elements each, event ring 1, doorbell burst disabled).
 * D123: event ring 1 is read with wrap-around and its elements are given back (Linux mhi_recycle_ev_ring_element); receive buffers are
 * re-posted; QRTR DATA packets addressed to our QMI port are queued for the QMI client; RESUME_TX is answered when the sender asks.
 * Linux: mhi main.c, qrtr mhi.c / af_qrtr.c (v1 header: version, type, src node, src port, confirm_rx, size, dst node, dst port). ---- */
enum{MZW_TRE20=0x4000,MZW_TRE21=0x4400,MZW_TXBUF=0x4800,MZW_RXBUF=0x8000,MZW_RXN=8,MZW_RXSZ=0x1000,MZW_QMI_PORT=0x4001};
static uint64_t gMzwCmdWp,gMzwTre20Wp,gMzwTre21Wp;
static unsigned gMzwEr1Rd,gMzwTx20Done,gMzwEr1Other;
static void mzwCmd(uint32_t chid,uint32_t type){
 if(!gMzwCmdWp)gMzwCmdWp=gMhiP+MZW_CMDR;
 uint8_t *t=gMhiV+(gMzwCmdWp-gMhiP);mzwPut64(t,0);mzwPut32(t+8,0);mzwPut32(t+12,(chid<<24)|(type<<16));
 gMzwCmdWp+=16;mzwPut64(gMhiV+MZW_CMDCTX+36,gMzwCmdWp);__asm__ volatile("dsb sy":::"memory");
 mzwDb(0x70,gMzwCmdWp);                                           /* CRDB */
}
/* control ring: completions of our commands (type 0x21), code in dword0 bits 31:24 */
static unsigned mzwCmdDone(unsigned *badCode){
 const uint64_t rp=mzwGet64(gMhiV+MZW_ECTX+28);unsigned n=0;*badCode=0;
 for(uint64_t a=gMhiP+MZW_ER0;a<rp && a<gMhiP+MZW_ER0+32*16;a+=16){const uint8_t *e=gMhiV+(a-gMhiP);
  if(((mzwGet32(e+12)>>16)&0xffu)==0x21u){++n;const uint32_t c=mzwGet32(e+8)>>24;if(c!=1u)*badCode=c;}}
 return n;
}
static void mzwTre(uint64_t *wp,uint32_t ringOff,uint64_t buf,uint32_t len){
 if(!*wp)*wp=gMhiP+ringOff;
 uint8_t *t=gMhiV+(*wp-gMhiP);mzwPut64(t,buf);mzwPut32(t+8,len&0xffffu);mzwPut32(t+12,(2u<<16)|(1u<<9));
 *wp+=16;if(*wp>=gMhiP+ringOff+64*16)*wp=gMhiP+ringOff;           /* 64-element ring wraps */
}
static void mzwRing(unsigned ch,uint64_t wp){mzwPut64(gMhiV+MZW_CCTX+44*ch+36,wp);__asm__ volatile("dsb sy":::"memory");mzwDb(gMhiChdb+8*ch,wp);}
static unsigned gQrtrHello,gQrtrServers,gQrtrPackets,gQrtrData;static bool gWlfwFound,gQrtrHelloSent,gQrtrNeedHello;
static uint32_t gQrtrNode=7,gQrtrWlfwPort=1,gQrtrResumeNode,gQrtrResumePort,gQrtrResumeMyNode,gQrtrResumeMyPort,gQrtrResumes;static bool gQrtrResume;
/* received QMI messages (QRTR DATA to our port) */
struct MzwQmiMsg{bool used;uint8_t type;uint16_t txn,id,len;uint8_t d[3072];};
static MzwQmiMsg gQmiQ[16];static unsigned gQmiDropped,gQmiPurged;static char gQmiPurgedIds[48];   /* D129: 16 slots (was 8) */
static void mzwQrtrPacket(const uint8_t *q,uint32_t len){
 const uint32_t ver=mzwGet32(q),qt=mzwGet32(q+4),sn=mzwGet32(q+8),sp=mzwGet32(q+12),conf=mzwGet32(q+16),sz=mzwGet32(q+20),dp=mzwGet32(q+28);
 ++gQrtrPackets;
 /* D130: any packet with confirm_rx is answered with RESUME_TX whose client is the packet's DESTINATION (us). D123-D129 named the sender,
  * so the firmware's flow control never reopened: it stops after QRTR_TX_FLOW_HIGH (10) unconfirmed packets, the BDF answer was the 11th. */
 if(conf){gQrtrResume=true;gQrtrResumeNode=sn;gQrtrResumePort=sp;gQrtrResumeMyNode=mzwGet32(q+24);gQrtrResumeMyPort=dp;}
 if(qt==2u){++gQrtrHello;if(gQrtrHello==1)mzwSay("  QRTR v%u HELLO from node %u port %x",ver,sn,sp);if(!gQrtrHelloSent)gQrtrNeedHello=true;return;}
 if(qt==4u && sz>=20 && len>=52){const uint32_t svc=mzwGet32(q+36),ins=mzwGet32(q+40),nn=mzwGet32(q+44),np=mzwGet32(q+48);++gQrtrServers;
  if(svc==0x45u){gWlfwFound=true;gQrtrNode=nn;gQrtrWlfwPort=np;}
  mzwSay("  QRTR NEW_SERVER service %x%s instance %x at node %u port %u",svc,svc==0x45u?" (WLFW)":"",ins,nn,np);return;}
 if(qt!=1u){static unsigned shown;if(shown<24){++shown;IOLog("WIFI: QRTR control type %u from node %u port %x size %u: %08x %08x %08x %08x %08x\n",qt,sn,sp,sz,
   len>=36?mzwGet32(q+32):0u,len>=40?mzwGet32(q+36):0u,len>=44?mzwGet32(q+40):0u,len>=48?mzwGet32(q+44):0u,len>=52?mzwGet32(q+48):0u);}return;}   /* D169 */
 if(qt==1u && sz>=7 && sz+32<=len && dp!=MZW_QMI_PORT){static unsigned shownD;if(shownD<24){++shownD;IOLog("WIFI: QRTR data to port %x from node %u port %x size %u\n",dp,sn,sp,sz);}}
 if(qt==1u && sz>=7 && sz+32<=len && dp==MZW_QMI_PORT){
  ++gQrtrData;
  const uint8_t *m=q+32;const uint16_t ml=(uint16_t)(m[5]|(m[6]<<8));
  if(ml+7u>sz || ml>sizeof gQmiQ[0].d){++gQmiDropped;return;}
  {char h[52];unsigned u=0;h[0]=0;for(unsigned i=0;i<ml && i<24 && u+3<sizeof h;i++){const int w=snprintf(h+u,sizeof h-u,"%02x",m[7+i]);if(w>0)u+=(unsigned)w;}
   IOLog("WIFI: QMI rx %s id %x txn %u len %u: %s\n",m[0]==4?"IND":m[0]==2?"resp":"?",(unsigned)(m[3]|(m[4]<<8)),(unsigned)(m[1]|(m[2]<<8)),(unsigned)ml,h);}   /* D150 */
  for(auto &s:gQmiQ)if(!s.used){s.used=true;s.type=m[0];s.txn=(uint16_t)(m[1]|(m[2]<<8));s.id=(uint16_t)(m[3]|(m[4]<<8));s.len=ml;memcpy(s.d,m+7,ml);return;}
  ++gQmiDropped;return;}
}
static void mzwQrtrPoll(void){
 const uint64_t base=gMhiP+MZW_ER1,rp=mzwGet64(gMhiV+MZW_ECTX+44+28);
 if(rp<base || rp>=base+256*16)return;
 const unsigned rpi=(unsigned)((rp-base)/16);unsigned n=0;
 while(gMzwEr1Rd!=rpi && n<256){
  const uint8_t *e=gMhiV+MZW_ER1+16*gMzwEr1Rd;gMzwEr1Rd=(gMzwEr1Rd+1)%256;++n;
  const uint32_t d0=mzwGet32(e+8),d1=mzwGet32(e+12),type=(d1>>16)&0xffu,chid=d1>>24,len=d0&0xffffu;
  if(type==0x22u && chid==20u){++gMzwTx20Done;continue;}
  if(type!=0x22u || chid!=21u){++gMzwEr1Other;continue;}
  const uint64_t tre=mzwGet64(e);
  if(tre<gMhiP+MZW_TRE21 || tre>=gMhiP+MZW_TRE21+64*16)continue;
  const uint64_t buf=mzwGet64(gMhiV+(tre-gMhiP));
  if(buf<gMhiP+MZW_RXBUF || buf+MZW_RXSZ>gMhiP+0x10000)continue;
  if(len>=32 && len<=MZW_RXSZ)mzwQrtrPacket(gMhiV+(buf-gMhiP),len);
  mzwTre(&gMzwTre21Wp,MZW_TRE21,buf,MZW_RXSZ);mzwRing(21,gMzwTre21Wp);   /* the buffer goes back to the device */
 }
 if(n){const uint64_t wp=base+16ull*((gMzwEr1Rd+255)%256);mzwPut64(gMhiV+MZW_ECTX+44+36,wp);__asm__ volatile("dsb sy":::"memory");mzwDb(gMhiErdb+8,wp);}
}
static bool mzwQrtrSend(uint32_t type,uint32_t srcPort,uint32_t dstNode,uint32_t dstPort,const uint8_t *data,uint32_t len){
 if(len>0x3000)return false;
 uint8_t *b=gMhiV+MZW_TXBUF;
 const uint32_t h[8]={1u,type,1u,srcPort,0u,len,dstNode,dstPort};
 for(unsigned i=0;i<8;i++)mzwPut32(b+4*i,h[i]);
 for(uint32_t i=0;i<len;i++)b[32+i]=data[i];
 for(uint32_t i=len;i<((len+3)&~3u);i++)b[32+i]=0;
 __asm__ volatile("dsb sy":::"memory");
 const unsigned before=gMzwTx20Done;
 mzwTre(&gMzwTre20Wp,MZW_TRE20,gMhiP+MZW_TXBUF,32+((len+3)&~3u));mzwRing(20,gMzwTre20Wp);
 for(unsigned ms=0;ms<1000;ms++){mzwQrtrPoll();if(gMzwTx20Done!=before)return true;IOSleep(1);}
 return false;
}
static void mzwQrtrHello(void){
 uint8_t p[20]={2};                                               /* ctrl packet: cmd HELLO */
 gQrtrHelloSent=true;(void)mzwQrtrSend(2,0xfffffffeu,0xffffffffu,0xfffffffeu,p,20);
}
static void mzwQrtrService(void){
 mzwQrtrPoll();
 if(gQrtrNeedHello && !gQrtrHelloSent){gQrtrNeedHello=false;mzwQrtrHello();}
 if(gQrtrResume){gQrtrResume=false;uint8_t p[20]={7};mzwPut32(p+4,gQrtrResumeMyNode);mzwPut32(p+8,gQrtrResumeMyPort);++gQrtrResumes;
  (void)mzwQrtrSend(7,gQrtrResumeMyPort,gQrtrResumeNode,gQrtrResumePort,p,20);}
}
static bool mzwStepQrtr(void){
 const unsigned chs[2]={20,21};const uint32_t rings[2]={MZW_TRE20,MZW_TRE21};
 for(unsigned k=0;k<2;k++){uint8_t *x=gMhiV+MZW_CCTX+44*chs[k];
  mzwPut32(x,1u|(2u<<8));mzwPut64(x+12,gMhiP+rings[k]);mzwPut64(x+20,64*16);mzwPut64(x+28,gMhiP+rings[k]);mzwPut64(x+36,gMhiP+rings[k]);}
 __asm__ volatile("dsb sy":::"memory");
 mzwCmd(20,0x12);mzwCmd(21,0x12);                                 /* START_CHAN */
 unsigned bad=0,n=0,ms=0;for(;ms<3000;ms+=10){n=mzwCmdDone(&bad);if(n>=2)break;IOSleep(10);}
 const uint32_t s20=mzwGet32(gMhiV+MZW_CCTX+44*20)&0xffu,s21=mzwGet32(gMhiV+MZW_CCTX+44*21)&0xffu;
 mzwSay("13 CHANNELS 20/21: %u of 2 started after %ums%s, states %u/%u",n,ms,bad?" (command error)":"",s20,s21);
 if(n<2)return false;
 for(unsigned i=0;i<MZW_RXN;i++)mzwTre(&gMzwTre21Wp,MZW_TRE21,gMhiP+MZW_RXBUF+(uint64_t)i*MZW_RXSZ,MZW_RXSZ);
 mzwRing(21,gMzwTre21Wp);
 mzwQrtrHello();
 if(gMzwRedraw)gMzwRedraw();
 for(ms=0;ms<6000 && !gWlfwFound;ms+=20){mzwQrtrService();IOSleep(20);}
 for(unsigned extra=0;extra<10;extra++){mzwQrtrService();IOSleep(20);}
 mzwSay("  QRTR: %u packets, %u servers%s",gQrtrPackets,gQrtrServers,gWlfwFound?", WLFW (0x45) is there":"");
 return gWlfwFound;
}

/* ================= D123 14: QMI WLFW (ath12k qmi.c, message and TLV numbers from its qmi_elem_info tables) ================= */
static uint8_t gQmiTx[6400];static unsigned gQmiTxLen;static uint16_t gQmiTxn=1;
static void qmiBegin(uint16_t id){gQmiTx[0]=0;gQmiTx[1]=(uint8_t)gQmiTxn;gQmiTx[2]=(uint8_t)(gQmiTxn>>8);gQmiTx[3]=(uint8_t)id;gQmiTx[4]=(uint8_t)(id>>8);gQmiTxLen=7;}
static void qmiTlv(uint8_t t,const void *v,uint16_t n){
 if(gQmiTxLen+3+n>sizeof gQmiTx)return;
 gQmiTx[gQmiTxLen]=t;gQmiTx[gQmiTxLen+1]=(uint8_t)n;gQmiTx[gQmiTxLen+2]=(uint8_t)(n>>8);memcpy(gQmiTx+gQmiTxLen+3,v,n);gQmiTxLen+=3+n;}
static void qmiU8(uint8_t t,uint8_t v){qmiTlv(t,&v,1);}
static void qmiU32(uint8_t t,uint32_t v){uint8_t b[4];mzwPut32(b,v);qmiTlv(t,b,4);}
static void qmiU64(uint8_t t,uint64_t v){uint8_t b[8];mzwPut64(b,v);qmiTlv(t,b,8);}
static MzwQmiMsg *qmiWait(uint8_t type,uint16_t id,int txn,unsigned ms){
 for(unsigned t=0;t<=ms;t+=2){
  mzwQrtrService();
  for(auto &s:gQmiQ)if(s.used && s.type==type && s.id==id && (txn<0 || s.txn==(uint16_t)txn))return &s;
  IOSleep(2);
 }
 return nullptr;
}
static void qmiFree(MzwQmiMsg *m){if(m)m->used=false;}
static bool qmiFind(const MzwQmiMsg *m,uint8_t t,const uint8_t **v,uint16_t *n){
 for(unsigned o=0;o+3<=m->len;){const uint8_t tt=m->d[o];const uint16_t l=(uint16_t)(m->d[o+1]|(m->d[o+2]<<8));
  if(o+3+l>m->len)return false;if(tt==t){*v=m->d+o+3;*n=l;return true;}o+=3+l;}
 return false;
}
static void qmiDump(const MzwQmiMsg *m,const char *what){                    /* D150: every TLV of a message */
 for(unsigned o=0;o+3<=m->len;){const uint8_t tt=m->d[o];const uint16_t l=(uint16_t)(m->d[o+1]|(m->d[o+2]<<8));if(o+3+l>m->len)break;
  char h[100];unsigned u=0;h[0]=0;for(unsigned i=0;i<l && i<40 && u+3<sizeof h;i++){const int w=snprintf(h+u,sizeof h-u,"%02x",m->d[o+3+i]);if(w>0)u+=(unsigned)w;}
  IOLog("WIFI: QMI %s tlv %x len %u: %s\n",what,tt,l,h);o+=3+l;}
}
/* sends the request built in gQmiTx and waits for its response; returns the QMI error (0 = success, -1 no answer, -2 send failed) */
/* D129: before a request, drop what nobody will collect: responses (their call returned already) and indications other than
 * REQUEST_MEM / FW_MEM_READY / FW_READY. A full queue silently dropped new messages, possibly the very answer being waited for. */
static void qmiPurge(void){
 for(auto &s:gQmiQ)if(s.used && (s.type==2 || (s.type==4 && s.id!=0x35 && s.id!=0x37 && s.id!=0x38))){
  const size_t l=strlen(gQmiPurgedIds);if(l+8<sizeof gQmiPurgedIds)snprintf(gQmiPurgedIds+l,sizeof gQmiPurgedIds-l,"%s%u:%x",l?" ":"",s.type,s.id);
  s.used=false;++gQmiPurged;}
}
static void qmiReport(void){
 char left[64];unsigned u=0;left[0]=0;
 for(auto &s:gQmiQ)if(s.used && u+10<sizeof left){const int w=snprintf(left+u,sizeof left-u,"%s%u:%x",u?" ":"",s.type,s.id);if(w>0)u+=(unsigned)w;}
 const uint64_t rp=mzwGet64(gMhiV+MZW_ECTX+44+28);
 mzwSay("  QMI queue: dropped %u, purged %u [%s], left [%s]",gQmiDropped,gQmiPurged,gQmiPurgedIds,left);
 mzwSay("  QRTR rx %u (data %u), resumes %u, tx done %u, ring 1 read %u device %llu, other %u",gQrtrPackets,gQrtrData,gQrtrResumes,gMzwTx20Done,gMzwEr1Rd,
        (unsigned long long)((rp-(gMhiP+MZW_ER1))/16),gMzwEr1Other);
}
static int qmiCall(MzwQmiMsg **out,unsigned ms){
 qmiPurge();
 const uint16_t len=(uint16_t)(gQmiTxLen-7);gQmiTx[5]=(uint8_t)len;gQmiTx[6]=(uint8_t)(len>>8);
 const uint16_t txn=gQmiTxn++;if(!gQmiTxn)gQmiTxn=1;const uint16_t id=(uint16_t)(gQmiTx[3]|(gQmiTx[4]<<8));
 if(!mzwQrtrSend(1,MZW_QMI_PORT,gQrtrNode,gQrtrWlfwPort,gQmiTx,gQmiTxLen))return -2;
 MzwQmiMsg *m=qmiWait(2,id,txn,ms);if(!m)return -1;
 const uint8_t *v;uint16_t n;int err=0;
 if(qmiFind(m,0x02,&v,&n) && n>=4){const uint16_t result=(uint16_t)(v[0]|(v[1]<<8)),error=(uint16_t)(v[2]|(v[3]<<8));if(result)err=error?error:0x7fff;}
 if(out)*out=m;else qmiFree(m);
 return err;
}
static uint32_t gWlfwBoard,gWlfwChip,gWlfwSoc,gWlfwFwVer;static char gWlfwBuild[48];
static unsigned gWlfwMemSegs;static uint64_t gWlfwMemBytes;
/* D151: QMI memory segments are kept across runs in one boot: the same type and size get the same buffer again, zeroed */
struct MzwQmiSeg{uint32_t type,size;uint64_t p;uint8_t *va;};static MzwQmiSeg gQmiSegC[8];static unsigned gQmiSegN;
static bool mzwQmiSeg(uint32_t type,uint32_t size,uint64_t al,uint64_t *p){
 for(unsigned i=0;i<gQmiSegN;i++)if(gQmiSegC[i].type==type && gQmiSegC[i].size==size){
  volatile uint32_t *z=(volatile uint32_t*)gQmiSegC[i].va;const uint32_t n=((size+4095)&~4095u)/4;for(uint32_t k=0;k<n;k++)z[k]=0;
  __asm__ volatile("dsb sy":::"memory");*p=gQmiSegC[i].p;return true;}
 uint8_t *va=nullptr;if(!mzwDmaAlloc((size+4095)&~4095u,al,p,&va))return false;
 if(gQmiSegN<8)gQmiSegC[gQmiSegN++]={type,size,*p,va};
 return true;
}
/* REQUEST_MEM indication (0x35): allocate every segment (physically contiguous, our DMA rule) and answer RESPOND_MEM (0x36) */
static int mzwQmiMem(MzwQmiMsg *ind){
 const uint8_t *v;uint16_t n;
 if(!qmiFind(ind,0x01,&v,&n) || n<1){qmiFree(ind);return -3;}
 const unsigned cnt=v[0];unsigned o=1;
 static uint8_t resp[1+52*17];unsigned rl=1,ok=0;bool fail=false;
 char list[100];unsigned ll=0;list[0]=0;
 for(unsigned i=0;i<cnt && i<52 && o+9<=n;i++){
  const uint32_t size=mzwGet32(v+o),type=mzwGet32(v+o+4);const unsigned cfg=v[o+8];o+=9+cfg*13;
  if(ll+16<sizeof list){const int w=snprintf(list+ll,sizeof list-ll," t%u:%uK",type,size>>10);if(w>0)ll+=(unsigned)w;}
  uint64_t p=0;uint8_t *va=nullptr;
  /* D127: ath12k allocates host DDR, M3 dump, CALDB, MLO global and pageable only; any other type is answered with address 0 */
  const bool want=type==1||type==3||type==4||type==8||type==9;
  if(want && !fail){uint64_t al=4096;while(al<size && al<0x1000000ull)al<<=1;   /* I/O address aligned to the size, as dma-iommu */
   if(!size || size>0x01000000u || !mzwQmiSeg(type,size,al,&p)){fail=true;continue;}(void)va;
   gWlfwMemBytes+=size;}
  mzwPut64(resp+rl,p);mzwPut32(resp+rl+8,size);mzwPut32(resp+rl+12,type);resp[rl+16]=0;rl+=17;++ok;
 }
 qmiFree(ind);
 mzwSay("14 QMI: memory request, %u segments:%s%s",cnt,list,fail?" (declined: allocation failed)":"");
 if(fail){rl=1;ok=0;}                                              /* ath12k: answer none, the firmware asks again in smaller pieces */
 resp[0]=(uint8_t)ok;gWlfwMemSegs+=ok;
 qmiBegin(0x36);qmiTlv(0x01,resp,(uint16_t)rl);
 int e=qmiCall(nullptr,10000);                                     /* ATH12K_QMI_WLANFW_TIMEOUT_MS */
 if(fail && e==0x7fff)e=0;                                         /* the error answer is expected after declining */
 return e;
}
/* D127: what the chip's MHI says now (did the firmware crash?) */
static void mzwMhiNow(const char *tag){
 volatile uint32_t *B=gMzwBar;const uint32_t st=mzwRd(B,0x48),bhi=gMzwBhi;
 mzwScanEvents();
 static const char *const stn[6]={"RESET","READY","M0","M1","M2","M3"};const unsigned ms_=(st>>8)&0xffu;
 mzwSay("  %s: MHI status %x (%s%s), env %s, BHI errcode %x errdbg %x %x %x, ring 0: %u events [%s]",tag,st,ms_<6?stn[ms_]:"SYS_ERR",(st&4u)?" SYSERR":"",
        mzwEe(mzwRd(B,bhi+0x28)),mzwRd(B,bhi+0x30),mzwRd(B,bhi+0x34),mzwRd(B,bhi+0x38),mzwRd(B,bhi+0x3c),gMhiEvSeen,gMhiEvText);   /* D150: 0x30 ERRCODE, 0x34-0x3c ERRDBG1-3 */
}
/* D150: firmware crash dump (RDDM). Linux: mhi_rddm_prepare writes BHIe RXVECADDR (0x60/0x64), RXVECSIZE (0x68) and RXVECDB (0x70,
 * sequence 29:0) before the firmware may crash; on a crash the device enters EE RDDM and writes its memory into the vector's segments,
 * RXVECSTATUS (0x78) 31:30 = 2 when done. ath12k WCN7850 rddm_size 0x780000, this phone's device tree wlan-ramdump-dynamic 0x780000. */
static uint8_t *gRddmV[15];static uint64_t gRddmVp;static unsigned gRddmSegs;
static void mzwRddmArm(const char *why,bool clear){
 volatile uint32_t *B=gMzwBar;const uint32_t bhie=mzwRd(B,0x2c);
 if(clear)for(uint32_t o=0x60;o<=0x78;o+=4)mzwWr(B,bhie+o,0);
 mzwWr(B,bhie+0x64,(uint32_t)(gRddmVp>>32));mzwWr(B,bhie+0x60,(uint32_t)gRddmVp);mzwWr(B,bhie+0x68,16u*gRddmSegs);
 const uint32_t seq=(uint32_t)(mach_absolute_time()&0x3fffffffu)|1u;
 mzwWr(B,bhie+0x70,(mzwRd(B,bhie+0x70)&~0x3fffffffu)|seq);
 IOLog("WIFI: RDDM %s: %u x 512 KB, vector at I/O %llx, BHIe %x, rx status %x\n",why,gRddmSegs,(unsigned long long)gRddmVp,bhie,mzwRd(B,bhie+0x78));
}
static void mzwRddmPrepare(void){
 if(gRddmSegs){for(unsigned i=0;i<gRddmSegs;i++){volatile uint32_t *z=(volatile uint32_t*)gRddmV[i];for(uint32_t k=0;k<0x80000/4;k++)z[k]=0;}
  __asm__ volatile("dsb sy":::"memory");mzwRddmArm("armed again",true);return;}   /* D151 */
 uint8_t *vv=nullptr;if(!mzwDmaAlloc(4096,4096,&gRddmVp,&vv)){mzwSay("  RDDM: no vector memory");return;}
 unsigned n=0;
 for(;n<15;n++){uint64_t sp=0;if(!mzwDmaAlloc(0x80000,4096,&sp,&gRddmV[n]))break;mzwPut64(vv+16*n,sp);mzwPut64(vv+16*n+8,0x80000);}
 __asm__ volatile("dsb sy":::"memory");
 gRddmSegs=n;if(!n){mzwSay("  RDDM: no segment memory");return;}
 mzwRddmArm("armed",true);
 mzwSay("  RDDM armed: %u x 512 KB for a firmware crash dump",n);
}
static bool mzwHas(const char *h,const char *k){const size_t l=strlen(k);for(;*h;h++)if(!strncmp(h,k,l))return true;return false;}
static void mzwRddmScan(void){
 /* Decode the actual assert's source-name pointer through the retained ELF,
  * rather than treating every embedded assert format as the crash cause. */
 if(gRddmSegs){char sfr[160];const uint32_t off=mzwGet32(gRddmV[0]+4);
  if(off<0x80000-sizeof sfr){for(unsigned i=0;i<sizeof sfr-1;i++)sfr[i]=(char)gRddmV[0][off+i];sfr[sizeof sfr-1]=0;
   const char *s=nullptr;for(unsigned i=0;i+14<sizeof sfr&&sfr[i];i++)if(!strncmp(sfr+i,"Asserted in:0x",14)){s=sfr+i;break;}
   if(s){uint32_t addr=0;s+=14;for(unsigned i=0;i<8;i++){const char ch=*s;unsigned v;if(ch>='0'&&ch<='9')v=ch-'0';else if(ch>='a'&&ch<='f')v=ch-'a'+10;else if(ch>='A'&&ch<='F')v=ch-'A'+10;else break;addr=(addr<<4)|v;++s;}
    uint8_t eh[64];if(!mzwFwRead(gMzwImage,gBhieOff,eh,sizeof eh)&&eh[0]==0x7f){
     const bool wide=eh[4]==2;const uint64_t po=wide?mzwGet64(eh+32):mzwGet32(eh+28);
     const unsigned pn=wide?(eh[56]|(eh[57]<<8)):(eh[44]|(eh[45]<<8)),ps=wide?(eh[54]|(eh[55]<<8)):(eh[42]|(eh[43]<<8));
     IOLog("WIFI: ASSERT ELF class %u at %llx, ph %llx count %u size %u\n",eh[4],(unsigned long long)gBhieOff,(unsigned long long)po,pn,ps);
     for(unsigned i=0;i<pn&&i<64;i++){uint8_t ph[56];if(mzwFwRead(gMzwImage,gBhieOff+po+i*ps,ph,wide?56:32))break;
      uint64_t va=wide?mzwGet64(ph+16):mzwGet32(ph+8);const uint64_t pa=wide?mzwGet64(ph+24):mzwGet32(ph+12),sz=wide?mzwGet64(ph+32):mzwGet32(ph+16),fo=wide?mzwGet64(ph+8):mzwGet32(ph+4);
      if(mzwGet32(ph)!=1)continue;if(addr<va||addr-va>=sz)va=pa;if(addr<va||addr-va>=sz)continue;
      char name[160];if(!mzwFwRead(gMzwImage,gBhieOff+fo+addr-va,name,sizeof name)){name[sizeof name-1]=0;IOLog("WIFI: ASSERT SOURCE %x: %s\n",addr,name);}break;
     }
    }
   }
  }
 }
 /* The old string search also matched format strings in the firmware image.
  * Keep the actual crash record's words, not just an arbitrary list of "assert"
  * strings. Do not interpret these words as registers without a matching ABI. */
 if(gRddmSegs){const volatile uint8_t *b=gRddmV[0];
  for(unsigned o=0;o<0x400;o+=16)
   IOLog("WIFI: RDDM RECORD +%03x: %08x %08x %08x %08x\n",o,mzwGet32(b+o),mzwGet32(b+o+4),mzwGet32(b+o+8),mzwGet32(b+o+12));
 }
 static const char *const strong[]={"ssert","ASSERT","FATAL","atal error","xception","EXCEPTION","rash","CRASH","PANIC","anic","Abort","ABORT","err_fatal","ERR_FATAL"};
 static const char *const line[]={"1239","4d7","4D7"};
 unsigned nLine=0,nStrong=0,shownLine=0,shownStrong=0;uint64_t nz=0;
 char run[200];unsigned rl=0;
 for(unsigned sg=0;sg<gRddmSegs;sg++){const volatile uint8_t *b=gRddmV[sg];unsigned segNz=0;
  for(uint32_t i=0;i<=0x80000;i++){
   const uint8_t c=i<0x80000?b[i]:0;if(c)++segNz;
   if(c>=0x20 && c<0x7f && rl<sizeof run-1){run[rl++]=(char)c;continue;}
   if(rl>=6){run[rl]=0;bool hl=false,hs=false;
    for(const char *k:line)if(mzwHas(run,k))hl=true;
    for(const char *k:strong)if(mzwHas(run,k))hs=true;
    if(hl){++nLine;if(shownLine<25){++shownLine;IOLog("WIFI: RDDM| line? seg %u +%x: %s\n",sg,i-rl,run);}}
    if(hs){++nStrong;if(shownStrong<70){++shownStrong;IOLog("WIFI: RDDM| crash? seg %u +%x: %s\n",sg,i-rl,run);}}}
   rl=0;}
  nz+=segNz;if(segNz)IOLog("WIFI: RDDM seg %u: %u non-zero bytes\n",sg,segNz);}
 {const volatile uint8_t *b=gRddmV[0];char h[100];unsigned u=0;h[0]=0;for(unsigned i=0;i<48 && u+3<sizeof h;i++){const int w=snprintf(h+u,sizeof h-u,"%02x",b[i]);if(w>0)u+=(unsigned)w;}
  IOLog("WIFI: RDDM seg 0 head: %s\n",h);
  unsigned shown=0;rl=0;
  for(uint32_t i=0;i<=0x2000 && shown<40;i++){const uint8_t c=i<0x2000?b[i]:0;
   if(c>=0x20 && c<0x7f && rl<sizeof run-1){run[rl++]=(char)c;continue;}
   if(rl>=4){run[rl]=0;++shown;IOLog("WIFI: RDDM| head +%x: %s\n",i-rl,run);}rl=0;}}
 mzwSay("  RDDM: %llu non-zero bytes; %u strings with 1239/4d7, %u crash words (shown on the serial log as RDDM|)",(unsigned long long)nz,nLine,nStrong);
}
static void mzwRddmCollect(void){
 if(!gRddmSegs){mzwSay("  RDDM: not armed");return;}
 volatile uint32_t *B=gMzwBar;const uint32_t bhie=mzwRd(B,0x2c);
 uint32_t st=0;unsigned ms=0;
 for(unsigned pass=0;pass<2;pass++){
  for(ms=0;ms<15000;ms+=20){st=mzwRd(B,bhie+0x78);if((st>>30)&3u)break;IOSleep(20);}
  if(((st>>30)&3u)==2u)break;
  mzwSay("  RDDM: rx status %x after %ums (pass %u)%s",st,ms,pass+1,pass?"":"; armed again");
  if(!pass)mzwRddmArm("re-armed after the crash",false);
 }
 const unsigned code=(st>>30)&3u;
 mzwSay("  RDDM: rx status %x (%s) after %ums",st,code==2?"COMPLETE":code==3?"ERROR":"no transfer",ms);
 __asm__ volatile("dsb sy":::"memory");
 mzwRddmScan();
}
static int mzwQmiFile(const char *path,uint8_t bdfType,uint32_t *sizeOut){
 uint64_t fsz=0;if(mzwFwStat(path,&fsz) || !fsz || fsz>0x200000)return -10;
 uint8_t *buf=(uint8_t*)IOMalloc((vm_size_t)fsz);if(!buf)return -12;
 if(mzwFwRead(path,0,buf,(size_t)fsz)){IOFree(buf,(vm_size_t)fsz);return -11;}
 const unsigned segs=(unsigned)((fsz+6143)/6144);
 mzwSay("14 QMI: %s (%lluKB, type %u): segment 0 of %u",path,(unsigned long long)(fsz>>10),bdfType,segs);const unsigned line=gWifiLines-1;
 if(gMzwRedraw)gMzwRedraw();
 uint32_t rem=(uint32_t)fsz,seg=0;const uint8_t *p=buf;int e=0;
 static uint8_t data[2+6144];
 while(rem && !e){
  const uint32_t chunk=rem>6144?6144:rem;
  qmiBegin(0x25);qmiU8(0x01,1);qmiU32(0x10,gWlfwBoard);qmiU32(0x11,rem);qmiU32(0x12,seg);
  data[0]=(uint8_t)chunk;data[1]=(uint8_t)(chunk>>8);memcpy(data+2,p,chunk);qmiTlv(0x13,data,(uint16_t)(chunk+2));
  qmiU8(0x14,rem==chunk?1:0);qmiU8(0x15,bdfType);
  e=qmiCall(nullptr,10000);                                      /* D128: ATH12K_QMI_WLANFW_TIMEOUT_MS per segment (was 3 s) */
  if(!e){rem-=chunk;p+=chunk;++seg;}
  if(e || !rem || !(seg&7)){
   snprintf(gWifiLine[line],sizeof gWifiLine[0],"14 QMI: %s (%lluKB, type %u): %s %u of %u%s",path,(unsigned long long)(fsz>>10),bdfType,
            e?"failed at segment":"segment",e?seg+1:seg,segs,e==-1?" (no answer in 10 s)":"");
   if(gMzwRedraw)gMzwRedraw();}
 }
 IOFree(buf,(vm_size_t)fsz);if(sizeOut)*sizeOut=(uint32_t)fsz;return e;
}
static bool mzwStepQmi(void){
 MzwQmiMsg *m=nullptr;int e;
 /* D150: phy capability first, as ath12k_qmi_event_server_arrive (num_phy, board id, single-chip MLO) */
 static unsigned gPhyNum;static bool gPhyMlo,gPhyMloValid;static uint32_t gPhyBoard;
 qmiBegin(0x57);e=qmiCall(&m,3000);
 if(e)mzwSay("14 QMI: phy_cap %s (%d)",e==-1?"no answer":"refused",e);
 else{const uint8_t *v;uint16_t n;qmiDump(m,"phy_cap");
  if(qmiFind(m,0x10,&v,&n) && n>=1)gPhyNum=v[0];
  if(qmiFind(m,0x11,&v,&n) && n>=4)gPhyBoard=mzwGet32(v);
  if(qmiFind(m,0x13,&v,&n) && n>=1){gPhyMloValid=true;gPhyMlo=v[0]!=0;}
  mzwSay("14 QMI: phy_cap: num_phy %u, board %x, single-chip MLO %s",gPhyNum,gPhyBoard,gPhyMloValid?(gPhyMlo?"YES":"no"):"not reported");}
 qmiFree(m);m=nullptr;
 /* ind_register: fw_ready, client id, request_mem, fw_mem_ready, fw_init_done, cal_done (D150, as ath12k) */
 qmiBegin(0x20);qmiU8(0x10,1);qmiU32(0x15,0x4b4e454cu);qmiU8(0x16,1);qmiU8(0x17,1);qmiU8(0x18,1);qmiU8(0x1B,1);
 e=qmiCall(nullptr,2000);
 if(e){mzwSay("14 QMI: ind_register %s (%d)",e==-1?"no answer":"refused",e);return false;}
 /* host_cap: 1 client, BDF and M3 by the host, mem cfg 0, feature QDSS_CFG_MISS */
 qmiBegin(0x34);qmiU32(0x10,1);qmiU8(0x14,1);qmiU8(0x16,1);qmiU8(0x17,1);qmiU8(0x1A,0);qmiU8(0x1C,0);
 if(!(gWifiVariant&256u))qmiU8(0x33,1); /* UniXNU/Ath12kWifi: host supports on-demand firmware memory (not sent to the Linux firmware: ath12k sends it only when PHY_CAP says dynamic DDR) */
 /* WCN7850 needs the host MLO allocation fields even when PHY_CAP omits
  * single-chip MLO. Match UniXNU/Ath12kWifi's host_cap_parse_mlo fix;
  * this does not enable multi-link association. */
 {const bool a12=(gWifiVariant&8u)!=0,wantMlo=true,mlo=gPhyNum>=1 && gPhyNum<=2;
  if(a12)qmiU8(0x13,0x02|0x04|0x08);                              /* ath12k WCN7850 nm_modem: internal sleep clock, host C-state, PCIe global reset */
  qmiU64(0x27,a12?((1ull<<3)|(1ull<<4)):(1ull<<3));                /* QDSS_CFG_MISS (+ PCIE_PERST_NO_PULL for WCN7850 in ath12k) */
  if(mlo){qmiU8(0x21,1);const uint8_t id2[2]={0,0};qmiTlv(0x22,id2,2);qmiU8(0x23,0);const uint8_t pr[2]={32,0};qmiTlv(0x24,pr,2);qmiU8(0x25,1);
   uint8_t ci[18]={0};ci[1]=(uint8_t)gPhyNum;for(unsigned j=0;j<gPhyNum;j++){ci[2+j]=(uint8_t)j;ci[4+j]=1;}qmiTlv(0x26,ci,18);}  /* ath12k_host_cap_parse_mlo, one device */
  mzwSay("  host_cap variant:%s%s%s",a12?" ath12k nm_modem + features":"",mlo?" MLO allocation (1 chip, links 0..n-1, 32 peers)":wantMlo?" MLO allocation skipped: invalid radio count":"",(gWifiVariant&16u)?" (cold boot calibration probe)":"");}
 e=qmiCall(nullptr,2000);
 if(e){mzwSay("14 QMI: host_cap %s (%d)",e==-1?"no answer":"refused",e);return false;}
 mzwSay("14 QMI: registered, host capabilities taken; waiting for the memory request");const unsigned line=gWifiLines-1;
 if(gMzwRedraw)gMzwRedraw();
 bool memReady=false,fwReady=false;unsigned rounds=0;
 for(unsigned t=0;t<8000 && !memReady;t+=10){
  if((m=qmiWait(4,0x35,-1,0))){++rounds;e=mzwQmiMem(m);if(e){mzwSay("14 QMI: respond_mem %s (%d)",e==-1?"no answer in 10 s":"refused",e);mzwMhiNow("after respond_mem");return false;}
   snprintf(gWifiLine[line],sizeof gWifiLine[0],"14 QMI: memory round %u: %u segments, %lluKB",rounds,gWlfwMemSegs,(unsigned long long)(gWlfwMemBytes>>10));if(gMzwRedraw)gMzwRedraw();}
  if((m=qmiWait(4,0x37,-1,0))){qmiFree(m);memReady=true;}
  if((m=qmiWait(4,0x38,-1,0))){qmiFree(m);fwReady=true;}
  IOSleep(10);
 }
 if(!memReady){mzwSay("14 QMI: no FW_MEM_READY (rounds %u, %u segments)",rounds,gWlfwMemSegs);mzwMhiNow("no FW_MEM_READY");return false;}
 /* capabilities */
 qmiBegin(0x24);e=qmiCall(&m,3000);
 if(e){mzwSay("14 QMI: cap %s (%d)",e==-1?"no answer":"refused",e);qmiFree(m);return false;}
 qmiDump(m,"cap");                                                   /* D150 */
 {const uint8_t *v;uint16_t n;                                        /* D155: wlfw_pmu_cfg (count, 48-byte entries: pin[32], wake valid/mV, sleep valid/mV) */
  if(qmiFind(m,0x22,&v,&n) && n>=1){const unsigned cnt=v[0];
   static const char *const map[][2]={{"VDD095_MX_PMU","s2c"},{"VDD095_PMU","s4i"},{"VDD_PMU_AON_I","s3c"},{"VDD095_PMU_BT","s3c"},{"VDD09_PMU_RFA_I","s3c"},
    {"VDD13_PMU_PCIE_I","s1c"},{"VDD13_PMU_RFA_I","s1c"},{"VDD19_PMU_PCIE_I","s6c"},{"VDD19_PMU_RFA_I","s6c"}};   /* qcom,pmu_vreg_map */
   for(unsigned i=0;i<cnt && 1u+48u*(i+1)<=n;i++){const uint8_t *e=v+1+48*i;char nm[33];memcpy(nm,e,32);nm[32]=0;
    const uint32_t wv=mzwGet32(e+32),w=mzwGet32(e+36),sv=mzwGet32(e+40),sl=mzwGet32(e+44);const char *rail="?";
    for(auto &mp:map)if(!strcmp(mp[0],nm))rail=mp[1];
    IOLog("WIFI: PMU %s -> %s: wake %s%u mV, sleep %s%u mV (cnss2 would send upval %u, dwnval %u)\n",nm,rail,wv?"":"invalid ",w,sv?"":"invalid ",sl,
          wv?(w+3)/4*4-16+30:0,sv?(sl+3)/4*4-16+10:0);}
   mzwSay("  PMU voltage table from the firmware: %u entries (WIFI: PMU lines)",cnt);}}
 {const uint8_t *v;uint16_t n;
  if(qmiFind(m,0x10,&v,&n) && n>=8)gWlfwChip=mzwGet32(v);
  if(qmiFind(m,0x11,&v,&n) && n>=4)gWlfwBoard=mzwGet32(v);
  if(qmiFind(m,0x12,&v,&n) && n>=4)gWlfwSoc=mzwGet32(v);
  if(qmiFind(m,0x13,&v,&n) && n>=4)gWlfwFwVer=mzwGet32(v);
  if(qmiFind(m,0x14,&v,&n)){const unsigned k=n<sizeof gWlfwBuild-1?n:(unsigned)sizeof gWlfwBuild-1;memcpy(gWlfwBuild,v,k);gWlfwBuild[k]=0;}}
 qmiFree(m);
 snprintf(gWifiLine[line],sizeof gWifiLine[0],"14 QMI: memory %u segments %lluKB; chip %x board %x soc %x fw %x",gWlfwMemSegs,(unsigned long long)(gWlfwMemBytes>>10),gWlfwChip,gWlfwBoard,gWlfwSoc,gWlfwFwVer);
 mzwSay("  build %s",gWlfwBuild[0]?gWlfwBuild:"-");
 if(gMzwRedraw)gMzwRedraw();
 /* regulatory database, then the board data (this phone's own files: xjmz BDF for M2461) */
 uint32_t sz=0;
 if(gWifiVariant&256u){e=mzwQmiFile("raw:ath12k/regdb255.bin",4,&sz);mzwSay("  c7: linux-firmware board-2.bin regdb entry bus=pci");}   /* D172 */
 else{e=mzwQmiFile("image/kiwi/regdb_m2461.bin",4,&sz);if(e==-10)e=mzwQmiFile("image/kiwi/regdb.bin",4,&sz);}
 if(e){mzwSay("14 QMI: regdb download failed (%d)",e);mzwMhiNow("after regdb");qmiReport();return false;}
 const uint32_t rsz=sz;
 e=(gWifiVariant&1024u)?mzwQmiFile("raw:ath12k/bdf255.bin",1,&sz):mzwQmiFile("image/kiwi/bdwlan_m2461.elf",1,&sz);   /* D153 c7ref */if(e==-10)e=mzwQmiFile("image/kiwi/bdwlan.elf",1,&sz);
 if(e){mzwSay("14 QMI: BDF download failed (%d)",e);mzwMhiNow("after BDF");qmiReport();return false;}
 const uint32_t bsz=sz;
 /* M3 (phy ucode for hardware 2.0) in DMA memory, its address to the firmware */
 const char *m3path=(gWifiVariant&256u)?"raw:ath12k/m3.bin":"image/kiwi/phy_ucode20.elf";   /* D153 */
 {uint64_t fsz=0;if(mzwFwStat(m3path,&fsz) || !fsz || fsz>0x400000){mzwSay("14 QMI: no M3 %s",m3path);return false;}
  static uint64_t m3p;static uint8_t *m3v;static uint64_t m3sz;uint64_t p=m3p;uint8_t *va=m3v;   /* D151: kept across runs */
  if(!m3v || m3sz<((fsz+4095)&~4095ull)){if(!mzwDmaAlloc((uint32_t)((fsz+4095)&~4095ull),4096,&p,&va)){mzwSay("14 QMI: no memory for M3");return false;}m3p=p;m3v=va;m3sz=(fsz+4095)&~4095ull;}
  if(mzwFwRead(m3path,0,va,(size_t)fsz)){mzwSay("14 QMI: M3 read failed");return false;}
  __asm__ volatile("dsb sy":::"memory");
  qmiBegin(0x3C);qmiU64(0x01,p);qmiU32(0x02,(uint32_t)fsz);e=qmiCall(nullptr,3000);
  if(e){mzwSay("14 QMI: m3_info refused (%d)",e);return false;}
  mzwSay("  regdb %uB, BDF %uB, M3 %lluKB sent",rsz,bsz,(unsigned long long)(fsz>>10));}
 if(gMzwRedraw)gMzwRedraw();
 for(unsigned t=0;t<8000 && !fwReady;t+=10){if((m=qmiWait(4,0x38,-1,0))){qmiFree(m);fwReady=true;}else IOSleep(10);}
 if(!fwReady){mzwSay("14 QMI: no FW_READY after the downloads");return false;}
 /* wlan_cfg: CE pipe table and service map of WCN7850 (ath12k hw.c), host version "WIN"; then mission mode */
 {qmiBegin(0x2F);qmiU8(0x10,1);const int ie=qmiCall(nullptr,10000);   /* D154: ATH12K_QMI_WLANFW_WLAN_INI_REQ_V01, enable_fwlog 1 */
  mzwSay("14 QMI: wlan_ini (firmware log on) %s (%d)",ie?(ie==-1?"no answer":"refused"):"taken",ie);}
 {uint32_t ce[9][5]={{0,2,32,2048,0},{1,1,32,2048,0},{2,1,32,2048,0},{3,2,32,2048,0},{4,2,256,256,8},{5,1,32,2048,0},{6,3,32,16384,0},{7,4,0,0,8},{8,3,32,16384,0}};
  uint32_t svc[15][3]={{0x104,2,3},{0x104,1,2},{0x102,2,3},{0x102,1,2},{0x101,2,3},{0x101,1,2},{0x103,2,3},{0x103,1,2},{0x100,2,3},{0x100,1,2},{0x1,2,0},{0x1,1,2},{0x300,2,4},{0x300,1,1}};
  unsigned nsvc=14;
  /* D135: shadow_reg_v3 (TLV 0x17) as ath12k for WCN7850 (supports_shadow_regs): CE0 src HP, CE1 dst HP + status TP, CE2 dst HP +
   * status TP, CE3 src HP, CE4 src HP. Direct register writes stay as they are. */
  uint32_t sh[9]={0x1b80400,0x1b83400,0x1b8340c,0x1b85400,0x1b8540c,0x1b86400,0x1b88400};unsigned nsh=7;
  /* D152: the Android kiwi differences, each selectable */
  if(gWifiVariant&32u){ce[7][1]=1;ce[7][2]=32;ce[7][3]=2048;ce[7][4]=0;svc[nsvc][0]=0x107;svc[nsvc][1]=1;svc[nsvc][2]=7;++nsvc;sh[nsh++]=0x1b8f400;sh[nsh++]=0x1b8f40c;}
  if(gWifiVariant&64u){ce[2][3]=3520;ce[3][3]=3520;}
  if(gWifiVariant&128u)ce[5][2]=0;
  if(gWifiVariant&(32u|64u|128u))mzwSay("  CE table variant:%s%s%s (Android kiwi)",(gWifiVariant&32u)?" CE7 WMI diag in 32x2048 + service 0x107":"",
                                         (gWifiVariant&64u)?" CE2/CE3 3520 B":"",(gWifiVariant&128u)?" CE5 0 entries":"");
  uint8_t t1[1+9*20],t2[1+15*12];t1[0]=9;t2[0]=(uint8_t)nsvc;
  for(unsigned i=0;i<9;i++)for(unsigned j=0;j<5;j++)mzwPut32(t1+1+i*20+j*4,ce[i][j]);
  for(unsigned i=0;i<nsvc;i++)for(unsigned j=0;j<3;j++)mzwPut32(t2+1+i*12+j*4,svc[i][j]);
  uint8_t t3[1+9*4];t3[0]=(uint8_t)nsh;
  for(unsigned i=0;i<nsh;i++)mzwPut32(t3+1+i*4,sh[i]);
  qmiBegin(0x23);qmiTlv(0x10,"WIN",3);qmiTlv(0x11,t1,sizeof t1);qmiTlv(0x12,t2,(uint16_t)(1+nsvc*12));qmiTlv(0x17,t3,(uint16_t)(1+nsh*4));
  e=qmiCall(nullptr,3000);if(e){mzwSay("14 QMI: wlan_cfg refused (%d)",e);return false;}}
 const bool calProbe=(gWifiVariant&16u)!=0;
 /* D169: Android cnss2 (wlan-platform cnss2/main.c cnss_fw_ready_hdlr) sends QMI_WLFW_CAL_REPORT_REQ (0x26) before the calibration mode:
  * TLV 0x01 meta_data (count 0), TLV 0x12 cal_file_download_size (0, no saved calibration file). Without it D166 got 0x5a for mode 7. */
 if(!(gWifiVariant&256u)){static const uint8_t noMeta[1]={0};qmiBegin(0x26);qmiTlv(0x01,noMeta,1);qmiU64(0x12,0);const int ce=qmiCall(nullptr,10000);
  mzwSay("14 QMI: cal_report (no saved calibration) %s (%d)",ce?(ce==-1?"no answer":"refused"):"taken",ce);}
 /* D169: mission mode asks for cold boot calibration in the same start (wlfw_wlan_mode_req TLV 0x13 do_coldboot_cal); the device tree has
  * qcom,wlan-cbc-enabled, and a separate calibration run needs a chip restart that fails here at BHIe. Variant nocbc (4096) leaves it out. */
 const bool askCbc=!calProbe && (gWifiVariant&(4096u|256u))==0;
 /* cnss_request_antenna_sharing before calibration. With no COEX service
  * connected cnss2 sends its zero-initialized grant, not an invented mask. */
 if(gWifiVariant&32768u){
  qmiBegin(0x47);MzwQmiMsg *ar=nullptr;const int ae=qmiCall(&ar,3000);
  uint64_t antenna=0;const uint8_t *av;uint16_t an;
  if(!ae&&ar&&qmiFind(ar,0x10,&av,&an)&&an>=8)antenna=mzwGet64(av);
  qmiFree(ar);mzwSay("14 ANTENNA: switch result %d, reported mask %llx",ae,(unsigned long long)antenna);
  if(!ae){qmiBegin(0x48);qmiU64(0x10,0);const int ge=qmiCall(nullptr,3000);mzwSay("14 ANTENNA: grant 0 (no COEX client), result %d",ge);}
 }
 qmiBegin(0x22);qmiU32(0x01,calProbe?7u:0u);qmiU8(0x10,0);if(askCbc)qmiU8(0x13,1);e=qmiCall(nullptr,10000);
 if(e && askCbc){mzwSay("14 QMI: mission mode with do_coldboot_cal refused (%d); again without it",e);
  qmiBegin(0x22);qmiU32(0x01,0u);qmiU8(0x10,0);e=qmiCall(nullptr,10000);}
 else if(askCbc)mzwSay("14 QMI: mission mode with do_coldboot_cal taken");   /* D154: 10 s as ath12k (was 3 s) */  /* 0 mission, 7 cold boot calibration (ath11k ATH11K_FIRMWARE_MODE_COLD_BOOT) */
 if(e){mzwSay("14 QMI: wlan_mode %u %s (%d)",calProbe?7u:0u,e==-1?"no answer in 10 s":"refused",e);mzwMhiNow("after wlan_mode");
  if(mzwRd(gMzwBar,gMzwBhi+0x28)==3u)mzwRddmCollect();return false;}
 if(calProbe){
  mzwSay("14 QMI: CALIBRATION mode (7) taken; waiting 30 s for COLD_BOOT_CAL_DONE (0x3e)");
  unsigned done=0;
  for(unsigned t=0;t<30000 && !done;t+=10){MzwQmiMsg *x=qmiWait(4,0x3e,-1,0);if(x){qmiDump(x,"cal_done");qmiFree(x);done=t+1;break;}
   if(t%5000==0)mzwMhiNow("calibrating");IOSleep(10);}
  if(done)mzwSay("14 QMI: COLD BOOT CALIBRATION DONE after %ums",done-1);else mzwSay("14 QMI: no calibration-done indication in 30 s");
  mzwMhiNow("after calibration");
  if(mzwRd(gMzwBar,gMzwBhi+0x28)==3u)mzwRddmCollect();
  return false;}
 if(askCbc && !e){unsigned done=0;
  for(unsigned t=0;t<15000 && !done;t+=10){MzwQmiMsg *x=qmiWait(4,0x3e,-1,0);if(x){qmiDump(x,"cal_done");qmiFree(x);done=t+1;break;}IOSleep(10);}
  if(done)mzwSay("14 QMI: COLD BOOT CALIBRATION DONE in mission start after %ums",done-1);
  else mzwSay("14 QMI: no calibration-done indication within 15 s of mission mode");
  mzwMhiNow("after mission calibration wait");if(mzwRd(gMzwBar,gMzwBhi+0x28)==3u){mzwRddmCollect();return false;}}
 mzwSay("14 QMI DONE: firmware ready, CE table set, mission mode");
 return true;
}

/* ================= D123 15: copy engines (ath12k ce.c / hal.c SRNG rings, polled) and HTC ================= */
enum{CE_RDP=0,CE0_RING=0x1000,CE3_RING=0x2000,CE1_DST=0x3000,CE1_STS=0x4000,CE2_DST=0x5000,CE2_STS=0x6000,
     CE1_BUF=0x10000,CE2_BUF=0x20000,CE0_BUF=0x30000,CE3_BUF=0x38000,CE_MGMT=0x48000,CE7_DST=0x7000,CE7_STS=0x8000,CE7_BUF=0x50000,CE2W_BUF=0x60000,CE4_RING=0x9000,CE4_BUF=0x80000,CE_BYTES=0xa0000,CE_N=32,CE0_N=16};   /* D164: HTT uplink on CE4 */
static uint8_t *gCeV;static uint64_t gCeP;
static void ceWin(void){mzwWr(gMzwBar,0x310c,0x40000000u|(0x1b80000u>>19));(void)mzwRd(gMzwBar,0x310c);}
static void ceW(uint32_t off,uint32_t v){mzwWr(gMzwBar,0x80000u+(off&0x7ffffu),v);}
static uint32_t ceR(uint32_t off){return mzwRd(gMzwBar,0x80000u+(off&0x7ffffu));}
static inline uint32_t ceSrc(unsigned n){return 0x1b80000u+n*0x2000u;}
static inline uint32_t ceDst(unsigned n){return 0x1b81000u+n*0x2000u;}
struct MzwCeTx{unsigned n,entries,idx;uint32_t ring,tp,buf;};
struct MzwCeRx{unsigned n,hpIdx,sw;uint32_t dst,sts,tpDst,hpSts,buf,bufSz;uint32_t slot[CE_N];};
static MzwCeTx gCe0={0,CE0_N,0,CE0_RING,CE_RDP+0,CE0_BUF},gCe3={3,CE_N,0,CE3_RING,CE_RDP+4,CE3_BUF};
static MzwCeTx gCe4={4,CE_N,0,CE4_RING,CE_RDP+32,CE4_BUF};
static MzwCeRx gCe1,gCe2,gCe7;static bool gCe7On;
/* a ring the host fills (CE source rings, and CE destination rings: both "source" SRNGs, ath12k_hal_srng_src_hw_init) */
static void ceSrcInit(uint32_t r0,uint32_t ringOff,unsigned entries,unsigned entryDw,uint32_t tpOff){
 const uint64_t base=gCeP+ringOff,tp=gCeP+tpOff;
 ceW(r0+0x00,(uint32_t)base);ceW(r0+0x04,((uint32_t)(base>>32)&0xffu)|((entries*entryDw)<<8));ceW(r0+0x08,entryDw);
 ceW(r0+0x30,0);ceW(r0+0x34,0);ceW(r0+0x1c,(uint32_t)tp);ceW(r0+0x20,(uint32_t)(tp>>32));
 ceW(r0+0x400,0);ceW(r0+0x404,0);mzwPut32(gCeV+tpOff,0);
 ceW(r0+0x10,(1u<<1)|(1u<<6));                                    /* loop count off, ring enable */
}
/* the status ring the target fills (ath12k_hal_srng_dst_hw_init with the REO1 register layout) */
static void ceStsInit(unsigned n,uint32_t ringOff,unsigned entries,uint32_t hpOff){
 const uint32_t r0=ceDst(n)+0x58;const uint64_t base=gCeP+ringOff,hp=gCeP+hpOff;
 ceW(r0+0x00,(uint32_t)base);ceW(r0+0x04,((uint32_t)(base>>32)&0xffu)|((entries*4u)<<8));ceW(r0+0x08,((100u+n)<<8)|4u);
 ceW(r0+0x24,0);ceW(r0+0x14,(uint32_t)hp);ceW(r0+0x18,(uint32_t)(hp>>32));
 ceW(ceDst(n)+0x408,0);ceW(ceDst(n)+0x40c,0);mzwPut32(gCeV+hpOff,0);
 ceW(r0+0x10,1u<<6);
}
static void ceRxPost(MzwCeRx &r,uint32_t bufOff){
 uint8_t *d=gCeV+r.dst+8*r.hpIdx;const uint64_t p=gCeP+bufOff;mzwPut32(d,(uint32_t)p);mzwPut32(d+4,(uint32_t)(p>>32)&0xffu);
 r.slot[r.hpIdx]=bufOff;r.hpIdx=(r.hpIdx+1)%CE_N;
}
static void ceRxInit(MzwCeRx &r,unsigned n,uint32_t dst,uint32_t sts,uint32_t tpDst,uint32_t hpSts,uint32_t buf,uint32_t sz=2048){
 r.n=n;r.dst=dst;r.sts=sts;r.tpDst=tpDst;r.hpSts=hpSts;r.buf=buf;r.bufSz=sz;r.hpIdx=0;r.sw=0;
 ceSrcInit(ceDst(n),dst,CE_N,2,tpDst);
 {const uint32_t v=ceR(ceDst(n)+0xb0);ceW(ceDst(n)+0xb0,(v&~0xffffu)|sz);}
 ceStsInit(n,sts,CE_N,hpSts);
 for(unsigned i=0;i<CE_N-1;i++)ceRxPost(r,buf+i*sz);
 __asm__ volatile("dsb sy":::"memory");ceW(ceDst(n)+0x400,r.hpIdx*2u);
}
static bool ceTx(MzwCeTx &t,const uint8_t *data,uint32_t len,uint32_t id){
 if(len>2048)return false;
 const uint32_t bo=t.buf+t.idx*2048u;memcpy(gCeV+bo,data,len);
 uint8_t *d=gCeV+t.ring+16*t.idx;const uint64_t p=gCeP+bo;
 mzwPut32(d,(uint32_t)p);mzwPut32(d+4,((uint32_t)(p>>32)&0xffu)|(len<<16));mzwPut32(d+8,id&0xffffu);mzwPut32(d+12,0);
 t.idx=(t.idx+1)%t.entries;__asm__ volatile("dsb sy":::"memory");ceW(ceSrc(t.n)+0x400,t.idx*4u);
 for(unsigned us=0;us<1000000;us+=50){if(mzwGet32(gCeV+t.tp)==t.idx*4u || ceR(ceSrc(t.n)+0x404)==t.idx*4u)return true;IODelay(50);}  /* D131: 1 s, register too */
 return false;
}
/* HTC/WMI receive side */
static unsigned gHtcCredits,gHtcCreditSize,gHtcMaxEp,gHtcWmiEp=0xff,gHtcWmiMax;
static bool gHtcReady,gHtcConnResp,gHtcHttResp;static unsigned gHtcConnStatus,gHtcHttStatus,gHtcHttEp=0xff;
static bool gHtcDiagResp;static unsigned gHtcDiagStatus,gHtcDiagEp=0xff,gDiagMsgs;   /* D152 */
static unsigned gCeRxCount[3],gWmiEvents;
static bool gHttVersionReady;static uint32_t gHttVersion;
static void wmiEvent(uint32_t id,const uint8_t *p,uint32_t len);
static void htcRx(const uint8_t *p,uint32_t len){
 if(len<8)return;
 const uint32_t info=mzwGet32(p),ctrl=mzwGet32(p+4);const unsigned eid=info&0xffu,flags=(info>>8)&0xffu;uint32_t plen=info>>16;
 if(plen+8>len)plen=len-8;
 unsigned tlen=(flags&2u)?(ctrl&0xffu):0;if(tlen>plen)tlen=0;
 const uint8_t *d=p+8;const uint32_t dlen=plen-tlen;
 for(const uint8_t *t=d+dlen,*e=d+plen;t+4<=e;){const unsigned rid=t[0],rl=t[1];
  if(rid==1)for(unsigned k=0;k+4<=rl && t+4+k+4<=e;k+=4)if(t[4+k]==gHtcWmiEp)gHtcCredits+=t[4+k+1];
  t+=4+rl;}
 if(eid==0){
  if(dlen<4)return;const uint32_t w0=mzwGet32(d);const unsigned msg=w0&0xffffu;
  if(msg==1 && dlen>=8){gHtcCredits=w0>>16;const uint32_t w1=mzwGet32(d+4);gHtcCreditSize=w1&0xffffu;gHtcMaxEp=(w1>>16)&0xffu;gHtcReady=true;}
  else if(msg==3 && dlen>=8 && (w0>>16)==0x300u){const uint32_t w1=mzwGet32(d+4);gHtcHttStatus=w1&0xffu;gHtcHttEp=(w1>>8)&0xffu;gHtcHttResp=true;}
  else if(msg==3 && dlen>=8 && (w0>>16)==0x107u){const uint32_t w1=mzwGet32(d+4);gHtcDiagStatus=w1&0xffu;gHtcDiagEp=(w1>>8)&0xffu;gHtcDiagResp=true;}
  else if(msg==3 && dlen>=8 && (w0>>16)==0x100u){const uint32_t w1=mzwGet32(d+4);gHtcConnStatus=w1&0xffu;gHtcWmiEp=(w1>>8)&0xffu;gHtcWmiMax=w1>>16;gHtcConnResp=true;}
  return;
 }
 if(eid==gHtcDiagEp){++gDiagMsgs;if(gDiagMsgs<=40){char h[100];unsigned u=0;h[0]=0;for(unsigned i=0;i<dlen && i<48 && u+3<sizeof h;i++){const int w=snprintf(h+u,sizeof h-u,"%02x",d[i]);if(w>0)u+=(unsigned)w;}
   IOLog("WIFI: WMI DIAG %u len %u: %s\n",gDiagMsgs,dlen,h);}return;}   /* D152 */
 if(eid==gHtcWmiEp && dlen>=4){++gWmiEvents;wmiEvent(mzwGet32(d)&0xffffffu,d+4,dlen-4);return;}
 if(eid==gHtcHttEp&&dlen>=4&&d[0]==0){gHttVersion=mzwGet32(d);gHttVersionReady=true;IOLog("WIFI: HTT version response %08x\n",gHttVersion);return;}
 {static unsigned other;if(other<32){++other;IOLog("WIFI: HTC rx endpoint %u flags %x len %u first %08x %08x\n",eid,flags,dlen,dlen>=4?mzwGet32(d):0u,dlen>=8?mzwGet32(d+4):0u);}}   /* D148 */
}
static void ceRxPoll(MzwCeRx &r){
 const unsigned hp=mzwGet32(gCeV+r.hpSts)/4u;unsigned n=0;
 while(r.sw!=hp%CE_N && n<CE_N){
  uint8_t *s=gCeV+r.sts+16*r.sw;const uint32_t fl=mzwGet32(s);const uint32_t len=fl>>16;
  if(!len)break;
  const uint32_t bo=r.slot[r.sw];
  mzwPut32(s,fl&0xffffu);
  htcRx(gCeV+bo,len);++gCeRxCount[r.n==1?1:2];
  r.sw=(r.sw+1)%CE_N;++n;
  ceW(ceDst(r.n)+0x40c,r.sw*4u);
  ceRxPost(r,bo);__asm__ volatile("dsb sy":::"memory");ceW(ceDst(r.n)+0x400,r.hpIdx*2u);
 }
}
static void cePoll(void){ceRxPoll(gCe1);ceRxPoll(gCe2);if(gCe7On)ceRxPoll(gCe7);}
static void mzwOnDemandMem(void){MzwQmiMsg *m=qmiWait(4,0x35,-1,0);if(m){const int e=mzwQmiMem(m);IOLog("WIFI: on-demand memory response %d\n",e);}}
static bool htcCtrl(const uint8_t *msg,uint32_t len){
 uint8_t b[64];if(len+8>sizeof b)return false;mzwPut32(b,0u|(len<<16));mzwPut32(b+4,0);memcpy(b+8,msg,len);
 return ceTx(gCe0,b,len+8,0);
}
static bool mzwStepHtc(void){
 if(!gCeV && !mzwDmaAlloc(CE_BYTES,0x10000,&gCeP,&gCeV)){mzwSay("15 CE: no ring memory");return false;}   /* D151: kept across runs */
 ceWin();
 ceSrcInit(ceSrc(0),CE0_RING,CE0_N,4,CE_RDP+0);
 ceSrcInit(ceSrc(3),CE3_RING,CE_N,4,CE_RDP+4);
 ceSrcInit(ceSrc(4),CE4_RING,CE_N,4,CE_RDP+32);
 ceRxInit(gCe1,1,CE1_DST,CE1_STS,CE_RDP+8,CE_RDP+12,CE1_BUF);
 if(gWifiVariant&64u)ceRxInit(gCe2,2,CE2_DST,CE2_STS,CE_RDP+16,CE_RDP+20,CE2W_BUF,4096);   /* D152: room for 3520-byte WMI messages */
 else ceRxInit(gCe2,2,CE2_DST,CE2_STS,CE_RDP+16,CE_RDP+20,CE2_BUF);
 gCe7On=(gWifiVariant&32u)!=0;if(gCe7On)ceRxInit(gCe7,7,CE7_DST,CE7_STS,CE_RDP+24,CE_RDP+28,CE7_BUF);   /* D152: WMI diag target->host */
 mzwSay("15 CE: rings 0/1/2/3 at %llx; waiting for HTC ready",(unsigned long long)gCeP);const unsigned line=gWifiLines-1;
 if(gMzwRedraw)gMzwRedraw();
 unsigned ms=0;for(;ms<5000 && !gHtcReady;ms++){cePoll();IOSleep(1);if((ms%500)==0)mzwQrtrService();}
 if(!gHtcReady){snprintf(gWifiLine[line],sizeof gWifiLine[0],"15 CE: no HTC ready after 5 s (rx %u/%u, ce1 hp %x ce2 hp %x)",gCeRxCount[1],gCeRxCount[2],mzwGet32(gCeV+CE_RDP+12),mzwGet32(gCeV+CE_RDP+20));return false;}
 /* D132: HTT data (0x300, no credit flow) first, as ath12k_core_start does (ath12k_dp_htt_connect before ath12k_wmi_connect) */
 {uint8_t c[8];mzwPut32(c,2u|(0x300u<<16));mzwPut32(c+4,1u<<3);if(!htcCtrl(c,8)){mzwSay("15 HTC: HTT connect not sent");return false;}}
 for(ms=0;ms<2000 && !gHtcHttResp;ms++){cePoll();IOSleep(1);}
 if(!gHtcHttResp || gHtcHttStatus){mzwSay("15 HTC: HTT connect %s (status %u)",gHtcHttResp?"refused":"no answer",gHtcHttStatus);return false;}
 /* D137: connection flags bits 8-15 = RECV_ALLOC, the receive buffers the target allocates for this endpoint (ath12k: total credits / WMI
  * endpoints = 2). D123-D136 sent 0: the target posted no CE3 buffers and WMI init was never taken. */
 {uint8_t c[8];mzwPut32(c,2u|(0x100u<<16));mzwPut32(c+4,((gHtcCredits?gHtcCredits:1u)&0xffu)<<8);if(!htcCtrl(c,8)){mzwSay("15 HTC: connect not sent");return false;}}
 for(ms=0;ms<2000 && !gHtcConnResp;ms++){cePoll();IOSleep(1);}
 if(!gHtcConnResp || gHtcConnStatus){mzwSay("15 HTC: WMI connect %s (status %u)",gHtcConnResp?"refused":"no answer",gHtcConnStatus);return false;}
 if(gCe7On){uint8_t c[8];mzwPut32(c,2u|(0x107u<<16));mzwPut32(c+4,1u<<3);gHtcDiagResp=false;gHtcDiagEp=0xff;   /* D152: WMI_CONTROL_DIAG, no credit flow */
  if(htcCtrl(c,8)){for(ms=0;ms<2000 && !gHtcDiagResp;ms++){cePoll();IOSleep(1);}}
  mzwSay("15 HTC: WMI diag connect %s (status %u, endpoint %u)",gHtcDiagResp?(gHtcDiagStatus?"refused":"accepted"):"no answer",gHtcDiagStatus,gHtcDiagEp);
  if(gHtcDiagStatus)gHtcDiagEp=0xff;}
 {uint8_t c[12];mzwPut32(c,5u);mzwPut32(c+4,0);mzwPut32(c+8,0);if(!htcCtrl(c,12)){mzwSay("15 HTC: setup complete not sent");return false;}}
 snprintf(gWifiLine[line],sizeof gWifiLine[0],"15 HTC READY: %u credits of %uB, HTT endpoint %u, WMI endpoint %u (max %uB)",gHtcCredits,gHtcCreditSize,gHtcHttEp,gHtcWmiEp,gHtcWmiMax);
 return true;
}

/* ================= D123 16-18: WMI (ath12k wmi.c / wmi.h; numbers computed from its enums) ================= */
static uint8_t gWmi[1600];static unsigned gWmiLen,gWmiViaCe0;
static void wmiBegin(void){gWmiLen=12;}                             /* HTC header 8 + WMI command header 4 */
static uint8_t *wmiFixed(uint16_t tag,unsigned words){uint8_t *p=gWmi+gWmiLen;memset(p,0,words*4u);mzwPut32(p,((uint32_t)tag<<16)|((words-1)*4u));gWmiLen+=words*4u;return p;}
static uint8_t *wmiArray(uint16_t tag,unsigned bytes){uint8_t *p=gWmi+gWmiLen;const unsigned al=(bytes+3)&~3u;memset(p,0,4+al);mzwPut32(p,((uint32_t)tag<<16)|al);gWmiLen+=4+al;return p+4;}
static inline void W(uint8_t *s,unsigned word,uint32_t v){mzwPut32(s+4*word,v);}
static unsigned gWmiSent,gWmiNoCredit;
static bool wmiSend(uint32_t cmd){
 const uint32_t plen=gWmiLen-8;
 const unsigned need=gHtcCreditSize?(gWmiLen+gHtcCreditSize-1)/gHtcCreditSize:1;
 for(unsigned ms=0;gHtcCredits<need && ms<1000;ms++){cePoll();IOSleep(1);}
 if(gHtcCredits<need){++gWmiNoCredit;return false;}
 gHtcCredits-=need;
 /* HTC credit-flow endpoints must request credit reports (ath12k_htc_prepare_tx_skb).
  * Without this flag INIT and CHAN_LIST exhaust the two initial credits. */
 mzwPut32(gWmi,gHtcWmiEp|(1u<<8)|(plen<<16));mzwPut32(gWmi+4,0);mzwPut32(gWmi+8,cmd&0xffffffu);
 /* D148: WMI goes on CE3 as ath12k maps WMI_CONTROL (UL pipe 3). D134-D147 read the target-side CE3 destination HP through the host
  * window, saw 0 and sent WMI on CE0 instead; the combination CE3 + RECV_ALLOC (D137) never ran. CE0 stays only as the fallback. */
 bool viaCe0=false;bool ok=ceTx(gCe3,gWmi,gWmiLen,gHtcWmiEp);
 if(!ok){const uint32_t s3=ceSrc(3);
  IOLog("WIFI: WMI %x not taken on CE3 in 1 s: hp %x tp %x tpmem %x base %x %x size %x misc %x | dst hp %x tp %x; trying CE0\n",cmd,ceR(s3+0x400),ceR(s3+0x404),
        mzwGet32(gCeV+gCe3.tp),ceR(s3+0),ceR(s3+4),ceR(s3+8),ceR(s3+0x10),ceR(ceDst(3)+0x400),ceR(ceDst(3)+0x404));
  viaCe0=true;ok=ceTx(gCe0,gWmi,gWmiLen,gHtcWmiEp);}
 IOLog("WIFI: WMI cmd %x (%u bytes) %s via CE%u, credits left %u\n",cmd,gWmiLen,ok?"taken":"NOT TAKEN",viaCe0?0u:3u,gHtcCredits);
 if(ok){++gWmiSent;if(viaCe0)++gWmiViaCe0;}return ok;
}
/* event state */
static bool gWmiSvcReady,gWmiSvcExt,gWmiSvcExt2,gWmiReady,gScanDone,gScanStarted,gVdevStarted,gPeerAssocConf;
static uint32_t gFwAbi[6];static bool gWmiEcho;   /* D149: variant bit0 = host ABI like the firmware's, bit1 = zero hw_mode TLV */
static unsigned gWmiRfChains=2,gWmiMemReqs,gScanFailed,gVdevStartStatus,gTxComplStatus=0xff,gTxCompls,gMgmtRx;
static uint8_t gWmiMac[6];static uint32_t gWmiReadyStatus,gWmiUnknown[4];
static bool gStatsEv;static unsigned gChanEvents;static uint64_t gChanRxFrames;
static bool gHwModeResp,gHwModeTransition;static uint32_t gHwModeStatus=0xffffffffu,gHwModeIndex=0xffffffffu;   /* D165 */
struct MzwBss{uint8_t bssid[6];char ssid[33];uint16_t freq,bi,cap;int snr;uint8_t rates[16],nrates;};
static MzwBss gBss[16];static unsigned gBssN;
static uint8_t gAuthResp[64],gAssocResp[400];static unsigned gAuthLen,gAssocLen;static uint8_t gTargetBssid[6];
static bool macEq(const uint8_t *a,const uint8_t *b){for(int i=0;i<6;i++)if(a[i]!=b[i])return false;return true;}
static void wmiMgmtRx(const uint8_t *hdr,const uint8_t *f,uint32_t flen){
 ++gMgmtRx;if(flen<24)return;
 const unsigned fc=f[0];const uint8_t *a2=f+10,*a3=f+16;
 if(fc==0xb0 && macEq(a2,gTargetBssid)){gAuthLen=flen<sizeof gAuthResp?flen:(unsigned)sizeof gAuthResp;memcpy(gAuthResp,f,gAuthLen);return;}
 if((fc==0x10||fc==0x30) && macEq(a2,gTargetBssid)){gAssocLen=flen<sizeof gAssocResp?flen:(unsigned)sizeof gAssocResp;memcpy(gAssocResp,f,gAssocLen);return;}
 if((fc!=0x80 && fc!=0x50) || flen<36)return;
 MzwBss *b=nullptr;for(unsigned i=0;i<gBssN;i++)if(macEq(gBss[i].bssid,a3))b=&gBss[i];
 if(!b){if(gBssN>=16)return;b=&gBss[gBssN++];memset(b,0,sizeof *b);memcpy(b->bssid,a3,6);}
 b->bi=(uint16_t)(f[32]|(f[33]<<8));b->cap=(uint16_t)(f[34]|(f[35]<<8));
 b->freq=(uint16_t)mzwGet32(hdr+64);if(!b->freq)b->freq=(uint16_t)mzwGet32(hdr);b->snr=(int)mzwGet32(hdr+4);
 b->nrates=0;
 for(uint32_t o=36;o+2<=flen;){const unsigned id=f[o],l=f[o+1];if(o+2+l>flen)break;
  if(id==0 && l<=32){memcpy(b->ssid,f+o+2,l);b->ssid[l]=0;}
  if(id==3 && l==1){const unsigned ch=f[o+2];if(ch>=1 && ch<=13)b->freq=(uint16_t)(2407+5*ch);}
  if((id==1||id==50))for(unsigned k=0;k<l && b->nrates<16;k++)b->rates[b->nrates++]=f[o+2+k];
  o+=2+l;}
}
static void wmiEvent(uint32_t id,const uint8_t *p,uint32_t len){
 {static unsigned logged;if(logged<80){++logged;char h[80];unsigned u=0;h[0]=0;                    /* D148: every WMI event to the log */
   for(unsigned i=0;i<len && i<32 && u+3<sizeof h;i++){const int w=snprintf(h+u,sizeof h-u,"%02x",p[i]);if(w>0)u+=(unsigned)w;}
   IOLog("WIFI: WMI event %x len %u: %s\n",id,len,h);}}
 if(id==0x1 || id==0x4009 || id==0x4022 || id==0x16005 || id==0x4010 || id==0x4011 || id==0x1d004){                                       /* D149: whole event, 32 bytes per line */
   for(uint32_t o=0;o<len;o+=32){char h[80];unsigned u=0;h[0]=0;
     for(uint32_t i=o;i<len && i<o+32 && u+3<sizeof h;i++){const int w=snprintf(h+u,sizeof h-u,"%02x",p[i]);if(w>0)u+=(unsigned)w;}
     IOLog("WIFI: EVT %x +%u: %s\n",id,o,h);}}
 const uint8_t *fixed=nullptr,*bytes=nullptr;uint32_t fixedLen=0,bytesLen=0;uint32_t firstTag=0;
 for(uint32_t o=0;o+4<=len;){const uint32_t h=mzwGet32(p+o);const uint32_t tag=h>>16,l=h&0xffffu;if(o+4+l>len)break;
  if(!fixed){fixed=p+o+4;fixedLen=l;firstTag=tag;}else if(tag==0x11 && !bytes){bytes=p+o+4;bytesLen=l;}
  o+=4+l;}
 switch(id){
 case 0x1:gWmiSvcReady=true;if(fixed && fixedLen>=76){gWmiRfChains=mzwGet32(fixed+36);gWmiMemReqs=mzwGet32(fixed+72);
   for(unsigned i=0;i<6;i++)gFwAbi[i]=mzwGet32(fixed+4+4*i);
   IOLog("WIFI: service ready: fw build %x, ABI %x %x ns %x %x %x %x, rf chains %u, num_mem_reqs %u\n",mzwGet32(fixed),gFwAbi[0],gFwAbi[1],gFwAbi[2],gFwAbi[3],gFwAbi[4],gFwAbi[5],gWmiRfChains,gWmiMemReqs);}break;
 case 0x1d001:gWmiEcho=true;break;
 case 0x4009:gWmiSvcExt=true;break;
 case 0x4022:gWmiSvcExt2=true;break;
 case 0x4010:if(fixed && fixedLen>=8){gHwModeStatus=mzwGet32(fixed);gHwModeIndex=mzwGet32(fixed+4);}gHwModeResp=true;break;   /* D165: WMI_PDEV_SET_HW_MODE_RESP */
 case 0x4011:gHwModeTransition=true;break;
 case 0x1d004:{gStatsEv=true;   /* D167: WMI_UPDATE_STATS_EVENTID answer to the pdev stats request */
   if(fixed && fixedLen>=12){const uint32_t npdev=mzwGet32(fixed+4);
     IOLog("WIFI: STATS id %x pdev %u vdev %u peer %u (array %u bytes)\n",mzwGet32(fixed),npdev,mzwGet32(fixed+8),mzwGet32(fixed+12),bytesLen);
     if(npdev && bytes && bytesLen>=28){
       IOLog("WIFI: STATS pdev base: noise %d tx_frames %u rx_frames %u rx_clear %u cycle %u phy_err %u tx_power %u\n",(int)mzwGet32(bytes),mzwGet32(bytes+4),mzwGet32(bytes+8),mzwGet32(bytes+12),mzwGet32(bytes+16),mzwGet32(bytes+20),mzwGet32(bytes+24));
       if(bytesLen>=176)IOLog("WIFI: STATS pdev rx: ppdu_route %d status_rcvd %d frags %d/%d/%d/%d htt_msdus %d htt_mpdus %d loc_msdus %d loc_mpdus %d oversize %d phy_errs %d phy_err_drop %d mpdu_errs %d\n",
         (int)mzwGet32(bytes+120),(int)mzwGet32(bytes+124),(int)mzwGet32(bytes+128),(int)mzwGet32(bytes+132),(int)mzwGet32(bytes+136),(int)mzwGet32(bytes+140),(int)mzwGet32(bytes+144),
         (int)mzwGet32(bytes+148),(int)mzwGet32(bytes+152),(int)mzwGet32(bytes+156),(int)mzwGet32(bytes+160),(int)mzwGet32(bytes+164),(int)mzwGet32(bytes+168),(int)mzwGet32(bytes+172));}}
   break;}
 case 0x4002:if(fixed && fixedLen>=36){   /* D166: WMI_CHAN_INFO_EVENTID, struct wmi_chan_info_event */
   const uint32_t rxf=mzwGet32(fixed+32);gChanRxFrames+=rxf;++gChanEvents;
   IOLog("WIFI: CHAN_INFO freq %u err %u flags %x noise %d rx_clear %u cycle %u txpwr %x/%x rx_frames %u bss_rx_cycles %u rx11b %u tx_frames %u mac_clk %u vdev %u len %u\n",
     mzwGet32(fixed+4),mzwGet32(fixed),mzwGet32(fixed+8),(int)mzwGet32(fixed+12),mzwGet32(fixed+16),mzwGet32(fixed+20),mzwGet32(fixed+24),mzwGet32(fixed+28),
     rxf,mzwGet32(fixed+36),fixedLen>=44?mzwGet32(fixed+40):0u,fixedLen>=48?mzwGet32(fixed+44):0u,fixedLen>=52?mzwGet32(fixed+48):0u,fixedLen>=56?mzwGet32(fixed+52):0u,fixedLen);
   if(fixedLen>56){char h[200];unsigned u=0;h[0]=0;for(uint32_t i=56;i<fixedLen && u+9<sizeof h;i+=4){const int w=snprintf(h+u,sizeof h-u,"%08x ",mzwGet32(fixed+i));if(w>0)u+=(unsigned)w;}
     IOLog("WIFI: CHAN_INFO tail words from +56: %s\n",h);}}break;
 case 0x2:if(fixed && fixedLen>=36){memcpy(gWmiMac,fixed+24,6);gWmiReadyStatus=mzwGet32(fixed+32);}gWmiReady=true;break;
 case 0x3001:if(fixed && fixedLen>=8){const uint32_t ev=mzwGet32(fixed);if(ev&1u)gScanStarted=true;if(ev&2u)gScanDone=true;if(ev&(0x40u|0x10u|0x20u)){gScanFailed=ev;gScanDone=true;}}break;
 case 0x7001:if(fixed && bytes && fixedLen>=68){uint32_t bl=mzwGet32(fixed+16);if(bl>bytesLen)bl=bytesLen;wmiMgmtRx(fixed,bytes,bl);}break;
 case 0x5001:if(fixed && fixedLen>=16){gVdevStartStatus=mzwGet32(fixed+12);gVdevStarted=true;}break;
 case 0x7006:if(fixed && fixedLen>=8){gTxComplStatus=mzwGet32(fixed+4);++gTxCompls;}break;
 case 0x6006:gPeerAssocConf=true;break;
 default:for(unsigned i=0;i<4;i++)if(!gWmiUnknown[i]||gWmiUnknown[i]==id){gWmiUnknown[i]=id;break;}break;
 }
 (void)firstTag;
}
static bool wmiWait(bool *flag,unsigned ms){for(unsigned t=0;t<ms && !*flag;t++){cePoll();if(t%100==0)mzwOnDemandMem();IOSleep(1);}return *flag;}
enum{RC_TLV,RC_num_vdevs,RC_num_peers,RC_num_offload_peers,RC_num_offload_reorder_buffs,RC_num_peer_keys,RC_num_tids,RC_ast_skid_limit,
 RC_tx_chain_mask,RC_rx_chain_mask,RC_rx_timeout_pri0,RC_rx_timeout_pri1,RC_rx_timeout_pri2,RC_rx_timeout_pri3,RC_rx_decap_mode,
 RC_scan_max_pending_req,RC_bmiss_offload_max_vdev,RC_roam_offload_max_vdev,RC_roam_offload_max_ap_profiles,RC_num_mcast_groups,
 RC_num_mcast_table_elems,RC_mcast2ucast_mode,RC_tx_dbg_log_size,RC_num_wds_entries,RC_dma_burst_size,RC_mac_aggr_delim,RC_rx_skip_defrag,
 RC_vow_config,RC_gtk_offload_max_vdev,RC_num_msdu_desc,RC_max_frag_entries,RC_num_tdls_vdevs,RC_num_tdls_conn_table_entries,
 RC_beacon_tx_offload_max_vdev,RC_num_multicast_filter_entries,RC_num_wow_filters,RC_num_keep_alive_pattern,RC_keep_alive_pattern_size,
 RC_max_tdls_sleep,RC_max_tdls_buffer,RC_wmi_send_separate,RC_num_ocb_vdevs,RC_num_ocb_channels,RC_num_ocb_schedules,RC_flag1,
 RC_smart_ant_cap,RC_bk_minfree,RC_be_minfree,RC_vi_minfree,RC_vo_minfree,RC_alloc_frag_desc,RC_num_ns_ext,RC_bpf_size,
 RC_max_bssid_rx_filters,RC_use_pdev_id,RC_max_num_dbs_scan_duty_cycle,RC_max_num_group_keys,RC_peer_map_unmap_version,RC_sched_params,
 RC_twt_ap_pdev_count,RC_twt_ap_sta_count,RC_max_nlo_ssids,RC_num_pkt_filters,RC_num_max_sta_vdevs,RC_max_bssid_indicator,
 RC_ul_resp_config,RC_msdu_flow0,RC_msdu_flow1,RC_flags2,RC_host_service_flags,RC_max_rnr_neighbours,RC_ema_max_vap_cnt,
 RC_ema_max_profile_period,RC_COUNT};
/* D151: resource config overrides from the serial command "wifi set name=value ...", applied after the defaults */
static const char *const kRcName[RC_COUNT]={"TLV","num_vdevs","num_peers","num_offload_peers","num_offload_reorder_buffs","num_peer_keys","num_tids","ast_skid_limit","tx_chain_mask","rx_chain_mask","rx_timeout_pri0","rx_timeout_pri1","rx_timeout_pri2","rx_timeout_pri3","rx_decap_mode","scan_max_pending_req","bmiss_offload_max_vdev","roam_offload_max_vdev","roam_offload_max_ap_profiles","num_mcast_groups","num_mcast_table_elems","mcast2ucast_mode","tx_dbg_log_size","num_wds_entries","dma_burst_size","mac_aggr_delim","rx_skip_defrag","vow_config","gtk_offload_max_vdev","num_msdu_desc","max_frag_entries","num_tdls_vdevs","num_tdls_conn_table_entries","beacon_tx_offload_max_vdev","num_multicast_filter_entries","num_wow_filters","num_keep_alive_pattern","keep_alive_pattern_size","max_tdls_sleep","max_tdls_buffer","wmi_send_separate","num_ocb_vdevs","num_ocb_channels","num_ocb_schedules","flag1","smart_ant_cap","bk_minfree","be_minfree","vi_minfree","vo_minfree","alloc_frag_desc","num_ns_ext","bpf_size","max_bssid_rx_filters","use_pdev_id","max_num_dbs_scan_duty_cycle","max_num_group_keys","peer_map_unmap_version","sched_params","twt_ap_pdev_count","twt_ap_sta_count","max_nlo_ssids","num_pkt_filters","num_max_sta_vdevs","max_bssid_indicator","ul_resp_config","msdu_flow0","msdu_flow1","flags2","host_service_flags","max_rnr_neighbours","ema_max_vap_cnt","ema_max_profile_period"};
static uint32_t gRcSetVal[RC_COUNT];static bool gRcSetOn[RC_COUNT];
static bool mzwStepWmi(void){
 if(!wmiWait(&gWmiSvcReady,5000)){mzwSay("16 WMI: no service ready (events %u, unknown %x %x)",gWmiEvents,gWmiUnknown[0],gWmiUnknown[1]);return false;}
 (void)wmiWait(&gWmiSvcExt,2000);(void)wmiWait(&gWmiSvcExt2,500);
 /* WMI_INIT: WCN7850 resource configuration (ath12k_wmi_init_wcn7850), no host memory chunks (ath12k sends none) */
 wmiBegin();
 uint8_t *c=wmiFixed(0x4a,8);                                      /* init cmd: abi version 0, 0 chunks */
 if(gWifiVariant&1u){for(unsigned i=0;i<6;i++)W(c,1+i,gFwAbi[i]);mzwSay("  variant abi: host ABI = firmware's %x %x ns %x %x %x %x",gFwAbi[0],gFwAbi[1],gFwAbi[2],gFwAbi[3],gFwAbi[4],gFwAbi[5]);}
 uint8_t *r=wmiFixed(0x4b,RC_COUNT);
 const uint32_t cm=(1u<<(gWmiRfChains&7u))-1u;
 W(r,RC_num_vdevs,4);W(r,RC_num_peers,16);W(r,RC_num_offload_peers,3);W(r,RC_num_offload_reorder_buffs,3);W(r,RC_num_peer_keys,2);
 W(r,RC_num_tids,32);W(r,RC_ast_skid_limit,16);W(r,RC_tx_chain_mask,cm);W(r,RC_rx_chain_mask,cm);
 W(r,RC_rx_timeout_pri0,100);W(r,RC_rx_timeout_pri1,100);W(r,RC_rx_timeout_pri2,100);W(r,RC_rx_timeout_pri3,40);W(r,RC_rx_decap_mode,1);
 W(r,RC_scan_max_pending_req,4);W(r,RC_bmiss_offload_max_vdev,3);W(r,RC_roam_offload_max_vdev,3);W(r,RC_roam_offload_max_ap_profiles,8);
 W(r,RC_tx_dbg_log_size,1024);W(r,RC_gtk_offload_max_vdev,2);W(r,RC_num_msdu_desc,0x400);W(r,RC_max_frag_entries,0xa);
 W(r,RC_num_tdls_vdevs,1);W(r,RC_num_tdls_conn_table_entries,8);W(r,RC_beacon_tx_offload_max_vdev,2);W(r,RC_num_multicast_filter_entries,0x20);
 W(r,RC_num_wow_filters,0x16);W(r,RC_use_pdev_id,1);W(r,RC_peer_map_unmap_version,1);W(r,RC_flag1,(1u<<5)|(1u<<18));W(r,RC_flags2,1u<<9);
 W(r,RC_host_service_flags,1u<<4);
 {char l[110];unsigned u=0;l[0]=0;unsigned n=0;
  for(unsigned i=1;i<RC_COUNT;i++)if(gRcSetOn[i]){W(r,i,gRcSetVal[i]);++n;const int w=snprintf(l+u,sizeof l-u,"%s%s=%u",u?" ":"",kRcName[i],gRcSetVal[i]);if(w>0 && (unsigned)w<sizeof l-u)u+=(unsigned)w;}
  if(n)mzwSay("  INIT overrides (%u): %s",n,l);}
 (void)wmiArray(0x12,0);                                           /* host memory chunks: none */
 if(gWifiVariant&2u){(void)wmiFixed(0x203,4);(void)wmiArray(0x12,0);mzwSay("  variant hwmode: zero hw_mode TLV + empty band_to_mac");}   /* wlan-fw-api: all zero = no HW mode */
 for(uint32_t o=12;o<gWmiLen;o+=32){char h[80];unsigned u=0;h[0]=0;for(uint32_t i=o;i<gWmiLen && i<o+32 && u+3<sizeof h;i++){const int w=snprintf(h+u,sizeof h-u,"%02x",gWmi[i]);if(w>0)u+=(unsigned)w;}
   IOLog("WIFI: INIT +%u: %s\n",o-12,h);}
 mzwSay("  init variant %u, num_mem_reqs from the firmware %u",gWifiVariant,gWmiMemReqs);
 if(!wmiSend(0x1)){mzwSay("16 WMI: init not sent (credits %u)",gHtcCredits);
  for(unsigned k=0;k<2;k++){const MzwCeTx &t=k?gCe0:gCe3;const uint32_t s=ceSrc(t.n);
   mzwSay("  CE%u: hp reg %x, tp reg %x, tp mem %x (sent to %x), base %x %x, size %x, misc %x",t.n,ceR(s+0x400),ceR(s+0x404),mzwGet32(gCeV+t.tp),t.idx*4u,ceR(s+0x00),ceR(s+0x04),ceR(s+0x08),ceR(s+0x10));
   mzwSay("  CE%u target side: dst hp %x tp %x, status hp %x tp %x",t.n,ceR(ceDst(t.n)+0x400),ceR(ceDst(t.n)+0x404),ceR(ceDst(t.n)+0x408),ceR(ceDst(t.n)+0x40c));}
  {char l[112];unsigned u=0;l[0]=0;for(unsigned n=0;n<9;n++){const int w=snprintf(l+u,sizeof l-u,"%u:%x/%x ",n,ceR(ceDst(n)+0x400),ceR(ceDst(n)+0x404));if(w>0 && (unsigned)w<sizeof l-u)u+=(unsigned)w;}
   mzwSay("  CE dst hp/tp %s",l);}
  return false;}
 if(gWmiViaCe0)mzwSay("  WMI init sent over CE0 (the target posted no CE3 buffers)");
 if(!wmiWait(&gWmiReady,10000)){mzwSay("16 WMI: no ready event after init (events %u)",gWmiEvents);
  mzwMhiNow("after init timeout");                                  /* D149: is the firmware alive? */
  for(unsigned t=0;t<1000;t+=10){mzwQrtrService();IOSleep(10);}     /* D150: late QMI indications (logged on arrival) */
  if(wmiWait(&gWmiReady,10))mzwSay("  READY arrived late");
  if(gCe7On)mzwSay("  WMI diag messages on CE7: %u",gDiagMsgs);
  mzwMsiReport("after the init timeout");
  if(mzwRd(gMzwBar,gMzwBhi+0x28)==3u)mzwRddmCollect();else mzwSay("  firmware not in RDDM: no dump");
  if(!gWmiReady)return false;}
 bool zero=true;for(int i=0;i<6;i++)if(gWmiMac[i])zero=false;
 if(zero){gWmiMac[0]=0x02;gWmiMac[1]=0x4d;gWmiMac[2]=0x5a;gWmiMac[3]=0x21;gWmiMac[4]=(uint8_t)gWlfwChip;gWmiMac[5]=(uint8_t)gWlfwBoard;}
 /* UniXNU/Ath12kWifi also rejects Qualcomm's per-boot placeholder prefix:
  * creating a scan vdev with it stops firmware replies. Retain its random
  * suffix but explicitly use a locally administered unicast address. */
 if(gWmiMac[0]==0 && gWmiMac[1]==3 && gWmiMac[2]==0x7f){
  gWmiMac[0]=2;gWmiMac[1]=0x4d;gWmiMac[2]=0x5a;
  mzwSay("  firmware placeholder MAC replaced with local scan address");}
 mzwMsiReport("at READY");
 mzwSay("16 WMI READY: status %u, %u chains, mac %02x:%02x:%02x:%02x:%02x:%02x%s, ext %u/%u",gWmiReadyStatus,gWmiRfChains,
  gWmiMac[0],gWmiMac[1],gWmiMac[2],gWmiMac[3],gWmiMac[4],gWmiMac[5],zero?" (local)":"",gWmiSvcExt,gWmiSvcExt2);
 return true;
}
static const unsigned kMzwPdev=1,kMzwVdev=0;
static void mzwRailDump(const char *when){
 static const struct{const char *n;unsigned ppid;unsigned mv;}R[]={{"ldoi1",0x840,912},{"ldoi3",0x842,1200},{"ldob15",0x14e,1800},{"ldoc3",0x242,1200},{"ldok6",0xa45,1800},
  {"smpc1",0x214,1316},{"smpc2",0x215,976},{"smpc3",0x216,916},{"smpc6",0x219,1864},{"smpi4",0x817,940}};
 mzwSay("RAILS (%s): ppid type sub st1 en mode vset (wanted mV)",when);
 for(unsigned i=0;i<sizeof R/sizeof R[0];i++){uint8_t b[8]={0};static const uint8_t reg[8]={0x04,0x05,0x08,0x46,0x45,0x40,0x41,0x00};bool ok=true;
  for(unsigned k=0;k<7;k++)if(!meizu21_spmi_read(R[i].ppid,reg[k],&b[k]))ok=false;
  mzwSay("  %-6s %03x: %s type %02x sub %02x st1 %02x en %02x mode %02x v %02x%02x (%u)",R[i].n,R[i].ppid,ok?"":"READ FAILED",b[0],b[1],b[2],b[3],b[4],b[6],b[5],R[i].mv);}
}
static void mzwStatsRequest(const char *when){
 gStatsEv=false;wmiBegin();uint8_t *c=wmiFixed(0x8f,6);W(c,1,4u);W(c,2,kMzwVdev);W(c,5,kMzwPdev);   /* WMI_REQUEST_PDEV_STAT = BIT(2) */
 if(!wmiSend(0x16001)){mzwSay("17 STATS (%s): request not sent",when);return;}
 (void)wmiWait(&gStatsEv,1500);
 mzwSay("17 STATS (%s): %s",when,gStatsEv?"pdev statistics received (see WIFI: STATS lines)":"no answer in 1 s");
}
/* D165: ath12k_core_start sends WMI_PDEV_SET_HW_MODE_CMDID (0x401e, TLV 0x203) with WMI_HOST_HW_MODE_DBS right after the
 * unified READY for single_pdev_only chips (WCN7850), before the HTT version request; pdev_id is WMI_PDEV_ID_SOC (0) and the
 * command carries no band_to_mac array (ath12k_wmi_set_hw_mode). For these chips ath12k_wmi_cmd_init puts no hw_mode TLV in INIT. */
static bool mzwStepHwMode(void){
 gHwModeResp=gHwModeTransition=false;gHwModeStatus=gHwModeIndex=0xffffffffu;
 wmiBegin();uint8_t *c=wmiFixed(0x203,4);W(c,1,0);W(c,2,1);W(c,3,0);
 if(!wmiSend(0x401e)){mzwSay("16 HW MODE: set DBS not sent");return false;}
 (void)wmiWait(&gHwModeResp,1000);
 if(gHwModeResp)mzwSay("16 HW MODE: DBS response status %u, configured hw mode index %u (firmware list index, not the host enum)%s",gHwModeStatus,gHwModeIndex,gHwModeTransition?", transition seen":"");
 else mzwSay("16 HW MODE: DBS sent, no response in 1 s (Linux does not wait either)");
 return true;
}
/* D165: ath12k_mac_start -> ath12k_set_antenna -> WMI_PDEV_SET_PARAM_CMDID (0x4003, TLV 0x52: pdev_id, param_id, value) with
 * WMI_PDEV_PARAM_TX_CHAIN_MASK (1) and WMI_PDEV_PARAM_RX_CHAIN_MASK (2), set to the pdev capability masks. */
static bool mzwPdevParam(uint32_t param,uint32_t value){
 wmiBegin();uint8_t *c=wmiFixed(0x52,4);W(c,1,kMzwPdev);W(c,2,param);W(c,3,value);return wmiSend(0x4003);
}
static bool mzwStepChains(void){
 const unsigned n=gWmiRfChains>=1 && gWmiRfChains<=4?gWmiRfChains:2;const uint32_t m=(1u<<n)-1u;
 if(!mzwPdevParam(1,m) || !mzwPdevParam(2,m)){mzwSay("17 SCAN: chain mask not sent");return false;}
 IOSleep(20);cePoll();mzwSay("17 SCAN: tx/rx chain mask %x set",m);return true;
}
static bool mzwStepHtt(void){
 uint8_t b[12]={0};mzwPut32(b,gHtcHttEp|(4u<<16)); /* legacy HTT VERSION_REQ type 0 */
 gHttVersionReady=false;
 if(!ceTx(gCe4,b,sizeof b,gHtcHttEp)){mzwSay("16 HTT: version request not taken on CE4");return false;}
 if(!wmiWait(&gHttVersionReady,2000)){mzwSay("16 HTT: no version response");return false;}
 mzwSay("16 HTT: version response %08x, data endpoint %u",gHttVersion,gHtcHttEp);return true;
}
#include "MeizuWifiRx.inc"
static bool mzwStepScan(void){
 if(!mzwStepChains())return false;
 mzwRailDump("firmware running, before scan");
 /* ath12k_reg_update_chan_list: scan PHY is legacy 11g, capabilities are
  * separate flags. Firmware currently reports US: channels 1..11 only. */
 const unsigned nch=11;
 wmiBegin();uint8_t *c=wmiFixed(0x4f,4);W(c,1,nch);W(c,3,kMzwPdev);
 uint8_t *a=wmiArray(0x12,nch*28);
 for(unsigned i=0;i<nch;i++){uint8_t *ch=a+28*i;mzwPut32(ch,(0x50u<<16)|24u);mzwPut32(ch+4,2412+5*i);mzwPut32(ch+8,2412+5*i);
  mzwPut32(ch+16,1u|(1u<<11)|(1u<<12)|(1u<<17));mzwPut32(ch+20,(40u<<8)|(40u<<16));mzwPut32(ch+24,40u<<8);}
 if(!wmiSend(0x3003)){mzwSay("17 SCAN: channel list not sent");return false;}
 /* station interface */
 wmiBegin();c=wmiFixed(0x56,12);W(c,1,kMzwVdev);W(c,2,2);W(c,3,0);memcpy(c+16,gWmiMac,6);W(c,6,2);W(c,7,kMzwPdev);
 a=wmiArray(0x12,32);
 for(unsigned b=0;b<2;b++){uint8_t *s=a+16*b;mzwPut32(s,(0x19bu<<16)|12u);mzwPut32(s+4,b);mzwPut32(s+8,gWmiRfChains);mzwPut32(s+12,gWmiRfChains);}
 if(!wmiSend(0x5001)){mzwSay("17 SCAN: vdev create not sent");return false;}
 IOSleep(50);cePoll();
 /* Match ath12k's host scan id/request id and wildcard broadcast probe. */
 wmiBegin();c=wmiFixed(0x4d,40);
 W(c,1,0xA000);W(c,2,1);W(c,3,kMzwVdev);W(c,4,0);W(c,5,0x7fu);W(c,6,50);W(c,7,150);W(c,8,50);W(c,9,500);W(c,13,20000);W(c,14,5);
 const bool act=(gWifiVariant&16384u)!=0;W(c,15,act?(0x2u|0x4u|0x8u|0x10u):(0x1u|0x10u|0x100u)|((gWifiVariant&2048u)?0x8000u:0u));if(act){W(c,19,1);mzwSay("  variant active: probe requests with a wildcard SSID");}if(gWifiVariant&2048u)mzwSay("  variant phyerr: WMI_SCAN_CAPTURE_PHY_ERROR set");W(c,17,nch);W(c,18,1); /* passive/promiscuous: receive unassociated beacons */
 a=wmiArray(0x10,nch*4);for(unsigned i=0;i<nch;i++)mzwPut32(a+4*i,2412+5*i);
 if(act)(void)wmiArray(0x13,36);   /* one wildcard SSID: length 0, 32 bytes of name */
 else (void)wmiArray(0x13,0); /* passive scan has no probe SSIDs */
 a=wmiArray(0x13,8);memset(a,0xff,6); /* broadcast BSSID; final two bytes padding */
 (void)wmiArray(0x11,0);
 gScanDone=gScanStarted=false;gScanFailed=0;gBssN=0;gChanEvents=0;gChanRxFrames=0;
 if(!wmiSend(0x3001)){mzwSay("17 SCAN: start not sent");return false;}
 mzwSay("17 SCAN: passive receive running");const unsigned line=gWifiLines-1;if(gMzwRedraw)gMzwRedraw();
 unsigned ms=0;for(;ms<12000 && !gScanDone;ms++){cePoll();if(ms%100==0)mzwOnDemandMem();IOSleep(1);
  if((ms%500)==0){snprintf(gWifiLine[line],sizeof gWifiLine[0],"17 SCAN: %us, %s, %u frames, %u networks",ms/1000,gScanStarted?"started":"not started",gMgmtRx,gBssN);if(gMzwRedraw)gMzwRedraw();}}
 snprintf(gWifiLine[line],sizeof gWifiLine[0],"17 SCAN %s after %ums: %u frames, %u networks%s; MAC counted %llu rx frames on %u channels",gScanFailed?"FAILED":gScanDone?"DONE":"TIMEOUT",ms,gMgmtRx,gBssN,gScanFailed?" (start failed)":"",(unsigned long long)gChanRxFrames,gChanEvents);
 if(gScanDone)mzwStatsRequest("after scan");
 mzwRxReport();
 mzwRailDump("after scan");
 if(!gScanDone){mzwMhiNow("scan timeout");mzwQrtrService();if(mzwRd(gMzwBar,gMzwBhi+0x28)==3u)mzwRddmCollect();}
 int test=-1;
 for(unsigned i=0;i<gBssN && i<10;i++){const MzwBss &b=gBss[i];const bool t=!strcmp(b.ssid,"test");if(t && test<0)test=(int)i;
  mzwSay("  %-20.20s %02x:%02x:%02x:%02x:%02x:%02x ch%u snr %d %s%s",b.ssid[0]?b.ssid:"(hidden)",b.bssid[0],b.bssid[1],b.bssid[2],b.bssid[3],b.bssid[4],b.bssid[5],
   b.freq>2400?(b.freq-2407)/5:0,b.snr,(b.cap&0x10)?"secured":"open",t?"  <- test":"");}
 for(unsigned i=10;i<gBssN && test<0;i++)if(!strcmp(gBss[i].ssid,"test"))test=(int)i;
 if(test<0){mzwSay("17 SCAN: \"test\" not found");return false;}
 memcpy(gTargetBssid,gBss[test].bssid,6);
 return true;
}
static unsigned gMgmtSeq=1;
static bool mzwMgmtTx(const uint8_t *frame,unsigned flen,unsigned freq){
 static unsigned slot=0;const uint32_t off=CE_MGMT+(slot++%8u)*1024u;memcpy(gCeV+off,frame,flen);__asm__ volatile("dsb sy":::"memory");
 const uint64_t p=gCeP+off;const unsigned bl=flen<64?flen:64;
 wmiBegin();uint8_t *c=wmiFixed(0x1a6,9);W(c,1,kMzwVdev);W(c,2,gMgmtSeq);W(c,3,freq);W(c,4,(uint32_t)p);W(c,5,(uint32_t)(p>>32));W(c,6,flen);W(c,7,bl);
 uint8_t *a=wmiArray(0x11,bl);memcpy(a,frame,bl);
 return wmiSend(0x7008);
}
static unsigned mzwHdr(uint8_t *f,uint8_t fc){memset(f,0,24);f[0]=fc;memcpy(f+4,gTargetBssid,6);memcpy(f+10,gWmiMac,6);memcpy(f+16,gTargetBssid,6);
 f[22]=(uint8_t)(gMgmtSeq<<4);f[23]=(uint8_t)(gMgmtSeq>>4);++gMgmtSeq;return 24;}
static bool mzwStepConnect(void){
 MzwBss *b=nullptr;for(unsigned i=0;i<gBssN;i++)if(macEq(gBss[i].bssid,gTargetBssid))b=&gBss[i];
 if(!b)return false;
 const unsigned freq=b->freq?b->freq:2437;
 if(b->cap&0x10){mzwSay("18 CONNECT: \"test\" is not open (privacy bit set)");return false;}
 /* peer for the AP, then the interface on its channel (WCN7850: vdev start after the peer, ath12k vdev_start_delay) */
 wmiBegin();uint8_t *c=wmiFixed(0x61,5);W(c,1,kMzwVdev);memcpy(c+8,gTargetBssid,6);
 if(!wmiSend(0x6001)){mzwSay("18 CONNECT: peer create not sent");return false;}
 IOSleep(100);cePoll();
 wmiBegin();c=wmiFixed(0x58,29);
 W(c,1,kMzwVdev);W(c,3,b->bi?b->bi:100);W(c,4,1);W(c,6,4);memcpy(c+28,"test",4);W(c,19,1);W(c,20,1);
 uint8_t *ch=wmiFixed(0x50,7);W(ch,1,freq);W(ch,2,freq);W(ch,4,1u);W(ch,5,(20u<<8)|(20u<<16));W(ch,6,20u<<8);  /* MODE_11G */
 (void)wmiArray(0x12,0);
 gVdevStarted=false;
 if(!wmiSend(0x5003)){mzwSay("18 CONNECT: vdev start not sent");return false;}
 if(!wmiWait(&gVdevStarted,3000) || gVdevStartStatus){mzwSay("18 CONNECT: vdev start %s (status %u)",gVdevStarted?"failed":"no answer",gVdevStartStatus);return false;}
 mzwSay("18 CONNECT: on channel %u (%u MHz), authenticating",(freq-2407)/5,freq);const unsigned line=gWifiLines-1;if(gMzwRedraw)gMzwRedraw();
 /* open system authentication */
 uint8_t f[128];unsigned n=mzwHdr(f,0xb0);f[n]=0;f[n+1]=0;f[n+2]=1;f[n+3]=0;f[n+4]=0;f[n+5]=0;n+=6;
 bool got=false;
 for(unsigned tries=0;tries<3 && !got;tries++){
  gAuthLen=0;if(!mzwMgmtTx(f,n,freq)){mzwSay("18 CONNECT: auth not sent");return false;}
  for(unsigned ms=0;ms<500 && !gAuthLen;ms++){cePoll();IOSleep(1);}got=gAuthLen>=30;
 }
 if(!got){snprintf(gWifiLine[line],sizeof gWifiLine[0],"18 CONNECT: no auth answer (tx completions %u, last status %u, frames %u)",gTxCompls,gTxComplStatus,gMgmtRx);return false;}
 const unsigned as=gAuthResp[28]|(gAuthResp[29]<<8);
 if(as){snprintf(gWifiLine[line],sizeof gWifiLine[0],"18 CONNECT: auth refused, status %u",as);return false;}
 /* association request: ESS, short preamble, short slot; SSID; 11b/g rates */
 n=mzwHdr(f,0x00);f[n]=0x21;f[n+1]=0x04;f[n+2]=10;f[n+3]=0;n+=4;
 f[n++]=0;f[n++]=4;memcpy(f+n,"test",4);n+=4;
 {static const uint8_t r1[]={1,8,0x82,0x84,0x8b,0x96,0x0c,0x12,0x18,0x24},r2[]={50,4,0x30,0x48,0x60,0x6c};memcpy(f+n,r1,sizeof r1);n+=sizeof r1;memcpy(f+n,r2,sizeof r2);n+=sizeof r2;}
 got=false;
 for(unsigned tries=0;tries<3 && !got;tries++){
  gAssocLen=0;if(!mzwMgmtTx(f,n,freq)){mzwSay("18 CONNECT: assoc not sent");return false;}
  for(unsigned ms=0;ms<500 && !gAssocLen;ms++){cePoll();IOSleep(1);}got=gAssocLen>=30;
 }
 if(!got){snprintf(gWifiLine[line],sizeof gWifiLine[0],"18 CONNECT: authenticated, no assoc answer (tx %u, status %u)",gTxCompls,gTxComplStatus);return false;}
 const unsigned cap=gAssocResp[24]|(gAssocResp[25]<<8),st=gAssocResp[26]|(gAssocResp[27]<<8),aid=(gAssocResp[28]|(gAssocResp[29]<<8))&0x3fffu;
 if(st){snprintf(gWifiLine[line],sizeof gWifiLine[0],"18 CONNECT: association refused, status %u",st);return false;}
 /* the AP's rates (500 kb/s units, bit 7 for CCK as ath12k_mac_bitrate_to_rate) */
 uint8_t rates[16];unsigned nr=0;
 for(unsigned o=30;o+2<=gAssocLen;){const unsigned id=gAssocResp[o],l=gAssocResp[o+1];if(o+2+l>gAssocLen)break;
  if(id==1||id==50)for(unsigned k=0;k<l && nr<16;k++){const unsigned v=gAssocResp[o+2+k]&0x7fu;rates[nr++]=(uint8_t)(v|((v==2||v==4||v==11||v==22)?0x80u:0u));}
  o+=2+l;}
 /* peer assoc (legacy 11g, 1 stream, open: AUTH flag) */
 gPeerAssocConf=false;
 wmiBegin();c=wmiFixed(0x65,62);
 memcpy(c+4,gTargetBssid,6);W(c,3,kMzwVdev);W(c,4,1);W(c,5,aid);W(c,6,1u);W(c,7,cap);W(c,8,10);W(c,13,1);W(c,15,1);W(c,18,nr);
 uint8_t *a=wmiArray(0x11,nr);memcpy(a,rates,nr);
 (void)wmiArray(0x11,0);
 (void)wmiFixed(0x66,6);                                         /* VHT rate set, unused */
 (void)wmiArray(0x12,0);(void)wmiArray(0x12,0);(void)wmiArray(0x12,0);(void)wmiArray(0x12,0);
 if(!wmiSend(0x6005)){mzwSay("18 CONNECT: peer assoc not sent");return false;}
 (void)wmiWait(&gPeerAssocConf,1000);
 /* interface up with the AID and BSSID, then the peer authorized */
 wmiBegin();c=wmiFixed(0x5c,9);W(c,1,kMzwVdev);W(c,2,aid);memcpy(c+12,gTargetBssid,6);
 if(!wmiSend(0x5005)){mzwSay("18 CONNECT: vdev up not sent");return false;}
 wmiBegin();c=wmiFixed(0x64,6);W(c,1,kMzwVdev);memcpy(c+8,gTargetBssid,6);W(c,4,3);W(c,5,1);
 (void)wmiSend(0x6004);
 IOSleep(50);cePoll();
 snprintf(gWifiLine[line],sizeof gWifiLine[0],"18 CONNECTED to \"test\" %02x:%02x:%02x:%02x:%02x:%02x: AID %u, %u rates%s",gTargetBssid[0],gTargetBssid[1],gTargetBssid[2],
  gTargetBssid[3],gTargetBssid[4],gTargetBssid[5],aid,nr,gPeerAssocConf?", firmware confirmed":"");
 mzwSay("  (no data path yet: no IP address until the next step)");
 return true;
}
/* the page keeps steps 1-13 as one line once the firmware is up, so the new steps fit */
static void mzwCompact(void){
 if(gWifiLines<2)return;
 static char keep[14][112];unsigned k=0;for(unsigned i=0;i<gWifiLines && k<14;i++){const char *t=gWifiLine[i];if(i==0 || !strncmp(t,"PMIC",4) || !strncmp(t,"  PON",5) || !strncmp(t,"0 READY",7) || !strncmp(t,"SMMU",4) || !strncmp(t,"8 SMMU translating",18))memcpy(keep[k++],t,112);}
 gWifiLines=0;for(unsigned i=0;i<k;i++)mzwSay("%s",keep[i]);
 mzwSay("1-13 OK: power, PCIe Gen2 x2, firmware %s, AMSS running, WLFW at node %u port %u",gMzwImage+11,gQrtrNode,gQrtrWlfwPort);
}

/* D151: chip registers outside the first 512 KB through the window (ath12k_pci_read32/write32, WINDOW_REG_ADDRESS 0x310c) */
static uint32_t mzwWinR(uint32_t a){if(a<0x80000u)return mzwRd(gMzwBar,a);mzwWr(gMzwBar,0x310c,0x40000000u|((a>>19)&0x3fu));(void)mzwRd(gMzwBar,0x310c);return mzwRd(gMzwBar,0x80000u+(a&0x7ffffu));}
static void mzwWinW(uint32_t a,uint32_t v){if(a<0x80000u){mzwWr(gMzwBar,a,v);return;}mzwWr(gMzwBar,0x310c,0x40000000u|((a>>19)&0x3fu));(void)mzwRd(gMzwBar,0x310c);mzwWr(gMzwBar,0x80000u+(a&0x7ffffu),v);}
static bool mzwLinkUp(void){return (mzwRd(gMzwDbi,0xf28)&(1u<<10))!=0;}   /* root port ELBI: our side, always safe to read */
static bool mzwLinkWait(unsigned ms){for(unsigned t=0;t<ms;t+=5){if(mzwLinkUp())return true;IOSleep(5);}return mzwLinkUp();}
static bool gMzwBaseUp;static unsigned gWifiRuns;
/* ath12k pci.c ath12k_pci_sw_reset: (power on: enable LTSSM, clear interrupts, QFPROM power) clear the BHIe vectors, clear the debug
 * registers, SOC global reset (0x3008 bit 0 set and cleared), MHICTRL reset. Every chip read waits for the link first (D117: a BAR read
 * with the link down froze the phone). */
static bool mzwSwReset(bool powerOn){
 volatile uint32_t *B=gMzwBar;const uint32_t bhie=mzwRd(B,0x2c);
 if(powerOn){
  uint32_t v=mzwWinR(0x1e081b0);for(unsigned i=0;v!=0x111u && i<5;i++){if(v==0xffffffffu)IOSleep(5);mzwWinW(0x1e081b0,0x111u);v=mzwWinR(0x1e081b0);}   /* PCIE_PCIE_PARF_LTSSM */
  v=mzwWinR(0x1e40304);mzwWinW(0x1e40304,v|0x10u);(void)mzwWinR(0x1e40304);IOSleep(5);    /* GCC_GCC_PCIE_HOT_RST (WCN7850) */
  mzwWinW(0x1e08228,0xffffffffu);                                   /* PCIE_PCIE_INT_ALL_CLEAR */
  v=mzwWinR(0x1f8031c);mzwWinW(0x1f8031c,v&~4u);                    /* WLAON_QFPROM_PWR_CTRL_REG: VDD4BLOW off */
 }
 mzwWr(B,bhie+0x3c,0);mzwWr(B,bhie+0x44,0);mzwWr(B,bhie+0x70,0);mzwWr(B,bhie+0x78,0);   /* ath12k_mhi_clear_vector */
 (void)mzwWinR(0x1f80500);(void)mzwWinR(0x1f80504);IOSleep(10);mzwWinW(0x1f80504,0);IOSleep(10);(void)mzwWinR(0x1f8060c);  /* clear_dbg_registers */
 const uint32_t g=mzwRd(B,0x3008);
 mzwWr(B,0x3008,g|1u);IOSleep(10);                                 /* PCIE_SOC_GLOBAL_RESET */
 if(!mzwLinkWait(2000)){mzwSay("R: PCIe link down during the SOC global reset");return false;}
 mzwWr(B,0x3008,g&~1u);IOSleep(10);
 if(!mzwLinkWait(2000)){mzwSay("R: PCIe link down after the SOC global reset");return false;}
 const uint32_t g2=mzwRd(B,0x3008);
 const uint32_t ms=mzwRd(B,0x48);mzwWr(B,0x38,2u);IOSleep(10);       /* ath12k_mhi_set_mhictrl_reset */
 mzwSay("R: sw_reset(%s): global reset %x -> %x, MHI status was %x, now %x, env %s",powerOn?"power on":"power off",g,g2,ms,mzwRd(B,0x48),mzwEe(mzwRd(B,gMzwBhi+0x28)));
 return true;
}
static bool mzwChipReset(void){
 if(!gMzwBar || !mzwLinkUp()){mzwSay("R: PCIe link is down: the phone must be rebooted");return false;}
 volatile uint32_t *B=gMzwBar;
 mzwSay("R: before: MHI status %x, env %s, Q6 cookie %x, warm entry %x",mzwRd(B,0x48),mzwEe(mzwRd(B,gMzwBhi+0x28)),mzwWinR(0x1f80500),mzwWinR(0x1f80504));
 mzwWr(B,0x3004,1);IOSleep(5);                                      /* ath12k_pci_force_wake */
 if(!mzwSwReset(false))return false;                                /* power down */
 if(!mzwSwReset(true))return false;                                 /* power up */
 /* the endpoint's configuration must have survived: BAR0 and memory/bus master enable */
 const uint32_t id=mzwRd(gMzwConf,0),bar=mzwRd(gMzwConf,0x10),cmd=mzwRd(gMzwConf,0x04);
 if((bar&~0xfu)!=(uint32_t)gMzwBarPhys || (cmd&6u)!=6u){
  mzwSay("R: config changed (id %x bar %x cmd %x): BAR0 and command written again",id,bar,cmd);
  mzwWr(gMzwConf,0x10,(uint32_t)gMzwBarPhys|(bar&0xfu));mzwWr(gMzwConf,0x14,0);mzwWr(gMzwConf,0x04,cmd|6u);}
 const uint32_t ee=mzwRd(B,gMzwBhi+0x28);
 mzwSay("R: chip reset done: id %x, MHI status %x, env %s",id,mzwRd(B,0x48),mzwEe(ee));
 return ee==0u;                                                     /* back in PBL: ready for the boot loader again */
}
/* everything on the host side that steps 9-16 build up, back to its start state; the buffers stay */
static void mzwHostReset(void){
 gMzwRxOn=false;
 {volatile uint32_t *z=(volatile uint32_t*)gMhiV;for(uint32_t k=0;k<0x10000/4;k++)z[k]=0;}
 gMhiEvSeen=0;gMhiEeAmss=0;gMhiEvText[0]=0;gMzwCmdWp=gMzwTre20Wp=gMzwTre21Wp=0;gMzwEr1Rd=0;gMzwTx20Done=0;gMzwEr1Other=0;
 gQrtrHello=gQrtrServers=gQrtrPackets=gQrtrData=0;gWlfwFound=gQrtrHelloSent=gQrtrNeedHello=false;gQrtrResume=false;gQrtrResumes=0;gQrtrNode=7;gQrtrWlfwPort=1;
 for(auto &q:gQmiQ)q.used=false;gQmiDropped=gQmiPurged=0;gQmiPurgedIds[0]=0;gWlfwMemSegs=0;gWlfwMemBytes=0;
 if(gCeV){volatile uint32_t *z=(volatile uint32_t*)gCeV;for(uint32_t k=0;k<CE_BYTES/4;k++)z[k]=0;}
 gCe0.idx=0;gCe3.idx=0;gCe4.idx=0;gHttVersionReady=false;gHttVersion=0;gCe7On=false;gHtcDiagResp=false;gHtcDiagStatus=0;gHtcDiagEp=0xff;gDiagMsgs=0;
 gHtcCredits=gHtcCreditSize=gHtcMaxEp=0;gHtcWmiEp=0xff;gHtcWmiMax=0;gHtcReady=gHtcConnResp=gHtcHttResp=false;gHtcConnStatus=gHtcHttStatus=0;gHtcHttEp=0xff;
 gCeRxCount[0]=gCeRxCount[1]=gCeRxCount[2]=0;gWmiEvents=0;
 gWmiSvcReady=gWmiSvcExt=gWmiSvcExt2=gWmiReady=gScanDone=gScanStarted=gVdevStarted=gPeerAssocConf=false;
 gWmiSent=gWmiNoCredit=gWmiViaCe0=0;gWmiRfChains=2;gWmiMemReqs=0;gWmiReadyStatus=0;for(auto &u:gWmiUnknown)u=0;
 __asm__ volatile("dsb sy":::"memory");
}
static bool mzwSteps9(void (*redraw)(void));
/* D153: MSI on as UniXNU-sheng WifiProbe does during the firmware load: the endpoint raises its completions as MSI writes; they land
 * in a sink page in our DMA memory (polled, no interrupt is attached). 16 vectors, as sheng. */
static uint64_t gMsiSinkP;static uint8_t *gMsiSinkV;
static void mzwMsiOn(void){
 const uint32_t msi=mzwCap(gMzwConf,0x05);if(!msi){mzwSay("  MSI: no capability");return;}
 if(!gMsiSinkV && !mzwDmaAlloc(4096,4096,&gMsiSinkP,&gMsiSinkV)){mzwSay("  MSI: no sink page");return;}
 const uint32_t ctl=mzwRd(gMzwConf,msi);const unsigned mmc=(ctl>>17)&7u,mme=mmc<4?mmc:4;const bool is64=((ctl>>23)&1u)!=0;
 mzwWr(gMzwConf,msi+4,(uint32_t)gMsiSinkP);
 if(is64){mzwWr(gMzwConf,msi+8,(uint32_t)(gMsiSinkP>>32));mzwWr(gMzwConf,msi+12,0);}else mzwWr(gMzwConf,msi+8,0);
 mzwWr(gMzwConf,msi,(ctl&~(7u<<20))|(mme<<20)|(1u<<16));
 mzwSay("  MSI on: %u vectors, sink at I/O %llx (polled), control %x",1u<<mme,(unsigned long long)gMsiSinkP,mzwRd(gMzwConf,msi)>>16);
}
static void mzwMsiReport(const char *when){
 if(!gMsiSinkV)return;unsigned nz=0;uint32_t first=0;
 for(unsigned i=0;i<1024;i++){const uint32_t w=mzwGet32(gMsiSinkV+4*i);if(w){if(!nz)first=w;++nz;}}
 mzwSay("  MSI sink %s: %u words written (first %x)",when,nz,first);
}
#include "MeizuAth12k.inc"
#include "MeizuBt.inc"   /* D243 */
static void meizuWifiRetry(void (*redraw)(void)){
 gWifiState=1;gWifiLines=0;gMzwRedraw=redraw;++gWifiRuns;
 mzwSay("WI-FI RUN %u IN THIS BOOT (variant %u): chip reset as ath12k, then from step 9",gWifiRuns+1,gWifiVariant);
 bool ok=mzwChipReset();
 if(ok){mzwHostReset();ok=mzwSteps9(redraw);}
 mzwSay(ok?"DONE: associated with \"test\" (data path and IP address are the next step)":"STOPPED at the step above");
 gWifiState=ok?2:3;redraw();
}
static bool mzwSteps9(void (*redraw)(void)){
 bool ok=true;
 if(gWifiVariant&512u)mzwMsiOn();                                  /* D153 */
 if(ok){mzwSay("9 BHI ... (firmware boot loader to the chip)");redraw();--gWifiLines;ok=mzwStepBhi();mzwSmmuCheck();redraw();}
 if(ok){mzwSay("10 MHI ... (ready, contexts, M0)");redraw();--gWifiLines;ok=mzwStepMhiReady();mzwSmmuCheck();redraw();}
 if(ok){mzwSay("11 BHIe ... (loading the full firmware, a few seconds)");redraw();--gWifiLines;ok=mzwStepBhie();mzwSmmuCheck();redraw();}
 if(ok){mzwSay("12 FIRMWARE ... (waiting for the Wi-Fi firmware to run)");redraw();--gWifiLines;ok=mzwStepAmss();mzwSmmuCheck();redraw();}
 if(ok){mzwSay("13 QRTR ... (channels 20/21, firmware services)");redraw();--gWifiLines;ok=mzwStepQrtr();mzwSmmuCheck();redraw();}
 if(ok)mzwRddmPrepare();                                          /* D150 */
 if(ok){mzwCompact();mzwSay("14 QMI ... (memory, board data, M3)");redraw();--gWifiLines;ok=mzwStepQmi();mzwSmmuCheck();redraw();}
 if(ok){mzwSay("15 CE/HTC ... (copy engines, host-target link)");redraw();--gWifiLines;ok=mzwStepHtc();mzwSmmuCheck();redraw();}
 if(ok){mzwSay("16 WMI ... (service ready, init)");redraw();--gWifiLines;ok=mzwStepWmi();mzwSmmuCheck();redraw();}
 if(ok){ok=mzwStepHwMode();redraw();}
 if(ok){ok=mzwStepHtt();mzwSmmuCheck();redraw();}
 if(ok && (gWifiVariant&65536u)){ok=mzwRxSetup();mzwSmmuCheck();redraw();}
 if(ok){mzwSay("17 SCAN ... (2.4 GHz)");redraw();--gWifiLines;ok=mzwStepScan();mzwSmmuCheck();redraw();}
 if(!ok && gMzwRxOn){
  mzwRxReport();mzwSmmuCheck();
  const uint32_t ee=mzwRd(gMzwBar,gMzwBhi+0x28);
  IOLog("WIFI: RXDMA failure: MHI status %x execution environment %u (%s), WMI credits %u\n",mzwRd(gMzwBar,0x48),ee,mzwEe(ee),gHtcCredits);
  if(ee==3u)mzwRddmCollect();
 }
 if(ok){mzwSay("18 CONNECT ... (open network \"test\")");redraw();--gWifiLines;ok=mzwStepConnect();mzwSmmuCheck();redraw();}
 return ok;
}
/* run everything once, redrawing after each step */
static void meizuWifiRunAll(void (*redraw)(void)){
 if(gWifiState)return;
 gWifiState=1;gWifiLines=0;gMzwRedraw=redraw;
 mzwSay("WI-FI BRING-UP (run 1 in this boot; \"wifi\" again resets the chip and runs from step 9)");
 mzwPmicDiag();
 redraw();
 mzwWaitReady();
 bool ok=true;
 if(ok){mzwSay("1 POWER ...");redraw();--gWifiLines;ok=mzwStepPower();mzwSmmuCheck();redraw();}
 if(ok){mzwSay("2 CLOCKS ...");redraw();--gWifiLines;ok=mzwStepClocks();mzwSmmuCheck();redraw();}
 if(ok){mzwSay("3 PHY ...");redraw();--gWifiLines;ok=mzwStepPhy();mzwSmmuCheck();redraw();}
 if(ok){mzwSay("4 LINK ...");redraw();--gWifiLines;ok=mzwStepLink();mzwSmmuCheck();redraw();}
 if(ok){mzwSay("5 ID ...");redraw();--gWifiLines;ok=mzwStepId();mzwSmmuCheck();redraw();}
 if(ok){mzwSay("6 BAR ...");redraw();--gWifiLines;ok=mzwStepBar();mzwSmmuCheck();redraw();}
 if(ok){mzwSay("7 MHI ...");redraw();--gWifiLines;ok=mzwStepMhi();mzwSmmuCheck();redraw();}
 if(ok && (gWifiVariant&256u)){gMzwImage="raw:ath12k/amss.bin";uint64_t fz=0;const int fe=mzwFwStat(gMzwImage,&fz);   /* D153 */
  mzwSay("  firmware: rawdump ath12k/amss.bin (WLAN.HMT.1.1.c7-00108), %lluKB, %s",(unsigned long long)(fz>>10),fe?"NOT READABLE":"found");if(fe)ok=false;}
 if(ok){mzwSay("8 SMMU ...");redraw();--gWifiLines;ok=mzwStepSmmu();mzwSmmuCheck();redraw();}
 if(ok)gMzwBaseUp=true;                                           /* D151: steps 1-8 stay for later runs */
 if(ok && (gWifiVariant&131072u)){   /* D186: variant ath12k: the Ath12kWifi module takes over from here */
  mzwSay("9 ATH12K MODULE ... (own chip power-up, MHI, QRTR/QMI, WMI, scan)");redraw();
  ok=mzwAth12kStart();mzwSay(ok?"DONE: module started; see the WIFI-MOD lines of the serial log":"STOPPED at the step above");
  gWifiState=ok?2:3;redraw();return;
 }
 if(ok && !(gWifiVariant&8192u)){mzwSay("8b SW RESET ... (as ath12k_pci_power_up: LTSSM, QFPROM VDD4BLOW off, global reset)");redraw();--gWifiLines;
  ok=mzwSwReset(true);mzwSmmuCheck();redraw();}                    /* D170, variant nosw leaves it out */
 if(ok)ok=mzwSteps9(redraw);
 mzwSay(ok?"DONE: associated with \"test\" (data path and IP address are the next step)":"STOPPED at the step above");
 gWifiState=ok?2:3;redraw();
}
static unsigned meizuWifiText(char *out,unsigned cap){
 unsigned n=0;
 for(unsigned i=0;i<gWifiLines && n+2<cap;i++){const int w=snprintf(out+n,cap-n,"%s\n",gWifiLine[i]);if(w<0)break;n+=(unsigned)w<cap-n?(unsigned)w:cap-n-1;}
 if(!gWifiLines)n=(unsigned)snprintf(out,cap,"WI-FI: opening this page runs the bring-up once.\n");
 return n;
}

/* D151: serial "wifi set name=value ..." (decimal or 0x hex), "wifi set" lists the names, "wifi clear" drops every override */
static bool mzwNum(const char *t,uint32_t *v){uint32_t x=0;unsigned n=0;
 if(t[0]=='0' && (t[1]=='x'||t[1]=='X')){t+=2;for(;*t && *t!=' ';t++,n++){const char c=*t;const int d=c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:c>='A'&&c<='F'?c-'A'+10:-1;if(d<0)return false;x=x*16+(uint32_t)d;}}
 else for(;*t && *t!=' ';t++,n++){if(*t<'0'||*t>'9')return false;x=x*10+(uint32_t)(*t-'0');}
 *v=x;return n>0;}
extern "C" void meizu_wifi_set(const char *args){
 while(*args==' ')++args;
 if(!strncmp(args,"clear",5)){for(unsigned i=0;i<RC_COUNT;i++)gRcSetOn[i]=false;IOLog("WIFI: INIT overrides cleared\n");return;}
 if(strncmp(args,"set",3)){IOLog("WIFI: usage: wifi set name=value ... | wifi clear\n");return;}
 args+=3;bool any=false;
 while(*args){while(*args==' ')++args;if(!*args)break;
  const char *eq=args;while(*eq && *eq!='=' && *eq!=' ')++eq;
  if(*eq!='='){IOLog("WIFI: set: '%.*s' needs =value\n",(int)(eq-args),args);while(*args && *args!=' ')++args;continue;}
  unsigned idx=0;for(unsigned i=1;i<RC_COUNT;i++)if(strlen(kRcName[i])==(size_t)(eq-args) && !strncmp(kRcName[i],args,(size_t)(eq-args)))idx=i;
  uint32_t v=0;const bool ok=mzwNum(eq+1,&v);
  if(!idx)IOLog("WIFI: set: unknown field '%.*s'\n",(int)(eq-args),args);
  else if(!ok)IOLog("WIFI: set: bad value for %s\n",kRcName[idx]);
  else{gRcSetOn[idx]=true;gRcSetVal[idx]=v;any=true;}
  while(*args && *args!=' ')++args;}
 char l[600];unsigned u=0;l[0]=0;
 for(unsigned i=1;i<RC_COUNT;i++)if(gRcSetOn[i]){const int w=snprintf(l+u,sizeof l-u,"%s%s=%u",u?" ":"",kRcName[i],gRcSetVal[i]);if(w>0 && (unsigned)w<sizeof l-u)u+=(unsigned)w;}
 IOLog("WIFI: INIT overrides now: %s\n",u?l:"(none)");
 if(!any && !u){u=0;l[0]=0;for(unsigned i=1;i<RC_COUNT && u+40<sizeof l;i++){const int w=snprintf(l+u,sizeof l-u,"%s%s",u?" ":"",kRcName[i]);if(w>0)u+=(unsigned)w;}
  IOLog("WIFI: fields: %s\n",l);}
}
