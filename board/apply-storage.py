#!/usr/bin/env python3
"""Restrict the native UFS HFSX backend to Meizu's existing userdata only."""
from pathlib import Path
import shutil,json,struct
r=Path(__file__).resolve().parents[2];d=r/'native/xnu-meizu21/iokit/Kernel/meizu21-ufs-root'
def put(p,s):
 if p.read_text()!=s:p.write_text(s)
shutil.copyfile(r/'native/meizu21/components/MeizuGpt.h',d/'MeizuGpt.h')
p=d/'Meizu21RootPolicy.h';s=p.read_text();end=s.index('static bool meizu21UfsRootCommandAllowed')
s='''// SPDX-License-Identifier: BSD-2-Clause-Patent
// Meizu: first LBA is set only after CRC-checked userdata discovery.
static uint32_t kMeizu21RootFirst=0;
static const uint32_t kMeizu21RootBlocks=2097152U;
static const uint64_t kMeizu21RootBytes=8589934592ULL;
'''+s[end:];put(p,s)
p=d/'RootCommands.h';s=p.read_text();import re
s=re.sub(r'      !meizu21UfsLogCommandAllowed\([^\n]+\) &&\n','',s)
s=re.sub(r'      !meizu21UfsRecoveryCommandAllowed\([^\n]+\) &&\n','',s);put(p,s)
p=d/'Meizu21ReadPolicy.h';s=p.read_text().replace('(lba == 2 && count == 2)','(lba == 2 && count == 4)');put(p,s)
p=d/'Meizu21UfsRead.cpp';s=p.read_text();s=s.replace('#include "MeizuGpt.h"','#include "Meizu21GptCheck.h"') if '#include "Meizu21GptCheck.h"' not in s else s;s=s.replace('#include "Meizu21GptCheck.h"','#include "Meizu21GptCheck.h"\n#include "MeizuGpt.h"')
s=s.replace('int v=0;PE_parse_boot_argn("meizu21_ufs_log",&v,sizeof(v));gLogEnabled=v==1;','int v=0;gLogEnabled=false; // No fixed-offset log writes on Meizu.')
s=s.replace('v=0;PE_parse_boot_argn("meizu21_return_recovery",&v,sizeof(v));gReturnRecovery=v==1;','gReturnRecovery=false; // Never modify misc/bootloader slot metadata.')
s=s.replace('entries[8192]','entries[16384]').replace('hostRead4k(0,2,2,entries)','hostRead4k(0,2,4,entries)')
s=s.replace('why=meizu21GptError(header,sizeof(header),entries,sizeof(entries));','why=meizuUserdata(header,entries,sizeof(entries),&kMeizu21RootFirst);')
s=s.replace('native GPT verified 631fc7ea/9f1bb496','Meizu userdata discovered; GPT untouched')
# Board-specific peripheral probing must not run as a side effect of root mount.
if '  if (!meizu21_smp_preflight())' in s:
 a=s.index('  if (!meizu21_smp_preflight())',s.index('extern "C" void meizu21_ufs_root_attach'))
 b=s.index('\n}\n\n#endif',a)
 s=s[:a]+'  IOLog("MEIZU ROOT: HFSX backend ready; touch starts through native HID\\n");'+s[b:]
put(p,s)
# Match the local HFSX volume UUID as well as its format and 8 GiB geometry.
image=r/'build/native-hfsx/userdata-hfsx.img'
with image.open('rb') as f:f.seek(1024);h=f.read(512)
assert h[:2]==b'HX' and struct.unpack_from('>II',h,40)==(4096,2097152)
id=h[104:112];p=d/'Meizu21RootWindow.h';s=p.read_text();s=re.sub(r'static const uint8_t id\[8\]=\{[^}]+\};','static const uint8_t id[8]={'+','.join(hex(x) for x in id)+'};',s);put(p,s)
(r/'native/meizu21/storage-board.json').write_text(json.dumps({'volume':'HFSX','root_bytes':8589934592,'uuid':id.hex(),'partition':'userdata','partition_bytes':238804348928,'gpt':'read only; CRC/name/size validated at runtime','first_lba':'discovered at runtime, not copied from Xiaomi','write_scope':'first 8 GiB of validated userdata; log and recovery write grants removed','phone_tested':False},indent=2)+'\n')
print('Applied userdata-only native HFSX storage; no phone operations.')
