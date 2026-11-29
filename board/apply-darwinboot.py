#!/usr/bin/env python3
"""Meizu native handoff changes applied to the pinned DarwinBoot assembly."""
from pathlib import Path
def put(p,s):
 if not p.exists() or p.read_text()!=s:p.write_text(s)

import shutil
r=Path(__file__).resolve().parents[2];d=r/'native/darwinboot-meizu21/DarwinBootPkg/Driver'
shutil.copyfile(r/'native/meizu21/components/MeizuTouchHandoff.h',d/'MeizuTouchHandoff.h')
p=d/'DarwinBoot.c';s=p.read_text()
if '#include "MeizuTouchHandoff.h"' not in s:s=s.replace('#include "DarwinBootZapHandoff.h"','#include "DarwinBootZapHandoff.h"\n#include "MeizuTouchHandoff.h"')
marker='  Status = GetMap (&Map, &Capacity, &MapSize, &Key, &Stride);'
if 'Status = PrepareTouchHandoff ();' not in s:s=s.replace(marker,"""  if (AsciiStrStr (CommandLine, "meizu_goodix=1") != NULL) {
    Status = PrepareTouchHandoff ();
    if (EFI_ERROR (Status)) { goto Fail; }
  }
""" + marker)
put(p,s)
p=d/'DarwinBoot.inf';s=p.read_text()
if '  MeizuTouchHandoff.h' not in s:s=s.replace('  DarwinBoot.c','  DarwinBoot.c\n  MeizuTouchHandoff.h')
if '  QcomPkg/QcomPkg.dec' not in s:s=s.replace('  MdePkg/MdePkg.dec','  MdePkg/MdePkg.dec\n  QcomPkg/QcomPkg.dec')
if '  gEfiClockProtocolGuid' not in s:s=s.replace('[Protocols]','[Protocols]\n  gEfiClockProtocolGuid ## CONSUMES')
put(p,s)

import re
p=d/'DarwinBoot.c';s=p.read_text()
s=re.sub(r'  Status = DarwinPrepareZapHandoff \(Tree, TreeSize, Address, WindowSize\);\n  Print \(L"MEIZU21 ZAP HANDOFF:[^\n]+\n  if \(EFI_ERROR \(Status\)\) \{ goto Fail; \}', '  Print (L"MEIZU NATIVE: GPU/ZAP handoff disabled for touch bring-up\\n");',s)
put(p,s)
p=d/'DarwinBoot.c';s=p.read_text().replace('GPU/ZAP handoff disabled for touch bring-up\n");','GPU/ZAP handoff disabled for touch bring-up\\n");');put(p,s)
p=d/'DarwinBoot.c';s=p.read_text().replace('#include "DarwinBootZapHandoff.h"\n','');put(p,s)
p=d/'DarwinBoot.c';s=p.read_text();marker='  CopyMem (Args->Video, Video, sizeof (Video));'
if 'Args->Video[1] = 0;' not in s:s=s.replace(marker,marker+'\n  if (AsciiStrStr (CommandLine, "-v") != NULL) { Args->Video[1] = 0; } // Text console for bring-up logs.')
put(p,s)

# Opt-in native GPU power acquisition. No ZAP/CP/SMMU or partition operations.
for name in ('MeizuGpuPower.h','MeizuGpuPowerPolicy.h','MeizuGpuQmp.h','MeizuGpuQmp.c'):
 shutil.copyfile(r/'native/meizu21/components'/name,d/name)
p=d/'DarwinBoot.c';s=p.read_text()
if '#include "MeizuGpuPower.h"' not in s:s=s.replace('#include "MeizuTouchHandoff.h"','#include "MeizuTouchHandoff.h"\n#include "MeizuGpuPower.h"')
marker='  Status = DarwinGpuBindPowerHandoff (Tree, TreeSize);'
if 'Status = BindMeizuGpuPower (Tree, TreeSize);' not in s:
 s=s.replace(marker,'''  if (AsciiStrStr (CommandLine, "meizu_gpu_prepare=1") != NULL) {
    Status = BindMeizuGpuPower (Tree, TreeSize);
    if (EFI_ERROR (Status)) { goto Fail; }
  }
'''+marker)
put(p,s)
p=d/'DarwinBoot.inf';s=p.read_text()
if '  MeizuGpuPower.h' not in s:s=s.replace('  MeizuTouchHandoff.h','  MeizuTouchHandoff.h\n  MeizuGpuPower.h\n  MeizuGpuQmp.h')
put(p,s)

