/* D199: the host side of the Wi-Fi module: an XNU network interface en0 (Ethernet semantics, 1500 MTU) that carries the module's frames, its
 * IOKit registry entries (so the network configuration finds the interface), link events, and a DHCP probe that logs what the access point
 * offers. Derived from UniXNU-sheng WifiNet.cpp (BSD-2-Clause-Patent); no Apple80211 layer yet. */
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOUserClient.h>
#include <sys/kern_event.h>
#include <sys/socket.h>
#include <sys/sockio.h>
#include <net/ethernet.h>
#include <net/if_ether.h>
#include <net/if.h>
#include <net/if_media.h>
#include <net/kpi_interface.h>
extern "C" {
#include <net/bpf.h>
#include <net/if_types.h>
#include <netinet/in.h>
}
extern "C" int mza_kev_post(struct kev_msg *) __asm__("_kev_post_msg");

static ifnet_t gMzaIf;static volatile uint32_t gMzaRxFrames,gMzaRxDropped,gMzaTxFrames,gMzaTxRefused,gMzaDhcpOffers;
static uint8_t gMzaMac[6];static bool gMzaLinkUp;
static uint32_t gMzaXid=0x4d5a3231u;static uint8_t gMzaDhcpTries;static uint64_t gMzaDhcpAt;

/* ---- IOKit registry: what the network configuration expects of an Ethernet-like interface ---- */
class IO80211Controller : public IOService { OSDeclareDefaultStructors(IO80211Controller); };
OSDefineMetaClassAndStructors(IO80211Controller,IOService);
class IONetworkInterface : public IOService { OSDeclareDefaultStructors(IONetworkInterface); };
OSDefineMetaClassAndStructors(IONetworkInterface,IOService);
class IO80211Interface : public IONetworkInterface {
 OSDeclareDefaultStructors(IO80211Interface);
public:
 IOReturn newUserClient(task_t,void*,UInt32 type,OSDictionary*,IOUserClient**) APPLE_KEXT_OVERRIDE {IOLog("WIFI-MOD: a user client of type %u was asked for: none offered\n",(unsigned)type);return kIOReturnUnsupported;}
};
OSDefineMetaClassAndStructors(IO80211Interface,IONetworkInterface);
static IOService *mzaPublish(IOService *s,IOService *provider,const char *name){
 if(!s||!s->attach(provider)){OSSafeReleaseNULL(s);return nullptr;}
 s->setName(name);if(!s->start(provider)){s->detach(provider);s->release();return nullptr;}
 s->registerService();return s;
}
static void mzaPublishRegistry(const char *ifname){
 IOService *platform=static_cast<IOService*>(IOService::getPlatform());
 IO80211Controller *ctl=OSTypeAlloc(IO80211Controller);IO80211Interface *itf=OSTypeAlloc(IO80211Interface);
 if(!platform||!ctl||!itf||!ctl->init()||!itf->init()){OSSafeReleaseNULL(ctl);OSSafeReleaseNULL(itf);IOLog("WIFI-MOD: registry objects not made\n");return;}
 if(OSData *mac=OSData::withBytes(gMzaMac,6)){ctl->setProperty("IOMACAddress",mac);mac->release();}
 ctl->setProperty("IOBuiltin",true);
 ctl=static_cast<IO80211Controller*>(mzaPublish(ctl,platform,"MeizuWLANController"));
 if(!ctl){itf->release();IOLog("WIFI-MOD: the controller did not start\n");return;}
 itf->setProperty("IOInterfaceName",ifname);itf->setProperty("BSD Name",ifname);itf->setProperty("IOInterfaceNamePrefix","en");
 if(OSNumber *n=OSNumber::withNumber((unsigned long long)IFT_ETHER,32)){itf->setProperty("IOInterfaceType",n);n->release();}
 if(OSNumber *n=OSNumber::withNumber(0ULL,32)){itf->setProperty("IOInterfaceUnit",n);n->release();}
 itf->setProperty("IOBuiltin",true);itf->setProperty("IOPrimaryInterface",true);itf->setProperty("IO80211InterfaceRole","Infrastructure");
 if(!mzaPublish(itf,ctl,"MeizuWLAN"))IOLog("WIFI-MOD: the interface service did not start\n");else itf->release();
 ctl->release();
}

