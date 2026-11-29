/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Opt-in firmware-owned bank import. Default boot retains upstream indexing.
 */
#include <arm64/MeizuRam.h>
#include <arm64/MeizuRamRanges.h>
SECURITY_READ_ONLY_LATE(unsigned) meizu_ram_enabled;
SECURITY_READ_ONLY_LATE(static struct MeizuRamRanges) meizuRamLayout;
uint64_t meizu_ram_bytes(void){return meizuRamLayout.total;}
uint64_t meizu_ram_extra_bytes(void){return meizu_ram_enabled?meizuRamLayout.total-meizuRamLayout.kernel_bytes:0;}
int meizu_ram_contains(uint64_t pa){uint64_t n;return meizu_ram_enabled && meizuRamPageIndex(&meizuRamLayout,pa,&n);}
int meizu_ram_span(uint64_t pa,uint64_t bytes){
 if(!bytes || pa>UINT64_MAX-bytes)return 0;
 while(bytes){uint64_t end=meizu_ram_limit(pa);if(!end)return 0;uint64_t n=bytes<end-pa?bytes:end-pa;pa+=n;bytes-=n;}
 return 1;
}
int meizu_ram_intersects(uint64_t first,uint64_t last){
 if(!meizu_ram_enabled || last<first)return 0;
 for(unsigned i=0;i<meizuRamLayout.count;i++)if(first<meizuRamLayout.bank[i].base+meizuRamLayout.bank[i].bytes && last>=meizuRamLayout.bank[i].base)return 1;
 return 0;
}
uint64_t meizu_ram_index(uint64_t pa){
 uint64_t index;if(!meizuRamPageIndex(&meizuRamLayout,pa,&index))panic("Meizu RAM index outside owned banks: %llx",pa);return index;
}
uint64_t meizu_ram_address(uint64_t index){
 uint64_t pa;if(!meizuRamPageAddress(&meizuRamLayout,index,&pa))panic("Meizu RAM ordinal outside owned banks: %llu",index);return pa;
}
uint64_t meizu_ram_limit(uint64_t pa){
 for(unsigned i=0;i<meizuRamLayout.count;i++)if(pa>=meizuRamLayout.bank[i].base && pa-meizuRamLayout.bank[i].base<meizuRamLayout.bank[i].bytes)return meizuRamLayout.bank[i].base+meizuRamLayout.bank[i].bytes;
 return 0;
}
uint64_t meizu_ram_vm_ppnum(uint64_t first,uint64_t offset){return meizu_ram_address(meizu_ram_index(first<<14)+offset)>>14;}
#define MEIZU_MEMMAP_PROPERTY "meizu,efi-memmap"
#define MEIZU_MEMMAP_BYTES 8192
static uint8_t meizuRamMapCopy[MEIZU_MEMMAP_BYTES];
static unsigned meizuRamMapLen;
unsigned meizu_ram_memmap(const void **map){*map=meizuRamMapCopy;return meizuRamMapLen;}
unsigned meizu_ram_bank(unsigned i,uint64_t *base,uint64_t *bytes){if(!meizu_ram_enabled)return 0;if(i<meizuRamLayout.count){*base=meizuRamLayout.bank[i].base;*bytes=meizuRamLayout.bank[i].bytes;}return meizuRamLayout.count;}
static void meizuRamBootInit(boot_args *args){
 int requested=0;if(!PE_parse_boot_argn("meizu_all_ram",&requested,sizeof(requested)) || requested!=1)return;
 DTEntry chosen;const void *property;unsigned bytes;
 if(SecureDTLookupEntry(NULL,"chosen",&chosen)!=kSuccess || SecureDTGetProperty(chosen,MEIZU_RAM_PROPERTY,&property,&bytes)!=kSuccess || bytes!=sizeof(meizuRamLayout))panic("Meizu RAM missing firmware ownership record");
 memcpy(&meizuRamLayout,property,sizeof(meizuRamLayout));
 if(!meizuRamValid(&meizuRamLayout) || meizuRamLayout.kernel_base!=args->physBase || meizuRamLayout.kernel_bytes!=args->memSize || meizuRamLayout.total!=args->memSizeActual)panic("Meizu RAM ownership record differs from boot args");
 meizu_ram_enabled=1;
 {const void *mp;unsigned mb;
  if(SecureDTGetProperty(chosen,MEIZU_MEMMAP_PROPERTY,&mp,&mb)==kSuccess && mb==MEIZU_MEMMAP_BYTES){memcpy(meizuRamMapCopy,mp,mb);meizuRamMapLen=mb;}}
}
