#!/usr/bin/env python3
"""Create the native HFSX cryptex cache aliases once, before launching PID1."""
from pathlib import Path
import shutil
r=Path(__file__).resolve().parents[2];tree=r/'native/xnu-meizu21'
shutil.copyfile(r/'native/meizu21/components/MeizuCachePaths.inc',tree/'bsd/vfs/MeizuCachePaths.inc')
p=tree/'bsd/vfs/vfs_syscalls.c';s=p.read_text();anchor='int\nsymlink(__unused proc_t p, struct symlink_args *uap, __unused int32_t *retval)';assert anchor in s
if '#include "MeizuCachePaths.inc"' not in s:s=s.replace(anchor,'#include "MeizuCachePaths.inc"\n\n'+anchor,1)
p.write_text(s)
p=tree/'bsd/kern/bsd_init.c';s=p.read_text();anchor='\tmeizu21_ufs_checkpoint("before launchd exec",5);';assert anchor in s
if 'meizu_prepare_cache_paths();' not in s:s=s.replace(anchor,'#if defined(ARM64_BOARD_CONFIG_SWEET)\n\textern void meizu_prepare_cache_paths(void);\n\tmeizu_prepare_cache_paths();\n#endif\n'+anchor,1)
p.write_text(s)
print('Native pre-launchd cache-path preparation applied; no phone operations.')