/* ---- link events ---- */
static void mzaPostLink(bool up){
 if(!gMzaIf)return;
 gMzaLinkUp=up;ifnet_set_flags(gMzaIf,up?IFF_RUNNING:0,IFF_RUNNING);
 struct{struct net_event_data data;}payload;memset(&payload,0,sizeof payload);
 payload.data.if_family=IFNET_FAMILY_ETHERNET;payload.data.if_unit=0;snprintf(payload.data.if_name,sizeof payload.data.if_name,"en");
 struct kev_msg msg;memset(&msg,0,sizeof msg);msg.vendor_code=KEV_VENDOR_APPLE;msg.kev_class=KEV_NETWORK_CLASS;msg.kev_subclass=KEV_DL_SUBCLASS;
 msg.event_code=up?KEV_DL_LINK_ON:KEV_DL_LINK_OFF;msg.dv[0].data_length=sizeof payload;msg.dv[0].data_ptr=&payload;
 const int e=mza_kev_post(&msg);IOLog("WIFI-MOD: en0 link %s (event %d)\n",up?"up":"down",e);
 if(up){gMzaDhcpTries=0;gMzaDhcpAt=0;gMzaXid+=0x101;}
}
#include "MeizuAth12kA80211.inc"
/* ---- a join whose link carries no data (seen after the first join of a boot: the access point's frames never arrive) is repeated, twice at most ---- */
static unsigned gMzaRetries;static uint64_t gMzaUpAt,gMzaRetryAt;static uint32_t gMzaRxAtUp;
static void mzaRxWatch(uint64_t now,bool up);
/* ---- transmit: the stack hands a frame, the module queues it ---- */
static int mzaMbufRead(void *context,size_t offset,void *destination,size_t length){return mbuf_copydata(static_cast<mbuf_t>(context),offset,length,destination);}
static void mzaMbufRelease(void *context){mbuf_freem(static_cast<mbuf_t>(context));}

