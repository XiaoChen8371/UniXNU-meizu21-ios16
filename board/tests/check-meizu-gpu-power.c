#include <stdio.h>
#include <string.h>
#include "MeizuGpuPowerPolicy.h"
struct Test {unsigned running,regs[GPP_REGISTER_COUNT],rates[GPP_RESOURCE_COUNT],sets,memnoc,dvm,ahb;};
static GPP_U64 resolve(void *p){(void)p;return 0;}
static GPP_U64 acd(void *p){(void)p;return 0;}
static GPP_U64 read_reg(void *p,unsigned n,GPP_U32 *v){*v=((struct Test*)p)->regs[n];return 0;}
static GPP_U64 delay(void *p,unsigned n){(void)p;(void)n;return 0;}
static GPP_U64 resource(void *p,unsigned n,unsigned op,GPP_U32 rate,GPP_U32 *actual){
 struct Test *t=p;
 if(op==GPP_SET_RATE){if(n==GPP_GMU_RATE && t->regs[GPP_REG_SYSRESET]!=1)return 1;t->rates[n]=rate;*actual=rate;++t->sets;return 0;}
 if(op==GPP_GET_RATE){*actual=t->rates[n];return 0;}
 if(op!=GPP_ENABLE)return 1;
 if(n==GPP_HUB_CLK && t->rates[GPP_HUB_RATE]!=200000000)return 1;
 if(n==GPP_AHB_CLK && (t->regs[GPP_REG_HUB]&0xd0000000u))return 1;
 if(n==GPP_CX){t->regs[GPP_REG_CX]=0;t->regs[GPP_REG_CX_HW]=0x80000000;return 0;}
 const unsigned resources[]={GPP_CFG,GPP_GMU_CLK,GPP_CXO_CLK,GPP_AXI_CLK,GPP_MEMNOC_CLK,GPP_DVM_CLK,GPP_AHB_CLK,GPP_HUB_CLK,GPP_SMMU_CLK};
 const unsigned regs[]={GPP_REG_CFG,GPP_REG_GMU,GPP_REG_CXO,GPP_REG_AXI,GPP_REG_MEMNOC,GPP_REG_DVM,GPP_REG_AHB,GPP_REG_HUB,GPP_REG_SMMU};
 for(unsigned i=0;i<sizeof(regs)/sizeof(*regs);i++)if(n==resources[i]){t->regs[regs[i]]=n==GPP_MEMNOC_CLK?t->memnoc:n==GPP_DVM_CLK?t->dvm:n==GPP_AHB_CLK?t->ahb:(n==GPP_CXO_CLK || n==GPP_HUB_CLK || n==GPP_SMMU_CLK || n==GPP_GMU_CLK)?t->running:1;return 0;}
 return 1;
}
int main(void){
 for(unsigned scenario=0;scenario<7;scenario++)for(unsigned inherited=0;inherited<2;inherited++)for(unsigned reset=0;reset<2;reset++){
  struct Test t={0};t.running=scenario==5?0:scenario==6?0x10000000:1;t.memnoc=(scenario==0 || scenario>=5)?1:(scenario==1 || scenario==4)?0x80000003:scenario==2?0x80000001:0x80000002;t.dvm=0x80000001;t.ahb=scenario>=5?t.running:scenario==4?0x80000000:0x20000000;t.regs[GPP_REG_CFG]=1;t.regs[GPP_REG_CX]=1;t.regs[GPP_REG_GMU]=inherited;t.regs[GPP_REG_SYSRESET]=reset;
  struct gpp_report report;gpp_report_init(&report);
  struct gpp_io io={&t,resolve,acd,resource,read_reg,delay};unsigned result=meizu_gpp_prepare(&io,&report);
  if((scenario>=2 && scenario<=4) || scenario==6){if(result!=GPP_ERR_TIMEOUT || t.sets!=(scenario==4?1u:0u) || (report.flags&GPP_READY))return 3;continue;}
  if(reset){if(result || !(report.flags&GPP_READY) || t.sets!=2 || !gpp_report_valid(&report))return 1;}
  else if(result!=GPP_ERR_RESET || t.sets!=1 || (report.flags&GPP_READY))return 2;
 }
 puts("PASS: OEM running nibble 0/2 accepts bit0-clear, rejects off/invalid nibble; MEMNOC HWCG idle HALT accepted; disabled or non-HWCG halted branch rejected; GCC DVM delayed enable and GPUCC actual-state checks; HUB rate/parent enabled before AHB; CM3 reset guards retained. Policy test only.");return 0;
}