# Meizu-owned low metadata allocation, retained before EBS. No PAS operation.
for name in ('MeizuZapReport.h','MeizuZapReserve.h'):
 shutil.copyfile(r/'native/meizu21/components'/name,d/name)
p=d/'DarwinBoot.c';s=p.read_text()
if '#include "MeizuZapReserve.h"' not in s:
 s=s.replace('STATIC\nEFI_STATUS\nEFIAPI\nBoot (', '#include "MeizuZapReserve.h"\n\nSTATIC\nEFI_STATUS\nEFIAPI\nBoot (')
 if '#include "MeizuZapReserve.h"' not in s:
  s=s.replace('EFI_STATUS\nEFIAPI\nDarwinBoot', '#include "MeizuZapReserve.h"\n\nEFI_STATUS\nEFIAPI\nDarwinBoot',1)
 if '#include "MeizuZapReserve.h"' not in s:raise SystemExit('Meizu ZAP include anchor missing')
if 'Status = BindMeizuZapReservation (' not in s:
 marker='  ArgsAddress = ALIGN_VALUE (Address + Kernel.End - Kernel.Base, SIZE_16KB);'
 s=s.replace(marker,'''  if (AsciiStrStr (CommandLine, "meizu_zap_reserve=1") != NULL) {
    Status = BindMeizuZapReservation (Tree, TreeSize, Address, WindowSize);
    if (EFI_ERROR (Status)) { goto Fail; }
  }
'''+marker)
s=s.replace('  Print (L"MEIZU NATIVE: GPU/ZAP handoff disabled for touch bring-up\\n");\n','')
put(p,s)

# Acquire only additional EFI conventional banks; the kernel validates the record.
for name in ('MeizuRamRanges.h','MeizuRamReserve.h'):
 shutil.copyfile(r/'native/meizu21/components'/name,d/name)
p=d/'DarwinBoot.c';s=p.read_text()
if '#include "MeizuRamReserve.h"' not in s:
 s=s.replace('#include "MeizuZapReserve.h"','#include "MeizuZapReserve.h"\n#include "MeizuRamReserve.h"')
if 'Status=BindMeizuRamOwnership(' not in s:
 marker='  Print (L"DARWINBOOT: ARM64 va='
 at=s.index(marker)
 s=s[:at]+'''  if (AsciiStrStr (CommandLine, "meizu_all_ram=1") != NULL) {
    UINT64 Actual=WindowSize;
    Status=BindMeizuRamOwnership((VOID*)(UINTN)TreeAddress,TreeSize,Address,WindowSize,&Actual);
    if (EFI_ERROR(Status)) { goto Fail; }
    Args->MemorySizeActual=Actual;
    Status=GetMap(&Map,&Capacity,&MapSize,&Key,&Stride);
    if (EFI_ERROR(Status)) { goto Fail; }
  }
'''+s[at:]
put(p,s)

# D229: opt-in reclaim of boot-services memory (freed by ExitBootServices) as extra owned banks.
p=d/'DarwinBoot.c';s=p.read_text()
if 'gMeizuRamBs=' not in s:
 assert '    UINT64 Actual=WindowSize;\n' in s
 s=s.replace('    UINT64 Actual=WindowSize;\n','    UINT64 Actual=WindowSize;\n    gMeizuRamBs=(AsciiStrStr (CommandLine, "meizu_ram_bs=1") != NULL);\n',1)
if 'gMeizuRamHi=' not in s:
 s=s.replace('    gMeizuRamBs=(AsciiStrStr (CommandLine, "meizu_ram_bs=1") != NULL);\n','    gMeizuRamBs=(AsciiStrStr (CommandLine, "meizu_ram_bs=1") != NULL);\n    gMeizuRamHi=(AsciiStrStr (CommandLine, "meizu_ram_hi=1") != NULL);\n',1)
put(p,s)

# Optional standard Qualcomm secure register access for verified GPUCC leaves.
p=d/'DarwinBoot.inf';s=p.read_text()
if '  gQcomScmProtocolGuid' not in s:s=s.replace('[Protocols]','[Protocols]\n  gQcomScmProtocolGuid ## CONSUMES')
put(p,s)
