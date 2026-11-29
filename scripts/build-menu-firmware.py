#!/usr/bin/env python3
"""Build a local Meizu21 UEFI menu candidate using measured memory reservations.
No phone operations. The resulting firmware has not been hardware validated.
"""
from pathlib import Path
import subprocess, os, json, re, hashlib, struct

ROOT = Path(__file__).resolve().parent
UEFI = ROOT / 'sources/uefi-meizu21-native'
EDK = ROOT / 'sources/Mu_Basecore'
UNIX = ROOT / 'sources/UniXNU'
DTB = ROOT / 'backups/pre-ios-20261108/running-fdt.dtb'
BRINGUP = os.environ.get('MEIZU21_XNU_BRINGUP') == '1'
VERSION = os.environ.get('MEIZU21_TEST_VERSION', '5')
assert VERSION in ('5', '6', '7', '8', '9', '10','11','12','13','14','15','16','17','18','19','20','21','22')
OUT = ROOT / ('build/native-v'+VERSION if BRINGUP else 'build/native')
OUT.mkdir(parents=True, exist_ok=True)

def fdt(*args):
    return subprocess.check_output(['fdtget', *args[:1], str(DTB), *args[1:]], text=True).strip()

def regions(node):
    r = subprocess.run(['fdtget', '-t', 'x', str(DTB), node, 'reg'], capture_output=True, text=True)
    if r.returncode: return []
    cells = [int(x, 16) for x in r.stdout.split()]
    assert len(cells) % 4 == 0
    return [(cells[i] << 32 | cells[i+1], cells[i+2] << 32 | cells[i+3])
            for i in range(0, len(cells), 4) if cells[i+2] or cells[i+3]]

reserved = []
for node in fdt('-l', '/reserved-memory').splitlines():
    for base, size in regions('/reserved-memory/' + node):
        reserved.append((node, base, size))
assert regions('/reserved-memory/splash_region') == [(0xe3940000, 0x2b00000)]
raw_reserved = list(reserved)
# Linux DT nodes may describe subregions of a parent reservation. Silicium's
# ValidateMemoryMap rejects even fully contained reservations. Preserve their
# union while emitting each physical byte only once.
merged = []
for name, base, size in sorted(reserved, key=lambda r: r[1]):
    end = base + size
    if merged and base < merged[-1][2]:
        merged[-1][0].append(name)
        merged[-1][2] = max(merged[-1][2], end)
    else:
        merged.append([[name], base, end])
for names, base, end in merged:
    if 'splash_region' in names:
        assert names == ['splash_region'], 'Display reservation needs separate mapping attributes'
reserved = [('+'.join(names), base, end-base) for names,base,end in merged]
for _, base, size in raw_reserved:
    assert any(b <= base and base+size <= b+n for _,b,n in reserved), 'Lost reservation'
assert sum(n for _,_,n in reserved) <= sum(n for _,_,n in raw_reserved)
if VERSION in ('13','14','15','16','17','18','19','20','21','22'):
    # Stock SecDtb.c pins BootDtBase=81A00000, BootDtSize=40000.
    # Split the measured XBL/AOP reservation: map only its DT prefix and
    # leave the remaining firmware reservation unaccessed.
    split_reserved = []
    for name, base, size in reserved:
        if name == 'xbl_aop_merged_region@81a00000':
            assert base == 0x81a00000 and size == 0x260000
            split_reserved.extend([('XBL DT', base, 0x40000),
                                   (name+' remainder', base+0x40000, size-0x40000)])
        else:
            split_reserved.append((name,base,size))
    assert sum(s for _,_,s in split_reserved) == sum(s for _,_,s in reserved)
    reserved = split_reserved
banks = regions('/memory')
allocs = [
    ('UEFI FD',0xa7100000,0x300000,'BsData'),
    ('Info Blk',0xa7601000,0x1000,'RtData'),
    ('MMU PageTables',0xa7602000,0x3000,'BsData'),
    ('Log Buffer',0xa7605000,0x8000,'RtData'),
    ('UEFI Stack',0xa760d000,0x40000,'BsData'),
    ('SEC Heap',0xa764d000,0x8c000,'BsData'),
    ('Sched Heap',0xa76d9000,0x400000,'BsData'),
    ('FV Region',0xa7ad9000,0x400000,'BsData'),
    ('CPU Vectors',0xa7600000,0x1000,'BsData'),
    ('DXE Heap',0xc0000000,0x8000000,'Conv'),
]
if BRINGUP:
    # Keep DXE allocation out of XNU's contiguous window. Do not advertise
    # Android reservations (including mzversion/ramoops at D4E/D4F) as RAM.
    allocs[-1] = ('DXE Heap', 0xa8000000, 0x8000000, 'Conv')
    allocs += [('XNU Window', 0xb0000000, 0x24000000, 'LdData'),
               ('XNU Payload', 0xf0000000, 0x3800000, 'LdData')]
    if VERSION in ('8','9','10','11','12','13','14','15','16','17','18','19','20','21','22'):
        allocs[-2] = ('XNU Window', 0x980000000, 0x180000000, 'LdData')
