/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * QEMU-only allocation/write/read proof. Never enabled by phone boot arguments.
 */
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <arm64/MeizuRam.h>
extern "C" uint64_t gPhysBase,gPhysSize;
static void meizuMemoryProbeWorker(void*,wait_result_t){
 IOBufferMemoryDescriptor *pages[32]={};unsigned allocated=0;bool ok=true;uint64_t highest=0;bool below=false;
 for(unsigned i=0;i<32;i++){
  /* Three distinct 4-GiB-aligned owned pages force the third allocation
   * beyond the first 8 GiB of a 12-GiB window. No arbitrary PA mapping. */
  pages[i]=(meizu_ram_enabled && i==3) ? IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,kIODirectionInOut|kIOMemoryMapperNone|kIOMemoryHostPhysicallyContiguous,2*PAGE_SIZE,(gPhysBase-1)&~(uint64_t)(PAGE_SIZE-1)) : i<3 ? IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,kIODirectionInOut,PAGE_SIZE,UINT64_C(0xffffffff00000000)) :
    IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,kIODirectionInOut,PAGE_SIZE,PAGE_SIZE);
  if(!pages[i]){ok=false;break;}
  ++allocated;IOByteCount len=0;uint64_t pa=pages[i]->getPhysicalSegment(0,&len);
  if(pa>highest)highest=pa;
  if(pa<gPhysBase){below=true;IOLog("MEIZU QEMU RAM LOW: allocation=%u pa=%llx bytes=%llu\n",i,pa,(uint64_t)pages[i]->getLength());}
  if(len<PAGE_SIZE || (meizu_ram_enabled ? (!meizu_ram_contains(pa) || !meizu_ram_contains(pa+PAGE_SIZE-1)) : (pa<gPhysBase || pa-gPhysBase>gPhysSize-PAGE_SIZE))){ok=false;break;}
  volatile uint64_t *p=(volatile uint64_t*)pages[i]->getBytesNoCopy();
  for(unsigned j=0;j<PAGE_SIZE/8;j++)p[j]=pa^(UINT64_C(0x9e3779b97f4a7c15)*(j+1));
  __asm__ volatile("dsb sy":::"memory");
  for(unsigned j=0;j<PAGE_SIZE/8;j++)if(p[j]!=(pa^(UINT64_C(0x9e3779b97f4a7c15)*(j+1)))){ok=false;break;}
 }
 if(meizu_ram_enabled && !below)ok=false;
 bool high=highest>=gPhysBase+UINT64_C(0x200000000);
 IOLog("MEIZU QEMU RAM: base=%llx size=%llu allocated=%u highest=%llx pattern=%s above8GiB=%u\n",gPhysBase,gPhysSize,allocated,highest,ok?"PASS":"FAIL",high);
 IOLog("MEIZU QEMU RAM BANKS: enabled=%u owned=%llu primary=%llu extra=%llu below-primary=%u\n",meizu_ram_enabled,meizu_ram_enabled?meizu_ram_bytes():gPhysSize,gPhysSize,meizu_ram_extra_bytes(),below);
 for(unsigned i=0;i<allocated;i++)pages[i]->release();
 thread_terminate(current_thread());
}
static void meizuMemoryProbeStart(void){
 int qemu=0,enabled=0;PE_parse_boot_argn("meizu_qemu_roots",&qemu,sizeof(qemu));PE_parse_boot_argn("meizu_memory_probe",&enabled,sizeof(enabled));
 if(qemu!=1 || enabled!=1)return;
 thread_t t;if(kernel_thread_start(meizuMemoryProbeWorker,nullptr,&t)==KERN_SUCCESS)thread_deallocate(t);
}
