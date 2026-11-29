#!/usr/bin/env python3
"""Apply deterministic architectural event-stream initialization; no device access."""
from pathlib import Path
import shutil
r=Path(__file__).resolve().parents[2]
d=r/'native/xnu-meizu21/osfmk/arm64'
shutil.copyfile(r/'native/meizu21/components/MeizuCpuTimer.h',d/'MeizuCpuTimer.h')
p=d/'machine_routines.c';s=p.read_text()
a=s.index('static void\n_enable_timebase_event_stream(')
prior=s.rfind('#if defined(SWEET)\n#include "MeizuCpuTimer.h"',0,a)
if prior>=0:a=prior
b=s.index('\n/*\n * Turn timer on',a)
s=s[:a]+(r/'native/meizu21/components/MeizuCpuTimerEnable.inc').read_text().rstrip()+s[b:]
p.write_text(s)
print('Applied explicit CNTKCTL event-stream initialization.')

shutil.copyfile(r/'native/meizu21/components/MeizuMemoryProbe.inc',r/'native/xnu-meizu21/iokit/Kernel/arm/MeizuMemoryProbe.inc')
p=r/'native/xnu-meizu21/iokit/Kernel/arm/SweetCPU.cpp';s=p.read_text()
if '#include "MeizuMemoryProbe.inc"' not in s:s=s.replace('#include "Meizu21CpuPolicy.h"','#include "Meizu21CpuPolicy.h"\n#include "MeizuMemoryProbe.inc"')
if '    meizuMemoryProbeStart();' not in s:s=s.replace('if (done == topology->num_cpus) {','if (done == topology->num_cpus) {\n    meizuMemoryProbeStart();')
p.write_text(s)