if VERSION in ('10','11','12','13','14','15','16','17','18','19','20','21','22'):
    # The original SEC core contains the live scheduler at A703ED18.
    # Keep its first MiB executable and outside every new allocation.
    allocs.append(('FD Reserved',0xa7000000,0x100000,'BsData'))
if VERSION in ('20','21','22'):
    allocs = [(n,b,s,'Conv' if n=='XNU Window' else k) for n,b,s,k in allocs]
# D230: advertise every remaining usable DRAM range of this phone's device tree "memory" node (12 GiB board, ddr-regions 2+4+6 GiB) as
# conventional memory. The static table used to list only the XNU window, so DarwinBoot could never own more than ~6 GiB. Pieces are clipped
# against every allocation and every reservation, so the firmware's overlap checks still hold.
if BRINGUP:
    taken = sorted([(b,b+n) for _,b,n,_ in allocs] + [(b,b+n) for _,b,n in reserved])
    extra = []
    for bb, nn in sorted(banks):
        cur, end = bb, bb + nn
        for ts, te in taken:
            if te <= cur or ts >= end:
                continue
            if ts > cur:
                extra.append((cur, ts))
            cur = max(cur, te)
        if cur < end:
            extra.append((cur, end))
    n_extra = 0
    for lo, hi in extra:
        lo = (lo + 0x3fff) & ~0x3fff; hi &= ~0x3fff
        if hi - lo >= 0x800000 and lo >= 0x80000000:
            allocs.append((f'D230 DRAM {n_extra}', lo, hi - lo, 'Conv')); n_extra += 1
    print('D230 DRAM pieces advertised:', n_extra, 'bytes', sum(s_ for n_,b_,s_,k_ in allocs if n_.startswith('D230 DRAM')))
for name, base, size, kind in allocs:
    assert any(b <= base and base + size <= b + n for b, n in banks), (name, 'outside measured RAM')
    assert all(base + size <= b or b + n <= base for _, b, n in reserved), (name, 'reserved overlap')
for i, a in enumerate(allocs):
    for b in allocs[i+1:]:
        assert a[1]+a[2] <= b[1] or b[1]+b[2] <= a[1], (a[0], b[0])

path = UEFI / 'Platforms/Meizu/meizu21Pkg/Library/MemoryMapLib/MemoryMapLib.c'
original = subprocess.check_output(['git','-C',str(UEFI),'show','HEAD:Platforms/Meizu/meizu21Pkg/Library/MemoryMapLib/MemoryMapLib.c'],text=True)
# Keep existing SoC MMIO descriptors, not inherited board RAM allocations.
mmio = [line for line in original.splitlines() if ', MMAP_IO,' in line and
        any('"'+n+'"' in line for n in ['IMEM Base','IMEM Cookie Base','IPC_ROUTER_TOP',
        'SECURITY CONTROL','QUP','PRNG_CFG_PRNG','CRYPTO0 CRYPTO','CORE_TOP_CSR',
        'PERIPH_SS','USB','AOSS','TLMM','SMMU','APSS_HM'])]
if VERSION in ('9','10','11','12','13','14','15','16','17','18','19','20','21','22'):
    # Original UFS/clock drivers can access these before their dynamic HWIO
    # mappings are established. All register ranges come from this phone DT.
    io = [('GCC',0x100000,0x1f5000),('UFS PHY',0x1d80000,0x2000),
          ('UFS HC',0x1d84000,0x3000),('UFS ICE',0x1d88000,0x8000),
          ('UFS VS',0x1d90000,0x9000),('UFS CFG',0x1da4000,0x1000),
          ('UFS DEV',0x1da5000,0x2000)]
    mmio += [f'  {{"{n}", 0x{b:x}, 0x{s:x}, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE}},' for n,b,s in io]
