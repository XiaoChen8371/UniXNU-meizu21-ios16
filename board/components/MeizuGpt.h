// SPDX-License-Identifier: BSD-2-Clause-Patent
// Locate only the existing userdata partition; never alter GPT or slot metadata.
#ifndef MEIZU_GPT_H
#define MEIZU_GPT_H
#include <stdint.h>
static uint32_t mzLe32(const uint8_t *p){return (uint32_t)p[0]|(uint32_t)p[1]<<8|(uint32_t)p[2]<<16|(uint32_t)p[3]<<24;}
static uint64_t mzLe64(const uint8_t *p){return mzLe32(p)|(uint64_t)mzLe32(p+4)<<32;}
static uint32_t mzCrc(const uint8_t *p,unsigned n,bool header=false){uint32_t c=~0u;for(unsigned i=0;i<n;i++){c^=header&&i>=16&&i<20?0:p[i];for(unsigned b=0;b<8;b++)c=(c>>1)^(0xedb88320u&(0u-(c&1)));}return ~c;}
static uint64_t gMzRootEnd;   // D374: last LBA of the partition the root lives in
static const char *meizuUserdata(const uint8_t *h,const uint8_t *e,unsigned capacity,uint32_t *first){
 static const uint8_t magic[8]={'E','F','I',' ','P','A','R','T'};
 for(unsigned i=0;i<8;i++)if(h[i]!=magic[i])return "GPT signature";
 unsigned hs=mzLe32(h+12),count=mzLe32(h+80),stride=mzLe32(h+84);
 if(mzLe32(h+8)!=0x10000 || hs<92 || hs>4096 || mzLe64(h+24)!=1 || mzLe64(h+72)!=2 ||
    !count || count>128 || stride!=128 || count*stride>capacity)return "Meizu GPT geometry";
 if(mzCrc(h,hs,true)!=mzLe32(h+16) || mzCrc(e,count*stride)!=mzLe32(h+88))return "GPT checksum";
 // D373: the root volume is in "unixnu" when the phone has it (dual boot), otherwise in "userdata". No fixed size: it has to hold the 8 GiB root window (2097152 blocks of 4096),
 // and the overlap check below still applies.
 static const char *const names[2]={"unixnu","userdata"};
 uint64_t start=0,end=0;unsigned found=0;
 for(unsigned w=0;w<2 && !found;w++){
  const char *name=names[w];unsigned nl=0;while(name[nl])nl++;
  for(unsigned i=0;i<count;i++){
   const uint8_t *p=e+i*stride;bool match=true;
   for(unsigned n=0;n<=nl;n++)if(p[56+n*2]!=(uint8_t)name[n] || p[57+n*2])match=false;
   if(!match)continue;found++;start=mzLe64(p+32);end=mzLe64(p+40);
  }
  if(found>1)return "root partition not unique";
 }
 if(found!=1 || !start || end<start || end>0xffffffffu || (end-start+1)<2097152ULL ||
    start<mzLe64(h+40) || end>mzLe64(h+48))return "root partition identity/size differs";
 for(unsigned i=0;i<count;i++){
  const uint8_t *p=e+i*stride;unsigned present=0;for(unsigned n=0;n<16;n++)present|=p[n];
  if(!present)continue;uint64_t a=mzLe64(p+32),b=mzLe64(p+40);
  if(a==start&&b==end)continue;if(a<=end&&b>=start)return "root partition overlaps another partition";
 }
 *first=(uint32_t)start;gMzRootEnd=end;return nullptr;
}
#endif
