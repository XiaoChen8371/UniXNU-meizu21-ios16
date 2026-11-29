#!/usr/bin/env python3
"""Rebuild D24 APFS with original framework resources; offline, no device IO."""
from pathlib import Path
import hashlib,json,os,shutil,struct,subprocess,sys
r=Path(__file__).resolve().parents[3];out=r/'build/native-root-d29';out.mkdir(exist_ok=True)
stage=out/'system';stage.mkdir(exist_ok=True)
sys.path.insert(0,str(r/'sources/hakios-reference/tools/apfs'));import apfs
base=r/'build/native-root-d24/system-d24.apfs'
v=apfs.pick_volume(apfs.Container(str(base)),None)
manifest=[];total=0
for path,name,oid,kind in apfs.walk(v,2):
 inode=v.inode(oid);relative=path.lstrip('/');dest=stage/relative;target=''
 if kind==4:dest.mkdir(exist_ok=True)
 elif kind==10:
  target=inode.contents().decode('utf-8','surrogateescape');os.symlink(target,dest)
 elif kind==8:
  data=inode.contents();dest.write_bytes(data);total+=len(data)
 else:raise RuntimeError((path,kind))
 manifest.append(f'{inode.mode:o}\t{inode.owner}\t{inode.group}\t{relative}\t{target}\n')
 if len(manifest)%5000==0:print('Retained',len(manifest),'entries,',total//2**20,'MiB',flush=True)
added=json.loads((r/'native/meizu21/graphics/extra-system-shaders.json').read_text())
for item in added:
 relative=item['path'].lstrip('/');data=(r/'build/native-gpu/shader-original'/relative).read_bytes()
 assert hashlib.sha256(data).hexdigest()==item['sha256']
 dest=stage/relative;assert not dest.exists(),relative;dest.write_bytes(data)
 manifest.append(f'100644\t0\t0\t{relative}\t\n')
metadata=out/'system.manifest';metadata.write_text(''.join(manifest),errors='surrogateescape')
image=out/'system-d29.apfs'
print('Building APFS with',len(added),'additional original resources',flush=True)
subprocess.run(['python3',str(r/'sources/hakios-reference/tools/apfs/mkapfs.py'),'-z','-o',str(image),'System='+str(stage)+',manifest='+str(metadata)],check=True)
def sha(path):
 h=hashlib.sha256()
 with path.open('rb') as f:
  while b:=f.read(8*1024*1024):h.update(b)
 return h.hexdigest()
digest=sha(image);header=bytearray(4096);header[:8]=b'MZIOSR01';struct.pack_into('<Q',header,8,image.stat().st_size);header[16:48]=bytes.fromhex(digest)
root=out/'userdata-ios16-d29.img'
with root.open('wb') as dst,image.open('rb') as src:dst.write(header);shutil.copyfileobj(src,dst,8*1024*1024)
report={'revision':'d29','base_image_sha256':'f98b6f8f299931b1fdebeec15069855cc64d23e8a62b3bdf549fd3631104a3e4','base_image_bytes':2490089472,'system_bytes':image.stat().st_size,'system_sha256':digest,'image':str(root),'image_bytes':root.stat().st_size,'image_sha256':sha(root),'retained_entries':len(manifest)-len(added),'added_shader_files':len(added),'resources':added}
(out/'root.json').write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report,indent=2),flush=True)