clock_regions = []
if VERSION in ('15','16','17','18','19','20','21','22'):
    # ClockDxe contains fixed physical accesses (e.g. GPUCC 3D99270 and
    # VIDEOCC AAF9A4C), so mapping only GCC/UFS is insufficient.
    # Read all six controller windows from this exact phone's /soc DT.
    for node in fdt('-l', '/soc').splitlines():
        if not node.startswith('clock-controller@'):
            continue
        values = subprocess.check_output(['fdtget','-t','x',str(DTB),'/soc/'+node,'reg'],text=True).split()
        assert len(values) == 2, node
        base, size = [int(x,16) for x in values]
        end = (base + size + 4095) & ~4095
        base &= ~4095
        covered = False
        for line in mmio:
            m = re.search(r'\{"([^"]+)",\s*(0x[0-9a-fA-F]+),\s*(0x[0-9a-fA-F]+)',line)
            if m and int(m[2],16) <= base and end <= int(m[2],16)+int(m[3],16):
                covered = True
                break
        clock_regions.append({'node':node,'base':base,'size':end-base,'already_mapped':covered})
        if not covered:
            mmio.append(f'  {{"{node[:31]}", 0x{base:x}, 0x{end-base:x}, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE}},')
    assert len(clock_regions) == 6
    (OUT/'clock-mmio.json').write_text(json.dumps(clock_regions,indent=2)+'\n')
if VERSION in ('16','17','18','19','20','21','22'):
    # The own-phone ClockDxe BSP requests full parent HWIO windows, not
    # just Linux clock-controller subregions. A partial GCD map cannot
    # satisfy SetMemorySpaceAttributes for the full requested range.
    row = next(r for r in json.loads((ROOT/'build/stock-io-manifest.json').read_text()) if r['name']=='ClockDxe')
    section = next(s for s in row['sections'] if s['type']==16)
    clock_pe = (ROOT/section['file']).read_bytes()
    assert hashlib.sha256(clock_pe).hexdigest() == section['sha256']
    bsp = [struct.unpack_from('<QQQ',clock_pe,0x20280+i*24) for i in range(8)]
    expected = [(0x17000000,0x2000000),(0x100000,0x200000),(0x1f00000,0x100000),
                (0x3d00000,0x100000),(0xaa00000,0x200000),(0xae00000,0x200000),
                (0x1d00000,0x15000),(0xac00000,0x200000)]
    assert [(b,s) for b,s,_ in bsp] == expected
    for index,(base,size,virtual_global) in enumerate(bsp):
        end = base+size
        parsed=[]
        for line in mmio:
            m=re.search(r'\{"([^"]+)",\s*(0x[0-9a-fA-F]+),\s*(0x[0-9a-fA-F]+)',line)
            assert m,line
            parsed.append((line,int(m[2],16),int(m[3],16)))
        if any(b<=base and end<=b+s for _,b,s in parsed):
            continue
        # Replace contained subregions by the exact parent requested by HWIO.
        for line,b,s in parsed:
            if b<end and base<b+s:
                assert base<=b and b+s<=end, ('Partial MMIO overlap',line,base,size)
                mmio.remove(line)
        mmio.append(f'  {{"Clock BSP HWIO {index}", 0x{base:x}, 0x{size:x}, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE}},')
    (OUT/'clock-hwio.json').write_text(json.dumps({'source_sha256':section['sha256'],
        'pe_table_offset':0x20280,'entry_bytes':24,
        'windows':[{'base':b,'size':s,'virtual_global_rva':v} for b,s,v in bsp]},indent=2)+'\n')
# Match the firmware's final-table check, including reservation/reservation
# overlap, rather than validating only allocations.
mmio_ranges = []
for line in mmio:
    m = re.search(r'\{"([^"]+)",\s*(0x[0-9a-fA-F]+),\s*(0x[0-9a-fA-F]+)',line)
    assert m, line
    mmio_ranges.append((m[1],int(m[2],16),int(m[3],16)))
final_ranges = sorted([(n,b,s) for n,b,s in reserved] +
                      [(n,b,s) for n,b,s,_ in allocs] + mmio_ranges,key=lambda r:r[1])
for left,right in zip(final_ranges, final_ranges[1:]):
    if left[1] >= 0x80000000:
        assert left[1]+left[2] <= right[1], ('Firmware table overlap',left,right)
lines = ['// SPDX-License-Identifier: BSD-3-Clause',
         '// Board RAM/reservations from this phone running-fdt.dtb; generated by build-menu-firmware.py.',
         '// Initial menu experiment only; high DRAM is not statically advertised.',
         '#include <Library/MemoryMapLib.h>',
         'STATIC EFI_MEMORY_REGION_DESCRIPTOR gMemoryDescriptor[] = {']
