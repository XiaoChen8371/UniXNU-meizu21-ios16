/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Dense page indices for separately firmware-owned DRAM banks.
 * The primary kernel window is bank0; extra banks never imply ownership of gaps.
 */
#ifndef MEIZU_RAM_RANGES_H
#define MEIZU_RAM_RANGES_H
#include <stdint.h>
#include <stddef.h>
#define MEIZU_RAM_PROPERTY "meizu,owned-ram"
#define MEIZU_RAM_BANKS 64u
#define MEIZU_RAM_PAGE 16384u
struct MeizuRamBank {uint64_t base,bytes,first_page;};
struct MeizuRamRanges {
 uint32_t magic,version,bytes,count;
 uint64_t kernel_base,kernel_bytes,total;
 struct MeizuRamBank bank[MEIZU_RAM_BANKS];
 uint32_t crc,reserved;
};
static inline uint32_t meizuRamCrc(const struct MeizuRamRanges *r){
 const uint8_t *p=(const uint8_t*)r;uint32_t c=~0u;
 for(size_t i=0;i<offsetof(struct MeizuRamRanges,crc);i++){c^=p[i];for(unsigned j=0;j<8;j++)c=(c>>1)^(0xedb88320u&(0u-(c&1)));}
 return ~c;
}
static inline int meizuRamValid(const struct MeizuRamRanges *r){
 if(!r || r->magic!=0x314d524d || r->version!=1 || r->bytes!=sizeof(*r) || !r->count || r->count>MEIZU_RAM_BANKS || r->reserved || r->crc!=meizuRamCrc(r))return 0;
 if(r->bank[0].base!=r->kernel_base || r->bank[0].bytes!=r->kernel_bytes)return 0;
 uint64_t total=0;
 for(unsigned i=0;i<r->count;i++){
  const struct MeizuRamBank *b=&r->bank[i];
  if(!b->bytes || ((b->base|b->bytes)&(MEIZU_RAM_PAGE-1)) || b->base>UINT64_MAX-b->bytes || b->first_page!=total/MEIZU_RAM_PAGE)return 0;
  for(unsigned j=0;j<i;j++)if(b->base<r->bank[j].base+r->bank[j].bytes && r->bank[j].base<b->base+b->bytes)return 0;
  if(b->bytes>UINT64_C(0x400000000)-total)return 0;
  total+=b->bytes;
 }
 return total==r->total;
}
static inline int meizuRamPageIndex(const struct MeizuRamRanges *r,uint64_t pa,uint64_t *index){
 for(unsigned i=0;i<r->count;i++)if(pa>=r->bank[i].base && pa-r->bank[i].base<r->bank[i].bytes){
  *index=r->bank[i].first_page+(pa-r->bank[i].base)/MEIZU_RAM_PAGE;return 1;
 }
 return 0;
}
static inline int meizuRamPageAddress(const struct MeizuRamRanges *r,uint64_t index,uint64_t *pa){
 unsigned lo=0,hi=r->count;
 while(lo<hi){unsigned mid=lo+(hi-lo)/2;if(r->bank[mid].first_page<=index)lo=mid+1;else hi=mid;}
 if(!lo)return 0;
 const struct MeizuRamBank *b=&r->bank[lo-1];uint64_t offset=index-b->first_page;
 if(offset>=b->bytes/MEIZU_RAM_PAGE)return 0;
 *pa=b->base+offset*MEIZU_RAM_PAGE;return 1;
}
#endif
