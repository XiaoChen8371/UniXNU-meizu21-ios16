// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure FAT12 validation; no allocations or I/O. HoujiGptCheck.h supplies LE/CRC.
static unsigned meizu21Le16(const uint8_t *p) {return unsigned(p[0])|(unsigned(p[1])<<8);}
static unsigned meizu21FatNext(const uint8_t *fat,unsigned c) {
  unsigned p=meizu21Le16(fat+c+c/2);return c&1?p>>4:p&0xfff;
}
static bool meizu21LogCluster(unsigned c) {
  for(unsigned i=0;i<16;i++) if(c==kMeizu21LogClusters[i]) return true;
  return false;
}
static const char *meizu21LogFatError(const uint8_t *m,unsigned n) {
  if(!m || n!=7*4096 || m[510]!=0x55 || m[511]!=0xaa) return "logfs boot signature";
  if(meizu21Le16(m+11)!=4096 || m[13]!=1 || meizu21Le16(m+14)!=1 || m[16]!=2 ||
     meizu21Le16(m+17)!=512 || meizu21Le16(m+19)!=1280 || m[21]!=0xf8 ||
     meizu21Le16(m+22)!=1 || meizu21Le32(m+32)!=0) return "logfs FAT12 geometry";
  const uint8_t *fat=m+4096;
  for(unsigned i=0;i<4096;i++) if(fat[i]!=fat[4096+i]) return "logfs FAT copies differ";
  for(unsigned i=0;i<16;i++) {
    unsigned c=kMeizu21LogClusters[i];
    if(c<2 || c>=1275 || kMeizu21LogLbas[i]!=4096+7+c-2) return "log allocation bounds";
    for(unsigned j=0;j<i;j++) if(kMeizu21LogClusters[j]==c) return "log allocation duplicate";
    unsigned next=meizu21FatNext(fat,c);
    if(i<15 ? next!=kMeizu21LogClusters[i+1] : next<0xff8) return "native log FAT chain changed";
  }
  static const uint8_t name[11]={'X','N','U','L','O','G',' ',' ','B','I','N'};
  unsigned found=0;
  for(unsigned at=3*4096;at<7*4096;at+=32) {
    const uint8_t *e=m+at;
    if(!e[0]) break;
    if(e[0]==0xe5 || e[11]==15 || (e[11]&8)) continue;
    if((e[11]&0x10) || meizu21Le16(e+20)) return "unexpected FAT directory/cluster";
    bool own=true;for(unsigned i=0;i<11;i++) if(e[i]!=name[i]) own=false;
    unsigned size=meizu21Le32(e+28),start=meizu21Le16(e+26);
    if(own) {
      if(++found!=1 || size!=65536 || start!=kMeizu21LogClusters[0] || (e[11]&1))
        return "native log directory entry changed";
      continue;
    }
    // OEM log names may alias each other; none may alias our reserved file.
    if(size>1280U*4096U) return "other log size outside FAT";
    unsigned c=start,count=(size+4095)/4096;
    for(unsigned i=0;i<count;i++) {
      if(c<2 || c>=1275 || meizu21LogCluster(c)) return "native log overlaps another file";
      c=meizu21FatNext(fat,c);
    }
    if(count && c<0xff8) return "other file chain malformed";
  }
  return found==1 ? nullptr : "native log missing";
}
static void meizu21Store32(uint8_t *p,uint32_t v) {
  for(unsigned i=0;i<4;i++) p[i]=uint8_t(v>>(i*8));
}
static bool meizu21LogInitialValid(const uint8_t *p,unsigned n) {
  return p && n==65536 && meizu21Crc32(p,n)==kMeizu21LogInitialCrc;
}
static void meizu21LogHeader(uint8_t *h,const uint8_t *payload,unsigned bytes) {
  for(unsigned i=0;i<4096;i++) h[i]=0;
  static const uint8_t magic[8]={'H','J','X','N','U','0','0','1'};
  for(unsigned i=0;i<8;i++) h[i]=magic[i];
  meizu21Store32(h+8,1);meizu21Store32(h+12,1);
  for(unsigned i=0;i<16;i++) h[16+i]=kMeizu21LogRunId[i];
  meizu21Store32(h+32,bytes);meizu21Store32(h+36,meizu21Crc32(payload,bytes));
  meizu21Store32(h+40,meizu21Crc32(h,4096));
}
