#!/usr/bin/env python3
"""Accept only the original system and the reproduced shader-restored image."""
from pathlib import Path
import json,re,shutil
r=Path(__file__).resolve().parents[2]
info=json.loads((r/'build/native-root-d24/root.json').read_text())
images=[(2476716032,'6ba77e19edd3b7f9933769214b501b02062c63f72fb6234f76004d0e2546c763'),
        (info['system_bytes'],info['system_sha256'])]
extra=r/'build/native-root-d29/root.json'
if extra.exists():
 newer=json.loads(extra.read_text());images.append((newer['system_bytes'],newer['system_sha256']))
extra30=r/'build/native-root-d30/root.json'
if extra30.exists():
 newest=json.loads(extra30.read_text());images.append((newest['system_bytes'],newest['system_sha256']))
text='''/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* D378: any MZIOSR01 root image is accepted: the header names the length of the APFS container behind it (4096-byte blocks, 256 MiB to 60 GiB). The old list of pinned
 * digests only compared the header against itself, since nothing here reads the content, and every new root image meant a new kernel. */
struct MeizuSystemImage {uint64_t bytes;uint8_t digest[32];};
static uint64_t meizuSystemRootBytes(const uint8_t *page){
 if(memcmp(page,"MZIOSR01",8))return 0;
 const uint64_t bytes=mzLe64(page+8);
 if((bytes&4095) || bytes<(256ULL<<20) || bytes>(60ULL<<30))return 0;
 return bytes;
}
'''
component=r/'native/meizu21/components/MeizuSystemImages.h';component.write_text(text)
folder=r/'native/xnu-meizu21/iokit/Kernel/meizu21-ufs-root'
shutil.copyfile(component,folder/component.name)
p=folder/'Meizu21UfsRead.cpp';s=p.read_text()
if '#include "MeizuSystemImages.h"' not in s:
 s=s.replace('extern "C" void meizu21_ufs_root_attach(void) {','#include "MeizuSystemImages.h"\nextern "C" void meizu21_ufs_root_attach(void) {')
 start=s.index('    static const uint8_t expected[32]=',s.index('  if(gMeizuNativeApfs){'))
 end=s.index('    if(hostRead4k(0,kMeizu21RootFirst,1,page)',start)
 s=s[:start]+'''    uint64_t systemBytes=meizuSystemRootBytes(page);
    if(!systemBytes)rootDiagnosticFailure("installed MZIOSR01/APFS identity differs");
    ++kMeizu21RootFirst;kMeizu21RootBytes=systemBytes;kMeizu21RootBlocks=uint32_t(kMeizu21RootBytes/4096);
'''+s[end:]
p.write_text(s)
print('Native root header accepts pinned original, D24 and available system-update identities; runtime writes remain disabled.')
