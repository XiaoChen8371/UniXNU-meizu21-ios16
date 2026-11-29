#!/usr/bin/env python3
"""Prepare the phone's original storage drivers for a separate native profile."""
from pathlib import Path
import json,shutil,struct,uuid,os
root=Path(__file__).resolve().parent
fw=root/'sources/uefi-meizu21-native/Platforms/Meizu/meizu21Pkg'
rows={r['name']:r for r in json.loads((root/'build/stock-uefi-drivers/inventory.json').read_text())}
names=['EnvDxeEnhanced','ScmDxeCompat','SmemDxe','DALSys','HWIODxeDriver','ChipInfo',
       'PlatformInfoDxeDriver','HALIOMMU','CmdDbDxe','PwrUtilsDxe','NpaDxe','RpmhDxe',
       'ULogDxe','VcsDxe','ClockDxe','ICBDxe','UFSDxe']
if int(os.environ.get('MEIZU21_TEST_VERSION','9')) >= 11:
    names.insert(names.index('ScmDxeCompat'), 'ShmBridgeDxeLA')
if int(os.environ.get('MEIZU21_TEST_VERSION','9')) >= 12:
    names.remove('ScmDxeCompat')
    names.insert(names.index('PlatformInfoDxeDriver')+1, 'ScmDxeCompat')
if int(os.environ.get('MEIZU21_TEST_VERSION','9')) >= 14:
    names.remove('ULogDxe')
    names.insert(names.index('HALIOMMU')+1, 'ULogDxe')
lines=[];manifest=[];ffs=[];table=['static const struct { const char *name; efi_guid guid; } meizu_stock_images[] = {']
for name in names:
    row=rows[name];directory=fw/'Binaries/Stock'/name;directory.mkdir(parents=True,exist_ok=True)
    binary=next(s for s in row['sections'] if s['type']==16)
    content=(root/binary['file']).read_bytes();pe=struct.unpack_from('<I',content,0x3c)[0]
    subsystem=struct.unpack_from('<H',content,pe+24+68)[0]
    kind='DXE_RUNTIME_DRIVER' if subsystem==12 else 'DXE_DRIVER'
    shutil.copyfile(root/binary['file'],directory/(name+'.efi'))
    depex=next((s for s in row['sections'] if s['type']==19),None)
    binaries=f'  PE32|{name}.efi|*\n'
    if depex:
        shutil.copyfile(root/depex['file'],directory/(name+'.depex'))
        binaries+=f'  DXE_DEPEX|{name}.depex|*\n'
    (directory/(name+'.inf')).write_text(f'''# Extracted from this phone's verified uefi_b.img; see stock-io-manifest.json.
[Defines]
  INF_VERSION = 0x00010017
  BASE_NAME = {name}
  FILE_GUID = {row['guid']}
  MODULE_TYPE = {kind}
  VERSION_STRING = 1.0
[Binaries.AARCH64]
{binaries}
''')
    lines.append(f'  INF meizu21Pkg/Binaries/Stock/{name}/{name}.inf')
    # Keep the images out of automatic DXE dispatch; start them with logs.
    ffs.append(f'''  FILE FREEFORM = {row['guid']} {{
    SECTION PE32 = meizu21Pkg/Binaries/Stock/{name}/{name}.efi
    SECTION UI = "{name}"
  }}''')
    a,b,c,d,e,f=uuid.UUID(row['guid']).fields
    tail=bytes([d,e])+f.to_bytes(6,'big')
    table.append(f'  {{"{name}", {{0x{a:x},0x{b:x},0x{c:x},{{'+','.join(hex(n) for n in tail)+'}}},')
    manifest.append(row)
(fw/'Include/StockIoDxe.inc').write_text('\n'.join(lines)+'\n')
(fw/'Include/StockIoDsc.inc').write_text('\n'.join(line.replace('  INF ','  ') for line in lines)+'\n')
(fw/'Include/StockIoFfs.inc').write_text('\n'.join(ffs)+'\n')
table.append('};')
out=root/('build/native-v'+os.environ.get('MEIZU21_TEST_VERSION','9'));out.mkdir(exist_ok=True)
(out/'stock-io-table.h').write_text('\n'.join(table)+'\n')
(root/'build/stock-io-manifest.json').write_text(json.dumps(manifest,indent=2)+'\n')
print('Prepared',len(names),'original drivers; display/charger/USB application policy excluded.')