/* D215: log every DNS packet (port 53, UDP or TCP) that crosses the interface, to see whether the resolver sends and whether answers come back */
static void mzaDnsLog(const char *dir,const uint8_t *eth,size_t len){
 if(true){(void)dir;(void)eth;(void)len;return;}   /* D239: per-packet DNS/ARP debug log off */
static unsigned said;
 /* D221: ARP and the IPv6 neighbour/router packets: the DHCP service waits about a minute before it publishes its address; these show which reply never arrives */
 if(len>=42&&eth[12]==0x08&&eth[13]==0x06){if(said<400){++said;const uint8_t *a=eth+14;IOLog("WIFI-MOD: D221 ARP %s op %u %u.%u.%u.%u (%02x%02x%02x%02x%02x%02x) > %u.%u.%u.%u\n",dir,(unsigned)a[6]<<8|a[7],a[14],a[15],a[16],a[17],a[8],a[9],a[10],a[11],a[12],a[13],a[24],a[25],a[26],a[27]);}return;}
 if(len>=62&&eth[12]==0x86&&eth[13]==0xdd&&eth[20]==58){const unsigned t=eth[54];if(t>=133&&t<=137&&said<400){++said;IOLog("WIFI-MOD: D221 ICMPv6 %s type %u (133 RS 134 RA 135 NS 136 NA) from ...%02x%02x:%02x%02x\n",dir,t,eth[34+12],eth[34+13],eth[34+14],eth[34+15]);}return;}
 if(said>=400||len<14+20+8||eth[12]!=0x08||eth[13]!=0x00)return;
 const uint8_t *ip=eth+14;if((ip[0]>>4)!=4)return;const uint8_t proto=ip[9];if(proto!=17&&proto!=6)return;
 const unsigned ihl=(ip[0]&15)*4;if(len<14+ihl+8)return;const uint8_t *l4=ip+ihl;
 const unsigned sp=(unsigned)l4[0]<<8|l4[1],dp=(unsigned)l4[2]<<8|l4[3];if(sp!=53&&dp!=53)return;
 const uint8_t *d=nullptr;size_t dl=0;
 if(proto==17){d=l4+8;}else{const unsigned th=(l4[12]>>4)*4;if(len<14+ihl+th+2+12){if(++said<=400)IOLog("WIFI-MOD: D215 DNS %s tcp %u.%u.%u.%u:%u > %u.%u.%u.%u:%u flags 0x%x (no payload)\n",dir,ip[12],ip[13],ip[14],ip[15],sp,ip[16],ip[17],ip[18],ip[19],dp,l4[13]);return;}d=l4+th+2;}
 dl=(size_t)(eth+len-d);if(dl<12)return;
 char name[64];unsigned n=0;const uint8_t *q=d+12;while(q<eth+len&&*q&&n<60){unsigned c=*q++;if(n&&n<60)name[n++]='.';while(c--&&q<eth+len&&n<60)name[n++]=(char)*q++;}name[n]=0;
 ++said;IOLog("WIFI-MOD: D215 DNS %s %s %u.%u.%u.%u:%u > %u.%u.%u.%u:%u id 0x%02x%02x %s rcode %u an %u name %s\n",dir,proto==17?"udp":"tcp",
  ip[12],ip[13],ip[14],ip[15],sp,ip[16],ip[17],ip[18],ip[19],dp,d[0],d[1],(d[2]&0x80)?"answer":"query",d[3]&15,(unsigned)d[6]<<8|d[7],name);
}
/* D223: packet filter taps. BPF only sees what the driver feeds it: the callback it hands over (here) has to be called with every received and every sent frame
 * (Ethernet header included; rcvif set = received, NULL = sent). Without it the DHCP client worked (it uses a UDP socket) but IPConfiguration's ARP client, which reads
 * through BPF, never saw the router's replies: 60 requests, one a second, then it gave up and published the address a minute late. */
