extern "C" unsigned meizu21_screen_off(void); /* D442 */
/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Meizu M2461 keys from saved FDT: PMK8550 SID0 PON(0x13),
 * PM8550 SID1 GPIO6 (0x8d). Independent implementation of the documented
 * Qualcomm arbiter v7 observer-read wire format, described by upstream Linux
 * spmi-pmic-arb.c, pm8941-pwrkey.c and pinctrl-spmi-gpio.c.
 * No PMIC reset policy, peripheral write command or IRQ routing changes.
 */
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/thread.h>
#include <kern/sched_prim.h>
extern "C" void sweet_hid_key(int,int);
extern "C" void meizu_display_diagnostics(void);
extern "C" int meizu_display_diag_active(void);
extern "C" void meizu_display_diag_turn(int);extern "C" void meizu_display_diag_power(void);
extern "C" void meizu21_haptic_play(unsigned);
namespace MeizuKeys {
static IOMemoryMap *coreMap,*configMap,*observerMap;
static uintptr_t core,config,observer;
static unsigned count,once;
static int ponApid=-1,gpioApid=-1;
static uint32_t read(uintptr_t base,unsigned off){uint32_t v=*(volatile uint32_t*)(base+off);__asm__ volatile("dmb oshld":::"memory");return v;}
static uintptr_t map(uint64_t pa,unsigned size,IOMemoryMap **out){
 IODeviceMemory *d=IODeviceMemory::withRange(pa,size);
 *out=d?d->map(kIOMapAnywhere|kIOMapInhibitCache):nullptr;if(d)d->release();
 return *out?(*out)->getVirtualAddress():0;
}
static int find(unsigned ppid){
 int found=-1;
 for(unsigned i=0;i<count;i++){
  uint32_t row=read(core,0x2000+4*i);
  if(row && ((row>>8)&0xfff)==ppid){
   if(found<0 || (read(config,4*i)&7)==0)found=(int)i;
  }
 }
 return found;
}
static volatile uint32_t spmiBusy;   /* D171: serializes every read through the observer channel */
static bool byteRaw(int apid,unsigned reg,uint8_t *value);
static bool byte(int apid,unsigned reg,uint8_t *value){
 while(__atomic_exchange_n(&spmiBusy,1u,__ATOMIC_ACQUIRE))IODelay(2);
 const bool ok=byteRaw(apid,reg,value);
 __atomic_store_n(&spmiBusy,0u,__ATOMIC_RELEASE);
 return ok;
}
static bool byteRaw(int apid,unsigned reg,uint8_t *value){
 if(apid<0 || (unsigned)apid>=count || !value)return false;
 unsigned offset=(unsigned)apid*0x20; /* AP execution environment 0. */
 uint32_t command=(1u<<27)|((reg&255)<<4); /* EXT_READL, one byte. */
 *(volatile uint32_t*)(observer+offset)=command;__asm__ volatile("dsb sy":::"memory");
 for(unsigned n=0;n<1000;n++){
  uint32_t status=read(observer,offset+8);
  if(status&1){if(status&14)return false;*value=(uint8_t)read(observer,offset+0x18);return true;}
  IODelay(1);
 }
 return false;
}
static bool sample(unsigned *bits){
 uint8_t pon,gpio;
 if(!byte(ponApid,0x10,&pon) || !byte(gpioApid,0x10,&gpio))return false;
 *bits=((pon&0x80)?1u:0u)|((gpio&1)?0u:2u)|((pon&0x40)?4u:0u);return true;
}
static void worker(void*,wait_result_t){
 core=map(0xc400000,0x3000,&coreMap);
 config=map(0xc42d000,0x4000,&configMap);
 observer=map(0xc440000,0x80000,&observerMap);
 if(!core || !config || !observer){IOLog("MEIZU KEYS: SPMI mapping failed\n");goto done;}
 {
  unsigned version=read(core,0);count=read(core,4)&0x7ff;
  if(version<0x70000000u || version>=0x80000000u || !count || count>1024){IOLog("MEIZU KEYS: unsupported arbiter version=%x APIDs=%u\n",version,count);goto done;}
  ponApid=find(0x013);gpioApid=find(0x18d);
  uint8_t subtype=0,type=0,enable=0;
  if(!byte(ponApid,5,&subtype) || subtype!=9 || !byte(gpioApid,4,&type) || type!=0x10 || !byte(gpioApid,0x46,&enable) || !(enable&0x80)){
   IOLog("MEIZU KEYS: inherited PON/GPIO not ready APIDs=%d/%d subtype=%x type=%x enable=%x\n",ponApid,gpioApid,subtype,type,enable);goto done;
  }
  unsigned stable=0,candidate=0,pending=0;
  if(!sample(&stable))goto done;candidate=stable;
  int diagnostic=0;PE_parse_boot_argn("meizu_hardware_diag",&diagnostic,sizeof(diagnostic));
  if(diagnostic){uint8_t mode=0,vin=0,pull=0,rt=0,pon=0;
   (void)byte(gpioApid,0x40,&mode);(void)byte(gpioApid,0x41,&vin);(void)byte(gpioApid,0x42,&pull);(void)byte(gpioApid,0x10,&rt);(void)byte(ponApid,0x10,&pon);
   IOLog("MEIZU KEY CONFIG: GPIO6 mode=%x VIN=%x pull=%x RT=%x PON=%x initial=%x\n",mode,vin,pull,rt,pon,stable);
  }
  IOLog("MEIZU KEYS: physical power/volume observer ready APIDs=%d/%d initial=%x; 20ms debounce\n",ponApid,gpioApid,stable);
  unsigned chordTicks=0,swallow=0,held=0,chord=0,failed=0;
  for(;;){
   IOSleep(meizu21_screen_off()?30:10);unsigned current;
   if(!sample(&current)){
    bool again=false;
    for(unsigned t=0;t<8 && !again;t++){IODelay(500);again=sample(&current);}   /* D171: a collision with another SPMI user is not fatal */
    if(!again){
     if(!failed){failed=1;IOLog("MEIZU KEYS: observer read failed repeatedly; releasing held keys, polling continues\n");
      for(unsigned k=0;k<3;k++)if(stable&(1u<<k))sweet_hid_key(k,0);
      stable=candidate=0;pending=0;held=0;chord=0;swallow=0;chordTicks=0;}
     IOSleep(50);continue;}
    if(failed){failed=0;stable=candidate=current;pending=0;IOLog("MEIZU KEYS: observer read recovered\n");}
   }
   if((current&6u)==6u){
    if(++chordTicks==100){
     meizu_display_diagnostics();
     meizu21_haptic_play(0);
     if(meizu_display_diag_active()){
      /* The system already saw both keys go down: release them there, and drop the physical releases. */
      sweet_hid_key(1,0);sweet_hid_key(2,0);swallow=6u;held=6u;chord=1;
     }else{swallow=current&6u;held=0;chord=0;}
    }
   }else chordTicks=0;
   if(current!=candidate){candidate=current;pending=1;continue;}
   if(pending && ++pending>=2){
    unsigned changed=stable^candidate;
    int diag=0;PE_parse_boot_argn("meizu_hardware_diag",&diag,sizeof(diag));
    if(diag)for(unsigned k=0;k<3;k++)if(changed&(1u<<k))IOLog("MEIZU KEY RAW: %s %s bits=%x\n",k==0?"POWER":k==1?"VOL+":"VOL-",candidate&(1u<<k)?"DOWN":"UP",candidate);
    for(unsigned k=0;k<3;k++)if(changed&(1u<<k)){
     const int down=(candidate>>k)&1;const unsigned bit=1u<<k;
     if(k==0){if(meizu_display_diag_active()){if(down)meizu_display_diag_power();continue;}sweet_hid_key(k,down);continue;}   /* D136: POWER = test step on the diagnostics */
     if(down){
      if(meizu_display_diag_active()){held|=bit;if((held&6u)==6u)chord=1;continue;}
      swallow&=~bit;sweet_hid_key(k,1);continue;
     }
     if(swallow&bit){swallow&=~bit;held&=~bit;if(!(held&6u))chord=0;continue;}
     if(held&bit){
      held&=~bit;
      if(!chord){meizu_display_diag_turn(k==1?1:-1);meizu21_haptic_play(0);}
      if(!(held&6u))chord=0;
      continue;
     }
     sweet_hid_key(k,0);
    }
    stable=candidate;pending=0;
   }
  }
 }
 done:thread_terminate(current_thread());
}
}
/* D124: one byte of any PMIC peripheral (ppid = SID<<8 | peripheral) through the observer channel; read only. */
extern "C" bool meizu21_spmi_read(unsigned ppid,unsigned reg,uint8_t *value){
 namespace M=MeizuKeys;
 if(!M::core){M::core=M::map(0xc400000,0x3000,&M::coreMap);M::config=M::map(0xc42d000,0x4000,&M::configMap);M::observer=M::map(0xc440000,0x80000,&M::observerMap);
  if(M::core){const unsigned v=M::read(M::core,0);const unsigned n=M::read(M::core,4)&0x7ff;if(v<0x70000000u || v>=0x80000000u || !n || n>1024)return false;M::count=n;}}
 if(!M::core || !M::config || !M::observer || !M::count)return false;
 return M::byte(M::find(ppid&0xfffu),reg,value);
}
/* D144: one byte written through the AP's own read/write channel (pmic-arb v7: "chnls" 0xc500000 + 0x1000 * APID, command
 * EXT_WRITEL = op 0, WDATA0 +0x10, STATUS +0x08), only to a peripheral whose ownership table entry names EE 0. Used for the eUSB2
 * repeater (PM8550B 0xfd00) as Linux phy-qcom-eusb2-repeater.c does. Returns 0, or <0: -1 arbiter, -2 no APID, -3 owned by another EE,
 * -4 map, -5 timeout, -16|status denied/failed/dropped. */
