#!/usr/bin/env python3
"""Build and round-trip verify a boot_b candidate. No phone operations."""
from pathlib import Path
import gzip, hashlib, json, struct, subprocess, zlib, uuid, re, os
from native.meizu21.boot_avb import seal_partition

ROOT = Path(__file__).resolve().parent
VERSION=os.environ.get('MEIZU21_TEST_VERSION','5')
assert VERSION in ('5','6','7','8','9','10','11','12','13','14','15','16','17','18','19','20','21','22')
OUT = ROOT/('build/native-v'+VERSION)
UEFI = ROOT/'sources/uefi-meizu21-native'
FD = UEFI/'Build/meizu21Pkg/DEBUG_CLANGPDB/FV/SILICIUM_UEFI.fd'

def shim(payload_size, output):
    assert payload_size > 0 and payload_size % 16 == 0
    subprocess.run(['clang-18','--target=aarch64-none-elf','-c',
                    '-DFD_BASE=0xa7100000','-DFD_SIZE=0x300000',
                    *(['-DMEIZU21_OPTICAL_LOG=1'] if VERSION in ('6','7','8','9','10','11','12','13','14','15','16','17','18','19','20','21','22') else []),
                    f'-DPAYLOAD_SIZE={payload_size}',str(ROOT/'meizu21-xnu-shim.S'),
                    '-o',str(output.with_suffix('.o'))],check=True)
    subprocess.run(['llvm-objcopy-18','-O','binary',str(output.with_suffix('.o')),str(output)],check=True)
    b=output.read_bytes()
    syms=subprocess.check_output(['llvm-nm-18','-n',str(output.with_suffix('.o'))],text=True)
    boundary=next(int(line.split()[0],16) for line in syms.splitlines() if line.endswith(' _Payload'))
    assert boundary == len(b) and len(b)%16 == 0
    assert b[56:60] == b'ARM\x64'
    assert struct.unpack_from('<QQ',b,8) == (0xa7100000,len(b)+0x300000+payload_size)
    return b

