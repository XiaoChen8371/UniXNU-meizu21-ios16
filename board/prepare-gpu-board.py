#!/usr/bin/env python3
"""Extract actual GPU power bins from saved Meizu FDT; do not select a fuse bin."""
import hashlib,json,struct
from pathlib import Path
R=Path(__file__).resolve().parents[2]
p=R/'backups/pre-ios-20261108/running-fdt.dtb';b=p.read_bytes()
magic,total,off,strings=struct.unpack_from('>4I',b)
if magic!=0xd00dfeed or total>len(b):raise SystemExit('Invalid saved FDT')
stack=[];nodes={};i=off
while i<total:
 token=struct.unpack_from('>I',b,i)[0];i+=4
 if token==1:
  end=b.index(0,i);stack.append(b[i:end].decode());i=(end+4)&~3
  nodes['/'+'/'.join(x for x in stack if x)]={}
 elif token==2:stack.pop()
 elif token==3:
  size,nameoff=struct.unpack_from('>2I',b,i);i+=8
  start=strings+nameoff;end=b.index(0,start);name=b[start:end].decode()
  nodes['/'+'/'.join(x for x in stack if x)][name]=b[i:i+size];i=(i+size+3)&~3
 elif token==4:pass
 elif token==9:break
 else:raise SystemExit('Unknown FDT token')
def cells(data):return list(struct.unpack('>'+str(len(data)//4)+'I',data))
def one(props,name):return cells(props[name])[0]
gpu='/soc/qcom,kgsl-3d0@3d00000';g=nodes[gpu]
bins=[]
for path,props in nodes.items():
 if path.startswith(gpu+'/qcom,gpu-pwrlevel-bins/qcom,gpu-pwrlevels-'):
  if 'qcom,initial-pwrlevel' not in props:continue
  levels=[]
  for sub,v in nodes.items():
   if sub.rsplit('/',1)[0]!=path or 'qcom,gpu-freq' not in v:continue
   levels.append({'index':one(v,'reg'),'hz':one(v,'qcom,gpu-freq'),
     'voltage_level':one(v,'qcom,level'),'bus_index':one(v,'qcom,bus-freq'),
     'bus_min':one(v,'qcom,bus-min'),'bus_max':one(v,'qcom,bus-max')})
  bins.append({'path':path,'initial_level':one(props,'qcom,initial-pwrlevel'),
   'sku_codes':cells(props.get('qcom,sku-codes',b'')),
   'levels':sorted(levels,key=lambda v:v['index'])})
if not bins:raise SystemExit('No GPU power bins')
common=set.intersection(*[{x['hz'] for x in v['levels']} for v in bins])
out={'source':str(p.relative_to(R)),'sha256':hashlib.sha256(b).hexdigest(),
 'model':g['qcom,gpu-model'].rstrip(b'\0').decode(),'chipid':hex(one(g,'qcom,chipid')),
 'bins':bins,'common_frequencies_hz':sorted(common),
 'proposed_fixed_boot_hz':500000000 if 500000000 in common else None,
 'selected_bin':None,'reason':'speed-bin/SoC SKU not yet qualified; no Xiaomi ARC or bandwidth vote bytes reused',
 'arc_vote_encoding':'requires Meizu live command database; voltage_level is not a packed HFI ARC vote'}
(R/'evidence/native-gpu/power-bins.json').write_text(json.dumps(out,indent=2)+'\n')
print('GPU bins:',len(bins),'common boot 500MHz:',500000000 in common)