static volatile uint32_t gMzaTapMode;static volatile bpf_packet_func gMzaTapFn;
static errno_t mzaSetBpfTap(ifnet_t,bpf_tap_mode mode,bpf_packet_func fn){gMzaTapFn=fn;gMzaTapMode=mode;IOLog("WIFI-MOD: D223 bpf tap mode %u %s\n",(unsigned)mode,fn?"callback set":"callback cleared");return 0;}
static errno_t mzaIfOutput(ifnet_t,mbuf_t m){
 const size_t length=mbuf_pkthdr_len(m);
 if(length>=14&&length<=2000){
  {uint8_t hb[160];const size_t hl=length<sizeof hb?length:sizeof hb;if(!mbuf_copydata(m,0,hl,hb))mzaDnsLog("TX",hb,hl);}
  {bpf_packet_func tf=gMzaTapFn;if(tf&&(gMzaTapMode&2))tf(gMzaIf,m);}
  if(!nw_wifi_tx_packet(m,length,mzaMbufRead,mzaMbufRelease)){ifnet_stat_increment_out(gMzaIf,1,(uint32_t)length,0);++gMzaTxFrames;return 0;}
  ++gMzaTxRefused;
 }
 mbuf_freem(m);return 0;
}
static void mzaIfEvent(ifnet_t,const struct kev_msg*){}
static errno_t mzaIfIoctl(ifnet_t ifp,unsigned long cmd,void *data){
 switch(cmd){
 case SIOCGA80211:case SIOCSA80211:{
  apple80211req *rq=static_cast<apple80211req*>(data);rq->req_kernel=0;
  const int type=rq->req_type;const uint32_t len=rq->req_len;const int32_t val=rq->req_val;
  /* D232: per-type budget instead of one global cap, so a private-address toggle is still seen after hours of polling: every set request logs its first 6 payloads
   * per type, and a 6-byte payload (an Ethernet address) is always logged, with up to 16 bytes. */
  static uint16_t sCnt[256];
  if(cmd==SIOCSA80211&&len>0&&len<=64&&rq->req_data&&type>=0&&type<256&&(sCnt[type]<6||len==6)){uint8_t pb[16]={0};const uint32_t n=len<16?len:16;
   if(!copyin(rq->req_data,pb,n)){if(sCnt[type]<60000)++sCnt[type];IOLog("WIFI-MOD: D232 a80211 S type %d len %u payload %02x%02x%02x%02x%02x%02x%02x%02x %02x%02x%02x%02x%02x%02x%02x%02x\n",type,len,pb[0],pb[1],pb[2],pb[3],pb[4],pb[5],pb[6],pb[7],pb[8],pb[9],pb[10],pb[11],pb[12],pb[13],pb[14],pb[15]);}}
  const uint64_t t0=mach_absolute_time();
  const int e=apple80211(cmd==SIOCSA80211,*rq);
  {uint64_t dt=mach_absolute_time()-t0,ns=0;absolutetime_to_nanoseconds(dt,&ns);if(ns>20000000ull)IOLog("WIFI-MOD: D224 slow a80211 %c type %d took %u ms (result %d)\n",cmd==SIOCSA80211?'S':'G',type,(unsigned)(ns/1000000ull),e);}
  static unsigned shown;const bool first=type>=0&&type<256&&!(gLogged[type/32]&(1u<<(type%32)));if(type>=0&&type<256)gLogged[type/32]|=1u<<(type%32);
  if(shown<300||first){++shown;IOLog("WIFI-MOD: a80211 %c type %d len %u val %d -> %d (len %u val %d)\n",cmd==SIOCSA80211?'S':'G',type,len,val,e,rq->req_len,rq->req_val);}
  return e;}
 case SIOCGIFMEDIA:{
  struct ifmediareq *m=static_cast<struct ifmediareq*>(data);
  m->ifm_current=IFM_IEEE80211|IFM_AUTO;m->ifm_mask=0;m->ifm_status=IFM_AVALID|(gMzaLinkUp?IFM_ACTIVE:0);m->ifm_active=IFM_IEEE80211|IFM_AUTO;m->ifm_count=1;return 0;}
 case SIOCSIFFLAGS:case SIOCSIFMTU:case SIOCADDMULTI:case SIOCDELMULTI:case SIOCSIFADDR:case SIOCSIFMEDIA:return 0;
 default:{static unsigned long seen[24];static unsigned ns;bool known=false;for(unsigned i=0;i<ns;i++)if(seen[i]==cmd){known=true;break;}
   if(!known&&ns<24){seen[ns++]=cmd;IOLog("WIFI-MOD: D232 interface request %lx not handled (EOPNOTSUPP)\n",cmd);}return EOPNOTSUPP;}
 }
}

