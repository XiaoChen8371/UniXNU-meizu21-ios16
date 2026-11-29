/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Import a loader-retained CPU page below 4GiB. Target-page translations may
 * be checked, but its IPA half is never read or written. No PAS calls here.
 */
#include "MeizuZapReport.h"
namespace MeizuZap {
static MeizuZapReport report;
static IOMemoryMap *metadataMap,*targetMap;
static uintptr_t metadata,target;
static bool ready;
static bool translation(uintptr_t va,uint64_t pa){
 uint64_t r,w;
 return meizu21FullHostAt(va,false,&r) && meizu21FullHostAt(va,true,&w) && !(r&1) && r==w && (r>>56)==0x44 &&
   ((r&UINT64_C(0x0000fffffffff000))|(va&4095))==pa;
}
static uintptr_t map(uint64_t pa,IOMemoryMap **result){
 IODeviceMemory *m=IODeviceMemory::withRange(pa,16384);
 *result=m?m->map(kIOMapAnywhere|kIOMapWriteCombineCache):nullptr;if(m)m->release();
 return *result?(*result)->getVirtualAddress():0;
}
static bool prepare(){
 IORegistryEntry *chosen=IORegistryEntry::fromPath("/chosen",gIODTPlane);
 OSData *data=chosen?OSDynamicCast(OSData,chosen->getProperty(MEIZU_ZAP_PROPERTY)):nullptr;
 bool valid=data && data->getLength()==sizeof(report);
 if(valid)memcpy(&report,data->getBytesNoCopy(),sizeof(report));if(chosen)chosen->release();
 if(!valid || !meizuZapReportValid(&report) || report.kernel_base!=gPhysBase || report.kernel_bytes!=gPhysSize){
  IOLog("MEIZU ZAP: no valid current-boot metadata reservation; authentication remains disabled\n");return false;
 }
 metadata=map(report.metadata,&metadataMap);target=map(report.target_page,&targetMap);
 if(!metadata || !target)return false;
 for(unsigned off=0;off<16384;off+=4096)if(!translation(metadata+off,report.metadata+off) || !translation(target+off,report.target_page+off)){
  IOLog("MEIZU ZAP: CPU page translation/cache attributes not NormalNC; authentication disabled\n");return false;
 }
 ready=true;
 IOLog("MEIZU ZAP: retained metadata=%llx NormalNC; GPU target=%llx; IPA half untouched, no PAS calls yet\n",report.metadata,report.target_gpu);
 return true;
}
}
