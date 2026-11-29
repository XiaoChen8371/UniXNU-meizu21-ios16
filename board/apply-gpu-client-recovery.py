#!/usr/bin/env python3
"""Remove Meizu's cumulative discovery-open cap, retaining live slot limits."""
from pathlib import Path
r=Path(__file__).resolve().parents[2]
p=r/'native/xnu-meizu21/iokit/Kernel/meizu21-ufs-root/Adreno740/NativeAdrenoPublish.cpp'
s=p.read_text()
old='    const unsigned cap=strncmp(opener,"backboardd",sizeof opener)?(limit && limit<8?limit:8):limit;'
new='''    // Meizu's Vulkan discovery opens and cleanly closes a query connection
    // before the real device connection. A lifetime count by process NAME
    // permanently disabled Metal after four ordinary discovery sequences or
    // process relaunches. The existing live slot allocator and failed-close
    // quarantine remain the resource limits; no failed slot is reclaimed.
    int meizuMode=0;PE_parse_boot_argn("meizu_gmu_start",&meizuMode,sizeof(meizuMode));
    const unsigned cap=meizuMode==5?0:
        (strncmp(opener,"backboardd",sizeof opener)?(limit && limit<8?limit:8):limit);'''
if 'int meizuMode=0;' not in s:
    assert s.count(old)==1
    s=s.replace(old,new)
# Preserve the first compositor Objective-C failure across process restarts.
old='''                row=value&0x3f;length=0;
                if(row<48)memset(native_adreno_metal_rows[row],0,sizeof(native_adreno_metal_rows[row]));'''
new='''                row=value&0x3f;length=0;
                if(row>=46 && row<48 && native_adreno_metal_rows[row][0])row=48;
                if(row<48)memset(native_adreno_metal_rows[row],0,sizeof(native_adreno_metal_rows[row]));'''
if new not in s:
    assert s.count(old)==1
    s=s.replace(old,new)
p.write_text(s)