/* ---- DHCP probe: a DISCOVER every 4 s while the link is up; what comes back is logged (the configuration agent does the real DHCP) ---- */
static uint16_t mzaIpSum(const uint8_t *p,unsigned n){uint32_t s=0;for(unsigned i=0;i+1<n;i+=2)s+=(uint32_t)p[i]<<8|p[i+1];while(s>>16)s=(s&0xffff)+(s>>16);return (uint16_t)~s;}
static void mzaDhcpDiscover(void){
 uint8_t f[342];memset(f,0,sizeof f);
 memset(f,0xff,6);memcpy(f+6,gMzaMac,6);f[12]=0x08;f[13]=0x00;
 uint8_t *ip=f+14,*udp=ip+20,*b=udp+8;
 const unsigned bootp=300,udplen=8+bootp,iplen=20+udplen;
 ip[0]=0x45;ip[2]=(uint8_t)(iplen>>8);ip[3]=(uint8_t)iplen;ip[8]=64;ip[9]=17;memset(ip+16,0xff,4);
 const uint16_t cs=mzaIpSum(ip,20);ip[10]=(uint8_t)(cs>>8);ip[11]=(uint8_t)cs;
 udp[0]=0;udp[1]=68;udp[2]=0;udp[3]=67;udp[4]=(uint8_t)(udplen>>8);udp[5]=(uint8_t)udplen;
 b[0]=1;b[1]=1;b[2]=6;b[4]=(uint8_t)(gMzaXid>>24);b[5]=(uint8_t)(gMzaXid>>16);b[6]=(uint8_t)(gMzaXid>>8);b[7]=(uint8_t)gMzaXid;b[10]=0x80;memcpy(b+28,gMzaMac,6);
 uint8_t *o=b+236;o[0]=99;o[1]=130;o[2]=83;o[3]=99;o+=4;
 *o++=53;*o++=1;*o++=1;                         /* DISCOVER */
 *o++=61;*o++=7;*o++=1;memcpy(o,gMzaMac,6);o+=6; /* client identifier */
 *o++=55;*o++=6;*o++=1;*o++=3;*o++=6;*o++=15;*o++=28;*o++=51;
 *o++=255;
 const int r=nw_wifi_tx(f,14+iplen);
 IOLog("WIFI-MOD: DHCP DISCOVER sent (try %u) -> %d\n",(unsigned)gMzaDhcpTries+1,r);
}
static void mzaDhcpRx(const uint8_t *eth,size_t len){
 if(len<14+20+8+240||eth[12]!=0x08||eth[13]!=0x00)return;
 const uint8_t *ip=eth+14;if((ip[0]>>4)!=4||ip[9]!=17)return;
 const unsigned ihl=(ip[0]&15)*4;if(len<14+ihl+8+240)return;
 const uint8_t *udp=ip+ihl;if(udp[2]!=0||udp[3]!=68)return;
 const uint8_t *b=udp+8;if(b[0]!=2)return;
 const uint32_t xid=(uint32_t)b[4]<<24|(uint32_t)b[5]<<16|(uint32_t)b[6]<<8|b[7];if(xid!=gMzaXid)return;
 if(b[236]!=99||b[237]!=130||b[238]!=83||b[239]!=99)return;
 unsigned type=0,lease=0;const uint8_t *router=nullptr,*dns=nullptr,*mask=nullptr,*server=nullptr;
 const uint8_t *end=eth+len;
 for(const uint8_t *o=b+240;o<end&&*o!=255;){if(*o==0){++o;continue;}if(o+2>end)break;const unsigned l=o[1];if(o+2+l>end)break;
  switch(*o){case 53:type=o[2];break;case 1:mask=o+2;break;case 3:router=o+2;break;case 6:dns=o+2;break;case 54:server=o+2;break;case 51:lease=(unsigned)o[2]<<24|(unsigned)o[3]<<16|(unsigned)o[4]<<8|o[5];break;}
  o+=2+l;}
 const uint8_t *y=b+16;++gMzaDhcpOffers;
 IOLog("WIFI-MOD: DHCP %s: address %u.%u.%u.%u mask %u.%u.%u.%u router %u.%u.%u.%u dns %u.%u.%u.%u server %u.%u.%u.%u lease %u s\n",type==2?"OFFER":type==5?"ACK":"reply",
  y[0],y[1],y[2],y[3],mask?mask[0]:0,mask?mask[1]:0,mask?mask[2]:0,mask?mask[3]:0,router?router[0]:0,router?router[1]:0,router?router[2]:0,router?router[3]:0,
  dns?dns[0]:0,dns?dns[1]:0,dns?dns[2]:0,dns?dns[3]:0,server?server[0]:0,server?server[1]:0,server?server[2]:0,server?server[3]:0,lease);
}

