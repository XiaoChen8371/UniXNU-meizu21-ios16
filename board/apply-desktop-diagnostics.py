#!/usr/bin/env python3
"""Install the volume-key cached Metal snapshot in the assembled native tree."""
from pathlib import Path
import shutil
r=Path(__file__).resolve().parents[2]
c=r/'native/meizu21/components'
arm=r/'native/xnu-meizu21/iokit/Kernel/arm'
gpu=r/'native/xnu-meizu21/iokit/Kernel/meizu21-ufs-root'
for name,destination in [('MeizuMetalSnapshot.inc',gpu),('MeizuDisplayDiagnostics.inc',arm),('MeizuDiagnosticCanvas.h',arm),('MeizuKeys.inc',arm/'hid')]:
    shutil.copyfile(c/name,destination/name)
p=gpu/'Adreno740/NativeAdrenoPublish.cpp';s=p.read_text()
if '#include "../MeizuMetalSnapshot.inc"' not in s:
    s+='\n#include "../MeizuMetalSnapshot.inc"\n'
p.write_text(s)
p=arm/'SweetFramebuffer.cpp';s=p.read_text()
if 'bool          fDiagnostics=false;' not in s:
    s=s.replace('bool          fDisplayOn=true;','bool          fDisplayOn=true;\n\tbool          fDiagnostics=false;')
if 'IOLock *fPresentLock;' not in s:
    s=s.replace('bool          fDiagnostics=false;','bool          fDiagnostics=false;\n\tIOLock *fPresentLock;\n\tvoid *fDiagnosticsSaved=nullptr;')
    s=s.replace('fLock = IOLockAlloc();','fLock = IOLockAlloc();\n\tfPresentLock=IOLockAlloc();')
    s=s.replace('if (fLock == NULL || fClients == NULL','if (fPresentLock == NULL || fLock == NULL || fClients == NULL')
if 'struct UnlockPresent' not in s:
    anchor=' if(!__atomic_load_n(&fDisplayOn,__ATOMIC_ACQUIRE) || __atomic_load_n(&fDiagnostics,__ATOMIC_ACQUIRE))return true;'
    assert s.count(anchor)==1
    s=s.replace(anchor,' IOLockLock(fPresentLock);\n struct UnlockPresent {IOLock *lock;~UnlockPresent(){IOLockUnlock(lock);}} presentLock{fPresentLock};\n'+anchor)
if 'static AppleCLCD *meizuDiagnosticDisplay;' not in s:
    # This declaration must follow the complete AppleCLCD class.
    i=s.index('\n};',s.index('class AppleCLCD :'))+4
    s=s[:i]+'\nstatic AppleCLCD *meizuDiagnosticDisplay;\n'+s[i:]
if 'meizuDiagnosticDisplay=this;' not in s:
    s=s.replace('meizu21_backlight_start(this);','meizu21_backlight_start(this);meizuDiagnosticDisplay=this;')
s=s.replace('if(!__atomic_load_n(&fDisplayOn,__ATOMIC_ACQUIRE))return true;',
    'if(!__atomic_load_n(&fDisplayOn,__ATOMIC_ACQUIRE) || __atomic_load_n(&fDiagnostics,__ATOMIC_ACQUIRE))return true;')
if '#include "MeizuDisplayDiagnostics.inc"' not in s:
    s=s.replace('static uint64_t sweet_fb_logged','#include "MeizuDisplayDiagnostics.inc"\n\nstatic uint64_t sweet_fb_logged')
p.write_text(s)
