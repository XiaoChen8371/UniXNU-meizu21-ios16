#!/usr/bin/env python3
"""Port the pinned hakios read-only APFS/VFS and RAMFS into native Darwin22.
Hardware I/O remains the native UFS/mdev backend; legacy hardware headers and
loader diagnostics are deliberately not dependencies of the filesystem.
"""
from pathlib import Path
import shutil,re
r=Path(__file__).resolve().parents[2];old=r/'sources/hakios-reference/xnu-src/xnu-8796.121.2';tree=r/'native/xnu-meizu21'
def put(p,s):
 if not p.exists() or p.read_text()!=s:p.write_text(s)
for name in ['apfs','ramfs']:
 shutil.copytree(old/'bsd/miscfs'/name,tree/'bsd/miscfs'/name,dirs_exist_ok=True)
p=tree/'bsd/miscfs/apfs/apfs_vfsops.c';s=p.read_text().replace('#include <sys/hakios.input.h>\n','').replace('#include <sys/hakios.virtio_blk.h>\n','')
a=s.index('/* kern.hakios_memory:');b=s.index('SYSCTL_PROC(_kern, OID_AUTO, apfs_stats',a);s=s[:a]+s[b:]
s=s.replace('am->am_nx.cheap_requests = !hakios_ufs_dev(rdev) && !hakios_virtio_blk_dev(rdev);','am->am_nx.cheap_requests = false; /* Native UFS-backed mdev; real hardware requests. */');put(p,s)
p=tree/'bsd/miscfs/apfs/apfs_vnops.c';s=p.read_text().replace('thread_runnable_and_run_self','meizu_apfs_thread_times');put(p,s)
p=tree/'osfmk/kern/thread.c';s=p.read_text();marker='uint64_t\nthread_last_run_time(thread_t th)'
if 'meizu_apfs_thread_times(uint64_t *runnable' not in s:
 assert marker in s;s=s.replace(marker,'''/* APFS lock timing, using native scheduler accounting. */
void meizu_apfs_thread_times(uint64_t *runnable, uint64_t *run);
void meizu_apfs_thread_times(uint64_t *runnable, uint64_t *run)
{
 thread_t thread=current_thread();
 boolean_t istate=ml_set_interrupts_enabled(FALSE);
 uint64_t now=mach_absolute_time();
 *runnable=thread->runnable_timer.all_bits+(now-thread->runnable_timer.tstamp);
 *run=recount_current_thread_time_mach();
 ml_set_interrupts_enabled(istate);
}

'''+marker,1)
put(p,s)
p=tree/'config/MASTER';s=p.read_text();anchor='options\t\tSWEET_HFS'
if not re.search(r'^options\s+APFS\b',s,re.M):s=s.replace(anchor,'options\t\tAPFS\t\t# Native read-only APFS\t# <apfs>\noptions\t\tRAMFS\t\t# Native writable RAM data\t# <ramfs>\n'+anchor,1)
put(p,s)
p=tree/'config/MASTER.arm64.sweet';s=p.read_text().replace('[ devfs fdesc fifo mockfs sweet_hfs','[ devfs fdesc fifo mockfs sweet_hfs apfs ramfs');put(p,s)
p=tree/'bsd/conf/files';s=p.read_text()
for name in ['apfs_deflate','apfs_zbitmap','apfs_lib','apfs_vfsops','apfs_vnops']:
 entry=f'bsd/miscfs/apfs/{name}.c\t\toptional apfs'
 if entry not in s:s+='\n'+entry
if 'bsd/miscfs/ramfs/ramfs.c' not in s:s+='\nbsd/miscfs/ramfs/ramfs.c\t\toptional ramfs\n'
put(p,s)
p=tree/'bsd/conf/Makefile.arm64';s=p.read_text();entry='apfs_deflate.o_CFLAGS_ADD += -idirafter $(shell $(CC) -print-resource-dir)/include'
if entry not in s:s+='\n'+entry+'\n'
put(p,s)
p=tree/'bsd/vfs/vfs_conf.c';s=p.read_text();src=(old/'bsd/vfs/vfs_conf.c').read_text()
# Integrate the original VFS records; preserve all existing native filesystem slots.
if 'FT_APFS' not in s:
 s=s.replace('FT_MOCKFS  = 0x6D6F636B','FT_APFS = 0x61706673,\n\tFT_RAMFS = 0x72616D66,\n\tFT_MOCKFS  = 0x6D6F636B')
 for macro in ['APFS','RAMFS']:
  pattern=r'#if '+macro+r'\n.*?#endif /\* '+macro+r' \*/'
  regions=re.findall(pattern,src,re.S)
  extern=next(x for x in regions if 'extern  struct vfsops' in x)
  table=next(x for x in regions if '.vfc_vfsops' in x)
  op=next(x for x in regions if 'extern const struct vnodeopv_desc' in x)
  ops=next(x for x in regions if '&'+macro.lower()+'_vnodeop_opv_desc' in x)
  s=s.replace('enum fs_type_num {',extern+'\n\nenum fs_type_num {',1)
  table_at=s.index('struct vfstable vfstbllist[]') if 'struct vfstable vfstbllist[]' in s else s.index('vfstbllist[]')
  at=s.index('#if MOCKFS',table_at);s=s[:at]+table+'\n\n'+s[at:]
  at=s.index('const struct vnodeopv_desc *vfs_opv_descs[]');s=s[:at]+op+'\n\n'+s[at:]
  at=s.index('#if MOCKFS',s.index('const struct vnodeopv_desc *vfs_opv_descs[]'));s=s[:at]+ops+'\n'+s[at:]
put(p,s)
print('Native read-only APFS and RAMFS source integration prepared. No phone operations.')
