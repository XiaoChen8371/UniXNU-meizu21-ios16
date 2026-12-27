/* D186: the Ath12kWifi module (Linux ath12k, MHI, QRTR on XNU, as UniXNU-sheng uses it) on this board. The module does its own chip
 * power-up, MHI boot, QRTR/QMI, WMI and data path; the board gives it what steps 1-8 already set up: power, clocks, the PCIe link, BAR0, the
 * configuration space, the endpoint's SMMU stream and DMA memory, plus firmware files, a clock and a log. Serial variant "ath12k"
 * (the module replaces steps 8b..18). Board side derived from UniXNU-sheng WifiProbe.cpp stage 6 (BSD-2-Clause-Patent) and its nw_abi.h. */
#include "nw_abi.h"
#include "nw_control_endpoint.h"
#include <sys/kern_control.h>
#include <sys/kpi_mbuf.h>
extern "C" void _disable_preemption(void);
extern "C" void _enable_preemption(void);

/* DMA memory: 16 MiB blocks (physically contiguous, mapped into the endpoint's I/O window); inside a block a first-fit allocator hands out
 * pieces aligned to their size rounded up to a power of two, as the module and the boot loader require. */
struct MzaChunk{uint8_t *va;uint64_t iova;uint32_t bytes;struct Blk{uint32_t off,size;bool used;}*blk;unsigned count;IOBufferMemoryDescriptor *md;};
static const unsigned kMzaMaxChunks=40,kMzaBlocks=4096;static const uint32_t kMzaChunkBytes=8u<<20;
static uint32_t mzaChunkSize(unsigned i){return i<3?16u<<20:8u<<20;}   /* the first three hold the firmware segments larger than 8 MiB */
static MzaChunk gMza[kMzaMaxChunks];static unsigned gMzaN;static size_t gMzaUsed,gMzaPeak;static unsigned gMzaFailures;
static uint8_t *gMzaSinkVa;static uint64_t gMzaSinkIova;
static void mzaLog(int level,const char *line);
static bool mzaArenaInit(void){
 if(gMzaN)return true;
 /* physically contiguous blocks get harder to find as the system runs: try 16 MiB, then 8, 4 and 2 MiB; at least 48 MiB are needed */
 static const uint32_t sizes[]={16u<<20,8u<<20,4u<<20,2u<<20};unsigned level=0;uint32_t total=0;
 while(gMzaN<kMzaMaxChunks&&total<(128u<<20)){
  MzaChunk &c=gMza[gMzaN];uint64_t iova=0;uint8_t *va=nullptr;IOBufferMemoryDescriptor *m=nullptr;uint32_t cb=0;
  while(level<4){cb=sizes[level];m=mzwDmaAlloc(cb,cb,&iova,&va);if(m)break;++level;}
  if(!m)break;
  c.va=va;c.iova=iova;c.bytes=cb;c.md=m;
  c.blk=static_cast<MzaChunk::Blk*>(IOMallocData(kMzaBlocks*sizeof(MzaChunk::Blk)));if(!c.blk)break;
  c.blk[0]={0,cb,false};c.count=1;++gMzaN;total+=cb;
 }
 if(total<(48u<<20)){mzwSay("ath12k: only %u MiB of DMA memory (%u blocks), need 48",total>>20,gMzaN);return false;}
 /* the first page of block 0 is the MSI sink */
 gMza[0].blk[0]={4096,gMza[0].bytes-4096,false};gMzaSinkVa=gMza[0].va;gMzaSinkIova=gMza[0].iova;
 mzwSay("ath12k: DMA window %u MiB in %u blocks (smallest %u KiB), first at I/O %llx",total>>20,gMzaN,gMza[gMzaN-1].bytes>>10,(unsigned long long)gMza[0].iova);
 return true;
}
static void *mzaAlloc(size_t n,uint64_t *bus){
 n=(n+63)&~(size_t)63;if(n>=4096)n=(n+4095)&~(size_t)4095;
 uint32_t align=64;if(n>=4096){align=4096;while(align<n)align<<=1;}
 for(unsigned ci=0;ci<gMzaN;ci++){
  MzaChunk &c=gMza[ci];
  for(unsigned i=0;i<c.count;i++){
   MzaChunk::Blk &b=c.blk[i];if(b.used)continue;
   const uint32_t start=(b.off+align-1)&~(align-1),pad=start-b.off;
   if(b.size<pad+n)continue;
   const bool tail=b.size>pad+n;const unsigned extra=(pad?1u:0u)+(tail?1u:0u);
   if(c.count+extra>kMzaBlocks)continue;
   const MzaChunk::Blk whole=b;
   memmove(&c.blk[i+extra],&c.blk[i],(c.count-i)*sizeof(MzaChunk::Blk));c.count+=extra;
   unsigned at=i;
   if(pad){c.blk[at]={whole.off,pad,false};++at;}
   c.blk[at]={start,(uint32_t)n,true};
   if(tail)c.blk[at+1]={start+(uint32_t)n,whole.size-pad-(uint32_t)n,false};
   uint8_t *p=c.va+start;gMzaUsed+=n;if(gMzaUsed>gMzaPeak)gMzaPeak=gMzaUsed;
   bzero(p,n);if(bus)*bus=c.iova+start;return p;
  }
 }
 ++gMzaFailures;char l[96];snprintf(l,sizeof l,"dma window full: want %zu used %zu",n,gMzaUsed);mzaLog(3,l);return nullptr;
}
static void mzaFree(void *p){
 if(!p)return;
 for(unsigned ci=0;ci<gMzaN;ci++){
  MzaChunk &c=gMza[ci];if((uint8_t*)p<c.va||(uint8_t*)p>=c.va+c.bytes)continue;
  const uint32_t off=(uint32_t)((uint8_t*)p-c.va);
  for(unsigned i=0;i<c.count;i++){
   if(c.blk[i].off!=off||!c.blk[i].used)continue;
   gMzaUsed-=c.blk[i].size;c.blk[i].used=false;
   if(i+1<c.count&&!c.blk[i+1].used){c.blk[i].size+=c.blk[i+1].size;memmove(&c.blk[i+1],&c.blk[i+2],(c.count-i-2)*sizeof(MzaChunk::Blk));--c.count;}
   if(i>0&&!c.blk[i-1].used){c.blk[i-1].size+=c.blk[i].size;memmove(&c.blk[i],&c.blk[i+1],(c.count-i-1)*sizeof(MzaChunk::Blk));--c.count;}
   return;
  }
  return;
 }
}
static uint64_t mzaNowNs(void){uint64_t ns=0;absolutetime_to_nanoseconds(mach_absolute_time(),&ns);return ns;}
static uint64_t mzaBootNs(void){uint64_t ns=0;absolutetime_to_nanoseconds(mach_continuous_time(),&ns);return ns;}
static uint64_t mzaNowMs(void){return mzaNowNs()/1000000ull;}
static void mzaSleep(unsigned ms){IOSleep(ms);}
static void mzaBusyDelay(unsigned us){IODelay(us);}
static void mzaHalt(void){for(;;)IOSleep(1000);}
static void *mzaHAlloc(size_t n){uint8_t *p=static_cast<uint8_t*>(IOMallocData(n+16));if(!p)return nullptr;*reinterpret_cast<size_t*>(p)=n+16;return p+16;}
static void mzaHFree(void *q){if(!q)return;uint8_t *p=static_cast<uint8_t*>(q)-16;IOFreeData(p,*reinterpret_cast<size_t*>(p));}
static void *mzaDmaAlloc(size_t n,uint64_t *bus){return mzaAlloc(n,bus);}
static void mzaDmaFree(size_t,void *p,uint64_t){mzaFree(p);}
static uint64_t mzaDmaMap(void *p,size_t,int){
 for(unsigned ci=0;ci<gMzaN;ci++){MzaChunk &c=gMza[ci];if((uint8_t*)p>=c.va&&(uint8_t*)p<c.va+c.bytes)return c.iova+((uint8_t*)p-c.va);}
 return 0;
}
static void mzaDmaSync(uint64_t,size_t,int){__asm__ volatile("dsb sy":::"memory");}
static volatile uint32_t gMzaLogDropped;static uint32_t *gMzaLogWindowPtr;
static bool mzaHas(const char *s,const char *w){for(;*s;++s){size_t k=0;while(w[k]&&s[k]==w[k])++k;if(!w[k])return true;}return false;}
static void mzaLog(int level,const char *line){
 if(mzaHas(line,"htc rx completion")||mzaHas(line,"mgmt rx event status")||mzaHas(line,"event mgmt rx"))return;   /* D224: the line-per-beacon chatter (55 lines a second, each one a console write) */
 static uint32_t window;if(window>=1500){__atomic_add_fetch(&gMzaLogDropped,1u,__ATOMIC_RELAXED);return;}   /* per-report-interval cap; the report resets it */
 static uint32_t recent[16];uint32_t h=2166136261u;
 for(const char *c=line;*c;++c)h=(h^static_cast<uint8_t>(*c))*16777619u;h^=(uint32_t)level;
 if(!mzaHas(line,"scan")&&!mzaHas(line,"chan info")&&!mzaHas(line,"mgmt"))for(uint32_t r:recent)if(r==h){__atomic_add_fetch(&gMzaLogDropped,1u,__ATOMIC_RELAXED);return;}
 memmove(&recent[1],&recent[0],sizeof recent-sizeof recent[0]);recent[0]=h;++window;gMzaLogWindowPtr=&window;
 IOLog("WIFI-MOD[%d]: %.150s\n",level,line);
}
extern "C" void native_wifi_logf(int level,const char *fmt,...){char l[160];va_list ap;va_start(ap,fmt);vsnprintf(l,sizeof l,fmt,ap);va_end(ap);mzaLog(level,l);}