for idx, (name, base, size) in enumerate(reserved):
    display = name == 'splash_region'
    label = 'Display Reserved' if display else ('XBL DT' if name == 'XBL DT' else f'RSV{idx:02d} {name}'[:31])
    policy = 'AddMem' if display or name == 'XBL DT' else 'HobOnlyNoCacheSetting'
    if VERSION in ('9','10','11','12','13','14','15','16','17','18','19','20','21','22') and name == 'smem_region@81d00000':
        label, policy = 'SMEM', 'AddMem'
    if VERSION in ('9','10','11','12','13','14','15','16','17','18','19','20','21','22') and name == 'aop_cmd_db_region@81c60000':
        label, policy = 'AOP CMD DB', 'AddMem'
    attr = 'WRITE_THROUGH_XN' if display else 'UNCACHED_UNBUFFERED_XN'
    lines.append(f'  {{"{label}", 0x{base:x}, 0x{size:x}, {policy}, MEM_RES, UNCACHEABLE, Reserv, {attr}}},')
for name, base, size, kind in allocs:
    lines.append(f'  {{"{name}", 0x{base:x}, 0x{size:x}, AddMem, SYS_MEM, SYS_MEM_CAP, {kind}, WRITE_BACK}},')
lines += mmio + ['};', 'VOID GetMemoryMap (EFI_MEMORY_REGION_DESCRIPTOR **Map, UINT8 *Count) {',
                  '  *Map = gMemoryDescriptor; *Count = ARRAY_SIZE(gMemoryDescriptor);', '}']
assert len(reserved) + len(allocs) + len(mmio) < 128
path.write_text('\n'.join(lines)+'\n')
dsc = UEFI / 'Platforms/Meizu/meizu21Pkg/meizu21.dsc'
text = dsc.read_text().replace('PcdFrameBufferWidth|2340','PcdFrameBufferWidth|1080').replace('PcdFrameBufferHeight|1080','PcdFrameBufferHeight|2340')
dsc.write_text(text)
(OUT/'memory-audit.json').write_text(json.dumps({'dtb_sha256':hashlib.sha256(DTB.read_bytes()).hexdigest(),
    'raw_reserved':raw_reserved,'reserved':reserved,'initial_allocations':allocs,
    'final_ranges':final_ranges,'allocations_within_measured_ram':True,
    'allocation_reserved_overlap':False,'firmware_ram_overlap_check_passed':True,
    'reservation_union_preserved':True,'hardware_validated':False},indent=2)+'\n')
conf = OUT/'conf'; conf.mkdir(exist_ok=True)
for name in ['target','tools_def','build_rule']:
    (conf/(name+'.txt')).write_bytes((EDK/'BaseTools/Conf'/(name+'.template')).read_bytes())
packages = [UEFI,UEFI/'Common/Mu',UEFI/'Common/Mu_OEM_Sample',UEFI/'Platforms/Meizu',
    UEFI/'Silicon/Qualcomm',UEFI/'Silicon/Silicium',UNIX/'package',UNIX/'drivers/DarwinBoot',EDK]
env = dict(os.environ,WORKSPACE=str(UEFI),EDK_TOOLS_PATH=str(EDK/'BaseTools'),
    CONF_PATH=str(conf),PACKAGES_PATH=':'.join(map(str,packages)),PYTHON_COMMAND='python3',
    CLANG_BIN='/usr/lib/llvm-18/bin/',SOURCE_DATE_EPOCH=subprocess.check_output(
        ['git','-C',str(UEFI),'log','-1','--format=%ct'],text=True).strip())
env['PATH'] = f'{EDK}/BaseTools/BinWrappers/PosixLike:{EDK}/BaseTools/Source/C/bin:'+env['PATH']
cmd = ['build','-p','Platforms/Meizu/meizu21Pkg/meizu21.dsc','-a','AARCH64','-b','DEBUG','-t','CLANGPDB','-n','4']
for define in ['FD_BASE=0xa7100000','FD_SIZE=0x300000','FD_BLOCKS=768','DEVICE_MODEL=meizu21','ENABLE_SECUREBOOT=0']:
    cmd += ['-D',define]
if BRINGUP:
    cmd += ['-D', 'MEIZU21_XNU_BRINGUP=1']
    if VERSION in ('6','7','8','9','10','11','12','13','14','15','16','17','18','19','20','21','22'): cmd += ['-D', 'MEIZU21_OPTICAL_LOG=1']
    if VERSION in ('9','10','11','12','13','14','15','16','17','18','19','20','21','22'): cmd += ['-D', 'MEIZU21_STOCK_IO=1']
with (OUT/'build.log').open('w') as log:
    r = subprocess.run(cmd,cwd=UEFI,env=env,stdout=log,stderr=subprocess.STDOUT)
if r.returncode: raise SystemExit('Firmware build failed; see '+str(OUT/'build.log'))
fd = UEFI/'Build/meizu21Pkg/DEBUG_CLANGPDB/FV/SILICIUM_UEFI.fd'
assert fd.stat().st_size == 0x300000
print('Firmware built:',fd)
