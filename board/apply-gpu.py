#!/usr/bin/env python3
"""Bind inherited Adreno firmware preparation to verified Meizu OEM assets.
Does not enable the inherited Xiaomi hardware-start/partition-log pipeline.
"""
from pathlib import Path
import hashlib,json,re,zlib,shutil,subprocess
ROOT=Path(__file__).resolve().parents[2]
driver=ROOT/'native/xnu-meizu21/iokit/Kernel/meizu21-ufs-root'
pins=json.loads((ROOT/'native/meizu21/firmware-inputs.json').read_text())
assets={}
for symbol,pin in pins.items():
    data=(ROOT/pin['source']).read_bytes()
    if len(data)!=pin['bytes'] or hashlib.sha256(data).hexdigest()!=pin['sha256']:
        raise SystemExit('OEM firmware identity differs: '+symbol)
    assets[symbol]=data
sqe=assets['gMeizu21SqeFirmwareImage']; aqe=assets['gMeizu21AqeFirmwareImage']
# The existing fixed code arena uses 21 SQE and 9 AQE pages, excluding headers.
if len(sqe)-4>21*4096 or len(aqe)-4>9*4096:
    raise SystemExit('Firmware does not fit GPU code mappings')
for filename in ('GpuCodeMemory.h','meizu21_native_full_host_graph.h'):
    p=driver/filename;s=p.read_text()
    s=re.sub(r'(HCC_SQE_BYTES=)\d+',lambda m:m[1]+str(len(sqe)),s)
    s=re.sub(r'(#define FHG_SQE_BYTES )\d+u',lambda m:m[1]+str(len(sqe))+'u',s)
    if filename=='GpuCodeMemory.h':
        s=re.sub(r'return hcc_crc32\(data,bytes\)!=.*?;',
            'return hcc_crc32(data,bytes)!=(aqe?UINT32_C(0x%08x):UINT32_C(0x%08x));'%(zlib.crc32(aqe),zlib.crc32(sqe)),s)
    p.write_text(s)
p=driver/'meizu21_native_full_host_graph.c';s=p.read_text()
rows=[]
for symbol in ('gMeizu21GmuFirmwareImage','gMeizu21SqeFirmwareImage','gMeizu21AqeFirmwareImage'):
    rows.append(' {'+','.join('0x%02x'%v for v in hashlib.sha256(assets[symbol]).digest())+'}')
s,n=re.subn(r'static const uint8_t asset_hash\[3\]\[32\]=\{.*?\};',
    'static const uint8_t asset_hash[3][32]={\n'+',\n'.join(rows)+'};',s,flags=re.S)
if n!=1:raise SystemExit('Firmware identity table not found')
p.write_text(s)
report={'board':'Meizu21','source_fdt':'backups/pre-ios-20261108/running-fdt.dtb',
 'fdt_sha256':hashlib.sha256((ROOT/'backups/pre-ios-20261108/running-fdt.dtb').read_bytes()).hexdigest(),
 'gpu_model':'Adreno750v2','chipid':'0x43051401','gpu_registers':['0x3d00000','0x40000'],
 'gpu_gic_intid':332,'gmu_gic_intids':[336,337],
 'smmu_base':'0x3da0000','streams':{'user':0,'lpac':1,'secure':2,'gmu':5},
 'firmware':pins,'sqe_crc32':'%08x'%zlib.crc32(sqe),
 'status':'firmware preparation adapted; hardware submission not enabled',
 'remaining':['Meizu power and SMMU handoff','GPU startup independent of Xiaomi fixed log/recovery writes',
 'Fence and known-image hardware execution','Darwin22/iOS16 userspace accelerator and presentation']}
(ROOT/'evidence/native-gpu/board-inputs.json').write_text(json.dumps(report,indent=2)+'\n')
print('Meizu GPU firmware length, CRC and SHA256 identities applied; no hardware operations.')

shutil.copyfile(ROOT/'native/meizu21/components/MeizuGpuMemory.inc',driver/'MeizuGpuMemory.inc')
shutil.copyfile(ROOT/'native/meizu21/components/MeizuGpuCmdDb.h',driver/'MeizuGpuCmdDb.h')
for name in ('MeizuGpuProfileData.h','MeizuGpuHfiProfile.h','MeizuGmuStart.inc','MeizuZapNative.inc','MeizuZapReport.h','MeizuZapLoad.h','MeizuZapAssets.h','MeizuGpuCp.inc','MeizuGpuSubmit.inc','MeizuGpuVm.inc','MeizuGpuBoard.h','MeizuGpuProvider.inc'):
    shutil.copyfile(ROOT/'native/meizu21/components'/name,driver/name)
