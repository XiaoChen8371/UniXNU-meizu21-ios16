#!/usr/bin/env python3
"""Linux port of UniXNU-sheng scripts/build-ath12k-wifi.py: compile the Ath12kWifi module to Mach-O kernel objects for the Meizu 21 XNU build.
Usage: build-ath12k-objects.py <module dir> <output dir>"""
import hashlib, json, shlex, shutil, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
TRIPLE='arm64-apple-macos13.3'
LLVM=Path('/usr/lib/llvm-18/bin')
module=Path(sys.argv[1]).resolve(); out=Path(sys.argv[2]).resolve(); out.mkdir(parents=True,exist_ok=True)
raw=out/'raw'; raw.mkdir(exist_ok=True)
subprocess.run(['bash',str(module/'tools/prepare.sh')],check=True,stdout=subprocess.DEVNULL)
clang=str(LLVM/'clang')
resource=subprocess.run([clang,'-print-resource-dir'],check=True,capture_output=True,text=True).stdout.strip()+'/include'
flags=['-target',TRIPLE,'-mkernel','-O2','-g0','-ffreestanding','-fno-builtin','-fno-common','-fno-strict-aliasing','-fwrapv',
 '-fno-stack-protector','-Wno-incompatible-pointer-types','-Wno-error','-fno-delete-null-pointer-checks','-mgeneral-regs-only','-momit-leaf-frame-pointer','-std=gnu11','-w',
 '-DCONFIG_ATH12K_DEBUG','-DCONFIG_ATH_REG_DYNAMIC_USER_REG_HINTS=1','-DCONFIG_CFG80211=1','-DCONFIG_MAC80211=1','-DCONFIG_MAC80211_STA_HASH_MAX_SIZE=0','-DCONFIG_MAC80211_RC_DEFAULT=""',
 '-nostdinc','-isystem',str(module/'shim/libc'),'-isystem',resource,'-include','lx_pci.h',
 '-I',str(module/'shim/include'),'-I',str(module/'include'),'-I',str(module/'out/pinned'),'-I',str(module/'src'),'-I',str(module/'out')]
trees={'ath12k':['-I',str(module/'out/ath12k-src'),'-I',str(module/'out/ath12k-src/wifi7')],'mhi':['-I',str(module/'out/mhi-src')],'qmi':['-I',str(module/'out/os-src')]}
trees.update({n:['-I',str(module/'out'/n)] for n in ('mac80211','cfg80211')})
trees['generated']=trees['cfg80211']
trees['crypto']=['-I',str(module/'shim/crypto'),'-I',str(module/'out/crypto')]
jobs=[]
for line in (module/'tools/sources.txt').read_text().splitlines():
    line=line.strip()
    if not line or line.startswith('#'): continue
    tree,_,name=line.partition(':') if ':' in line else ('','',line)
    if tree=='ath12k': src=module/'out/ath12k-src'/name
    elif tree=='mhi': src=module/'out/mhi-src'/name
    elif tree=='qmi': src=module/'out/os-src'/name
    elif tree in ('mac80211','cfg80211','crypto'): src=module/'out'/tree/name
    elif tree=='generated': src=module/'out'/name
    else: src=module/name
    obj=out/(('w7_' if '/wifi7/' in str(src) else tree+'_' if tree else '')+src.stem+'.o')
    extra=trees.get(tree,trees['ath12k'] if name.startswith('src/') else [])
    if name.startswith('src/nw_cfg80211_'): extra=trees['cfg80211']
    if name=='src/nw_fils.c': extra=trees['mac80211']
    if name=='src/nw_crypto_mac80211.c': extra=trees['crypto']+trees['mac80211']
    if tree=='crypto' and name=='aes-siv.c': extra=[*extra,'-Daes_siv_encrypt=nw_aes_siv_encrypt','-Daes_siv_decrypt=nw_aes_siv_decrypt']
    jobs.append((src,obj,extra))
def build(job):
    src,obj,extra=job; r_obj=raw/obj.name
    r=subprocess.run([clang,'-c',*extra,*flags,str(src),'-o',str(r_obj)],capture_output=True,text=True)
    if r.returncode:
        sys.stderr.write(f'compile failed: {src}\n{r.stderr[:1500]}\n'); return None
    return r_obj
with ThreadPoolExecutor(6) as pool: res=list(pool.map(build,jobs))
bad=[j[0] for j,r in zip(jobs,res) if r is None]
print(f'objects {len(jobs)-len(bad)}/{len(jobs)} compiled; failures {len(bad)}')
for b in bad[:20]: print('FAIL',b)
if bad: sys.exit(1)
(out/'objects.txt').write_text(''.join(f'{r}\n' for r in res))
