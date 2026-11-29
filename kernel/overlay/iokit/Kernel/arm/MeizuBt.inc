/* D243 Bluetooth stage 1 (serial "bt"): WCN7850 Bluetooth on QUPv3 wrapper 2 SE6 (0x898000, GPIO24 CTS, 25 RTS, 26 TX, 27 RX),
 * BT_EN GPIO17, SW_CTRL GPIO18 (device tree bt_kiwi, qcom,qup_uart@898000). Polled FIFO mode, no interrupt, no DMA, 115200 8N1 with RTS/CTS.
 * Register layout from Linux qcom-geni-se.c / qcom_geni_serial.c, clock votes and DFS levels from gcc-sm8650.c / clk-rcg2.c.
 * It reads the serial engine's identity, powers the Bluetooth half of the chip and sends HCI Reset and the QCA version request; every
 * reply byte is logged. No firmware download yet (stage 2). Shared WCN rails stay as the Wi-Fi bring-up left them. */
#include "MeizuBtFw.h"
#include <sys/kern_control.h>
#include <sys/kpi_mbuf.h>
#include <sys/conf.h>
#include <miscfs/devfs/devfs.h>
namespace MeizuBt {
static volatile uint32_t *se,*gccVote,*gccS6,*wrap;
static bool ready;
static unsigned rxDepth=16,txDepth=16;
static inline uint32_t rd(volatile uint32_t *b,uint32_t o){return mzwRd(b,o);}
static inline void wr(volatile uint32_t *b,uint32_t o,uint32_t v){mzwWr(b,o,v);}
static uint64_t nowUs(){uint64_t ns=0;absolutetime_to_nanoseconds(mach_absolute_time(),&ns);return ns/1000;}
static void hex(const char *what,const uint8_t *p,unsigned n){
 char l[200];unsigned u=0;for(unsigned i=0;i<n && u+4<sizeof l;i++)u+=(unsigned)snprintf(l+u,sizeof l-u,"%02x ",p[i]);
 l[u]=0;IOLog("MEIZU BT: %s (%u bytes): %s\n",what,n,u?l:"-");
}
/* clk-rcg2.c DFS: PERF_DFSR(l) = src[10:8] mode[13:12] hid[4:0]; M/N registers when mode != 0 (N holds ~(N-M)). Parent map 10:
 * 0 TCXO 19.2 MHz, 1 GPLL0 600 MHz, 2 GPLL7 (unused here), 6 GPLL0 even 300 MHz. */
static uint32_t levelHz(unsigned l){
 const uint32_t cfg=rd(gccS6,0x1c+4*l);const unsigned src=(cfg>>8)&7,hid=cfg&0x1f,mode=(cfg>>12)&3;
 uint64_t parent=src==0?19200000ull:src==1?600000000ull:src==6?300000000ull:0;if(!parent)return 0;
 uint64_t r=parent;if(hid)r=r*2/(hid+1);
 if(mode){const uint32_t m=rd(gccS6,0x5c+4*l)&0xffff,n=((~rd(gccS6,0x9c+4*l))&0xffff)+m;if(!n)return 0;r=r*m/n;}
 return (uint32_t)r;
}
static bool setBaud(uint32_t baud){
 const uint32_t ver=rd(wrap,4);const unsigned major=(ver>>28)&0xf,minor=(ver>>16)&0xfff;
 const unsigned sampling=(major>2 || (major==2 && minor>=5))?16:32;const uint64_t want=(uint64_t)baud*sampling;
 unsigned best=99,bestDiv=0;uint64_t bestErr=~0ull;
 for(unsigned l=0;l<8;l++){const uint64_t r=levelHz(l);if(!r || r<want)continue;
  const uint64_t div=(r+want-1)/want;if(!div || div>0xfff)continue;const uint64_t got=r/div,err=got>want?got-want:want-got;
  if(err*100<=want && err<bestErr){bestErr=err;best=l;bestDiv=(unsigned)div;}}
 if(best>7){
  /* D244: DFS is off on this RCG (CMD_DFSR bit 0 clear) and it runs from the 19.2 MHz crystal. Program it like clk-rcg2 does:
   * M = 384, N register = ~(N-M), D register = ~N (50% duty), CFG = HW_CLK_CTRL kept | mode dual-edge | src 6 | hid 1, then UPDATE. */
  if(rd(gccS6,0x14)&1u){IOLog("MEIZU BT: DFS on but no level gives %u baud\n",baud);return false;}
  const bool fast=baud==3000000u;   /* D284: 48 MHz = 300 MHz * 4 / 25 for 3 Mbps */
  const uint32_t m=fast?4:384,n=fast?25:15625,cfg=(rd(gccS6,4)&(1u<<20))|(2u<<12)|(6u<<8)|1u;
  wr(gccS6,8,m);wr(gccS6,0xc,(~(n-m))&0xffffu);wr(gccS6,0x10,(~n)&0xffffu);wr(gccS6,4,cfg);wr(gccS6,0,rd(gccS6,0)|1u);
  unsigned t=0;for(;t<1000 && (rd(gccS6,0)&1u);t++)IODelay(10);
  const uint64_t r=fast?48000000ull:7372800ull,div=(r+want-1)/want;
  IOLog("MEIZU BT: D244 RCG -> %llu Hz (cmd %x cfg %x m %x n %x d %x, update %s), divider %llu\n",(unsigned long long)r,rd(gccS6,0),rd(gccS6,4),rd(gccS6,8),rd(gccS6,0xc),rd(gccS6,0x10),t<1000?"done":"STUCK",(unsigned long long)div);
  if(t>=1000 || r%want)return false;
  wr(se,0x48,1u|((uint32_t)div<<4));wr(se,0x4c,1u|((uint32_t)div<<4));wr(se,0x7c,0);
  IOLog("MEIZU BT: %u baud = %llu Hz / %llu / %u (QUP %u.%u)\n",baud,(unsigned long long)r,(unsigned long long)div,sampling,major,minor);
  return true;
 }
 wr(se,0x48,1u|(bestDiv<<4));wr(se,0x4c,1u|(bestDiv<<4));wr(se,0x7c,best&7u);
 IOLog("MEIZU BT: %u baud = level %u (%u Hz) / %u / %u (QUP %u.%u)\n",baud,best,levelHz(best),bestDiv,sampling,major,minor);
 return true;
}
static unsigned rxPoll(uint8_t *out,unsigned cap,unsigned waitMs){
 unsigned n=0;const uint64_t end=nowUs()+waitMs*1000ull;
 while(nowUs()<end && n<cap){
  const uint32_t st=rd(se,0x804),wc=st&0x1ffffffu;
  if(!wc){IODelay(200);continue;}
  const bool last=st>>31;const unsigned lb=(st>>28)&7;
  for(uint32_t w=0;w<wc;w++){const uint32_t v=rd(se,0x780);unsigned k=(w==wc-1 && last && lb)?lb:4;
   for(unsigned b=0;b<k && n<cap;b++)out[n++]=(uint8_t)(v>>(8*b));}
  wr(se,0x648,rd(se,0x640));
 }
 return n;
}
static bool tx(const uint8_t *p,unsigned len){
 for(unsigned t=0;t<100 && (rd(se,0x40)&1u);t++)IODelay(100);
 wr(se,0x618,1u);wr(se,0x270,len);wr(se,0x600,1u<<27);
 for(unsigned i=0;i<len;i+=4){uint32_t v=0;for(unsigned b=0;b<4 && i+b<len;b++)v|=(uint32_t)p[i+b]<<(8*b);
  for(unsigned t=0;t<1000 && (rd(se,0x800)&0x0fffffffu)>=txDepth;t++)IODelay(50);
  wr(se,0x700,v);}
 for(unsigned t=0;t<1000;t++){if((rd(se,0x610)&1u) || (!(rd(se,0x40)&1u) && !(rd(se,0x800)&0x0fffffffu))){wr(se,0x618,1u);return true;}IODelay(100);}
 IOLog("MEIZU BT: TX of %u bytes not done in 100 ms (M_IRQ %x STATUS %x TX_FIFO %x IOS %x) -> cancel\n",len,rd(se,0x610),rd(se,0x40),rd(se,0x800),rd(se,0x908));
 wr(se,0x604,4u);IODelay(1000);if(rd(se,0x40)&1u){wr(se,0x604,2u);IODelay(1000);}
 wr(se,0x618,0xffffffffu);return false;
}
/* D244: H4 event reader on top of the FIFO poll: skips stray bytes (IBS 0xfc/0xfd/0xfe) and returns one event (code, payload). */
static uint8_t rxBuf[512];static unsigned rxHave,rxPos;
static int rxByte(uint64_t endUs){
 for(;;){if(rxPos<rxHave)return rxBuf[rxPos++];
  if(nowUs()>=endUs)return -1;
  rxHave=rxPoll(rxBuf,sizeof rxBuf,1);rxPos=0;}
}
/* D246: H4 packet reader. 0xfd is the controller's in-band wake-up indication and is answered with 0xfc (wake-up ack), as hci_qca does;
 * 0xfc / 0xfe are skipped; ACL (type 2, the controller's log stream) and SCO (type 3) packets are skipped by their length; an event
 * (type 4) is returned as (code, payload). */
static unsigned gIbsAcks,gSkippedAcl,gStray;
static int event(uint8_t *payload,unsigned cap,unsigned *len,unsigned ms){
 const uint64_t end=nowUs()+ms*1000ull;
 for(;;){
  const int t=rxByte(end);if(t<0)return -1;
  if(t==0xfd){static const uint8_t ack=0xfc;tx(&ack,1);gIbsAcks++;continue;}
  if(t==0xfc || t==0xfe)continue;
  if(t==0x02 || t==0x03){
   unsigned hdr=t==2?4:3,h[4]={};for(unsigned i=0;i<hdr;i++){const int v=rxByte(end);if(v<0)return -1;h[i]=(unsigned)v;}
   const unsigned n=t==2?(h[2]|(h[3]<<8)):h[2];for(unsigned i=0;i<n;i++)if(rxByte(end)<0)return -1;
   gSkippedAcl++;continue;}
  if(t!=0x04){gStray++;continue;}
  const int code=rxByte(end),n=code<0?-1:rxByte(end);if(n<0)return -1;
  unsigned k=0;for(;k<(unsigned)n;k++){const int v=rxByte(end);if(v<0)return -1;if(k<cap)payload[k]=(uint8_t)v;}
  *len=k<cap?k:cap;return code;
 }
}
/* D246: send one H4 command and wait for the Command Complete (or Command Status) carrying its opcode. */
static bool command(const char *name,const uint8_t *p,unsigned len,unsigned waitMs){
 hex(name,p,len);
 if(!tx(p,len)){IOLog("MEIZU BT: %s: UART write failed\n",name);return false;}
 const uint16_t op=(uint16_t)(p[1]|(p[2]<<8));const uint64_t end=nowUs()+waitMs*1000ull;
 uint8_t ev[64];unsigned el=0;unsigned other=0;
 while(nowUs()<end){
  const int code=event(ev,sizeof ev,&el,(unsigned)((end-nowUs())/1000+1));
  if(code<0)break;
  if(code==0x0e && el>=3 && (uint16_t)(ev[1]|(ev[2]<<8))==op){hex("  complete",ev,el);IOLog("MEIZU BT: %s: status %02x (skipped log %u, ibs acks %u, other %u)\n",name,el>3?ev[3]:0xff,gSkippedAcl,gIbsAcks,other);return el>3 && ev[3]==0;}
  if(code==0x0f && el>=4 && (uint16_t)(ev[2]|(ev[3]<<8))==op){IOLog("MEIZU BT: %s: command status %02x\n",name,ev[0]);return ev[0]==0;}
  ++other;if(other<=2)hex("  other event",ev,el);
 }
 IOLog("MEIZU BT: %s: no reply in %u ms (skipped log %u, ibs acks %u, other %u)\n",name,waitMs,gSkippedAcl,gIbsAcks,other);return false;
}
static int vendorCmd(const uint8_t *data,unsigned n,bool wait,uint8_t *ev,unsigned *evLen,unsigned ms){
 uint8_t c[260];if(n+4>sizeof c)return -2;c[0]=0x01;c[1]=0x00;c[2]=0xfc;c[3]=(uint8_t)n;memcpy(c+4,data,n);
 if(!tx(c,n+4))return -3;
 if(!wait)return 0;
 return event(ev,64,evLen,ms);
}
static bool download(const char *what,const uint8_t *data,unsigned size,unsigned mode){
 const uint64_t t0=nowUs();unsigned seg=0,acked=0;uint8_t ev[64];unsigned el=0;
 for(unsigned off=0;off<size;seg++){
  const unsigned n=size-off<243?size-off:243;off+=n;const bool last=off>=size || n<243;
  uint8_t c[245];c[0]=0x1e;c[1]=(uint8_t)n;memcpy(c+2,data+off-n,n);
  const bool wait=last || !(mode==1 || mode==3);
  const int code=vendorCmd(c,n+2,wait,ev,&el,wait?2000:0);
  if(code<-1){IOLog("MEIZU BT: %s segment %u: UART write failed (%d)\n",what,seg,code);return false;}
  if(wait){if(code<0){IOLog("MEIZU BT: %s segment %u: no event in 2 s\n",what,seg);return false;}
   ++acked;if(last || seg<2)hex(code==0x0e?"  segment ack (command complete)":"  segment ack (other event)",ev,el);}
 }
 IOLog("MEIZU BT: %s downloaded: %u bytes, %u segments, %u acked, %llu ms\n",what,size,seg,acked,(unsigned long long)((nowUs()-t0)/1000));
 return true;
}
static uint8_t gOperCode;   /* D284: QCA baud rate code in use (0 = 115200, 0x0e = 3000000) */
static void stage2(void){
 uint8_t ev[64];unsigned el=0;const uint8_t ver=0x19;
 int code=vendorCmd(&ver,1,true,ev,&el,500);
 if(code<0){IOLog("MEIZU BT: version request: no event\n");return;}
 hex("version event",ev,el);
 /* WCN7850 answers in Command Complete: 01 00 fc status 00(cresp) 19(rtype) product[4] soc[4] rom[2] patch[2] */
 if(code==0x0e && el>=19)IOLog("MEIZU BT: product %02x%02x%02x%02x soc %02x%02x%02x%02x rom %02x%02x patch %02x%02x\n",ev[9],ev[8],ev[7],ev[6],ev[13],ev[12],ev[11],ev[10],ev[15],ev[14],ev[17],ev[16]);
 const unsigned mode=mz_bt_patch_len>14?mz_bt_patch[14]:0;
 IOLog("MEIZU BT: patch TLV type %u, download mode %u\n",mz_bt_patch[0],mode);
 if(!download("rampatch hmtbtfw20.tlv",mz_bt_patch,mz_bt_patch_len,mode))return;
 /* NVM: tag 17 (HCI): software in-band sleep off (bit 7 of byte 0 cleared, no IBS handling here) and UART baud 0 = 115200. */
 uint8_t *nvm=(uint8_t*)IOMallocData(mz_bt_nvm_len);if(!nvm)return;memcpy(nvm,mz_bt_nvm,mz_bt_nvm_len);
 {unsigned base=4,len=(nvm[1]|(nvm[2]<<8)|(nvm[3]<<16));if(nvm[0]==4){base=8;len=(nvm[5]|(nvm[6]<<8)|(nvm[7]<<16));}
  unsigned idx=0,tags=0;bool hci=false;
  while(nvm[base-4]==2 && idx+12<=len && base+idx+12<=mz_bt_nvm_len){
   const unsigned id=nvm[base+idx]|(nvm[base+idx+1]<<8),tl=nvm[base+idx+2]|(nvm[base+idx+3]<<8);
   if(base+idx+12+tl>mz_bt_nvm_len)break;
   if(id==17 && tl>=3){uint8_t *d=nvm+base+idx+12;IOLog("MEIZU BT: NVM HCI tag %02x %02x %02x -> ",d[0],d[1],d[2]);d[0]&=0x7f;d[1]=gOperCode;IOLog("%02x %02x %02x\n",d[0],d[1],d[2]);hci=true;}
   idx+=12+tl;++tags;}
  IOLog("MEIZU BT: NVM type %u, %u tags, HCI tag %s\n",nvm[base-4],tags,hci?"patched":"NOT FOUND");}
 const bool ok=download("NVM hmtnv20.bin",nvm,mz_bt_nvm_len,0);IOFreeData(nvm,mz_bt_nvm_len);if(!ok)return;
 IOSleep(100);
 static const uint8_t reset[]={0x01,0x03,0x0c,0x00},lver[]={0x01,0x01,0x10,0x00},addr[]={0x01,0x09,0x10,0x00};
 command("HCI Reset after firmware",reset,sizeof reset,500);
 command("HCI Read Local Version",lver,sizeof lver,300);
 command("HCI Read BD_ADDR",addr,sizeof addr,300);
 /* D245: stop the controller streaming debug log packets (btqca qca_disable_soc_logging: 0xfc17 sub-op 0x14) and give it an address
  * (qca_set_bdaddr: 0xfc14 with the six bytes in text order; 02:4d:5a:21:00:01 is locally administered). */
 static const uint8_t nolog[]={0x01,0x17,0xfc,0x02,0x14,0x00},setaddr[]={0x01,0x14,0xfc,0x06,0x02,0x4d,0x5a,0x21,0x00,0x01};
 command("QCA disable SoC logging",nolog,sizeof nolog,500);
 command("QCA set BD_ADDR 02:4d:5a:21:00:01",setaddr,sizeof setaddr,500);
 IODelay(200000);command("HCI Read BD_ADDR (after set)",addr,sizeof addr,300);
 IOLog("MEIZU BT: D246 stage 2 done\n");
}

/* D247 groundwork for iOS 16.5 BlueTool (a Broadcom-oriented stack: BT_UART default "com.apple.uart.bluetooth", cdev nodes /dev/btwake,
 * /dev/btreset, /dev/btpoweroff). Once the controller has its firmware (stage 2) this exposes it to userland: a kernel control socket
 * (stream) carries H4 bytes both ways, a polled packet pump takes complete H4 packets from the UART (answering the controller's in-band
 * 0xfd wake-up with 0xfc, dropping packets while nobody is connected), and the three device nodes accept open/close/read/write without
 * touching the chip. Every control event and the first 600 packets are logged ("MEIZU BT hci ...") so the real BlueTool start-up
 * sequence can be read from the serial log. Nothing here changes what BlueTool sends: it is forwarded as is. */
/* D269: BlueTool and bluetoothd both connect (bluetoothd got EBUSY from the single-client version and aborted with reason 1201 right after its connect). Up to four
 * clients, per connection (kern_ctl_ref, unit); every controller packet goes to all of them, anything any of them sends goes to the UART. */
struct BtSlot{kern_ctl_ref ref;uint32_t unit;int used;};static BtSlot gSlots[4];static kern_ctl_ref gRefs[2];static IOLock *gTxLock;

static unsigned gTraceLeft=1500,gRxPkts,gTxPkts,gRxDrop,gEnqFail,gBridgeStarted;
static void trace(const char *dir,const uint8_t *p,unsigned n){
 if(!gTraceLeft)return;if(p[0]==0x02||p[0]==0x03||(n>=2&&p[0]==0x04&&p[1]==0x13)){static unsigned data;if(++data>40)return;}--gTraceLeft;char l[100];unsigned u=0;for(unsigned i=0;i<n && i<28 && u+4<sizeof l;i++)u+=(unsigned)snprintf(l+u,sizeof l-u,"%02x ",p[i]);l[u]=0;
 IOLog("MEIZU BT hci %s %u: %s%s\n",dir,n,l,n>28?"...":"");
}
/* D285: AVDTP stream signalling seen on the HCI link (who asks for START/SUSPEND/OPEN/CLOSE/ABORT, and the answers): short single-packet L2CAP frames on a dynamic
 * channel whose second byte is one of those signal ids. "first play silent until pause/play" needs to know whether the headset started the stream on its own. */
static void avdtpNote(const char *dir,const uint8_t *p,unsigned n){
 if(n<11 || p[0]!=0x02)return;const unsigned l2=p[5]|(p[6]<<8),cid=p[7]|(p[8]<<8);if(l2<2 || l2>3 || cid<0x40)return;
 const unsigned pt=(p[9]>>2)&3,mt=p[9]&3,sig=p[10]&0x3f;if(pt)return;
 const char *nm=sig==3?"SET_CONFIG":sig==6?"OPEN":sig==7?"START":sig==8?"CLOSE":sig==9?"SUSPEND":sig==10?"ABORT":nullptr;if(!nm)return;
 static unsigned said;if(said>=300)return;++said;
 IOLog("MEIZU BT AVDTP %s %s %s (label %u, cid %04x, seid %u)\n",dir,nm,mt==0?"command":mt==2?"accept":mt==3?"reject":"general reject",p[9]>>4,cid,l2>2?(p[11]>>2):0);
}
static void lockedTx(const uint8_t *p,unsigned n){IOLockLock(gTxLock);(void)tx(p,n);IOLockUnlock(gTxLock);}
extern "C" {void meizu_bt_sk_rx(const uint8_t *,unsigned);int meizu_bt_sk_connected(void);int meizu_bt_sk_uuid(uint8_t *);void meizu_bt_sk_start(void);}
static uint16_t gVscOp[8];static uint8_t gVscP0[8];static unsigned gVscN;   /* D276: first parameter byte of the last vendor commands, echoed by the synthesised replies */
static void vscNote(const uint8_t *p,unsigned n){if(n>=5 && p[0]==1 && p[2]>=0xfc){const uint16_t op=(uint16_t)(p[1]|(p[2]<<8));unsigned i=0;for(;i<gVscN && gVscOp[i]!=op;i++){}if(i==gVscN){if(gVscN<8)++gVscN;else i=7;}gVscOp[i]=op;gVscP0[i]=p[4];}}
/* D279: bluetoothd starts LE scans/advertising/connections with own address type "random" and relies on a Broadcom vendor command (0xfd4e) to have set the random address; the
 * Qualcomm controller never received one and answers LE Set Scan Parameters/Enable with 0x0c (command disallowed), which bluetoothd treats as fatal. The controller's own public
 * address (02:4d:5a:21:00:01) is used instead: own address type random (1) / resolvable (2,3) becomes public (0) in the commands that carry it. */
extern "C" void meizu_bt_uart_tx(const uint8_t *p,unsigned n){
 avdtpNote("phone->headset",p,n);
 uint8_t cp[300];
 if(n>=10 && n<=sizeof cp && p[0]==1 && p[2]==0x20){
  memcpy(cp,p,n);const unsigned op=cp[1]|(cp[2]<<8);unsigned at=0;
  if(op==0x200b || op==0x2006)at=9;else if(op==0x200d && n>=17)at=16;
  if(at && at<n && cp[at]!=0){static unsigned said;if(said<20){++said;IOLog("MEIZU BT: shim: LE command %04x own address type %u -> 0\n",op,cp[at]);}cp[at]=0;}
  p=cp;
 }
 trace("tx",p,n);++gTxPkts;vscNote(p,n);lockedTx(p,n);}   /* D271: packets from the Skywalk channel */
static errno_t ctlConnect(kern_ctl_ref ref,struct sockaddr_ctl *sac,void **){
 const int which=ref==gRefs[1]?1:0;int slot=-1;
 for(int i=0;i<4;i++)if(!gSlots[i].used){slot=i;break;}
 if(slot<0){IOLog("MEIZU BT: control connect refused (4 clients)\n");return EBUSY;}
 gSlots[slot].ref=ref;gSlots[slot].unit=sac->sc_unit;gSlots[slot].used=1;
 IOLog("MEIZU BT: control connect %s unit %u pid %d slot %d\n",which?"uart.sk.bluetooth":"uart.bluetooth",(unsigned)sac->sc_unit,proc_selfpid(),slot);return 0;
}
static errno_t ctlDisconnect(kern_ctl_ref ref,u_int32_t unit,void *){
 for(int i=0;i<4;i++)if(gSlots[i].used && gSlots[i].ref==ref && gSlots[i].unit==unit)gSlots[i].used=0;
 IOLog("MEIZU BT: control disconnect unit %u (tx %u rx %u dropped %u)\n",(unsigned)unit,gTxPkts,gRxPkts,gRxDrop);return 0;}
static errno_t ctlSend(kern_ctl_ref,u_int32_t,void *,mbuf_t m,int){
 uint8_t buf[2048];unsigned n=0;
 for(mbuf_t c=m;c;c=mbuf_next(c)){const size_t l=mbuf_len(c);if(n+l>sizeof buf){IOLog("MEIZU BT: control send larger than %u bytes, truncated\n",(unsigned)sizeof buf);break;}memcpy(buf+n,mbuf_data(c),l);n+=(unsigned)l;}
 mbuf_freem(m);if(!n)return 0;
 trace("tx",buf,n);++gTxPkts;lockedTx(buf,n);return 0;
}
static errno_t ctlSetopt(kern_ctl_ref,u_int32_t,void *,int opt,void *data,size_t len){
 uint32_t v=0;if(data && len>=4)memcpy(&v,data,4);IOLog("MEIZU BT: control setopt %d len %u first word %x\n",opt,(unsigned)len,v);return 0;
}
static errno_t ctlGetopt(kern_ctl_ref,u_int32_t,void *,int opt,void *data,size_t *len){
 IOLog("MEIZU BT: control getopt %d len %u\n",opt,len?(unsigned)*len:0);
 if(opt==0x40105412 && data && len && *len>=16){const int e=meizu_bt_sk_uuid((uint8_t *)data);if(!e){*len=16;IOLog("MEIZU BT: control getopt -> Skywalk nexus UUID\n");return 0;}IOLog("MEIZU BT: no nexus yet (%d)\n",e);return e;}
 if(len)*len=0;return 0;}
/* one complete H4 packet from the controller into pk, 0 on timeout; skips the in-band bytes */
static unsigned readPacket(uint8_t *pk,unsigned cap){
 const uint64_t end=nowUs()+300000;int t;
 for(;;){
  t=rxByte(end);if(t<0)return 0;
  if(t==0xfd){static const uint8_t ack=0xfc;lockedTx(&ack,1);continue;}
  if(t==0xfc || t==0xfe)continue;
  break;
 }
 unsigned hdr,n=0;pk[n++]=(uint8_t)t;
 if(t==0x04)hdr=2;else if(t==0x02)hdr=4;else if(t==0x03)hdr=3;else {IOLog("MEIZU BT: stray byte %02x on the UART\n",t);return 0;}
 for(unsigned i=0;i<hdr;i++){const int v=rxByte(end);if(v<0)return 0;pk[n++]=(uint8_t)v;}
 const unsigned body=t==0x04?pk[2]:t==0x02?(pk[3]|(pk[4]<<8)):pk[3];
 if(n+body>cap){IOLog("MEIZU BT: packet of %u bytes larger than the buffer\n",n+body);return 0;}
 for(unsigned i=0;i<body;i++){const int v=rxByte(end);if(v<0)return 0;pk[n++]=(uint8_t)v;}
 return n;
}
static void pump(void *,wait_result_t){
 static uint8_t pk[1100];
 for(;;){
  if(!(rd(se,0x804)&0x1ffffffu) && rxPos>=rxHave){IOSleep(meizu21_screen_off()?5:1);continue;}
  unsigned n=readPacket(pk,sizeof pk);if(!n)continue;
  /* D272: bluetoothd's HCI start-up stops with "HCI initialization failed" (reason 108) after OI_HCICMD_WriteDefaultErroneousDataReporting status 628: the stack tests the
   * Read Local Supported Commands mask, finds the command (octet 18, bits 2-3: Read/Write Default Erroneous Data Reporting) missing and treats that as fatal. Mark both
   * as supported in the response and turn a rejection of the write command (0x0c5b) into success, so the stack goes on; everything else is forwarded unchanged. */
  if(pk[0]==0x04 && pk[1]==0x0e && n>=7){
   const unsigned opc=pk[4]|(pk[5]<<8);
   if(opc==0x1002 && n>=7+64 && pk[6]==0){pk[7+18]|=0x0c;}
   /* D278: the controller refuses LE Set Scan Parameters (0x200b) with 0x0c (command disallowed) right after the stack's Inquiry; bluetoothd takes that as fatal and restarts every
    * 31 s, so the power state never settles and Settings keeps spinning. Report success; the scan then runs with the parameters the controller already has. */
   /* D280: the controller answers LE scan configuration and enabling with 0x0c even with a public own address, and bluetoothd restarts on every such refusal. Any LE command (OGF 8)
    * refused with 0x0c is reported as done so that the stack settles and the power state becomes "on"; LE scanning itself is investigated separately. */
   else if(pk[5]==0x20 && n==7 && pk[6]==0x0c){static unsigned said;if(said<40){++said;IOLog("MEIZU BT: shim: LE command %04x status 0c -> 00\n",opc);}pk[6]=0;}
   else if(opc==0x200b && n==7 && pk[6]==0x0c){static unsigned said;if(said<20){++said;IOLog("MEIZU BT: shim: LE set scan parameters status 0c -> 00\n");}pk[6]=0;}
   else if(opc==0x0c5b && n==7 && pk[6]!=0){IOLog("MEIZU BT: shim: write default erroneous data reporting status %02x -> 00\n",pk[6]);pk[6]=0;}
   /* D273: bluetoothd's start-up also sends Broadcom/Apple vendor commands (OGF 0x3f: 0xfce9, 0xfce2, 0xfd3c, 0xfd47, 0xfd48 ...) that the Qualcomm controller rejects with
    * status 01 (unknown command); the stack treats that as "HCI initialization failed". A rejected vendor command that returns only a status becomes a success. */
   else if(pk[5]>=0xfc && n==7 && pk[6]!=0){static unsigned said;if(said<40){++said;IOLog("MEIZU BT: shim: vendor command %04x status %02x -> 00 (+8 zero bytes)\n",opc,pk[6]);}pk[6]=0;
    /* D274: the vendor parsers (bcm_vsc.c) assert that the reply has parameters after the status (ByteStream_NumReadBytesAvail >= 1), so the synthesised success carries eight zero bytes */
    if(n+8<=sizeof pk){memset(pk+n,0,8);for(unsigned i=0;i<gVscN;i++)if(gVscOp[i]==opc)pk[n]=gVscP0[i];   /* bcm_vsc.c compares the first reply byte with the sub-opcode it sent (VSC stall otherwise) */
     n+=8;pk[2]=(uint8_t)(pk[2]+8);}}
  }
  ++gRxPkts;trace("rx",pk,n);avdtpNote("headset->phone",pk,n);
  if(meizu_bt_sk_connected())meizu_bt_sk_rx(pk,n);   /* D271: the Skywalk channel of bluetoothd */
  {bool any=false;for(int i=0;i<4;i++)if(gSlots[i].used && gSlots[i].ref!=gRefs[1]){any=true;const errno_t e=ctl_enqueuedata(gSlots[i].ref,gSlots[i].unit,pk,n,CTL_DATA_EOR);if(e){++gEnqFail;if(gEnqFail<5)IOLog("MEIZU BT: ctl_enqueuedata %d\n",e);}}if(!any)++gRxDrop;}
 }
}
static const char *devName(dev_t d){const int m=minor(d);return m==0?"btwake":m==1?"btreset":m==2?"btpoweroff":"bt?";}
static int devOpen(dev_t d,int,int,struct proc *p){IOLog("MEIZU BT: /dev/%s open pid %d\n",devName(d),proc_pid(p));return 0;}
static int devClose(dev_t d,int,int,struct proc *p){IOLog("MEIZU BT: /dev/%s close pid %d\n",devName(d),proc_pid(p));return 0;}
static int devRead(dev_t,struct uio *,int){return 0;}
static int devWrite(dev_t d,struct uio *u,int){IOLog("MEIZU BT: /dev/%s write %d bytes ignored\n",devName(d),(int)uio_resid(u));uio_setresid(u,0);return 0;}
static int devIoctl(dev_t d,u_long cmd,caddr_t,int,struct proc *){IOLog("MEIZU BT: /dev/%s ioctl %lx ignored\n",devName(d),cmd);return 0;}
static int devStop(struct tty *,int){return 0;}
static int devReset(int){return 0;}
static int devSelect(dev_t,int,void *,struct proc *){return ENODEV;}
static const struct cdevsw btCdevsw={.d_open=devOpen,.d_close=devClose,.d_read=devRead,.d_write=devWrite,.d_ioctl=devIoctl,.d_stop=devStop,.d_reset=devReset,
 .d_select=devSelect,.d_mmap=eno_mmap,.d_strategy=eno_strat,.d_reserved_1=eno_getc,.d_reserved_2=eno_putc};
static void bridgeStart(void){
 if(gBridgeStarted)return;gBridgeStarted=1;
 gTxLock=IOLockAlloc();if(!gTxLock){IOLog("MEIZU BT: bridge: no lock\n");return;}
 const int major=cdevsw_add(-1,&btCdevsw);
 if(major>=0){
  devfs_make_node(makedev(major,0),DEVFS_CHAR,UID_ROOT,GID_WHEEL,0666,"btwake");
  devfs_make_node(makedev(major,1),DEVFS_CHAR,UID_ROOT,GID_WHEEL,0666,"btreset");
  devfs_make_node(makedev(major,2),DEVFS_CHAR,UID_ROOT,GID_WHEEL,0666,"btpoweroff");
 }
 meizu_bt_sk_start();   /* D271: kernel pipe nexus whose UUID getopt hands to bluetoothd */
 static const char *names[2]={"com.apple.uart.bluetooth","com.apple.uart.sk.bluetooth"};
 for(unsigned i=0;i<2;i++){
  struct kern_ctl_reg reg;memset(&reg,0,sizeof reg);reg.ctl_flags=CTL_FLAG_REG_SOCK_STREAM;
  reg.ctl_connect=ctlConnect;reg.ctl_disconnect=ctlDisconnect;reg.ctl_send=ctlSend;reg.ctl_setopt=ctlSetopt;reg.ctl_getopt=ctlGetopt;
  strlcpy(reg.ctl_name,names[i],sizeof reg.ctl_name);kern_ctl_ref ref=nullptr;
  const errno_t e=ctl_register(&reg,&ref);gRefs[i]=ref;IOLog("MEIZU BT: ctl_register %s -> %d\n",names[i],e);
 }
 thread_t t=THREAD_NULL;if(kernel_thread_start(pump,nullptr,&t)==KERN_SUCCESS)thread_deallocate(t);
 IOLog("MEIZU BT: D247 bridge started (cdev major %d, controls, packet pump)\n",major);
}
static void probe(void){
 IOLog("MEIZU BT: D243 stage 1 probe (D244 clock and firmware)\n");
 if(!se){se=mzwMap(0x898000ull,0x4000);gccVote=mzwMap(0x152000ull,0x1000);gccS6=mzwMap(0x11e760ull,0x100);wrap=mzwMap(0x8c0000ull,0x1000);}
 if(!se||!gccVote||!gccS6||!wrap){IOLog("MEIZU BT: map failed\n");return;}
 /* GCC_APCS_CLOCK_BRANCH_ENA_VOTE_2 (0x52010): wrap2 core 0, s-ahb 1, m-ahb 2, core-2x 3, s6 10 */
 const uint32_t vote=rd(gccVote,0x10);wr(gccVote,0x10,vote|0x40fu);IODelay(50);
 volatile uint32_t *cb=mzwMap(0x11e000ull,0x1000);
 IOLog("MEIZU BT: clock vote %x -> %x, S6 CBCR %x, RCG cmd %x cfg %x DFS %x\n",vote,rd(gccVote,0x10),cb?rd(cb,0x754):0,rd(gccS6,0),rd(gccS6,4),rd(gccS6,0x14));
 for(unsigned l=0;l<8;l++)IOLog("MEIZU BT:  DFS level %u: perf %x m %x n %x -> %u Hz\n",l,rd(gccS6,0x1c+4*l),rd(gccS6,0x5c+4*l),rd(gccS6,0x9c+4*l),levelHz(l));
 const uint32_t fw=rd(se,0x68),p0=rd(se,0xe24),p1=rd(se,0xe28);
 IOLog("MEIZU BT: QUP ver %x, SE fw %x (protocol %u), status %x, hw0 %x hw1 %x, clk sel %x m-clk %x, dma %x, if-disable %x, ios %x\n",
  rd(wrap,4),fw,(fw>>8)&0xff,rd(se,0x40),p0,p1,rd(se,0x7c),rd(se,0x48),rd(se,0x258),rd(se,0x64),rd(se,0x908));
 static const unsigned pins[6]={17,18,24,25,26,27};
 for(unsigned i=0;i<6;i++){const unsigned g=pins[i];volatile uint32_t *r=mzwGpio(g);IOLog("MEIZU BT: gpio%u cfg %x io %x\n",g,r?rd(r,0):0,r?rd(r,4):0);}
 if(((fw>>8)&0xff)!=2){IOLog("MEIZU BT: serial engine has no UART firmware; stage 1 stops here\n");return;}
 txDepth=(p0>>16)&0x3f;rxDepth=(p1>>16)&0x3f;if(!txDepth)txDepth=16;if(!rxDepth)rxDepth=16;
 /* pins: function 1 = qup2_se6; CTS/RTS pull-down, TX/RX pull-up (Linux sm8650.dtsi qup_uart14 states) */
 mzwGpioCfg(24,1,1,false);mzwGpioCfg(25,1,1,false);mzwGpioCfg(26,1,3,false);mzwGpioCfg(27,1,3,false);
 /* engine init in FIFO mode: geni_se_irq_clear, geni_se_io_init, geni_se_io_set_mode, packing 8x4, watermarks */
 wr(se,0xe18,0);wr(se,0x618,0xffffffffu);wr(se,0x648,0xffffffffu);wr(se,0xc44,0xffffffffu);wr(se,0xd44,0xffffffffu);
 wr(se,0x28,rd(se,0x28)|0x7fu);wr(se,0xe30,rd(se,0xe30)|0xfu);wr(se,0x24,0x7fu);wr(se,0x20,1u);
 wr(se,0xe1c,0);wr(se,0x258,rd(se,0x258)&~1u);wr(se,0xe18,0);   /* no line to the GIC: nothing here owns SPI 461, status bits are polled */
 wr(se,0x260,0x4380eu);wr(se,0x264,0xc3e0eu);wr(se,0x284,0x4380eu);wr(se,0x288,0xc3e0eu);wr(se,0x254,0);
 wr(se,0x810,2u);wr(se,0x814,rxDepth>2?rxDepth-2:1);
 wr(se,0x614,rd(se,0x614)|0x7f|(3u<<22)|(3u<<24)|(3u<<28));wr(se,0x644,rd(se,0x644)|0x3e|(0x1fu<<9)|(3u<<22)|(3u<<24));
 wr(se,0x294,160u);wr(se,0x22c,0);wr(se,0x2ac,0);
 /* 8N1, hardware flow control (CTS honoured) */
 wr(se,0x25c,rd(se,0x25c)&~3u);wr(se,0x2a4,0);wr(se,0x280,rd(se,0x280)&~(1u<<4));wr(se,0x2a8,0);
 wr(se,0x268,8);wr(se,0x28c,8);wr(se,0x26c,0);
 if(!setBaud(115200))return;
 /* Bluetooth on: BT_EN low 20 ms, high, then 100 ms for the ROM */
 mzwGpioOut(17,false);IOSleep(20);mzwGpioOut(17,true);IOSleep(100);
 IOLog("MEIZU BT: BT_EN high, SW_CTRL gpio18=%d, IOS %x (CTS in bit 1)\n",mzwGpioIn(18),rd(se,0x908));
 wr(se,0x630,1u<<27);IODelay(100);   /* UART_START_READ */
 uint8_t early[64];const unsigned e=rxPoll(early,sizeof early,50);hex("bytes after power-on",early,e);
 static const uint8_t reset[]={0x01,0x03,0x0c,0x00},ver[]={0x01,0x00,0xfc,0x01,0x19},lver[]={0x01,0x01,0x10,0x00};
 command("HCI Reset",reset,sizeof reset,300);
 command("QCA version (0xfc00 0x19)",ver,sizeof ver,300);
 command("HCI Read Local Version",lver,sizeof lver,300);
 rxHave=rxPos=0;
 /* D284: A2DP (AAC 224-256 kbit/s plus L2CAP/HCI framing) does not fit into 115200 baud: bluetoothd flushed its audio queue continuously ("Audio Queue full").
  * hci_qca order: QCA vendor command 0xfc48 (set baud rate, code 0x0e = 3000000), host to 3 Mbps, check with the version request; the NVM HCI tag then carries
  * the same code so that every later HCI Reset (BlueTool's boot script sends one) keeps 3 Mbps. Fallback: back to 115200 if the controller does not answer. */
 {static const uint8_t setbaud[]={0x01,0x48,0xfc,0x01,0x0e};hex("QCA set baud rate 3000000",setbaud,sizeof setbaud);
  if(tx(setbaud,sizeof setbaud)){IOSleep(10);
   if(setBaud(3000000)){IOSleep(50);uint8_t junk[64];const unsigned j=rxPoll(junk,sizeof junk,50);if(j)hex("  bytes after the switch",junk,j);rxHave=rxPos=0;
    if(command("QCA version at 3 Mbps",ver,sizeof ver,300)){gOperCode=0x0e;IOLog("MEIZU BT: D284 UART at 3000000 baud\n");}
    else{IOLog("MEIZU BT: D284 no answer at 3 Mbps, back to 115200\n");setBaud(115200);IOSleep(20);rxHave=rxPos=0;command("QCA version at 115200",ver,sizeof ver,300);}}}
  rxHave=rxPos=0;}
 stage2();
 IOLog("MEIZU BT: probe done; M_IRQ %x S_IRQ %x STATUS %x RX_FIFO %x\n",rd(se,0x610),rd(se,0x640),rd(se,0x40),rd(se,0x804));
 ready=true;bridgeStart();
}
static void off(void){mzwGpioOut(17,false);IOLog("MEIZU BT: BT_EN low\n");}
static void thread(void *arg,wait_result_t){const uintptr_t what=(uintptr_t)arg;if(what==1){if(ready)IOLog("MEIZU BT: already up (bridge %s), not probing again\n",gBridgeStarted?"started":"idle");else probe();}else if(ready)IOLog("MEIZU BT: bridge active, BT_EN stays high\n");else off();thread_terminate(current_thread());}
static void bootThread(void *,wait_result_t){IOSleep(20000);IOLog("MEIZU BT: D247 boot start\n");probe();thread_terminate(current_thread());}
}
extern "C" void meizu_bt_cmd(const char *rest){
 while(*rest==' ')++rest;
 const uintptr_t what=!strcmp(rest,"off")?2:1;
 thread_t t=THREAD_NULL;if(kernel_thread_start(MeizuBt::thread,(void*)what,&t)==KERN_SUCCESS)thread_deallocate(t);
}
extern "C" void meizu_bt_boot(void){
 int on=0;PE_parse_boot_argn("meizu21_bt",&on,sizeof(on));if(on<1)return;
 thread_t t=THREAD_NULL;if(kernel_thread_start(MeizuBt::bootThread,nullptr,&t)==KERN_SUCCESS)thread_deallocate(t);
}