def build():
    audit=json.loads((OUT/'memory-audit.json').read_text())
    allocs={name:(base,size,kind) for name,base,size,kind in audit['initial_allocations']}
    assert allocs['XNU Window']==((0x980000000,0x180000000,'Conv' if VERSION in ('20','21','22') else 'LdData') if VERSION in ('8','9','10','11','12','13','14','15','16','17','18','19','20','21','22') else (0xb0000000,0x24000000,'LdData'))
    assert allocs['XNU Payload']==(0xf0000000,0x3800000,'LdData')
    fd=FD.read_bytes(); assert len(fd)==0x300000
    # Verify the built inner FV contains our application and its exact PE,
    # rather than trusting only the source FDF or a successful EDK build.
    fv=(FD.parent/'FVMAIN.Fv').read_bytes()
    target=uuid.UUID('DF419D41-58BC-48D8-BD4C-2178C96427A1').bytes_le
    at=(struct.unpack_from('<H',fv,48)[0]+7)&~7
    matches=[]
    stock=[]
    wanted={uuid.UUID(row['guid']).bytes_le:row for row in json.loads((ROOT/'build/stock-io-manifest.json').read_text())} if VERSION in ('9','10','11','12','13','14','15','16','17','18','19','20','21','22') else {}
    while at+24<=len(fv) and fv[at:at+24]!=b'\xff'*24:
        size=int.from_bytes(fv[at+20:at+23],'little')
        assert size>=24 and at+size<=len(fv)
        if fv[at:at+16]==target:
            assert fv[at+18]==9
            section=at+24
            while section+4<=at+size:
                count=int.from_bytes(fv[section:section+3],'little')
                assert count>=4 and section+count<=at+size
                if fv[section+3]==0x10: matches.append(fv[section+4:section+count])
                section=(section+count+3)&~3
        if fv[at:at+16] in wanted:
            row=wanted[fv[at:at+16]]
            assert fv[at+18]==2, 'Original drivers must wait for loader-controlled initialization'
            section=at+24
            while section+4<=at+size:
                count=int.from_bytes(fv[section:section+3],'little')
                assert count>=4 and section+count<=at+size
                if fv[section+3]==0x10:
                    expected=next(s for s in row['sections'] if s['type']==16)
                    assert hashlib.sha256(fv[section+4:section+count]).hexdigest()==expected['sha256']
                    stock.append(row['name'])
                section=(section+count+3)&~3
        at=(at+size+7)&~7
    assert matches==[(OUT/'Meizu21XnuLoader.efi').read_bytes()]
    if VERSION in ('9','10','11','12','13','14','15','16','17','18','19','20','21','22'): assert len(stock)==len(wanted)
    autogen=UEFI/'Build/meizu21Pkg/DEBUG_CLANGPDB/AARCH64/UniXNUPkg/Driver/UniXNUDxe/UniXNUDxe/DEBUG/AutoGen.c'
    value=re.search(r'_gPcd_FixedAtBuild_PcdUniXNUApplicationFile\[16\] = \{([^}]+)\}',autogen.read_text())[1]
    assert bytes(int(v.strip(),16) for v in value.split(','))==target
    payload=(OUT/'payload.bin').read_bytes()
    magic,body_size=struct.unpack_from('<II',payload)
    assert magic==0x50554e58 and body_size+8==len(payload)
    assert len(payload)<0x3700000 # final MB includes panic log, below trust_ui
    if VERSION in ('6','7','8','9','10','11','12','13','14','15','16','17','18','19','20','21','22'): assert len(payload)<0x3400000 # firmware log capture starts here
    payload+=bytes(-len(payload)%16)
    bootshim=shim(len(payload),OUT/'xnu-shim.bin')
    combined=bootshim+fd+payload
    dtb=(ROOT/'baselines/stock-firmware.dtb').read_bytes()
    baseline=json.loads((ROOT/'baselines/menu-v4-boot.json').read_text())
    assert hashlib.sha256(dtb).hexdigest()==baseline['stock_dtb_sha256']
    assert dtb[:4]==b'\xd0\x0d\xfe\xed' and len(dtb)==struct.unpack_from('>I',dtb,4)[0]
    kernel=gzip.compress(combined,mtime=0)+dtb
    (OUT/'Image.gz-dtb').write_bytes(kernel)
    (OUT/'empty-ramdisk').write_bytes(b'')
    image=OUT/('meizu21-xnu-test-v'+VERSION+'.img')
    subprocess.run(['python3',str(UEFI/'Resources/Scripts/mkbootimg.py'),
                    '--header_version','4','--kernel',str(OUT/'Image.gz-dtb'),
                    '--ramdisk',str(OUT/'empty-ramdisk'),'-o',str(image)],check=True)
    b=image.read_bytes()
    ks,rs,_,hs=struct.unpack_from('<4I',b,8)
    assert b[:8]==b'ANDROID!' and hs==1584 and rs==0 and struct.unpack_from('<I',b,40)[0]==4
    assert b[4096:4096+ks]==kernel
    dec=zlib.decompressobj(31)
    assert dec.decompress(kernel)==combined and dec.eof and dec.unused_data==dtb
    assert len(b)<96*1024*1024
    signature=struct.unpack_from('<I',b,1580)[0]
    sig_at=4096+((ks+4095)//4096)*4096
    assert len(b)==sig_at+((signature+4095)//4096)*4096 and not any(b[sig_at:])
    # A short write cannot repair original AVB metadata overwritten by a
    # previous larger image. Carry the complete own-phone boot_b extent.
    # The embedded vbmeta is original; the replacement kernel remains unsigned
    # and still requires the already-unlocked device.
    boot_avb = None
    if VERSION == '22':
        b, boot_avb = seal_partition(b, (ROOT/'backups/pre-ios-20261108/boot_b.img').read_bytes())
        image.write_bytes(b)
    sha=lambda data:hashlib.sha256(data).hexdigest()
    purpose='Conditional desktop boot from external system-root package, with minimal userspace fallback' if VERSION in ('9','10','11','12','13','14','15','16','17','18','19','20','21','22') else 'SM8650 single-core XNU and minimal Darwin userspace test; no full iOS system volume'
    if VERSION in ('20','21','22'): purpose='Native DarwinBoot/Darwin22/HFSX RAM-root and Goodix hardware qualification; userdata untouched'
    if VERSION=='22': purpose='Native DarwinBoot/Darwin22/Goodix; read-only APFS native UFS root and RAMFS data'
    if VERSION=='21': purpose='Native DarwinBoot/Darwin22/Goodix; native UFS HFSX root desktop candidate'
    result={'image':image.name,'bytes':len(b),'sha256':sha(b),'purpose':purpose,
            'firmware_sha256':sha(fd),'payload_sha256':sha((OUT/'payload.bin').read_bytes()),
            'shim_bytes':len(bootshim),'payload_bytes_padded':len(payload),'stock_dtb_sha256':sha(dtb),
            'header_version':4,'ramdisk_bytes':0,'signature_bytes':signature,'round_trip_verified':True,
            'fv_application_and_bds_target_verified':True,
            'original_storage_driver_images_verified':stock,
            'phone_tested':False,'storage_drivers':VERSION in ('9','10','11','12','13','14','15','16','17','18','19','20','21','22'),'deployment':('boot_b and first 2476720128 bytes of userdata only; APFS system read-only and RAMFS data volatile' if VERSION=='22' else 'boot_b and first 8GiB of existing userdata only; no other partitions or slot changes' if VERSION=='21' else 'boot_b only; existing rollback image retained separately')}
    if boot_avb is not None:
        result['embedded_boot_avb'] = boot_avb
    (OUT/'boot.json').write_text(json.dumps(result,indent=2)+'\n')
    (OUT/'firmware.fd').write_bytes(fd)
    print(json.dumps(result,indent=2))

if __name__=='__main__': build()