/* firmware files by the last path component, from the rawdump partition (ath12k/ directory of the FAT image) */
struct MzaFw{char name[24];uint8_t *data;size_t size;bool tried;};static MzaFw gMzaFw[8];
/* D217: the hardware address the device tree already carries (the one the stock system uses); read once, before this driver publishes its own */
static bool mzaDtMac(uint8_t m[6]){
 static bool done,have;static uint8_t keep[6];
 if(!done){done=true;const IORegistryPlane *dt=IORegistryEntry::getPlane("IODeviceTree");
  uint8_t a[6]={0},b[6]={0};bool ha=false,hb=false;
  if(IORegistryEntry *c=IORegistryEntry::fromPath("/chosen",dt)){if(OSData *d=OSDynamicCast(OSData,c->getProperty("mac-address-wifi0")))if(d->getLength()>=6){memcpy(a,d->getBytesNoCopy(),6);ha=(a[0]|a[1]|a[2]|a[3]|a[4]|a[5])!=0;}c->release();}
  if(IORegistryEntry *w=IORegistryEntry::fromPath("/arm-io/wlan",dt)){if(OSData *d=OSDynamicCast(OSData,w->getProperty("local-mac-address")))if(d->getLength()>=6){memcpy(b,d->getBytesNoCopy(),6);hb=(b[0]|b[1]|b[2]|b[3]|b[4]|b[5])!=0;}w->release();}
  IOLog("WIFI-MOD: D217 device tree mac-address-wifi0 %s%02x:%02x:%02x:%02x:%02x:%02x, local-mac-address %s%02x:%02x:%02x:%02x:%02x:%02x\n",ha?"":"(absent) ",a[0],a[1],a[2],a[3],a[4],a[5],hb?"":"(absent) ",b[0],b[1],b[2],b[3],b[4],b[5]);
  if(ha){memcpy(keep,a,6);have=true;}else if(hb){memcpy(keep,b,6);have=true;}}
 if(have)memcpy(m,keep,6);return have;
}
static bool mzaMac(uint8_t m[6]){
 if(mzaDtMac(m)){static bool said;if(!said){said=true;IOLog("WIFI-MOD: D217 using the device tree address %02x:%02x:%02x:%02x:%02x:%02x\n",m[0],m[1],m[2],m[3],m[4],m[5]);}return true;}
 IORegistryEntry *chosen=IORegistryEntry::fromPath("/chosen",IORegistryEntry::getPlane("IODeviceTree"));
 OSData *id=chosen?OSDynamicCast(OSData,chosen->getProperty("unique-chip-id")):nullptr;uint64_t seed=0;
 if(id&&id->getLength()>=sizeof seed)memcpy(&seed,id->getBytesNoCopy(),sizeof seed);
 if(chosen)chosen->release();if(!seed)return false;
 uint64_t h=0xcbf29ce484222325ull;for(unsigned i=0;i<8;++i)h=(h^((seed>>(8*i))&0xff))*0x100000001b3ull;
 for(unsigned i=0;i<6;++i)m[i]=(uint8_t)(h>>(8*i));m[0]=(uint8_t)((m[0]&0xfe)|0x02);return true;
}
extern "C" void meizu21_raw_diag(void);
static int mzaFwGet(const char *path,const uint8_t **data,size_t *size){
 const char *base=path;for(const char *c=path;*c;++c)if(*c=='/')base=c+1;
 if(!strcmp(base,"wlan_mac.bin")){
  static char text[40];static size_t len;
  if(!len){uint8_t m[6];if(!mzaMac(m))return -1;len=(size_t)snprintf(text,sizeof text,"address=%02x%02x%02x%02x%02x%02x\n",m[0],m[1],m[2],m[3],m[4],m[5]);}
  *data=(const uint8_t*)text;*size=len;return 0;
 }
 MzaFw *slot=nullptr;
 for(auto &f:gMzaFw)if(f.tried&&!strncmp(f.name,base,sizeof f.name)){slot=&f;break;}
 if(!slot)for(auto &f:gMzaFw)if(!f.tried){slot=&f;strlcpy(f.name,base,sizeof f.name);f.tried=true;break;}
 if(!slot)return -1;
 if(!slot->data&&!slot->size){
  char p[64];snprintf(p,sizeof p,"raw:ath12k/%s",base);uint64_t sz=0;
  const int fe=mzwFwStat(p,&sz);
  if(fe||!sz){IOLog("WIFI-MOD: firmware %s not found (stat %d, size %llu)\n",base,fe,(unsigned long long)sz);{static bool diagDone;if(!diagDone && strcmp(base,"firmware-2.bin")){diagDone=true;meizu21_raw_diag();}}slot->size=0;return -1;}
  uint8_t *buf=static_cast<uint8_t*>(IOMallocData((size_t)sz));if(!buf)return -1;
  if(mzwFwRead(p,0,buf,(size_t)sz)){IOFreeData(buf,(size_t)sz);return -1;}
  slot->data=buf;slot->size=(size_t)sz;IOLog("WIFI-MOD: firmware %s %zu bytes\n",base,slot->size);
 }
 if(!slot->data)return -1;*data=slot->data;*size=slot->size;return 0;
}