p=driver/'Meizu21UfsRead.cpp';s=p.read_text()
anchor='#include "Meizu21GpuFullHostProbe.inc"'
if '#include "MeizuGpuBoard.h"' not in s:s=s.replace(anchor,'#include "MeizuGpuBoard.h"\n'+anchor)
if '#include "MeizuGpuMemory.inc"' not in s:s=s.replace(anchor,anchor+'\n#include "MeizuGpuMemory.inc"')
anchor='  gRootArmed=true;attached=true;'
if '  meizuGpuMemoryStart();' not in s:s=s.replace(anchor,anchor+'\n  meizuGpuMemoryStart();')
p.write_text(s)

if 'int fhr_meizu_gmu_only(' not in (driver/'meizu21_full_host_runtime.c').read_text():
    subprocess.run(['patch','-p1','--input',str(ROOT/'native/meizu21/patches/meizu-gmu-only.patch')],cwd=ROOT/'native/xnu-meizu21',check=True)

# Route native IOKit callbacks to the separately qualified Meizu owner.
p=driver/'Meizu21GpuNativeProvider.inc';s=p.read_text()
pairs={
'const NativeAdrenoStatus*native_adreno_board_status(void){':'if(MeizuProvider::selected())return MeizuProvider::status();',
'bool native_adreno_board_running(void){':'if(MeizuProvider::selected())return MeizuProvider::running();',
'bool native_adreno_board_va_window(uint64_t start,uint64_t bytes){':'if(MeizuProvider::selected())return MeizuProvider::window(start,bytes);',
'IOReturn native_adreno_board_quiesce(void){':'if(MeizuProvider::selected())return MeizuProvider::quiesce();',
'IOReturn native_adreno_board_prepare_submit(void){':'if(MeizuProvider::selected())return MeizuProvider::prepare();',
'void native_adreno_board_teardown_checkpoint(const char*step,uint32_t handle,uint32_t method){':'if(MeizuProvider::selected()){MeizuProvider::teardown(step,handle,method);return;}'
}
for anchor,body in pairs.items():
 if anchor+body not in s:
  assert anchor in s;s=s.replace(anchor,anchor+body)
p.write_text(s)
p=driver/'Meizu21GpuNativeSubmit.inc';s=p.read_text();anchor='bool native_adreno_board_fence_pending(uint32_t fence) {';body='if(MeizuProvider::selected())return MeizuProvider::fencePending(fence);'
if anchor+body not in s:
 assert anchor in s;s=s.replace(anchor,anchor+body)
p.write_text(s)
p=driver/'Adreno740/Meizu21NativeAccelerator.cpp';s=p.read_text()
if '#include <pexpert/pexpert.h>' not in s:s=s.replace('#include <IOKit/IOService.h>','#include <IOKit/IOService.h>\n#include <pexpert/pexpert.h>')
if 'MeizuAdreno750' not in s:
 s=s.replace('a->setName("Meizu21Adreno750");','int meizu=0;PE_parse_boot_argn("meizu_gmu_start",&meizu,sizeof(meizu));a->setName(meizu==5?"MeizuAdreno750":"Meizu21Adreno750");')
 s=s.replace('a->setProperty("model","Adreno 750 (meizu21)");','a->setProperty("model",meizu==5?"Adreno 750v2 (Meizu21)":"Adreno 750 (meizu21)");')
p.write_text(s)

# Meizu-specific retained-clock semantics must also apply inside the reusable
# stock-GMU live-context check; otherwise GCC CFG=3 fails after SMMU attach.
shutil.copyfile(ROOT/'native/meizu21/components/MeizuGpuClockCheck.h',driver/'MeizuGpuClockCheck.h')
p=driver/'GpuStockGmu.h';s=p.read_text()
if '#include "MeizuGpuClockCheck.h"' not in s:
 s=s.replace('#include "GpuSmmuContext.h"','#include "GpuSmmuContext.h"\n#include "MeizuGpuClockCheck.h"')
a=s.index('\n',s.index(' const uint32_t a[]=',s.index('static inline int hgf_power(')))+1;b=s.index(' return 1;',a)
s=s[:a]+''' for(unsigned i=0;i<7;i++)if(!hgf_read(io,r,a[i],&value) || !meizu_gpu_clock_gate(i,value))return 0;
'''+s[b:]
p.write_text(s)
