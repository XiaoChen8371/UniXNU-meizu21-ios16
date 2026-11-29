#!/usr/bin/env python3
"""Linux/iOS16.5 port of Ath12kWifi tools/build-supplicant.py: the original wpa_supplicant 2.12 plus the native control backend for the Meizu 21 (iOS 16.5, arm64)."""
import hashlib, json, shlex, shutil, subprocess, sys
from pathlib import Path
R = Path(__file__).resolve().parents[2]
M = R / 'sources/Ath12kWifi'
subprocess.run(['python3', str(M / 'tools/prepare-supplicant.py')], check=True)
out = R / 'build/wpa-ios16'; out.mkdir(parents=True, exist_ok=True)
sdk = R / 'toolchains/theos/sdks/iPhoneOS16.5.sdk'
ld = R / 'sources/hakios-reference/xnu-deps/host/bin/ld64'
cc = '/usr/lib/llvm-18/bin/clang'
link = ['-target', 'arm64-apple-ios16.5', '-isysroot', str(sdk), '--ld-path=' + str(ld)]
flags = ['-O2', '-g', '-Wall', '-MMD', '-Werror=implicit-function-declaration', '-w',
         '-I' + str(M / 'include'), '-I' + str(M / 'userspace'), '-I' + str(M / 'out/wpa-src/wpa_supplicant')] + link
cmd = ['make', '-j6', 'wpa_supplicant', 'V=1', 'CC=' + cc, 'BUILDDIR=' + str(out), 'EXTRA_CFLAGS=' + shlex.join(flags), 'LDFLAGS=' + shlex.join(link)]
(M / 'out/wpa-src/wpa_supplicant/wpa_supplicant').unlink(missing_ok=True)
with (out / 'build.log').open('w') as log:
    r = subprocess.run(cmd, cwd=M / 'out/wpa-src/wpa_supplicant', stdout=log, stderr=subprocess.STDOUT)
if r.returncode:
    print('\n'.join(l for l in (out / 'build.log').read_text().splitlines() if 'error' in l.lower())[-3000:]); sys.exit(r.returncode)
b = out / "bin" / "wpa_supplicant"
shutil.copy2(M / 'out/wpa-src/wpa_supplicant/wpa_supplicant', b)
print('built', b, hashlib.sha256(b.read_bytes()).hexdigest()[:16], b.stat().st_size)