/* configuration space of the endpoint (32-bit window at gMzwConf); offsets with bit 31 set are inside the PCI Express capability */
static uint32_t gMzaPcieCap,gMzaMsiCap;
static int mzaCfgRead(int off,int size,uint32_t *v){
 uint32_t o=(uint32_t)off;if(o&0x80000000u)o=gMzaPcieCap+(o&0x7fffffffu);
 const uint32_t w=mzwRd(gMzwConf,o&~3u);
 *v=size==4?w:size==2?(w>>((o&2)*8))&0xffffu:(w>>((o&3)*8))&0xffu;return 0;
}
static int mzaCfgWrite(int off,int size,uint32_t v){
 uint32_t o=(uint32_t)off;if(o&0x80000000u)o=gMzaPcieCap+(o&0x7fffffffu);
 if(size==4){mzwWr(gMzwConf,o,v);return 0;}
 const unsigned shift=(size==2?(o&2):(o&3))*8;const uint32_t mask=(size==2?0xffffu:0xffu)<<shift;
 mzwWr(gMzwConf,o&~3u,(mzwRd(gMzwConf,o&~3u)&~mask)|((v<<shift)&mask));return 0;
}
static int mzaMsiTarget(uint32_t *lo,uint32_t *hi,uint32_t *data){*lo=(uint32_t)gMzaSinkIova;*hi=(uint32_t)(gMzaSinkIova>>32);*data=0;return 0;}
static void mzaPoll(void){nw_wifi_irq_mode(0);nw_wifi_poll();}

/* the test: scan, list what the radio hears */
static volatile uint32_t gMzaScanDone,gMzaState;static volatile uint32_t gMzaJoinPending,gMzaJoinAuto;static volatile uint32_t gMzaRejoin,gMzaLeave;static char gMzaJoinSsid[40],gMzaJoinPass[72];static uint32_t gMzaJoinSsidLen,gMzaJoinPassLen;
static void mzaOnScanDone(void){gMzaScanDone=1;}
static void mzaOnConnect(int r){IOLog("WIFI-MOD: connect result %d\n",r);}
static void mzaOnLost(int r){IOLog("WIFI-MOD: link lost %d\n",r);}
static void mzaOnRx(const uint8_t *,size_t){}
static void mzaOnRxFlush(void){}
static void mzaListBss(void){
 const int n=nw_wifi_bss_count();IOLog("WIFI-MOD: scan found %d networks\n",n);
 for(int i=0;i<n&&i<40;i++){struct nw_bss_info b;if(nw_wifi_bss_get(i,&b))continue;char ssid[33];unsigned l=b.ssid_len>32?32:b.ssid_len;memcpy(ssid,b.ssid,l);ssid[l]=0;
  IOLog("WIFI-MOD:   %d: \"%s\" %02x:%02x:%02x:%02x:%02x:%02x %u MHz %d dBm\n",i,ssid,b.bssid[0],b.bssid[1],b.bssid[2],b.bssid[3],b.bssid[4],b.bssid[5],b.freq_mhz,(int)b.signal_dbm);}
}
/* The module'"'"'s control endpoint is where the Wi-Fi daemon (wpa_supplicant) talks to cfg80211: scans are requested there. Until that daemon exists
 * on iOS 16, this board code plays the daemon: it attaches a session, sends INFO and SCAN requests and reads the replies and events. */
