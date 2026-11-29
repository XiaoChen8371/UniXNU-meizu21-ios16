/* SPDX-License-Identifier: BSD-3-Clause-Clear
 * WCN7850 firmware-managed RX rings. Wire layouts follow Linux ath12k
 * dp_tx.c/hal_desc.h (v6.16); reference copies are in evidence/wifi/reference.
 * This supplies receive buffers, not a network interface or a complete REO path.
 */
enum { MZW_RX_ENTRIES=256, MZW_RX_BUFFER=2048, MZW_RX_RING_BYTES=0x2000,
       MZW_RX_ARENA=0x10000+3*MZW_RX_ENTRIES*MZW_RX_BUFFER };
struct MzwRxRing {
 const char *name;unsigned mac,id,type,words;bool filled;
};
/* HTT ring type: HW->SW=0, SW->HW=1, SW->SW=2. These are HTT IDs,
 * not HAL ring IDs: host refill=5, MAC buffer=0, error=7, monitor status=1. */
static const MzwRxRing kMzwRxRing[6]={
 {"host refill",0,5,2,2,true},
 {"MAC0 buffer",1,0,1,2,false}, {"MAC1 buffer",2,0,1,2,false},
 {"RXDMA error",1,7,0,8,false},
 {"MAC0 status",1,1,1,2,true}, {"MAC1 status",2,1,1,2,true}
};
static uint8_t *gMzwRxV;static uint64_t gMzwRxP;static bool gMzwRxOn;
static bool mzwHttSend(const uint8_t *p,unsigned len){
 uint8_t msg[128]={0};if(len>sizeof msg-8)return false;
 mzwPut32(msg,gHtcHttEp|(len<<16));memcpy(msg+8,p,len);
 const bool ok=ceTx(gCe4,msg,len+8,gHtcHttEp);
 if(ok){IOSleep(10);cePoll();}return ok;
}
static bool mzwRxSetup(void){
 if(!gMzwRxV&&!mzwDmaAlloc(MZW_RX_ARENA,4096,&gMzwRxP,&gMzwRxV)){
  mzwSay("16 RXDMA: no receive memory");return false;}
 memset(gMzwRxV,0,MZW_RX_ARENA);
 unsigned pool=0;
 for(unsigned i=0;i<6;i++){
  const MzwRxRing &r=kMzwRxRing[i];
  const unsigned ro=0x1000+i*MZW_RX_RING_BYTES,po=16*i;
  if(r.filled){
   for(unsigned n=0;n<MZW_RX_ENTRIES-1;n++){
    const uint64_t pa=gMzwRxP+0x10000+(pool*MZW_RX_ENTRIES+n)*MZW_RX_BUFFER;
    uint8_t *d=gMzwRxV+ro+n*8;mzwPut32(d,(uint32_t)pa);
    /* WCN7850 return manager SW1_BM=6, 20-bit software cookie. */
    mzwPut32(d+4,((uint32_t)(pa>>32)&0xffu)|(6u<<8)|((pool*MZW_RX_ENTRIES+n)<<12));
   }
   mzwPut32(gMzwRxV+po,(MZW_RX_ENTRIES-1)*r.words);++pool;
  }
  uint8_t c[52]={0};
  mzwPut32(c,0xbu|(r.mac<<8)|(r.id<<16)|(r.type<<24));
  mzwPut64(c+4,gMzwRxP+ro);
  mzwPut32(c+12,MZW_RX_ENTRIES*r.words|(r.words<<16)|(r.type==1?(1u<<25):0u));
  mzwPut64(c+16,gMzwRxP+po);mzwPut64(c+24,gMzwRxP+po+4);
  mzwPut32(c+44,62u<<16); /* polled: no MSI; Linux RX timer 500us / 8 */
  mzwPut32(c+48,r.type?MZW_RX_ENTRIES/8:0);
  __asm__ volatile("dsb sy":::"memory");
  if(!mzwHttSend(c,sizeof c)){mzwSay("16 RXDMA: HTT setup not taken for %s",r.name);return false;}
  IOLog("WIFI: RXDMA setup %s: mac %u id %u type %u, %u entries x %u words, IOVA %llx hp %u tp %u\n",
        r.name,r.mac,r.id,r.type,MZW_RX_ENTRIES,r.words,(unsigned long long)(gMzwRxP+ro),mzwGet32(gMzwRxV+po),mzwGet32(gMzwRxV+po+4));
 }
 /* ath12k_dp_rxdma_ring_sel_config_wcn7850: exact noncompact descriptor
  * offsets, measured from upstream rx_desc.h: payload400/header272/MPDU144/MSDU0.
  * Management frames stay on the firmware's WMI route, as in ath12k. */
 for(unsigned mac=1;mac<=2;mac++){
  uint8_t f[68]={0};mzwPut32(f,0xcu|(mac<<8)|(1u<<26)|(1u<<28));
  mzwPut32(f+4,MZW_RX_BUFFER);mzwPut32(f+16,1u<<24);
  mzwPut32(f+20,(1u<<18)|(1u<<21)|(1u<<24));mzwPut32(f+24,0xdu);
  mzwPut32(f+28,400u|(272u<<16));mzwPut32(f+32,144u<<16);
  if(!mzwHttSend(f,sizeof f)){mzwSay("16 RXDMA: filter not taken for MAC%u",mac-1);return false;}
 }
 gMzwRxOn=true;
 mzwSay("16 RXDMA: 6 firmware rings + both MAC filters sent; 765 buffers, REO/data delivery unfinished");
 return true;
}
static void mzwRxReport(void){
 if(!gMzwRxOn)return;
 __asm__ volatile("dmb oshld":::"memory");
 for(unsigned i=0;i<6;i++)IOLog("WIFI: RXDMA %s: hp %u tp %u\n",kMzwRxRing[i].name,mzwGet32(gMzwRxV+16*i),mzwGet32(gMzwRxV+16*i+4));
 unsigned dirty=0;
 for(unsigned n=0;n<3*MZW_RX_ENTRIES;n++){
  const uint8_t *p=gMzwRxV+0x10000+n*MZW_RX_BUFFER;
  if(mzwGet32(p)||mzwGet32(p+4)){++dirty;if(dirty<=8)IOLog("WIFI: RXDMA buffer %u: %08x %08x %08x %08x\n",n,mzwGet32(p),mzwGet32(p+4),mzwGet32(p+8),mzwGet32(p+12));}
 }
 mzwSay("17 RXDMA: %u buffers written by device (finite scan capture; no buffer recycling)",dirty);
}
