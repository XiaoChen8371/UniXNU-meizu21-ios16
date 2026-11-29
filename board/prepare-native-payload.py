#!/usr/bin/env python3
from pathlib import Path
import struct,sys,subprocess,shutil,json,os
r=Path(__file__).resolve().parents[2];version=os.environ.get('MEIZU21_TEST_VERSION','20');assert version in ('20','21','22');out=r/('build/native-v'+version);out.mkdir(exist_ok=True)
sys.path.insert(0,str(r/'sources/UniXNU/scripts'));from unixnu.devicetree import node,empty_nvram_proxy
u32=lambda x:struct.pack('<I',x);u64=lambda x:struct.pack('<Q',x)
base=r/'native/meizu21/tests/make-smoke-adt.py'
# Keep the native test and phone trees explicit; never reuse Xiaomi MMIO.
chosen=node('chosen',[('random-seed',__import__('os').urandom(256)),('dram-base',u64(0)),('dram-size',u64(0)),('darwinboot-memory-size',u64(int(os.environ.get('MEIZU21_MEMORY_BYTES','0x100000000' if version=='22' else '0x80000000'),0))),('display-scale',u32(3)),('debug-enabled',u32(1)),*([('meizu,gpu-power',bytes(256)),('meizu,gpu-clock-io',bytes(64)),('meizu,gpu-clock-reset',bytes(64))] if os.environ.get('MEIZU21_NATIVE_GPU')=='1' else []),*([('meizu,gpu-zap-memory',bytes(88))] if os.environ.get('MEIZU21_ZAP_RESERVE')=='1' else []),*([('meizu,owned-ram',bytes(1584))] if os.environ.get('MEIZU21_ALL_RAM')=='1' else []),*([('meizu,efi-memmap',bytes(8192))] if os.environ.get('MEIZU21_ALL_RAM')=='1' else []),('embedded-panic-log-size',u32(0x40000)),*empty_nvram_proxy()],[node('memory-map',[] if version=='21' else [('RAMDisk',bytes(16))]),*([node('asmb',[('lp-sip0',u64(2))]) ] if version=='22' else [])])
sys.path.insert(0,str(r/'native/meizu21/components'))
from MeizuCpuTree import cpu_tree
cpu_count=int(os.environ.get('MEIZU21_CPUS','8'))
cpus,psci=cpu_tree(r/'backups/pre-ios-20261108/running-fdt.dtb',cpu_count)
gic=node('gic',[('reg',struct.pack('<QQQQ',0x7100000,0x10000,0x7180000,0x200000)),('virtual-timer-intid',u32(27)),('redistributor-stride',u64(0x40000)),('compatible',b'arm,gic-v3\0')])
armio=node('arm-io',[('device_type',b'arm-io\0'),('#address-cells',u32(2)),('#size-cells',u32(2)),('ranges',struct.pack('<QQQ',0,0x10000000,0x10000000))],[gic,node('wlan',[('compatible',b'wlan,kiwi\0'),('device_type',b'wlan\0')]),node('disp0',[('compatible',b'sweet,display\0'),('device_type',b'display-subsystem\0'),('canvas-width',u32(1080)),('canvas-height',u32(2340))])])
adt=node('device-tree',[('compatible',b'D22AP\0meizu,meizu21\0iPhone10,3\0'),('model',b'iPhone10,3\0'),('target-type',b'D22AP\0'),('#address-cells',u32(2)),('#size-cells',u32(2))],[chosen,cpus,psci,armio,node('pram',[('reg',struct.pack('<QQ',0xf3400000,0x40000))]),node('defaults',[('kern.vm_compressor',u32(2))]),node('options'),node('product',[('artwork-scale-factor',u32(3)),('product-name',b'iPhone X\0')])])
(out/'phone.adt').write_bytes(adt)
subprocess.run(['python3',str(r/'native/meizu21/merge-userland-identity.py'),str(out/'phone.adt')],check=True)
# Pack only nonzero HFS pages. DarwinBoot expands the actual 64 MiB RAM disk.
src=r/(('build/native-gpu/desktop-bootstrap.apfs' if os.environ.get('MEIZU21_GPU_USERLAND')=='1' else 'build/native-apfs/bootstrap.apfs') if version=='22' else 'build/native-migration/qemu-esp/root.hfsx');data=src.read_bytes();spans=[]
for at in range(0,len(data),4096):
 if any(data[at:at+4096]):
  if spans and spans[-1][0]+spans[-1][1]==at:spans[-1][1]+=4096
  else:spans.append([at,4096])
packed=b'DBRDISK1'+struct.pack('<IIQQ',1,4096,len(data),len(spans))+b''.join(struct.pack('<QQ',*s) for s in spans)+b''.join(data[a:a+n] for a,n in spans)
if os.environ.get('MEIZU21_HARDWARE_DIAG')=='1':packed=b'DBRDISK1'+struct.pack('<IIQQ',1,4096,4096,0)
(out/'root.packed').write_bytes(packed)
# Build a separate board prelude; the known desktop loader source is unchanged.
s=(r/'sources/hakios-reference/xnuloader/loader.c').read_text()
marker='efi_status EFIAPI\nefi_main('
assert marker in s
s=s.replace(marker,'#include "MeizuNativeBridge.h"\n\n'+marker)
s=s.replace('\tprint_banner();','\tprint("UniXNU native DarwinBoot / Darwin 22.6.0\\n");')
s=s.replace('== XNULOADER v3 ==','== MEIZU NATIVE BOARD BOOTSTRAP ==')
s=s.replace(r'\\EFI\\hakios\\payload.bin',r'\\EFI\\UniXNU\\payload.bin')
s=s.replace('\twdt_arm();','''#ifdef MEIZU21_NATIVE_DARWINBOOT
    meizu_native_boot();
    for(;;)BS->stall(1000000);
#endif
\twdt_arm();''')
s=s.replace('#if defined(MEIZU21_UFS_WAKE)','#if defined(MEIZU21_NATIVE_DARWINBOOT)\n#define MEIZU_TEST_LABEL "v20-native-darwinboot"\n#elif defined(MEIZU21_UFS_WAKE)',1)
s=s.replace("v20-native-darwinboot", "v"+version+"-native-darwinboot")
(out/'board-bootstrap.c').write_text(s)
print('Prepared native phone ADT, sparse '+('APFS bootstrap' if version=='22' else 'HFSX RAM disk')+' and native protocol bootstrap.')
