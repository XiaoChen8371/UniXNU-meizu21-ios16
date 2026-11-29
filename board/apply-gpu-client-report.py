#!/usr/bin/env python3
"""Keep full per-process rendering failures in the existing static GPU page."""
from pathlib import Path
r=Path(__file__).resolve().parents[2]
p=r/'native/xnu-meizu21/iokit/Kernel/meizu21-ufs-root/Adreno740/NativeAdrenoPublish.cpp'
s=p.read_text()
anchor='struct NativeAdrenoClientText native_adreno_client_text[4];'
if 'struct MeizuGpuRenderFailure' not in s:
 s=s.replace(anchor,anchor+'''
struct MeizuGpuRenderFailure {char name[20],first[256],last[256];unsigned length,count;bool active,keepFirst;};
static MeizuGpuRenderFailure meizu_gpu_render_failures[8];
''')
 anchor='        if(value>=0x8000) {'
 block='''        // A render failure is distinct from the short latest-status stream.
        // Process-local cursors prevent interleaved clients mixing characters.
        if(value==0x7ffd || value==0x7ffc || (value>=0x7000 && value<0x7100)) {
            char who[20]={};proc_selfname(who,sizeof who);
            MeizuGpuRenderFailure *record=nullptr;
            for(auto &entry:meizu_gpu_render_failures) {
                if(!strncmp(entry.name,who,sizeof who)){record=&entry;break;}
            }
            if(!record && value==0x7ffd)for(auto &entry:meizu_gpu_render_failures)
                if(!entry.name[0]){strlcpy(entry.name,who,sizeof entry.name);record=&entry;break;}
            if(record) {
                if(value==0x7ffd){record->length=0;record->last[0]=0;record->active=true;record->keepFirst=!record->first[0];record->count++;return kIOReturnUnsupported;}
                if(value==0x7ffc){record->active=false;return kIOReturnUnsupported;}
                if(record->active){
                    unsigned n=record->length;
                    if(n<sizeof(record->last)-1){record->last[n]=char(value&255);record->last[n+1]=0;if(record->keepFirst){record->first[n]=record->last[n];record->first[n+1]=0;}record->length=n+1;}
                    return kIOReturnUnsupported;
                }
            }
        }
'''
 assert s.count(anchor)==1;s=s.replace(anchor,block+anchor)
p.write_text(s)
