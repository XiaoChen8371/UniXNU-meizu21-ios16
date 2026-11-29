#!/usr/bin/env python3
"""Build native DarwinBoot module with the existing measured Meizu platform.
Does not build/flash a phone boot image or modify userdata.
"""
from pathlib import Path
import os,subprocess,json,hashlib,sys
smoke="--smoke" in sys.argv
module="MeizuNativeSmoke/NativeSmoke.inf" if smoke else "DarwinBootPkg/Driver/DarwinBoot.inf"
filename="MeizuNativeSmoke.efi" if smoke else "DarwinBoot.efi"
root=Path(__file__).resolve().parents[2];uefi=root/'sources/uefi-meizu21-native';edk=root/'sources/Mu_Basecore';unix=root/'sources/UniXNU';out=root/'build/native-migration';out.mkdir(exist_ok=True)
conf=out/'conf';conf.mkdir(exist_ok=True)
for name in ('target','tools_def','build_rule'):(conf/(name+'.txt')).write_bytes((edk/'BaseTools/Conf'/(name+'.template')).read_bytes())
paths=[root/'native/darwinboot-meizu21',uefi,uefi/'Common/Mu',uefi/'Common/Mu_OEM_Sample',uefi/'Platforms/Meizu',uefi/'Silicon/Qualcomm',uefi/'Silicon/Silicium',unix/'package',edk]
env=dict(os.environ,WORKSPACE=str(uefi),EDK_TOOLS_PATH=str(edk/'BaseTools'),CONF_PATH=str(conf),PACKAGES_PATH=':'.join(map(str,paths)),PYTHON_COMMAND='python3',CLANG_BIN='/usr/lib/llvm-18/bin/')
env['PATH']=str(edk/'BaseTools/BinWrappers/PosixLike')+':'+str(edk/'BaseTools/Source/C/bin')+':'+env['PATH']
cmd=['build','-p','Platforms/Meizu/meizu21Pkg/meizu21.dsc','-m',module,'-a','AARCH64','-b','DEBUG','-t','CLANGPDB','-n','4','-D','MEIZU21_NATIVE_DARWINBOOT=1','-D','FD_BASE=0xa7100000','-D','FD_SIZE=0x300000','-D','FD_BLOCKS=768','-D','DEVICE_MODEL=meizu21','-D','ENABLE_SECUREBOOT=0']
with (out/'darwinboot-build.log').open('w') as log:subprocess.run(cmd,cwd=uefi,env=env,stdout=log,stderr=subprocess.STDOUT,check=True)
files=list((uefi/'Build/meizu21Pkg/DEBUG_CLANGPDB').rglob(filename));assert files
image=out/filename;image.write_bytes(files[0].read_bytes())
(out/('native-smoke.json' if smoke else 'darwinboot.json')).write_text(json.dumps({'file':str(image),'sha256':hashlib.sha256(image.read_bytes()).hexdigest(),'bytes':image.stat().st_size,'Darwin22_boot_args':736,'command_line':608,'phone_tested':False,'integration':'Module build only; native kernel, board handoff and Goodix hardware qualification pending'},indent=2)+'\n')
print(image)
