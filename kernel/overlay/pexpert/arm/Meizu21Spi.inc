/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * GICv3 SPI routing adapted from UniXNU/ArmCpu 9066b53b (armcpu_spi_attach).
 * Houji uses its existing timer/IPI controller. No redistributor reads, no
 * arbitrary INTIDs, no replacement of an enabled or active unowned SPI.
 */
#include "Meizu21Spi.h"
struct Meizu21SpiEntry {uint32_t id;void (*handler)(void *);void *context;uint64_t count;};
static struct Meizu21SpiEntry meizu21_spis[2];
static unsigned meizu21_spi_used,meizu21_spi_writer,meizu21_spi_ready;
static uint64_t meizu21_spi_boot_affinity;
static void meizu21_spi_fence(void) {
#if defined(__aarch64__)
    __asm__ volatile("dsb sy" ::: "memory");
#else
    /* The host fixture checks routing policy, not hardware ordering. */
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}
static void meizu21_spi_controller_ready(void) {
    if(ml_get_cpu_number_local()!=0)return;
    meizu21_spi_boot_affinity=__builtin_arm_rsr64("MPIDR_EL1") & 0xff00ffffffULL;
    __atomic_store_n(&meizu21_spi_ready,1u,__ATOMIC_RELEASE);
}
static int meizu21_spi_wait(void) {
    uint64_t deadline;nanoseconds_to_deadline(10000000ULL,&deadline);
    while(gicd_read32(0)&(1u<<31))if(mach_absolute_time()>=deadline)return 0;
    return 1;
}
int meizu21_spi_attach(uint32_t intid,int edge,void (*handler)(void *),void *context,
                     uint32_t *readback,uint64_t *router) {
    if(readback)*readback=0;if(router)*router=0;
    if(!gicd_base || !__atomic_load_n(&meizu21_spi_ready,__ATOMIC_ACQUIRE))return Meizu21SpiNotReady;
    /* Actual FDT: IPCC SPI 229 (INTID 261), apps RSC SPI 5 (INTID 37). */
    if(!handler || (intid!=261 && intid!=37) || edge)return Meizu21SpiArgument;
    unsigned expected=0;
    if(!__atomic_compare_exchange_n(&meizu21_spi_writer,&expected,1u,0,__ATOMIC_ACQUIRE,__ATOMIC_RELAXED))return Meizu21SpiBusy;
    int result=Meizu21SpiBusy;unsigned used=__atomic_load_n(&meizu21_spi_used,__ATOMIC_ACQUIRE);
    uint32_t word=(intid/32)*4,bit=1u<<(intid%32),cfg=0xc00+(intid/16)*4,shift=(intid%16)*2+1;
    if(used>=2)goto done;
    for(unsigned i=0;i<used;i++)if(meizu21_spis[i].id==intid)goto done;
    if(intid>=((gicd_read32(4)&31)+1)*32){result=Meizu21SpiArgument;goto done;}
    if((gicd_read32(0x100+word)|gicd_read32(0x300+word))&bit)goto done;
    gicd_write32(0x180+word,bit);
    if(!meizu21_spi_wait()){result=Meizu21SpiTimeout;goto done;}
    gicd_write32(0x80+word,gicd_read32(0x80+word)|bit);
    *(volatile uint8_t *)(gicd_base+0x400+intid)=0xa0;
    gicd_write32(cfg,gicd_read32(cfg)&~(1u<<shift));
    *(volatile uint64_t *)(gicd_base+0x6000+8*intid)=meizu21_spi_boot_affinity;
    meizu21_spi_fence();
    if(!(gicd_read32(0x80+word)&bit) || (gicd_read32(cfg)&(1u<<shift)) ||
       *(volatile uint8_t *)(gicd_base+0x400+intid)!=0xa0 ||
       _gic_read64(gicd_base+0x6000+8*intid)!=meizu21_spi_boot_affinity){result=Meizu21SpiReadback;goto done;}
    meizu21_spis[used]=(struct Meizu21SpiEntry){intid,handler,context,0};
    __atomic_store_n(&meizu21_spi_used,used+1,__ATOMIC_RELEASE);
    meizu21_spi_fence();
    gicd_write32(0x100+word,bit);
    if(!meizu21_spi_wait() || !(gicd_read32(0x100+word)&bit)) {
        gicd_write32(0x180+word,bit);(void)meizu21_spi_wait();
        /* Keep the handler/context registered and retained even on failure. */
        result=Meizu21SpiReadback;goto done;
    }
    if(readback)*readback=3u|(0xa0u<<8);
    if(router)*router=_gic_read64(gicd_base+0x6000+8*intid);
    result=Meizu21SpiOk;
done:
    __atomic_store_n(&meizu21_spi_writer,0u,__ATOMIC_RELEASE);return result;
}
int meizu21_spi_dispatch(uint32_t intid) {
    unsigned count=__atomic_load_n(&meizu21_spi_used,__ATOMIC_ACQUIRE);
    for(unsigned i=0;i<count;i++)if(meizu21_spis[i].id==intid) {
        __atomic_add_fetch(&meizu21_spis[i].count,1ULL,__ATOMIC_RELAXED);
        meizu21_spis[i].handler(meizu21_spis[i].context);return 1;
    }
    return 0;
}
uint64_t meizu21_spi_count(uint32_t intid) {
    unsigned count=__atomic_load_n(&meizu21_spi_used,__ATOMIC_ACQUIRE);
    for(unsigned i=0;i<count;i++)if(meizu21_spis[i].id==intid)return __atomic_load_n(&meizu21_spis[i].count,__ATOMIC_RELAXED);
    return 0;
}
