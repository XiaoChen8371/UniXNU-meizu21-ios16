#!/usr/bin/env python3
from pathlib import Path
import os,subprocess
r=Path(__file__).resolve().parents[2];ref=r/'sources/hakios-reference';out=r/'build/native-apfs/bootstrap/lib';out.mkdir(exist_ok=True)
cc=ref/'xnu-deps/host/bin/xnu-clang';sdk=r/'toolchains/theos/sdks/iPhoneOS16.5.sdk'
subprocess.run([str(cc),'-arch','arm64','-isysroot',str(sdk),'-O1','-x','objective-c','-dynamiclib','-install_name','/redwood/lib/libMeizuDesktopCompat.dylib','-framework','CoreFoundation','-lobjc','-o',str(out/'libMeizuDesktopCompat.dylib'),str(r/'native/meizu21/components/MeizuDesktopCompat.c')],check=True)
subprocess.run([str(r/'toolchains/theos/toolchain/linux/iphone/bin/ldid'),'-S',str(out/'libMeizuDesktopCompat.dylib')],check=True)
print(out/'libMeizuDesktopCompat.dylib')