static volatile uint32_t gCtlScanDone,gCtlScanStarted,gCtlBssStatus,gCtlBssGot;
static uint32_t gCtlSeq;static uint64_t gCtlGen;   /* the generation every request after INFO must carry (the INFO reply names it) */
static void mzaPrintBss(const struct nw_control_view *v){
 size_t n=0;const uint8_t *bssid=(const uint8_t*)nw_control_get(v,NW_CONTROL_ATTR_BSSID,&n);uint32_t freq=0,sig=0;
 nw_control_get_u32(v,NW_CONTROL_ATTR_FREQUENCY,&freq);nw_control_get_u32(v,NW_CONTROL_ATTR_SIGNAL,&sig);
 size_t iel=0;const uint8_t *ie=(const uint8_t*)nw_control_get(v,NW_CONTROL_ATTR_IE,&iel);char ssid[33];ssid[0]=0;
 for(size_t o=0;ie&&o+2<=iel;){const unsigned t=ie[o],l=ie[o+1];if(o+2+l>iel)break;if(t==0){unsigned c=l>32?32:l;memcpy(ssid,ie+o+2,c);ssid[c]=0;break;}o+=2+l;}
 IOLog("WIFI-MOD: BSS \"%s\" %02x:%02x:%02x:%02x:%02x:%02x %u MHz %d dBm\n",ssid,bssid?bssid[0]:0,bssid?bssid[1]:0,bssid?bssid[2]:0,bssid?bssid[3]:0,bssid?bssid[4]:0,bssid?bssid[5]:0,freq,(int)sig);
}
static int mzaCtlSend(void *,uint64_t,const void *bytes,size_t length){
 struct nw_control_view v;if(nw_control_decode(bytes,length,&v))return NW_CONTROL_SEND_OK;
 const unsigned kind=v.header.kind,op=v.header.operation;const int status=v.header.status;
 if(kind==NW_CONTROL_EVENT&&op==NW_CONTROL_SCAN_STARTED){gCtlScanStarted=1;IOLog("WIFI-MOD: control event SCAN_STARTED\n");}
 else if(kind==NW_CONTROL_EVENT&&op==NW_CONTROL_SCAN_DONE){gCtlScanDone=1;IOLog("WIFI-MOD: control event SCAN_DONE\n");}
 else if(kind==NW_CONTROL_REPLY&&op==NW_CONTROL_INFO&&!status){gCtlGen=v.header.generation;IOLog("WIFI-MOD: control INFO reply, generation %llu\n",(unsigned long long)gCtlGen);}
 else if(kind==NW_CONTROL_REPLY&&op==NW_CONTROL_GET_BSS){gCtlBssStatus=(uint32_t)status;if(!status)mzaPrintBss(&v);gCtlBssGot=1;}
 else IOLog("WIFI-MOD: control %s op %u status %d len %zu\n",kind==NW_CONTROL_EVENT?"event":kind==NW_CONTROL_REPLY?"reply":"?",op,status,length);
 return NW_CONTROL_SEND_OK;
}
static void mzaCtlWake(void *){}
struct MzaReq{const uint8_t *p;size_t n;};
static int mzaCtlRead(void *c,void *dst,size_t n){const MzaReq *r=static_cast<const MzaReq*>(c);if(n!=r->n)return -1;memcpy(dst,r->p,n);return 0;}
static int mzaCtlRequest(uint64_t session,unsigned op,const void *ssids,size_t ssidBytes,bool withIndex,uint32_t index){
 uint8_t buf[256];struct nw_control_builder b;
 if(nw_control_begin(&b,buf,sizeof buf,NW_CONTROL_REQUEST,op,++gCtlSeq,session,op==NW_CONTROL_INFO?0:gCtlGen,0))return -1;
 if(ssidBytes&&nw_control_put(&b,NW_CONTROL_ATTR_SCAN_SSIDS,ssids,ssidBytes))return -2;
 if(withIndex&&nw_control_put_u32(&b,NW_CONTROL_ATTR_BSS_INDEX,index))return -3;
 MzaReq r={buf,b.length};return nw_wifi_control_receive(session,b.length,mzaCtlRead,&r);
}

/* The kernel control socket org.unixnu.wifi.control: wpa_supplicant (userspace, driver "sheng") connects to it; the module's control endpoint
 * talks to that one client (port of UniXNU-sheng WifiProbe.cpp). */
