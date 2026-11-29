#!/usr/bin/env python3
"""Apply EFI-owned discontiguous RAM support to the pinned native assembly."""
from pathlib import Path
import shutil, subprocess
r=Path(__file__).resolve().parents[2]; tree=r/'native/xnu-meizu21'
patch=r/'native/meizu21/patches/meizu-owned-ram.patch'
check=subprocess.run(['patch','--dry-run','--batch','--forward','-p1','-i',str(patch)],cwd=tree,stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
if check.returncode==0:
 subprocess.run(['patch','--batch','--no-backup-if-mismatch','--forward','-p1','-i',str(patch)],cwd=tree,check=True)
else:
 reverse=subprocess.run(['patch','--dry-run','--batch','-R','-p1','-i',str(patch)],cwd=tree,stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
 if reverse.returncode:raise SystemExit('RAM patch differs from the pinned assembly; inspect before applying.\n'+check.stdout.decode())
for name in ('MeizuRam.h','MeizuRamRanges.h','MeizuRam.inc'):
 shutil.copyfile(r/'native/meizu21/components'/name,tree/'osfmk/arm64'/name)
print('EFI-owned RAM mappings and dense page indexing applied; no phone operations.')