extern "C" int meizu21_spmi_owner(unsigned ppid){
 namespace M=MeizuKeys;uint8_t d;if(!meizu21_spmi_read(ppid,0x04,&d) && !M::count)return -1;
 const int a=M::find(ppid&0xfffu);if(a<0)return -2;return (int)(M::read(M::config,4*(unsigned)a)&7u);
}
extern "C" int meizu21_spmi_write(unsigned ppid,unsigned reg,uint8_t value){
 namespace M=MeizuKeys;uint8_t d;if(!meizu21_spmi_read(ppid,0x04,&d) && !M::count)return -1;
 const int a=M::find(ppid&0xfffu);if(a<0)return -2;
 if((M::read(M::config,4*(unsigned)a)&7u)!=0)return -3;
 static IOMemoryMap *cm;static int capid=-1;static uintptr_t cb;
 if(capid!=a){if(cm){cm->release();cm=nullptr;}cb=M::map(0xc500000ULL+0x1000ULL*(unsigned)a,0x1000,&cm);capid=cb?a:-1;}
 if(!cb)return -4;
 *(volatile uint32_t*)(cb+0x10)=value;__asm__ volatile("dsb sy":::"memory");
 *(volatile uint32_t*)(cb+0x00)=((reg&0xffu)<<4);__asm__ volatile("dsb sy":::"memory");
 for(unsigned n=0;n<1000;n++){const uint32_t st=M::read(cb,0x08);if(st&1u)return (st&14u)?-(int)(16u|st):0;IODelay(1);}
 return -5;
}
extern "C" void meizu_keys_start(void){
 int enabled=0;PE_parse_boot_argn("meizu_keys",&enabled,sizeof(enabled));
 if(enabled!=1 || __atomic_exchange_n(&MeizuKeys::once,1u,__ATOMIC_ACQ_REL))return;
 thread_t thread;if(kernel_thread_start(MeizuKeys::worker,nullptr,&thread)==KERN_SUCCESS)thread_deallocate(thread);
}