struct MzaCtlClient{uint64_t session;uint32_t unit;};
static kern_ctl_ref gMzaCtlRef;static IOLock *gMzaCtlLock;static MzaCtlClient *gMzaCtlClient;static volatile uint32_t gMzaCtlMsgs;
static errno_t mzaCtlError(int status){
 switch(status){case NW_CONTROL_OK:return 0;case NW_CONTROL_INVALID:return EINVAL;case NW_CONTROL_BUSY:return EWOULDBLOCK;case NW_CONTROL_NOT_READY:return ENXIO;
  case NW_CONTROL_AUTH_FAILED:return EACCES;case NW_CONTROL_TIMED_OUT:return ETIMEDOUT;case NW_CONTROL_UNSUPPORTED:return EOPNOTSUPP;case NW_CONTROL_NO_MEMORY:return ENOBUFS;
  case NW_CONTROL_NOT_FOUND:return ENOENT;case NW_CONTROL_STALE:return ESTALE;default:return EIO;}
}
static errno_t mzaCtlConnect(kern_ctl_ref,sockaddr_ctl *address,void **information){
 auto *owner=static_cast<MzaCtlClient*>(IOMalloc(sizeof(MzaCtlClient)));if(!owner)return ENOMEM;
 const int status=nw_wifi_control_attach(&owner->session);
 if(status){IOFree(owner,sizeof(*owner));IOLog("WIFI-MOD: supplicant connect refused (%d)\n",status);return mzaCtlError(status);}
 owner->unit=address->sc_unit;IOLockLock(gMzaCtlLock);gMzaCtlClient=owner;IOLockUnlock(gMzaCtlLock);*information=owner;
 IOLog("WIFI-MOD: supplicant connected (session %llu)\n",(unsigned long long)owner->session);return 0;
}
static errno_t mzaCtlDisconnect(kern_ctl_ref,uint32_t,void *information){
 if(!information)return 0;auto *owner=static_cast<MzaCtlClient*>(information);nw_wifi_control_detach(owner->session);
 IOLockLock(gMzaCtlLock);if(gMzaCtlClient==owner)gMzaCtlClient=nullptr;IOLockUnlock(gMzaCtlLock);IOFree(owner,sizeof(*owner));IOLog("WIFI-MOD: supplicant disconnected\n");return 0;
}
static int mzaCtlReadMbuf(void *source,void *destination,size_t length){return mbuf_copydata(static_cast<mbuf_t>(source),0,length,destination);}
static const char *mzaOpName(unsigned op){
 static const char *const n[]={"?","INFO","SCAN","GET_BSS","AUTHENTICATE","ASSOCIATE","DEAUTHENTICATE","SET_KEY","SET_PORT","TX_EAPOL","SET_OPERSTATE","GET_CHANNELS","REPORT_RESULT","SEND_MGMT"};
 static const char *const e[]={"READY","SCAN_STARTED","SCAN_DONE","AUTH_FRAME","ASSOC_RESULT","DISCONNECTED","RX_EAPOL","EAPOL_STATUS","JOIN_REQUEST","DISCONNECT_REQUEST","POWER_REQUEST","SCAN_REQUEST","AUTH_TIMEOUT","ASSOC_TIMEOUT","WIRELESS_EVENT"};
 if(op<sizeof n/sizeof n[0])return n[op];if(op>=0x100&&op-0x100<sizeof e/sizeof e[0])return e[op-0x100];return "?";
}
static errno_t mzaCtlReceive(kern_ctl_ref,uint32_t,void *information,mbuf_t packet,int){
 auto *owner=static_cast<MzaCtlClient*>(information);
 {struct nw_control_header h;if(!mbuf_copydata(packet,0,sizeof h,&h)&&gMzaCtlMsgs<400){++gMzaCtlMsgs;IOLog("WIFI-MOD: supplicant -> %s%s\n",mzaOpName(h.operation),h.operation==NW_CONTROL_SET_KEY||h.operation==NW_CONTROL_TX_EAPOL?" (payload not logged)":"");}}
 const int status=nw_wifi_control_receive(owner->session,mbuf_pkthdr_len(packet),mzaCtlReadMbuf,packet);
 mbuf_freem(packet);return mzaCtlError(status);
}
static void mzaCtlReceived(kern_ctl_ref,uint32_t,void *information,int){nw_wifi_control_writable(static_cast<MzaCtlClient*>(information)->session);}
static errno_t mzaCtlGetOption(kern_ctl_ref,uint32_t,void *information,int option,void *bytes,size_t *length){
 if(option!=NW_CONTROL_GET_SESSION)return ENOPROTOOPT;if(!length)return EINVAL;
 if(!bytes||*length<sizeof(uint64_t)){*length=sizeof(uint64_t);return EMSGSIZE;}
 const uint64_t session=static_cast<MzaCtlClient*>(information)->session;memcpy(bytes,&session,sizeof session);*length=sizeof session;return 0;
}
static int mzaCtlSendReal(void *,uint64_t session,const void *bytes,size_t length){
 IOLockLock(gMzaCtlLock);const bool active=gMzaCtlClient&&gMzaCtlClient->session==session;const uint32_t unit=active?gMzaCtlClient->unit:0;IOLockUnlock(gMzaCtlLock);
 if(!active)return NW_CONTROL_SEND_CLOSED;
 {struct nw_control_header h;if(length>=sizeof h&&gMzaCtlMsgs<400){memcpy(&h,bytes,sizeof h);++gMzaCtlMsgs;
   if(h.kind==NW_CONTROL_EVENT||h.status)IOLog("WIFI-MOD: module -> supplicant %s %s status %d\n",h.kind==NW_CONTROL_EVENT?"event":"reply",mzaOpName(h.operation),h.status);}}
 const errno_t r=ctl_enqueuedata(gMzaCtlRef,unit,const_cast<void*>(bytes),length,CTL_DATA_EOR);
 if(!r)return NW_CONTROL_SEND_OK;if(r==ENOBUFS||r==EWOULDBLOCK)return NW_CONTROL_SEND_AGAIN;return NW_CONTROL_SEND_CLOSED;
}
static void mzaCtlWakeReal(void *){}
static int mzaCtlStart(void){
 if(gMzaCtlRef)return 0;if(!gMzaCtlLock)gMzaCtlLock=IOLockAlloc();if(!gMzaCtlLock)return ENOMEM;
 kern_ctl_reg reg{};snprintf(reg.ctl_name,sizeof reg.ctl_name,"%s",NW_CONTROL_NAME);reg.ctl_flags=CTL_FLAG_PRIVILEGED|CTL_FLAG_REG_EXTENDED;
 reg.ctl_sendsize=256*1024;reg.ctl_recvsize=512*1024;reg.ctl_connect=mzaCtlConnect;reg.ctl_disconnect=mzaCtlDisconnect;reg.ctl_send=mzaCtlReceive;
 reg.ctl_getopt=mzaCtlGetOption;reg.ctl_rcvd=mzaCtlReceived;
 const errno_t r=ctl_register(&reg,&gMzaCtlRef);if(r)return r;
 static const struct nw_control_transport tr={nullptr,mzaCtlSendReal,mzaCtlWakeReal};
 const int st=nw_wifi_control_transport_set(&tr);if(st){ctl_deregister(gMzaCtlRef);gMzaCtlRef=nullptr;return mzaCtlError(st);}
 return 0;
}
extern "C" void proc_iterate(unsigned int flags,int (*callout)(proc_t,void*),void *arg,int (*filterfn)(proc_t,void*),void *filterarg);
static const char *gMzaProcWant;
static int mzaProcCb(proc_t p,void *arg){char n[20];n[0]=0;proc_name(proc_pid(p),n,sizeof n);if(gMzaProcWant&&!strncmp(n,gMzaProcWant,strlen(gMzaProcWant)))*static_cast<int*>(arg)=proc_pid(p);return 0;}
static int mzaFindProc(const char *prefix){int pid=0;gMzaProcWant=prefix;proc_iterate(1u,mzaProcCb,&pid,nullptr,nullptr);return pid;}
static int mzaWpaPid(void){return mzaFindProc("wpa_");}
#include "MeizuAth12kNet.inc"
static void mzaThread(void *,wait_result_t){
 static const struct lx_platform plat={mzaNowMs,mzaSleep,mzaPoll,mzaLog,mzaHalt,mzaHAlloc,mzaHFree,mzaDmaAlloc,mzaDmaFree,mzaDmaMap,mzaDmaSync,mzaFwGet,mzaNowNs,mzaBootNs,mzaBusyDelay,_disable_preemption,_enable_preemption};
 static struct nw_board board;
 gMzaState=1;
 nw_wifi_set_platform(&plat);
 const bool dbg=(gWifiVariant&262144u)!=0;   /* ath12kdbg: this board code plays the daemon itself */
 if(dbg){static const struct nw_control_transport tr={nullptr,mzaCtlSend,mzaCtlWake};const int tre=nw_wifi_control_transport_set(&tr);if(tre)IOLog("WIFI-MOD: control transport set failed %d\n",tre);}
 else{const int cs=mzaCtlStart();IOLog("WIFI-MOD: control socket %s registered (%d); wpa_supplicant connects to it\n",NW_CONTROL_NAME,cs);}
 uint32_t id=mzwRd(gMzwConf,0);
 volatile uint32_t *bar=mzwMap(gMzwBarPhys,(uint32_t)gMzwBarSize);
 if(!bar){mzwSay("ath12k: BAR map failed");gMzaState=0x80000001u;thread_terminate(current_thread());return;}
 board.bar=const_cast<uint32_t*>(bar);board.bar_len=(size_t)gMzwBarSize;board.device_id=(uint16_t)(id>>16);board.msi_cap=(uint16_t)gMzaMsiCap;board.irq_base=1000;
 board.cfg_read=mzaCfgRead;board.cfg_write=mzaCfgWrite;board.msi_target=mzaMsiTarget;board.map_phys=nullptr;board.diagnostics=0;
 IOLog("WIFI-MOD: starting the module (BAR %llx, %llu KB, device %04x, MSI cap %x, PCIe cap %x)\n",(unsigned long long)gMzwBarPhys,(unsigned long long)(gMzwBarSize>>10),board.device_id,gMzaMsiCap,gMzaPcieCap);
 const int r=nw_wifi_start(&plat,&board);
 IOLog("WIFI-MOD: nw_wifi_start returned %d, stage %u\n",r,nw_wifi_stats.stage);
 if(r){gMzaState=0x80000000u|(uint32_t)(-r&0xffff);thread_terminate(current_thread());return;}
 gMzaState=2;nw_wifi_set_events(&mzaNetEvents);
 uint64_t nextReport=0,phaseAt=0,lastScan=0;unsigned phase=0,scans=0,bssIdx=0;uint64_t session=0;bool joined=false;unsigned gMzaLastState=0xffffu;int gMzaLastResult=-1000;
 for(;;){
  const int busy=nw_wifi_step();
  if(!busy)IOSleep(meizu21_screen_off()?15:3);
  const uint64_t now=mzaNowMs();
  if(!dbg&&nw_wifi_stats.stage>=4){
   struct nw_wifi_status st;nw_wifi_status_get(&st);
   if(!gMzaIf){uint8_t z=0;for(unsigned q=0;q<6;q++)z|=st.mac[q];if(z)mzaNetStart(st.mac);}
   if(gMzaIf)mzaRxWatch(now,st.state==NW_STA_UP);
   if(gMzaIf){const bool up=st.state==NW_STA_UP;if(up&&!gMzaLinkUp)mzaPostLink(true);else if(!up&&gMzaLinkUp)mzaPostLink(false);
    if(gMzaLinkUp&&!gMzaDhcpOffers&&false&&now>=gMzaDhcpAt){gMzaDhcpAt=now+4000;mzaDhcpDiscover();++gMzaDhcpTries;}}
   if(gMzaScanDone){gMzaScanDone=0;mzaListBss();}
   if(st.state!=gMzaLastState||st.result!=gMzaLastResult){gMzaLastState=st.state;gMzaLastResult=st.result;
    char sid[33];unsigned l=st.ssid_len>32?32:st.ssid_len;memcpy(sid,st.ssid,l);sid[l]=0;
    IOLog("WIFI-MOD: link state %u result %d ssid \"%s\" bssid %02x:%02x:%02x:%02x:%02x:%02x %u MHz %d dBm\n",st.state,st.result,sid,st.bssid[0],st.bssid[1],st.bssid[2],st.bssid[3],st.bssid[4],st.bssid[5],st.freq_mhz,(int)st.signal_dbm);}
   if(!joined&&now-lastScan>25000&&gMzaCtlClient){lastScan=now;const int sr=nw_wifi_scan(nullptr,0);IOLog("WIFI-MOD: scan request -> %d\n",sr);}
   if(gMzaLeave){gMzaLeave=0;gAutoJoinGuard=false;joined=false;memset(&gLast,0,sizeof gLast);IOLog("WIFI-MOD: leave requested\n");disconnect_user();}
   if(gMzaRejoin&&gMzaCtlClient){gMzaRejoin=0;
    if(!gKeep.valid)IOLog("WIFI-MOD: D398 rejoin: nothing kept, join once from the phone first\n");
    else{disconnect_user();gAssocResult=kAssocPending;gUserJoin=true;gLinkSuppressed=false;__atomic_store_n(&gJoinPending,true,__ATOMIC_RELEASE);
     const int r=nw_wifi_connect(gKeep.ssid,gKeep.ssidLen,nullptr,gKeep.passLen?gKeep.pass:nullptr,gKeep.passLen);IOLog("WIFI-MOD: D398 rejoin -> %d\n",r);}}
   if(gMzaJoinPending&&gMzaCtlClient){
    const uint32_t isAuto=gMzaJoinAuto; gMzaJoinPending=0; gMzaJoinAuto=0; joined=true;
    const uint32_t sl=gMzaJoinSsidLen?gMzaJoinSsidLen:(uint32_t)strlen(gMzaJoinSsid);
    const uint32_t pl=gMzaJoinPassLen;
    gAssocResult=kAssocPending;gUserJoin=true;gLinkSuppressed=false;gKeyed=(pl>0);
    gAutoJoinGuard=(isAuto!=0);
    __atomic_store_n(&gJoinPending,true,__ATOMIC_RELEASE);
    memset(&gLast,0,sizeof gLast);
    if(sl>0&&sl<=32){gLast.valid=true;gLast.ssidLen=sl;memcpy(gLast.ssid,gMzaJoinSsid,sl);gLast.passLen=pl;if(pl>0&&pl<=64)memcpy(gLast.pass,gMzaJoinPass,pl);gKeep=gLast;}
    const int jr=nw_wifi_connect((const uint8_t*)gMzaJoinSsid,sl,nullptr,pl?gMzaJoinPass:nullptr,pl);
    IOLog("WIFI-MOD: join request (auto=%u ssidLen=%u keyLen=%u) -> %d\n",isAuto,sl,pl,jr);
    if(jr){gAssocResult=kAssocFailed;__atomic_store_n(&gJoinPending,false,__ATOMIC_RELEASE);}
    bzero(gMzaJoinPass,sizeof gMzaJoinPass);gMzaJoinPassLen=0;}
  }
  if(dbg&&nw_wifi_stats.stage>=4){
   switch(phase){
   case 0:{ /* attach a control session and send INFO (activates it) */
    const int a=nw_wifi_control_attach(&session);IOLog("WIFI-MOD: control attach %d session %llu\n",a,(unsigned long long)session);
    if(!a){const int r=mzaCtlRequest(session,NW_CONTROL_INFO,nullptr,0,false,0);IOLog("WIFI-MOD: control INFO request %d\n",r);phase=1;phaseAt=now;}
    else phaseAt=now,phase=9;
    break;}
   case 1: if(now-phaseAt>1500){ /* SCAN: all channels, wildcard on odd scans, directed to "test" on even scans */
    uint8_t rec[33];memset(rec,0,sizeof rec);rec[0]=4;memcpy(rec+1,"test",4);
    gCtlScanDone=0;gCtlScanStarted=0;
    uint8_t wild[33];memset(wild,0,sizeof wild);const int r=(scans&1)?mzaCtlRequest(session,NW_CONTROL_SCAN,rec,sizeof rec,false,0):mzaCtlRequest(session,NW_CONTROL_SCAN,wild,sizeof wild,false,0);
    IOLog("WIFI-MOD: control SCAN request #%u (%s) -> %d\n",scans+1,(scans&1)?"directed \"test\"":"wildcard",r);++scans;phase=2;phaseAt=now;} break;
   case 2: if(gCtlScanDone||now-phaseAt>25000){IOLog("WIFI-MOD: scan %s after %llu ms\n",gCtlScanDone?"done":"TIMED OUT",(unsigned long long)(now-phaseAt));bssIdx=0;gCtlBssGot=0;
     mzaCtlRequest(session,NW_CONTROL_GET_BSS,nullptr,0,true,bssIdx);phase=3;phaseAt=now;} break;
   case 3: if(gCtlBssGot){ if(gCtlBssStatus==0&&bssIdx<60){++bssIdx;gCtlBssGot=0;mzaCtlRequest(session,NW_CONTROL_GET_BSS,nullptr,0,true,bssIdx);phaseAt=now;}
     else{IOLog("WIFI-MOD: %u networks listed (last status %u)\n",bssIdx,gCtlBssStatus);phase=scans<4?4:9;phaseAt=now;} }
     else if(now-phaseAt>3000){IOLog("WIFI-MOD: GET_BSS no answer\n");phase=scans<4?4:9;phaseAt=now;} break;
   case 4: if(now-phaseAt>8000)phase=1; break;
   default: break;
   }
  }
  if(now>=nextReport){nextReport=now+10000;
   {static int lastWifid=-1;const int wf=mzaFindProc("wifid");if(wf!=lastWifid){IOLog("WIFI-MOD: wifid process: %s (pid %d)\n",wf?"running":"not running",wf);lastWifid=wf;}}
   {static int lastPid=-1;const int wp=mzaWpaPid();if(wp!=lastPid){IOLog("WIFI-MOD: wpa_supplicant process: %s (pid %d)\n",wp?"running":"not running",wp);lastPid=wp;}}
   IOLog("WIFI-MOD: stage %u phase %u scans %u; DMA used %zu peak %zu failures %u; log lines dropped %u\n",nw_wifi_stats.stage,phase,scans,gMzaUsed,gMzaPeak,gMzaFailures,gMzaLogDropped);
   mzaNetReport();
   if(gMzaLogWindowPtr)*gMzaLogWindowPtr=0;mzwSmmuCheck();}
 }
}
static bool mzwAth12kStart(void){
 if(!mzaArenaInit())return false;
 gMzaPcieCap=mzwCap(gMzwConf,0x10);gMzaMsiCap=mzwCap(gMzwConf,0x05);
 if(!gMzaPcieCap||!gMzaMsiCap){mzwSay("ath12k: capabilities missing (pcie %x msi %x)",gMzaPcieCap,gMzaMsiCap);return false;}
 thread_t t;if(kernel_thread_start(mzaThread,nullptr,&t)!=KERN_SUCCESS){mzwSay("ath12k: thread failed");return false;}
 thread_deallocate(t);
 mzwSay("ath12k: the module runs in its own thread; scan results go to the serial log (WIFI-MOD)");
 return true;
}

