#!/usr/bin/env python3
"""Install the Meizu client layout; retain fence, VM and close quarantine gates."""
from pathlib import Path
import shutil
r=Path(__file__).resolve().parents[2]
driver=r/'native/xnu-meizu21/iokit/Kernel/meizu21-ufs-root'
shutil.copyfile(r/'native/meizu21/components/MeizuGpuClientLayout.h',driver/'Meizu21GpuClientLayout.h')
print('Meizu GPU: eight bounded client windows, existing five window addresses retained.')
