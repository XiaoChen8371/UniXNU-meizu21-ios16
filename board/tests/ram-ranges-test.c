/* Test the real dense index helper with a high kernel bank, low DRAM and holes. */
#include <assert.h>
#include <string.h>
#include "MeizuRamRanges.h"
int main(void){
 struct MeizuRamRanges r={0};r.magic=0x314d524d;r.version=1;r.bytes=sizeof(r);r.count=3;
 r.kernel_base=0x8c0000000ULL;r.kernel_bytes=0x200000000ULL;
 r.bank[0]=(struct MeizuRamBank){r.kernel_base,r.kernel_bytes,0};
 r.bank[1]=(struct MeizuRamBank){0xa2000000,0x30000000,r.kernel_bytes/MEIZU_RAM_PAGE};
 r.bank[2]=(struct MeizuRamBank){0xac0000000ULL,0x40000000,(r.kernel_bytes+0x30000000)/MEIZU_RAM_PAGE};
 r.total=r.kernel_bytes+0x70000000;r.crc=meizuRamCrc(&r);assert(meizuRamValid(&r));
 for(unsigned b=0;b<r.count;b++)for(uint64_t at=0;at<r.bank[b].bytes;at+=MEIZU_RAM_PAGE){
  uint64_t n,pa;assert(meizuRamPageIndex(&r,r.bank[b].base+at,&n));assert(meizuRamPageAddress(&r,n,&pa));assert(pa==r.bank[b].base+at);
 }
 uint64_t n;assert(!meizuRamPageIndex(&r,0x9b09a000,&n));assert(!meizuRamPageIndex(&r,0xd2000000,&n));assert(!meizuRamPageAddress(&r,r.total/MEIZU_RAM_PAGE,&n));
 r.bank[1].base=r.bank[0].base;r.crc=meizuRamCrc(&r);assert(!meizuRamValid(&r));return 0;
}
