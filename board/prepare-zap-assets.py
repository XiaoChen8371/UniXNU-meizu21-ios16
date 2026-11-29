#!/usr/bin/env python3
"""Extract this Meizu's signed GPU image; no firmware authentication or device access."""
from pathlib import Path
import hashlib,json,struct,zlib
r=Path(__file__).resolve().parents[2]
p=r/'inputs/stock-flyme-12.6.0.0A/vendor-firmware/gen70900_zap.mbn';b=p.read_bytes()
assert hashlib.sha256(b).hexdigest()=='708678531be893356bec70c7a75ccd4a85215378ecd7017564a16b3a325fab52'
assert b[:7]==b'\x7fELF\x01\x01\x01'
phoff=struct.unpack_from('<I',b,28)[0];step,count=struct.unpack_from('<HH',b,42)
headers=[struct.unpack_from('<8I',b,phoff+i*step) for i in range(count)]
assert headers==[(0,0,0,0,148,0,0x7000000,0),(1,4096,4096,4096,1072,1072,0x8000007,1048576),(0,8192,0,0,3896,3896,0x2000000,4096)]
meta=b[:148]+b[8192:12088];segment=b[4096:5168]
text='/* OEM Meizu firmware bytes: unchanged signature and executable segment. */\n#ifndef MEIZU_ZAP_ASSETS_H\n#define MEIZU_ZAP_ASSETS_H\n#include <stdint.h>\n'
report={'source':str(p.relative_to(r)),'source_sha256':hashlib.sha256(b).hexdigest(),'metadata':{},'segment':{},'pas_id':13,'destination':hex(0x9b09a000),'reservation_bytes':8192,'loaded_or_authenticated':False}
for name,data in [('Metadata',meta),('Segment',segment)]:
 text+='static const uint8_t meizuZap%s[%d]={\n'%(name,len(data))
 text+=''.join(' '+','.join('0x%02x'%v for v in data[at:at+16])+',\n' for at in range(0,len(data),16))+'};\n'
 crc=zlib.crc32(data);text+='#define MEIZU_ZAP_%s_CRC32 UINT32_C(0x%08x)\n'%(name.upper(),crc)
 report[name.lower()]={'bytes':len(data),'sha256':hashlib.sha256(data).hexdigest(),'crc32':'%08x'%crc}
text+='#endif\n';(r/'native/meizu21/components/MeizuZapAssets.h').write_text(text)
(r/'evidence/native-gpu/zap-assets.json').write_text(json.dumps(report,indent=2)+'\n')
print(json.dumps(report,indent=2))
