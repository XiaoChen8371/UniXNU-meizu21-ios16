#!/usr/bin/env python3
"""Complete the iOS16 userland identity; leave hardware/MMIO nodes intact."""
from pathlib import Path
import re,struct,sys
r=Path(__file__).resolve().parents[2]
s=(r/'sources/hakios-reference/xnuloader/identity.h').read_text()
def identity(label):
 table=re.search(r'identity_'+label+r'\[\] = \{(.*?)\};',s,re.S)[1]
 raw=re.search(r'identity_'+label+r'_data\[\] = \{(.*?)\};',s,re.S)[1]
 b=bytes(int(x,16) for x in re.findall(r'0x([0-9a-fA-F]{2})',raw))
 return {k:b[int(o):int(o)+int(n)] for k,o,n in re.findall(r'\{ "([^"]+)", (\d+), (\d+) \}',table)}
u32=lambda n:struct.pack('<I',n)
u64=lambda n:struct.pack('<Q',n)
root=identity('root');root.update({'platform-name':b't8015\0','serial-number':b'MEIZU21DEV001'.ljust(32,b'\0'),'mlb-serial-number':b'MEIZU21DEVMLB001'.ljust(32,b'\0'),'model-number':b'MQAC2'.ljust(32,b'\0'),'region-info':b'LL/A'.ljust(32,b'\0'),'regulatory-model-number':b'A1865'.ljust(32,b'\0')})
chosen={'display-scale':u32(3),'display-rotation':u32(0),'unique-chip-id':u64(0x4d5a3231444556),'chip-id':u32(0x8015),'board-id':u32(6),'mac-address-wifi0':bytes.fromhex('024d5a210001'),'mac-address-bluetooth0':bytes.fromhex('024d5a210002'),'boot-manifest-hash':b'MEIZU21-DEVELOPMENT'.ljust(48,b'\0'),'software-behavior':bytes(16),'firmware-version':b'iBoot-8422.100.650\0'}
for arg in sys.argv[1:]:
 p=Path(arg);data=p.read_bytes()
 def walk(at):
  n,c=struct.unpack_from('<II',data,at);at+=8;props={}
  for _ in range(n):
   k=data[at:at+32].split(b'\0')[0].decode();l=struct.unpack_from('<I',data,at+32)[0]&0x7fffffff;props[k]=data[at+36:at+36+l];at+=36+(l+3)//4*4
  name=props.get('name',b'').rstrip(b'\0').decode();children=[]
  for _ in range(c):child,at=walk(at);children.append(child)
  if name=='device-tree':
   old=props.get('compatible',b'');props.update(root);props['compatible']=b'\0'.join(dict.fromkeys([x for x in (root['compatible']+old+b'meizu,meizu21\0').split(b'\0') if x]))+b'\0'
  elif name=='chosen':props.update(chosen)
  elif name=='product':props.update(identity('product'));props['artwork-display-gamut']=b'sRGB\0'
  if name=='product':
   hp={'name':b'haptics\0','closed-loop':u32(1),'supports-3rd-party-haptics':u32(1)}
   node=struct.pack('<II',len(hp),0)
   for k,v in hp.items():node+=k.encode().ljust(32,b'\0')+struct.pack('<I',len(v))+v+bytes((-len(v))%4)
   if not any(ch[8+32+4:8+32+4+8]==b'haptics\0' for ch in children if len(ch)>50):children.append(node)
  if name=='arm-io':
   # D248: the Bluetooth node bluetoothd and BlueTool read (transport-encoding, transport-speed, local-mac-address; IODeviceTree:/arm-io/bluetooth).
   bp={'name':b'bluetooth\0','device_type':b'bluetooth\0','compatible':b'bluetooth,wcn7850\0','transport-encoding':u32(1),'transport-speed':u32(115200),
       'local-mac-address':bytes.fromhex('024d5a210001')}
   bnode=struct.pack('<II',len(bp),0)
   for k,v in bp.items():bnode+=k.encode().ljust(32,b'\0')+struct.pack('<I',len(v))+v+bytes((-len(v))%4)
   if not any(b'bluetooth\0' in ch[:80] for ch in children):children.append(bnode)
  c=len(children)
  out=struct.pack('<II',len(props),c)
  for k,v in props.items():out+=k.encode().ljust(32,b'\0')+struct.pack('<I',len(v))+v+bytes((-len(v))%4)
  return out+b''.join(children),at
 p.write_bytes(walk(0)[0]);print('Completed userland identity:',p)