/* serial "join <ssid> <password>": the password is kept in RAM only until the module has taken it, and is never logged */
extern "C" void meizu_wifi_rejoin(void){gMzaRejoin=1;}
extern "C" void meizu_wifi_leave(void){gMzaLeave=1;}
extern "C" int meizu_wifi_join(const char *ssid,const char *pass){
 if(!ssid||!*ssid)return -1;
 const size_t sl=strlen(ssid),pl=strlen(pass?pass:"");
 if(sl>32||pl>64)return -1;
 memset(gMzaJoinSsid,0,sizeof gMzaJoinSsid);memset(gMzaJoinPass,0,sizeof gMzaJoinPass);
 memcpy(gMzaJoinSsid,ssid,sl);gMzaJoinSsidLen=(uint32_t)sl;
 if(pl)memcpy(gMzaJoinPass,pass,pl);gMzaJoinPassLen=(uint32_t)pl;
 gMzaJoinAuto=0;gMzaJoinPending=1;return 0;
}

/* Stage 12t: hex-safe Wi-Fi status/scan/auto-join/export bridge for root daemon (meizu-ipa-installer) */
static void mzaHexEnc(const uint8_t *in,unsigned len,char *out,unsigned cap){
 static const char H[]="0123456789abcdef";
 if(!out||cap<2)return;
 if(!in||!len){out[0]='-';out[1]=0;return;}
 unsigned p=0;
 for(unsigned i=0;i<len&&p+2<cap;i++){out[p++]=H[in[i]>>4];out[p++]=H[in[i]&15];}
 out[p]=0;
}
static int mzaHexVal(char c){
 if(c>='0'&&c<='9')return c-'0';
 if(c>='a'&&c<='f')return c-'a'+10;
 if(c>='A'&&c<='F')return c-'A'+10;
 return -1;
}
static int mzaHexDec(const char *s,uint8_t *out,unsigned maxLen){
 if(!s||!s[0]||(s[0]=='-'&&s[1]==0))return 0;
 unsigned n=0;
 while(s[0]&&s[0]!=' '&&s[0]!='\t'){
  int hi=mzaHexVal(s[0]),lo=s[1]?mzaHexVal(s[1]):-1;
  if(hi<0||lo<0||n>=maxLen)return -1;
  out[n++]=(uint8_t)((hi<<4)|lo); s+=2;
 }
 return (int)n;
}
extern "C" unsigned meizu21_wifi_status(char *out,unsigned cap){
 if(!out||!cap)return 0;
 struct nw_wifi_status st; memset(&st,0,sizeof st);
 if(gMzaIf) nw_wifi_status_get(&st);
 char shex[72]; mzaHexEnc(st.ssid,st.ssid_len<=32?st.ssid_len:32,shex,sizeof shex);
 const int bss=gMzaIf?nw_wifi_bss_count():0;
 const uint32_t seq=__atomic_load_n(&gVerifiedSeq,__ATOMIC_ACQUIRE);
 const int n=snprintf(out,cap,"state=%u ctl=%u bss=%d seq=%u guard=%u power=%u freq=%u rssi=%d ssid_hex=%s",
  (unsigned)st.state,gMzaCtlClient?1u:0u,bss,seq,gAutoJoinGuard?1u:0u,gPower?1u:0u,
  (unsigned)st.freq_mhz,(int)st.signal_dbm,shex);
 return n>0?(unsigned)n:0;
}
extern "C" unsigned meizu21_wifi_cmd(const char *cmd,char *out,unsigned cap,int allowExport){
 if(!out||!cap)return 0;
 if(!cmd||!cmd[0]||!strcmp(cmd,"status")) return meizu21_wifi_status(out,cap);
 if(!strcmp(cmd,"export")){
  if(!allowExport){snprintf(out,cap,"err=denied");return (unsigned)strlen(out);}
  const uint32_t seq=__atomic_load_n(&gVerifiedSeq,__ATOMIC_ACQUIRE);
  if(!seq||!gVerifiedJoin.valid||!gVerifiedJoin.ssidLen){snprintf(out,cap,"seq=0");return (unsigned)strlen(out);}
  char shex[72],phex[140];
  mzaHexEnc(gVerifiedJoin.ssid,gVerifiedJoin.ssidLen<=32?gVerifiedJoin.ssidLen:32,shex,sizeof shex);
  mzaHexEnc((const uint8_t*)gVerifiedJoin.pass,gVerifiedJoin.passLen<=64?gVerifiedJoin.passLen:64,phex,sizeof phex);
  snprintf(out,cap,"seq=%u ssid_hex=%s pass_hex=%s",seq,shex,phex);
  bzero(phex,sizeof phex);
  return (unsigned)strlen(out);
 }
 if(!strcmp(cmd,"scan")){
  if(!gMzaIf){snprintf(out,cap,"count=0 list=");return (unsigned)strlen(out);}
  const int total=nw_wifi_bss_count();
  unsigned pos=(unsigned)snprintf(out,cap,"count=%d list=",total);
  struct {uint8_t ssid[32]; uint8_t len; int16_t rssi; uint16_t freq;} seen[16];
  unsigned nseen=0;
  for(int i=0;i<total;i++){
   struct nw_bss_info b; if(nw_wifi_bss_get(i,&b))continue;
   if(!b.ssid_len||b.ssid_len>32)continue;
   bool empty=true; for(unsigned k=0;k<b.ssid_len;k++)if(b.ssid[k])empty=false;
   if(empty)continue;
   int dup=-1;
   for(unsigned j=0;j<nseen;j++)if(seen[j].len==b.ssid_len&&!memcmp(seen[j].ssid,b.ssid,b.ssid_len)){dup=(int)j;break;}
   if(dup>=0){if(b.signal_dbm>seen[dup].rssi){seen[dup].rssi=b.signal_dbm;seen[dup].freq=b.freq_mhz;}continue;}
   if(nseen<16){memcpy(seen[nseen].ssid,b.ssid,b.ssid_len);seen[nseen].len=b.ssid_len;seen[nseen].rssi=b.signal_dbm;seen[nseen].freq=b.freq_mhz;nseen++;}
   else{
    unsigned wi=0; for(unsigned j=1;j<16;j++)if(seen[j].rssi<seen[wi].rssi)wi=j;
    if(b.signal_dbm>seen[wi].rssi){memcpy(seen[wi].ssid,b.ssid,b.ssid_len);seen[wi].len=b.ssid_len;seen[wi].rssi=b.signal_dbm;seen[wi].freq=b.freq_mhz;}
   }
  }
  for(unsigned i=0;i<nseen&&pos+84<cap;i++){
   char shex[72]; mzaHexEnc(seen[i].ssid,seen[i].len,shex,sizeof shex);
   int w=snprintf(out+pos,cap-pos,"%s%s:%d:%u",i?",":"",shex,(int)seen[i].rssi,(unsigned)seen[i].freq);
   if(w>0)pos+=(unsigned)w;
  }
  return pos;
 }
 if(!strcmp(cmd,"leave")){
  gMzaLeave=1; snprintf(out,cap,"ok=1 action=leave"); return (unsigned)strlen(out);
 }
 if(!strncmp(cmd,"guard ",6)){
  gAutoJoinGuard=(cmd[6]=='1'); return meizu21_wifi_status(out,cap);
 }
 if(!strncmp(cmd,"join_hex ",9)){
  if(!allowExport){snprintf(out,cap,"err=denied");return (unsigned)strlen(out);}
  if(!gMzaCtlClient){snprintf(out,cap,"err=no_supplicant");return (unsigned)strlen(out);}
  const char *p=cmd+9; while(*p==' ')p++;
  const char *sp=p; while(*sp&&*sp!=' ')sp++;
  uint8_t sbuf[33],pbuf[65]; memset(sbuf,0,sizeof sbuf); memset(pbuf,0,sizeof pbuf);
  int sl=mzaHexDec(p,sbuf,32);
  if(sl<=0){snprintf(out,cap,"err=bad_ssid");return (unsigned)strlen(out);}
  int pl=0;
  if(*sp==' '){while(*sp==' ')sp++; pl=mzaHexDec(sp,pbuf,64); if(pl<0){bzero(pbuf,sizeof pbuf);snprintf(out,cap,"err=bad_pass");return (unsigned)strlen(out);}}
  memset(gMzaJoinSsid,0,sizeof gMzaJoinSsid);memset(gMzaJoinPass,0,sizeof gMzaJoinPass);
  memcpy(gMzaJoinSsid,sbuf,(unsigned)sl);gMzaJoinSsidLen=(uint32_t)sl;
  if(pl>0)memcpy(gMzaJoinPass,pbuf,(unsigned)pl);gMzaJoinPassLen=(uint32_t)pl;
  bzero(pbuf,sizeof pbuf);
  gMzaJoinAuto=1; gMzaJoinPending=1;
  snprintf(out,cap,"ok=1 action=join ssidLen=%d keyLen=%d",sl,pl);
  return (unsigned)strlen(out);
 }
 snprintf(out,cap,"err=unknown_cmd"); return (unsigned)strlen(out);
}
