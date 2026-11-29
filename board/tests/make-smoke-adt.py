from pathlib import Path
import sys,struct,os
r=Path(__file__).resolve().parents[3];sys.path.insert(0,str(r/'sources/UniXNU/scripts'))
from unixnu.devicetree import node,empty_nvram_proxy
u32=lambda x:struct.pack('<I',x)
u64=lambda x:struct.pack('<Q',x)
chosen=node('chosen',[('random-seed',os.urandom(256)),('dram-base',u64(0)),('dram-size',u64(0)),('darwinboot-memory-size',u64(0x80000000)),('debug-enabled',u32(1)),*empty_nvram_proxy()],[node('memory-map',[('RAMDisk',bytes(16))])])
cpu=node('cpu0',[('reg',u32(0)),('state',b'running\0'),('device_type',b'cpu\0'),('compatible',b'qcom,kryo\0arm,armv8\0'),('timebase-frequency',u32(62500000)),('clock-frequency',u32(1000000000)),('cluster-type',u32(ord('E')))])
gic=node('gic',[('reg',struct.pack('<QQQQ',0,0x10000,0xa0000,0xf60000)),('virtual-timer-intid',u32(27)),('redistributor-stride',u64(0x20000)),('compatible',b'arm,gic-v3\0')])
armio=node('arm-io',[('device_type',b'arm-io\0'),('#address-cells',u32(2)),('#size-cells',u32(2)),('ranges',struct.pack('<QQQ',0,0x8000000,0x2000000))],[gic])
adt=node('device-tree',[('compatible',b'D22AP\0meizu,meizu21\0iPhone10,3\0'),('model',b'iPhone10,3\0'),('target-type',b'D22AP\0'),('#address-cells',u32(2)),('#size-cells',u32(2))],[chosen,node('cpus',children=[cpu]),armio,node('defaults',[('kern.vm_compressor',u32(2))]),node('options'),node('product',[('product-name',b'iPhone X\0')])])
(r/'build/native-migration/qemu-esp/kernel.macho.adt').write_bytes(adt)
