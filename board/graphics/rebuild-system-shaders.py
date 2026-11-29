#!/usr/bin/env python3
"""Offline: retain the existing APFS root and restore its omitted shader files."""
from pathlib import Path
import hashlib,json,os,shutil,struct,subprocess,sys
r=Path(__file__).resolve().parents[3];out=r/'build/native-root-d24';out.mkdir(exist_ok=True)
stage=out/'system';stage.mkdir(exist_ok=True)
sys.path.insert(0,str(r/'sources/hakios-reference/tools/apfs'));import apfs
base=r/'sources/hakios-reference/userland/system.apfs'
v=apfs.pick_volume(apfs.Container(str(base)),None)
manifest=[];total=0
for path,name,oid,kind in apfs.walk(v,2):
 inode=v.inode(oid);relative=path.lstrip('/');dest=stage/relative
 target=''
 if kind==4:dest.mkdir(exist_ok=True)
 elif kind==10:
  target=inode.contents().decode('utf-8','surrogateescape');os.symlink(target,dest)
 elif kind==8:
  data=inode.contents();dest.write_bytes(data);total+=len(data)
 else:raise RuntimeError((path,kind))
 manifest.append(f'{inode.mode:o}\t{inode.owner}\t{inode.group}\t{relative}\t{target}\n')
 if len(manifest)%5000==0:print('Retained',len(manifest),'entries,',total//2**20,'MiB',flush=True)
shaders=json.loads((r/'build/native-gpu/shader-resources.json').read_text())
for row in shaders['files']:
 relative=row['original_path'].lstrip('/');source=r/'build/native-gpu/shader-original'/relative
 data=source.read_bytes();assert hashlib.sha256(data).hexdigest()==row['sha256']
 dest=stage/relative;assert not dest.exists(),relative;dest.write_bytes(data)
 manifest.append(f'100644\t0\t0\t{relative}\t\n')
metadata=out/'system.manifest';metadata.write_text(''.join(manifest),errors='surrogateescape')
print('Building APFS with original metadata and',len(shaders['files']),'restored shaders',flush=True)
image=out/'system-d24.apfs'
subprocess.run(['python3',str(r/'sources/hakios-reference/tools/apfs/mkapfs.py'),'-z','-o',str(image),'System='+str(stage)+',manifest='+str(metadata)],check=True)
def sha(path):
 h=hashlib.sha256()
 with path.open('rb') as f:
  while b:=f.read(8*1024*1024):h.update(b)
 return h.hexdigest()
digest=sha(image);header=bytearray(4096);header[:8]=b'MZIOSR01';struct.pack_into('<Q',header,8,image.stat().st_size);header[16:48]=bytes.fromhex(digest)
root=out/'userdata-ios16-d24.img'
with root.open('wb') as dst,image.open('rb') as src:
 dst.write(header);shutil.copyfileobj(src,dst,8*1024*1024)
report={'revision':'d24','base_image_sha256':'f2a7d2977176dc6abaf2b8c5c4e67411b1a1e817a034c73c7e4bac78398e01c3','base_image_bytes':2476720128,'system_bytes':image.stat().st_size,'system_sha256':digest,'image':str(root),'image_bytes':root.stat().st_size,'image_sha256':sha(root),'retained_entries':len(manifest)-len(shaders['files']),'added_shader_files':len(shaders['files'])}
(out/'root.json').write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report,indent=2),flush=True)