/* ---- receive: a frame from the module goes to the stack as a packet with the Ethernet header apart ---- */
static void mzaNetRx(const uint8_t *eth,size_t length){
 if(length>=14+20+8+240)mzaDhcpRx(eth,length);
 mzaDnsLog("RX",eth,length);
 if(!gMzaIf||length<14||length>2000)return;
 mbuf_t m=nullptr;if(mbuf_allocpacket(MBUF_DONTWAIT,length,nullptr,&m)||!m){++gMzaRxDropped;return;}
 size_t off=0;for(mbuf_t n=m;n&&off<length;n=mbuf_next(n)){const size_t room=mbuf_maxlen(n);const size_t take=length-off<room?length-off:room;memcpy(mbuf_data(n),eth+off,take);mbuf_setlen(n,take);off+=take;}
 if(off!=length){mbuf_freem(m);++gMzaRxDropped;return;}
 mbuf_pkthdr_setlen(m,length);mbuf_pkthdr_setrcvif(m,gMzaIf);{bpf_packet_func tf=gMzaTapFn;if(tf&&(gMzaTapMode&1))tf(gMzaIf,m);}
 mbuf_pkthdr_setheader(m,mbuf_data(m));mbuf_adj(m,14);mbuf_setnextpkt(m,nullptr);
 struct ifnet_stat_increment_param inc;memset(&inc,0,sizeof inc);inc.packets_in=1;inc.bytes_in=(uint32_t)length;
 if(ifnet_input(gMzaIf,m,&inc))++gMzaRxDropped;else ++gMzaRxFrames;
}
static void mzaNetRxFlush(void){}
static void mzaOnScanDoneBoth(void){gMzaScanDone=1;on_scan_done();}
static const struct nw_wifi_events mzaNetEvents={mzaOnScanDoneBoth,on_connect_done,on_link_lost,mzaNetRx,mzaNetRxFlush,nullptr,on_link_update};

