// SPDX-License-Identifier: BSD-2-Clause-Patent
// A read-only native firmware qualification before any PAS call. The same
// FAT and MDT reader will feed ADSP startup; this mode does not start it.
#include "battery/Meizu21Firmware.h"
#include "battery/QcomMdt.h"
extern "C" int meizu21_adsp_preflight(void);
extern "C" int meizu21_fw_stat(const char *path,uint64_t *size);
/* Wi-Fi bring-up, stage 0 (reads only): the kiwi (WCN7850) firmware files on modem_a, the PCIe0 power domains in the clock controller, and the
 * WLAN_EN pin (GPIO16, qcom,cnss pins in this phone's device tree). Nothing is powered, written or started. */
static struct {unsigned done;int err[6];uint64_t size[6];uint32_t gdsc0,gdscPhy,gpioCfg,gpioIo;} gMeizu21Wifi;
static struct {uint32_t gdsc,mclk,phy,id,gctl,dctl,dsts,u2,u3,mapped;} gMeizu21Usb;
static const char *const gMeizu21WifiFiles[6]={"image/kiwi/amss.bin","image/kiwi/amss20.bin","image/kiwi/Data.msc","image/kiwi/Data20.msc","image/kiwi/bdwlan.e01","image/kiwi/bdwlan.e07"};
static void meizu21WifiSurvey(void) {
  for(unsigned i=0;i<6;i++){uint64_t size=0;gMeizu21Wifi.err[i]=meizu21_fw_stat(gMeizu21WifiFiles[i],&size);gMeizu21Wifi.size[i]=size;}
  IODeviceMemory *gcc=IODeviceMemory::withRange(0x100000ULL,0x200000);
  IOMemoryMap *gm=gcc?gcc->map(kIOMapAnywhere|kIOMapInhibitCache):nullptr;if(gcc)gcc->release();
  if(gm){volatile uint32_t *b=reinterpret_cast<volatile uint32_t*>(gm->getVirtualAddress());gMeizu21Wifi.gdsc0=b[0x6b004/4];gMeizu21Wifi.gdscPhy=b[0x6c000/4];
   gMeizu21Usb.gdsc=b[0x39004/4];gMeizu21Usb.mclk=b[0x39018/4];gMeizu21Usb.phy=b[0x50018/4];gm->release();}
  /* USB stage 0 (reads only): the DWC3 core at 0xa600000 is read only when its power domain is on and its master clock runs (a read of a gated block hangs the bus). */
  if((gMeizu21Usb.gdsc&0x80000000u) && !(gMeizu21Usb.mclk&0x80000000u)){
   IODeviceMemory *ud=IODeviceMemory::withRange(0xa600000ULL,0x10000);IOMemoryMap *um=ud?ud->map(kIOMapAnywhere|kIOMapInhibitCache):nullptr;if(ud)ud->release();
   if(um){volatile uint32_t *b=reinterpret_cast<volatile uint32_t*>(um->getVirtualAddress());gMeizu21Usb.id=b[0xc120/4];gMeizu21Usb.gctl=b[0xc110/4];gMeizu21Usb.dctl=b[0xc704/4];gMeizu21Usb.dsts=b[0xc70c/4];gMeizu21Usb.u2=b[0xc200/4];gMeizu21Usb.u3=b[0xc2c0/4];gMeizu21Usb.mapped=1;um->release();}
  }
  IODeviceMemory *tl=IODeviceMemory::withRange(0xf110000ULL,0x1000);
  IOMemoryMap *tm=tl?tl->map(kIOMapAnywhere|kIOMapInhibitCache):nullptr;if(tl)tl->release();
  if(tm){volatile uint32_t *b=reinterpret_cast<volatile uint32_t*>(tm->getVirtualAddress());gMeizu21Wifi.gpioCfg=b[0];gMeizu21Wifi.gpioIo=b[1];tm->release();}
  __atomic_store_n(&gMeizu21Wifi.done,1u,__ATOMIC_RELEASE);
  IOLog("MEIZU21 WIFI SURVEY: amss=%llu(%d) amss20=%llu(%d) Data=%llu(%d) Data20=%llu(%d) bdwlan.e01=%llu(%d) e07=%llu(%d) gdsc=%x/%x gpio16=%x/%x; reads only\n",
    gMeizu21Wifi.size[0],gMeizu21Wifi.err[0],gMeizu21Wifi.size[1],gMeizu21Wifi.err[1],gMeizu21Wifi.size[2],gMeizu21Wifi.err[2],gMeizu21Wifi.size[3],gMeizu21Wifi.err[3],
    gMeizu21Wifi.size[4],gMeizu21Wifi.err[4],gMeizu21Wifi.size[5],gMeizu21Wifi.err[5],gMeizu21Wifi.gdsc0,gMeizu21Wifi.gdscPhy,gMeizu21Wifi.gpioCfg,gMeizu21Wifi.gpioIo);
}
extern "C" unsigned meizu21_wifi_row(char *out,unsigned capacity) {
  if(!out || !capacity)return 0;
  int n;
  if(!__atomic_load_n(&gMeizu21Wifi.done,__ATOMIC_ACQUIRE))n=snprintf(out,capacity,"USB survey not run\n");
  else if(gMeizu21Usb.mapped)n=snprintf(out,capacity,"USB gdsc=%x mclk=%x phy=%x dwc3 id=%x gctl=%x dctl=%x dsts=%x u2=%x u3=%x\n",gMeizu21Usb.gdsc,gMeizu21Usb.mclk,gMeizu21Usb.phy,gMeizu21Usb.id,gMeizu21Usb.gctl,gMeizu21Usb.dctl,gMeizu21Usb.dsts,gMeizu21Usb.u2,gMeizu21Usb.u3);
  else n=snprintf(out,capacity,"USB gdsc=%x mclk=%x phy=%x dwc3 not read (power domain or clock off)\n",gMeizu21Usb.gdsc,gMeizu21Usb.mclk,gMeizu21Usb.phy);
  if(n<0)return 0;return (unsigned)n<capacity?(unsigned)n:capacity-1;
}
extern "C" void meizu21_adsp_run(void);
static char gMeizu21FwProbe[4][384];
static unsigned gMeizu21FwProbeBytes[4],gMeizu21FwProbePhases;
static void meizu21FwNote(const char *phase,int error,uint64_t dtbSize,uint64_t adspSize,
                       const char *dtbSha,const char *adspSha) {
    unsigned i=__atomic_load_n(&gMeizu21FwProbePhases,__ATOMIC_RELAXED);if(i>=4)return;
    unsigned storage=0;uint32_t result=0,sense=0;meizu21_modem_status(&storage,&result,&sense);
    int n=snprintf(gMeizu21FwProbe[i],sizeof(gMeizu21FwProbe[i]),
        "MEIZU21 BATTERY FIRMWARE: phase=%s error=%d storage=%u/%x/%x source=modem_a dtb-bytes=%llu adsp-bytes=%llu "
        "dtb-sha=%s adsp-sha=%s; read-only, no PAS or carveout writes\n",
        phase,error,storage,result,sense,dtbSize,adspSize,dtbSha,adspSha);
    gMeizu21FwProbeBytes[i]=n<=0?0:(unsigned)n<sizeof(gMeizu21FwProbe[i])?(unsigned)n:sizeof(gMeizu21FwProbe[i])-1;
    __atomic_store_n(&gMeizu21FwProbePhases,i+1,__ATOMIC_RELEASE);
    IOLog("%s",gMeizu21FwProbe[i]);
    meizu21_ufs_checkpoint("battery native firmware qualification",0);
}
static int meizu21FwRead(void *file,uint64_t offset,void *to,size_t bytes) {
    return meizu21_fw_read(file,offset,to,bytes);
}
static int meizu21FwCheck(const char *name,uint64_t base,uint64_t region,uint64_t *bytes,char digest[65]) {
    void *file=nullptr;int error=meizu21_fw_open(name,&file,bytes);if(error)return error;
    QcomMdtImage *mdt=static_cast<QcomMdtImage *>(IOMalloc(sizeof(QcomMdtImage)));
    constexpr size_t chunk=32768;
    uint8_t *buffer=static_cast<uint8_t *>(IOMalloc(chunk));
    if(!mdt || !buffer)error=ENOMEM;
    if(!error && (*bytes>128*1024*1024 || !*bytes))error=EFBIG;
    if(!error)error=qcom_mdt_parse(mdt,*bytes,meizu21FwRead,file);
    for(unsigned i=0;!error && i<mdt->count;i++) {
        uint64_t offset=0;
        if(mdt->segment[i].load)error=qcom_mdt_place(mdt,i,base,region,&offset);
    }
    if(!error && qcom_mdt_span(mdt)>region)error=EFBIG;
    SHA256_CTX hash;SHA256_Init(&hash);
    for(uint64_t at=0;!error && at<*bytes;) {
        size_t n=*bytes-at<chunk?(size_t)(*bytes-at):chunk;
        error=meizu21_fw_read(file,at,buffer,n);
        if(error)break;
        SHA256_Update(&hash,buffer,n);at+=n;
    }
    uint8_t raw[32];SHA256_Final(raw,&hash);
    if(!error) {
        static const char hex[]="0123456789abcdef";
        for(unsigned i=0;i<32;i++){digest[2*i]=hex[raw[i]>>4];digest[2*i+1]=hex[raw[i]&15];}
        digest[64]=0;
    }
    if(buffer)IOFree(buffer,chunk);
    if(mdt)IOFree(mdt,sizeof(QcomMdtImage));
    meizu21_fw_close(file);return error;
}
static void meizu21FwProbeThread(void *,wait_result_t) {
    uint64_t dtbSize=0,adspSize=0;char dtbSha[65]="unread",adspSha[65]="unread";
    meizu21FwNote("before-read",0,dtbSize,adspSize,dtbSha,adspSha);
    int error=meizu21FwCheck("adsp_dtb",0x9de80000,0x80000,&dtbSize,dtbSha);
    meizu21FwNote("dtb-read",error,dtbSize,adspSize,dtbSha,adspSha);
    if(!error)error=meizu21FwCheck("adsp",0x9df00000,0x4080000,&adspSize,adspSha);
    meizu21FwNote(error?"failed":"complete",error,dtbSize,adspSize,dtbSha,adspSha);
    meizu21WifiSurvey();
    unsigned mode=0;PE_parse_boot_argn("meizu21_battery_probe",&mode,sizeof(mode));
    if(!error && mode>=3 && meizu21_adsp_preflight() && mode==4)meizu21_adsp_run();
    thread_terminate(current_thread());
}
static void meizu21FwProbeStart(void) {
    unsigned mode=0;
    if(!PE_parse_boot_argn("meizu21_battery_probe",&mode,sizeof(mode)) || (mode<2 || mode>4))return;
    thread_t thread=THREAD_NULL;
    kern_return_t status=kernel_thread_start(meizu21FwProbeThread,nullptr,&thread);
    if(status==KERN_SUCCESS)thread_deallocate(thread);
    else meizu21FwNote("thread-failed",status,0,0,"unread","unread");
}
static unsigned meizu21FwProbeSnapshot(char *out,unsigned capacity) {
    if(!out || !capacity)return 0;
    unsigned n=__atomic_load_n(&gMeizu21FwProbePhases,__ATOMIC_ACQUIRE);
    if(!n){out[0]=0;return 0;}
    unsigned bytes=gMeizu21FwProbeBytes[n-1];if(bytes>=capacity)bytes=capacity-1;
    memcpy(out,gMeizu21FwProbe[n-1],bytes);out[bytes]=0;return bytes;
}
