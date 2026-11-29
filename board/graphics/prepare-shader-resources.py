#!/usr/bin/env python3
"""Restore original 20F66 shader resources to the boot overlay; offline only."""
from pathlib import Path
import hashlib,json,re,shutil,struct,subprocess,sys
r=Path(__file__).resolve().parents[3]
out=r/'build/native-gpu';original=out/'shader-original'
prefixes=(
 'System/Library/Frameworks/QuartzCore.framework/',
 'System/Library/Frameworks/MetalPerformanceShaders.framework/Frameworks/MPSCore.framework/',
 'System/Library/Frameworks/MetalPerformanceShaders.framework/Frameworks/MPSFunctions.framework/',
 'System/Library/Frameworks/MetalPerformanceShaders.framework/Frameworks/MPSImage.framework/',
 'System/Library/Frameworks/CoreImage.framework/',
 'System/Library/PrivateFrameworks/CoreUI.framework/',
 'System/Library/PrivateFrameworks/MediaCoreUI.framework/',
 'System/Library/PrivateFrameworks/RenderBox.framework/',
)
# The original selector intentionally omitted framework .metallib files.
# Read the existing IPSW's technical listing instead of relying on that subset.
listing=r/'sources/hakios-reference/sysimage/rootfs.slt'
paths=[];entry={}
for line in listing.open():
 line=line.rstrip('\n')
 if not line:
  path=entry.get('Path','')
  if path.endswith('.metallib') and path.startswith(prefixes):paths.append(path)
  entry={}
 elif ' = ' in line:
  key,value=line.split(' = ',1);entry[key]=value
assert paths and len(set(paths))==len(paths)
files=out/'shader-files.txt';files.write_text('\n'.join(paths)+'\n')
if any(not (original/p).is_file() for p in paths):
 subprocess.run(['7z','x','-y','-bso0','-bsp0','-o'+str(original),
                 str(r/'build/ipsw/20F66/096-04088-077.dmg'),'@'+str(files)],check=True)
sys.path.insert(0,str(r/'sources/hakios-reference/tools'));import metallib
destination=out/'desktop-extensions/MeizuShaderResources';rows=[]
if destination.exists():shutil.rmtree(destination)
for path in paths:
 data=(original/path).read_bytes();functions=[]
 if data[:4]==b'MTLB':
  data,header,functions=metallib.parse(str(original/path))
  assert len(data)==header['total'] and functions
  for function in functions:
   bitcode,_=metallib.bitcode_of(data,header,function)
   assert bitcode[:4]==b'BC\xc0\xde',(path,function.get('name'))
  kind='MTLB/AIR'
 else:
  # CoreImage also ships optional Apple GPU binary archives alongside its
  # AIR libraries. Preserve their bytes; never describe them as Adreno code.
  assert data[:4]==b'\xcf\xfa\xed\xfe',path
  kind='original Apple Mach-O archive, not Adreno code'
 target=destination/path;target.parent.mkdir(parents=True,exist_ok=True)
 target.write_bytes(data);target.chmod(0o644)
 rows.append({'original_path':'/'+path,'bytes':len(data),'format':kind,'functions':len(functions),
              'sha256':hashlib.sha256(data).hexdigest()})
report={'source':'iPhone10,3/iPhone10,6 iOS 16.5 20F66 existing restore IPSW',
        'source_dmg':'096-04088-077.dmg','files':rows,'userdata_modified':False}
(out/'shader-resources.json').write_text(json.dumps(report,indent=2)+'\n')
print('Restored original shader libraries:',len(rows),'bytes:',sum(x['bytes'] for x in rows))
