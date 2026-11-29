#!/usr/bin/env python3
"""Native UFS view of the already-downloaded MZIOSR01 APFS root; no disk writes."""
from pathlib import Path
r=Path(__file__).resolve().parents[2];t=r/'native/xnu-meizu21';d=t/'iokit/Kernel/meizu21-ufs-root'
p=d/'Meizu21RootPolicy.h';s=p.read_text().replace('static const uint32_t kMeizu21RootBlocks=','static uint32_t kMeizu21RootBlocks=').replace('static const uint64_t kMeizu21RootBytes=','static uint64_t kMeizu21RootBytes=');p.write_text(s)
p=d/'Meizu21UfsRead.cpp';s=p.read_text()
if 'static bool gMeizuNativeApfs;' not in s:s=s.replace('static IOLock *gRootWindowLock;','static bool gMeizuNativeApfs;\nstatic IOLock *gRootWindowLock;',1)
s=s.replace('static int nativeRootTransfer(void *,uint64_t offset,void *data,size_t bytes,int write) {','static int nativeRootTransfer(void *,uint64_t offset,void *data,size_t bytes,int write) {\n  if(gMeizuNativeApfs && write)return EROFS;',1) if 'if(gMeizuNativeApfs && write)' not in s else s
old='''  if(hostRead4k(0,kMeizu21RootFirst,1,page)!=kIOReturnSuccess || !meizu21HfsRootHeader(page,sizeof(page)))
    rootDiagnosticFailure("root HFSX geometry/volume ID does not match installed image");'''
new='''  int native_apfs=0;PE_parse_boot_argn("meizu_native_apfs",&native_apfs,sizeof(native_apfs));
  gMeizuNativeApfs=native_apfs==1;
  if(hostRead4k(0,kMeizu21RootFirst,1,page)!=kIOReturnSuccess)rootDiagnosticFailure("root header read");
  if(gMeizuNativeApfs){
    static const uint8_t expected[32]={0x6b,0xa7,0x7e,0x19,0xed,0xd3,0xb7,0xf9,0x93,0x37,0x69,0x21,0x4b,0x50,0x1b,0x02,0x06,0x2c,0x63,0xf7,0x2f,0xb6,0x23,0x4f,0x76,0x00,0x4d,0x0e,0x25,0x46,0xc7,0x63};
    if(memcmp(page,"MZIOSR01",8) || mzLe64(page+8)!=2476716032ULL || memcmp(page+16,expected,32))
      rootDiagnosticFailure("installed MZIOSR01/APFS identity differs");
    ++kMeizu21RootFirst;kMeizu21RootBytes=2476716032ULL;kMeizu21RootBlocks=uint32_t(kMeizu21RootBytes/4096);
    if(hostRead4k(0,kMeizu21RootFirst,1,page)!=kIOReturnSuccess || memcmp(page+32,"NXSB",4) || mzLe32(page+36)!=4096)
      rootDiagnosticFailure("APFS container NXSB identity differs");
    IOLog("MEIZU ROOT: native APFS view; MZIOSR01 header excluded; disk writes disabled\\n");
  }else if(!meizu21HfsRootHeader(page,sizeof(page)))rootDiagnosticFailure("root HFSX geometry/volume ID does not match installed image");'''
if '#include "MeizuSystemImages.h"' not in s and new not in s:
 assert old in s;s=s.replace(old,new,1)
s=s.replace('IOLog("MEIZU ROOT: HFSX backend ready; touch starts through native HID\\n");','IOLog("MEIZU ROOT: %s backend ready; touch starts through native HID\\n",gMeizuNativeApfs?"APFS read-only":"HFSX");')
p.write_text(s)
p=t/'iokit/bsddev/IOKitBSDInit.cpp';s=p.read_text();old='(void)mdevadd(-1, ml_static_ptovirt(ramdParms[0]) >> 12,'
if 'int meizu_apfs=0;' not in s:
 assert old in s;s=s.replace(old,'int meizu_apfs=0;PE_parse_boot_argn("meizu_native_apfs",&meizu_apfs,sizeof(meizu_apfs));\n\t\t\t\t(void)mdevadd(meizu_apfs==1?1:-1, ml_static_ptovirt(ramdParms[0]) >> 12,',1)
p.write_text(s)
# HFS cache symlink preparation is unnecessary on a read-only APFS root; init
# adds synthetic aliases through the imported APFS VFS instead.
p=t/'bsd/vfs/MeizuCachePaths.inc';s=p.read_text();marker=' if(native_root!=1)return;'
if 'if(apfs_root==1)return;' not in s:s=s.replace(marker,marker+'\n int apfs_root=0;PE_parse_boot_argn("meizu_native_apfs",&apfs_root,sizeof(apfs_root));\n if(apfs_root==1)return;',1)
p.write_text(s)
print('Native APFS UFS view and separate md1 bootstrap image applied; no phone operations.')

# Development-only RAM-root harness: support the separate GPU APFS volume.
p=t/'iokit/bsddev/IOKitBSDInit.cpp';s=p.read_text()
if 'const uint64_t system_bytes=2476716032ULL;uint64_t boot_bytes=4194304;' in s:pass
elif 'const uint64_t system_bytes=2476716032ULL,boot_bytes=4194304ULL;' in s:
 s=s.replace('const uint64_t system_bytes=2476716032ULL,boot_bytes=4194304ULL;','const uint64_t system_bytes=2476716032ULL;uint64_t boot_bytes=4194304;\n                    PE_parse_boot_argn("meizu_qemu_boot_bytes",&boot_bytes,sizeof(boot_bytes));\n                    if(boot_bytes<4194304 || boot_bytes>134217728 || (boot_bytes&4095))panic("QEMU bootstrap size");')
p.write_text(s)