static void mzaRxWatch(uint64_t now,bool up){
 if(!up){gMzaUpAt=0;}
 else if(!gMzaUpAt){gMzaUpAt=now;gMzaRxAtUp=gMzaRxFrames;}
 if(gMzaRetryAt&&now>=gMzaRetryAt){
  gMzaRetryAt=0;
  if(gLast.valid){
   gAssocResult=kAssocPending;gUserJoin=true;gLinkSuppressed=false;__atomic_store_n(&gJoinPending,true,__ATOMIC_RELEASE);
   const int r=nw_wifi_connect(gLast.ssid,gLast.ssidLen,gLast.hasBssid?gLast.bssid:nullptr,gLast.passLen?gLast.pass:nullptr,gLast.passLen);
   IOLog("WIFI-MOD: join repeated -> %d\n",r);gMzaUpAt=0;
  }
  return;
 }
 if(!up||!gMzaUpAt)return;
 if(gMzaRxFrames>gMzaRxAtUp){if(gLast.valid||gMzaRetries){memset(&gLast,0,sizeof gLast);gMzaRetries=0;}return;}   /* data arrives: the password is forgotten */
 if(gLast.valid&&now-gMzaUpAt>8000){
  if(gMzaRetries<2){++gMzaRetries;IOLog("WIFI-MOD: link up for 8 s without a single frame received: leaving and joining again (%u)\n",gMzaRetries);disconnect_user();gMzaRetryAt=now+1500;}
  else memset(&gLast,0,sizeof gLast);
 }
}
static bool mzaNetStart(const uint8_t mac[6]){
 if(gMzaIf)return true;
 memcpy(gMzaMac,mac,6);
 struct ifnet_init_eparams p;memset(&p,0,sizeof p);
 p.ver=IFNET_INIT_CURRENT_VERSION;p.len=sizeof p;p.flags=IFNET_INIT_LEGACY|IFNET_INIT_NX_NOAUTO;p.name="en";p.unit=0;p.family=IFNET_FAMILY_ETHERNET;p.subfamily=IFNET_SUBFAMILY_WIFI;p.type=IFT_ETHER;
 p.output=mzaIfOutput;p.demux=ether_demux;p.add_proto=ether_add_proto;p.del_proto=ether_del_proto;p.check_multi=ether_check_multi;p.framer=ether_frameout;
 p.ioctl=mzaIfIoctl;p.event=mzaIfEvent;p.set_bpf_tap=mzaSetBpfTap;static const uint8_t bcast[6]={0xff,0xff,0xff,0xff,0xff,0xff};p.broadcast_addr=bcast;p.broadcast_len=6;
 ifnet_t ifp=nullptr;errno_t e=ifnet_allocate_extended(&p,&ifp);
 if(e||!ifp){IOLog("WIFI-MOD: ifnet allocation failed: %d\n",e);return false;}
 ifnet_set_mtu(ifp,1500);ifnet_set_flags(ifp,IFF_BROADCAST|IFF_SIMPLEX|IFF_MULTICAST,0xffff);ifnet_set_baudrate(ifp,54000000ULL);
 ifnet_set_hdrlen(ifp,14);ifnet_set_addrlen(ifp,6);ifnet_set_eflags(ifp,IFEF_ENQUEUE_MULTI,IFEF_ENQUEUE_MULTI);
 e=ifnet_attach(ifp,nullptr);if(e){IOLog("WIFI-MOD: ifnet attach failed: %d\n",e);ifnet_release(ifp);return false;}
 ifnet_set_lladdr(ifp,mac,6);
 e=bpf_attach(ifp,DLT_EN10MB,14,nullptr,nullptr);if(e)IOLog("WIFI-MOD: packet filter attach failed: %d\n",e);
 gMzaIf=ifp;ifnet_set_flags(ifp,IFF_UP,IFF_UP);
 nw_wifi_set_events(&mzaNetEvents);
 mzaPublishRegistry("en0");
 {const IORegistryPlane *dt=IORegistryEntry::getPlane("IODeviceTree");   /* the system derives the private Wi-Fi addresses from these */
  if(IORegistryEntry *chosen=IORegistryEntry::fromPath("/chosen",dt)){chosen->setProperty("mac-address-wifi0",gMzaMac,6);chosen->release();}
  if(IORegistryEntry *wlan=IORegistryEntry::fromPath("/arm-io/wlan",dt)){wlan->setProperty("local-mac-address",gMzaMac,6);wlan->release();}}
 IOLog("WIFI-MOD: en0 is up, hardware address %02x:%02x:%02x:%02x:%02x:%02x\n",mac[0],mac[1],mac[2],mac[3],mac[4],mac[5]);
 return true;
}
static void mzaNetReport(void){
 if(!gMzaIf)return;
 {static unsigned calls;if((calls++)%6)return;}   /* D239: once a minute instead of every 10 s */
 char text[48]="none";ifaddr_t *list=nullptr;
 if(!ifnet_get_address_list_family(gMzaIf,&list,AF_INET)&&list){
  if(list[0]){struct sockaddr_in a;memset(&a,0,sizeof a);
   if(!ifaddr_address(list[0],reinterpret_cast<struct sockaddr*>(&a),sizeof a)){const uint8_t *b=reinterpret_cast<const uint8_t*>(&a.sin_addr);snprintf(text,sizeof text,"%u.%u.%u.%u",b[0],b[1],b[2],b[3]);}}
  ifnet_free_address_list(list);}
 struct ifnet_stats_param st;memset(&st,0,sizeof st);ifnet_stat(gMzaIf,&st);
 IOLog("WIFI-MOD: en0 address %s; stack in %llu out %llu; module rx %u dropped %u tx %u refused %u; DHCP replies %u\n",text,(unsigned long long)st.packets_in,(unsigned long long)st.packets_out,
  gMzaRxFrames,gMzaRxDropped,gMzaTxFrames,gMzaTxRefused,gMzaDhcpOffers);
}
