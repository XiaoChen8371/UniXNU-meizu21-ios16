#!/usr/bin/env python3
"""Generate Meizu HFI inputs from the saved FDT, without packed foreign votes."""
from pathlib import Path
import sys,json,hashlib
R=Path(__file__).resolve().parents[2]
sys.path.insert(0,str(R/'sources/UniXNU/scripts'))
from unixnu.devicetree import read_fdt
source=R/'backups/pre-ios-20261108/running-fdt.dtb'
root=read_fdt(source.read_bytes())
gpu=next(n for n in root.walk() if n.name=='qcom,kgsl-3d0@3d00000')
gmu=next(n for n in root.walk() if n.name=='qcom,gmu@3d69000')
assert 'qcom,adreno-gpu-gen7-9-1' in gpu.strings('compatible')
bins=next(n for n in gpu.children if n.name=='qcom,gpu-pwrlevel-bins')
profiles=[]
for b in bins.children:
 levels=sorted([(n.cells('qcom,gpu-freq')[0]//1000,n.cells('qcom,level')[0],n.cells('qcom,bus-freq')[0])
                for n in b.children if 'qcom,gpu-freq' in n.properties])
 if not 0<len(levels)<16:raise ValueError('GPU OPP count exceeds HFI table')
 profiles.append({'name':b.name,'sku_codes':b.cells('qcom,sku-codes'),'levels':levels})
# Each supported bin is kept separately: no invented speed-bin selection.
cx=list(zip(gmu.cells('qcom,gmu-freq-table')[::2],gmu.cells('qcom,gmu-freq-table')[1::2]))
ddr=gpu.cells('qcom,bus-table-ddr');cnoc=gpu.cells('qcom,bus-table-cnoc')
if len(cx)!=2 or len(ddr)>16 or len(cnoc)!=2:raise ValueError('HFI format differs')
text='''/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Generated from this Meizu FDT. Values are requests, not measured clocks.
 * ARC/BCM packed words must be supplied by the live Meizu command database. */
#ifndef MEIZU_GPU_PROFILE_DATA_H
#define MEIZU_GPU_PROFILE_DATA_H
#include <stdint.h>
struct MeizuGpuOpp {uint32_t khz,level,bw;};
'''
for i,p in enumerate(profiles):
 text+='static const struct MeizuGpuOpp meizuGpuBin%d[]={\n'%i
 text+=''.join(' {%du,%du,%du},\n'%tuple(x) for x in p['levels'])+'};\n'
text+='static const struct MeizuGpuOpp meizuGmuOpps[]={\n'+''.join(' {%du,%du,0},\n'%(hz//1000,level) for hz,level in cx)+'};\n'
text+='static const uint32_t meizuDdrBw[]={'+','.join(str(v)+'u' for v in ddr)+'};\n'
text+='static const uint32_t meizuCnocBw[]={'+','.join(str(v)+'u' for v in cnoc)+'};\n#endif\n'
(R/'native/meizu21/components/MeizuGpuProfileData.h').write_text(text)
report={'source':str(source.relative_to(R)),'sha256':hashlib.sha256(source.read_bytes()).hexdigest(),'profiles':profiles,'cx':cx,'ddr':ddr,'cnoc':cnoc,'selected_bin':None,'hardware_executed':False,'gpu_compatible':gpu.strings('compatible'),'gmu_revision_word':'0x07090100','acv_vote':4,'acv_threshold_kbps':10944000,'core_protocol_reference':'OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_sm8650@38d50357db2728300a61b6f757f2d3a09651c155, adreno-gpulist.h gen7_9_1'}
(R/'evidence/native-gpu/hfi-inputs.json').write_text(json.dumps(report,indent=2)+'\n')
print('Meizu GPU HFI inputs generated:',[len(p['levels']) for p in profiles],'OPPs; two GMU levels; live ARC/BCM data required')
