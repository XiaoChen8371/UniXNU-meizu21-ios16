#!/usr/bin/env python3
from pathlib import Path
import os,shutil,plistlib,subprocess,json
r=Path(__file__).resolve().parents[2];out=r/'build/native-apfs';out.mkdir(exist_ok=True);stage=out/'bootstrap';stage.mkdir(exist_ok=True)
for name in ['sbin','etc','var','LaunchDaemons','empty','xpc','hal']:(stage/name).mkdir(exist_ok=True)
data_image=stage/'etc/qemu-data.hfs'
if os.environ.get('MEIZU21_QEMU_HFS_DATA')=='1':
 with data_image.open('wb') as f:f.truncate(128*1024*1024)
 subprocess.run(['mkfs.hfsplus','-s','-J','-b','4096','-U','0','-G','0','-M','755','-v','MeizuData',str(data_image)],check=True)
else:data_image.unlink(missing_ok=True)
mini=r/'sources/hakios-reference/userland/libmini';host=r/'sources/hakios-reference/xnu-deps/host/bin'
flags=['--target=arm64-apple-macos13.3','-Os','-ffreestanding','-fno-builtin','-fno-stack-protector','-nostdlib','-I'+str(mini)]
for src,dest in [(mini/'mini.c',out/'mini.o'),(mini/'start.S',out/'start.o'),(r/'native/meizu21/components/MeizuApfsInit.c',out/'init.o')]:
 subprocess.run(['clang-18',*flags,'-c',str(src),'-o',str(dest)],check=True)
subprocess.run([str(host/'ld64'),'-arch','arm64','-platform_version','macos','13.3','13.3','-static','-e','_start','-pagezero_size','0x100000000','-o',str(stage/'sbin/init'),str(out/'start.o'),str(out/'mini.o'),str(out/'init.o')],check=True)
subprocess.run([str(r/'toolchains/theos/toolchain/linux/iphone/bin/ldid'),'-S',str(stage/'sbin/init')],check=True)
shutil.copyfile(r/'sources/hakios-reference/userland/root/etc/var.skel',stage/'etc/var.skel')
shutil.copytree(r/'sources/hakios-reference/userland/root/var',stage/'var',dirs_exist_ok=True)
subprocess.run(['python3',str(r/'native/meizu21/build-desktop-compat.py')],check=True)
jobs=0
# D248: com.apple.bluetoothd.plist is not in the inherited job set; it comes from the iOS 16.5 root (native/meizu21/jobs).
for p in [*(r/'sources/hakios-reference/userland/root/LaunchDaemons').glob('*.plist'),*(r/'native/meizu21/jobs').glob('*.plist')]:
 job=plistlib.loads(p.read_bytes());label=job.get('Label','');program=job.get('Program',(job.get('ProgramArguments') or [''])[0])
 if not label.startswith('com.apple.') or program.startswith('/redwood/'):continue
 job.get('EnvironmentVariables',{}).pop('DYLD_INSERT_LIBRARIES',None)
 # launchd requires an integer; inherited chrono/liveactivities jobs used strings.
 if isinstance(job.get('ThrottleInterval'),str):job['ThrottleInterval']=int(job['ThrottleInterval'])
 job.setdefault('EnvironmentVariables',{}).update({'CA_DISABLE_FRAMEBUFFER_COMPRESSION':'1'})
 if program in ('/usr/sbin/mediaserverd','/usr/libexec/backboardd','/usr/libexec/containermanagerd','/usr/libexec/containermanagerd_system','/System/Library/CoreServices/SpringBoard.app/SpringBoard'):
  job.setdefault('EnvironmentVariables',{})['DYLD_INSERT_LIBRARIES']='/redwood/lib/libMeizuDesktopCompat.dylib'
  if program=='/usr/libexec/backboardd':job['EnvironmentVariables']['CA_FORCE_TIMER']='1'
 if program.endswith('/chronod') or program.endswith('/liveactivitiesd'):
  job.setdefault('EnvironmentVariables',{})['DYLD_INSERT_LIBRARIES']='/redwood/lib/libMeizuDesktopCompat.dylib'
  job['RunAtLoad']=True

 job['StandardOutPath']='/dev/console';job['StandardErrorPath']='/dev/console'
 if program=='/usr/libexec/configd':
  # D213: configd logs its decisions (IPMonitor election) to stderr in debug mode; a file lets process 1 forward them to the kernel log
  job['ProgramArguments']=['/usr/libexec/configd','-d','-v'];job['StandardErrorPath']='/private/var/tmp/configd.log';job['StandardOutPath']='/private/var/tmp/configd.log'
 # D249: the Bluetooth daemons log to files that process 1 forwards to the kernel log (MEIZU BTD / MEIZU BTT)
 if program=='/usr/libexec/backboardd':job.setdefault('EnvironmentVariables',{}).update({'OS_ACTIVITY_DT_MODE':'YES'});job['StandardErrorPath']='/private/var/tmp/backboardd.log';job['StandardOutPath']='/private/var/tmp/backboardd.log'   # D255: its native-metal log lines go to the kernel log through init
 if program in ('/usr/sbin/bluetoothd','/usr/sbin/BlueTool'):job.setdefault("EnvironmentVariables",{}).update({"OS_ACTIVITY_DT_MODE":"YES","OS_ACTIVITY_MODE":"debug"})   # D250: os_log lines of these daemons go to stderr
 if program=='/usr/sbin/wifid':job.setdefault('EnvironmentVariables',{}).update({'OS_ACTIVITY_DT_MODE':'YES'});job['StandardErrorPath']='/private/var/tmp/wifid.log';job['StandardOutPath']='/private/var/tmp/wifid.log'   # D427: why a joined network is left
 if program=='/usr/libexec/splashboardd':job.setdefault('EnvironmentVariables',{}).update({'OS_ACTIVITY_DT_MODE':'YES'});job['StandardErrorPath']='/private/var/tmp/splashboardd.log';job['StandardOutPath']='/private/var/tmp/splashboardd.log'   # D426: why no launch image is made
 if program=='/usr/sbin/bluetoothd':job['StandardErrorPath']='/private/var/tmp/bluetoothd.log';job['StandardOutPath']='/private/var/tmp/bluetoothd.log'
 if program=='/usr/sbin/BlueTool':job['StandardErrorPath']='/private/var/tmp/BlueTool.log';job['StandardOutPath']='/private/var/tmp/BlueTool.log'
 if program=='/usr/sbin/mediaserverd':job.setdefault('EnvironmentVariables',{}).update({'OS_ACTIVITY_DT_MODE':'YES'});job['StandardErrorPath']='/private/var/tmp/mediaserverd.log';job['StandardOutPath']='/private/var/tmp/mediaserverd.log'   # D283: HAL plug-in loading (BTAudioHALPlugin)
 if os.environ.get('MEIZU21_RELEASE')=='1':   # D440: daemons print to the boot screen only; no debug log, nothing kept in files
  job['StandardOutPath']='/dev/console';job['StandardErrorPath']='/dev/console'
  for k in ('OS_ACTIVITY_DT_MODE','OS_ACTIVITY_MODE'):job.get('EnvironmentVariables',{}).pop(k,None)
  if program=='/usr/libexec/configd':job['ProgramArguments']=['/usr/libexec/configd']
 (stage/'LaunchDaemons'/p.name).write_bytes(plistlib.dumps(job,fmt=plistlib.FMT_BINARY));jobs+=1
# Wi-Fi: the original wpa_supplicant 2.12 with the native backend (build/wpa-ios16/bin, from native/meizu21/build-supplicant-ios16.py) and its launchd job.
wpa=r/'build/wpa-ios16/bin/wpa_supplicant'
wpa_job=stage/'LaunchDaemons/local.meizu.wpa_supplicant.plist'
if wpa.exists():
 (stage/'bin').mkdir(exist_ok=True)
 shutil.copyfile(wpa,stage/'bin/wpa_supplicant');(stage/'bin/wpa_supplicant').chmod(0o755)
 subprocess.run([str(r/'toolchains/theos/toolchain/linux/iphone/bin/ldid'),'-S',str(stage/'bin/wpa_supplicant')],check=True)
 np=r/'build/wpa-ios16/bin/netprobe'
 if np.exists():
  shutil.copyfile(np,stage/'bin/netprobe');(stage/'bin/netprobe').chmod(0o755);subprocess.run([str(r/'toolchains/theos/toolchain/linux/iphone/bin/ldid'),'-S',str(stage/'bin/netprobe')],check=True)
 sc=r/'build/wpa-ios16/bin/scdump'
 if sc.exists():
  shutil.copyfile(sc,stage/'bin/scdump');(stage/'bin/scdump').chmod(0o755);subprocess.run([str(r/'toolchains/theos/toolchain/linux/iphone/bin/ldid'),'-S',str(stage/'bin/scdump')],check=True)
 (stage/'etc/wpa_supplicant.conf').write_text('update_config=0\nap_scan=1\n')
 wpa_job.unlink(missing_ok=True)   # started by process 1 (MeizuApfsInit.c), not by a launchd job
else:wpa_job.unlink(missing_ok=True)
# Registration experiment on the disposable QEMU data layer, before enabling
# this initialization step on a phone image.
registry_job=stage/'LaunchDaemons/local.meizu.ui-registry.plist'
registry_binary=stage/'bin/meizu-ui-register'
if os.environ.get('MEIZU21_UI_REGISTRY_PROBE')=='1':
 registry_binary.parent.mkdir(exist_ok=True)
 subprocess.run([str(r/'sources/hakios-reference/xnu-deps/host/bin/xnu-clang'),'-arch','arm64','-isysroot',str(r/'toolchains/theos/sdks/iPhoneOS16.5.sdk'),'-O2','-fobjc-arc','-framework','Foundation',str(r/'native/meizu21/components/MeizuUiRegistry.m'),'-o',str(registry_binary)],check=True)
 subprocess.run([str(r/'toolchains/theos/toolchain/linux/iphone/bin/ldid'),'-S'+str(r/'native/meizu21/components/ui-registry-entitlements.plist'),str(registry_binary)],check=True)
 registry_job.write_bytes(plistlib.dumps({'Label':'local.meizu.ui-registry','ProgramArguments':['/redwood/bin/meizu-ui-register'],'UserName':'mobile','RunAtLoad':True,'StandardOutPath':'/dev/console','StandardErrorPath':'/dev/console'},fmt=plistlib.FMT_BINARY))
else:
 registry_job.unlink(missing_ok=True)
 registry_binary.unlink(missing_ok=True)
# launchd refuses group/other-writable job files. Host umask must not
# determine ownership policy in the generated boot volume (writer uses uid 0).
for path in [stage,stage/'LaunchDaemons',stage/'sbin',stage/'etc',stage/'lib']:
 path.chmod(0o755)
for path in (stage/'LaunchDaemons').glob('*.plist'):
 path.chmod(0o644)
(stage/'lib/libMeizuDesktopCompat.dylib').chmod(0o755)
(stage/'sbin/init').chmod(0o755)
(stage/'etc/var.skel').chmod(0o644)
subprocess.run(['python3',str(r/'sources/hakios-reference/tools/apfs/mkapfs.py'),'-z','-o',str(out/'bootstrap.apfs'),'MeizuBoot='+str(stage)],check=True)
(out/'bootstrap.json').write_text(json.dumps({'jobs':jobs,'root':'native APFS on UFS /dev/md0','bootstrap':'small APFS RAM image /dev/md1 mounted at /redwood by existing stage0','var':'RAMFS; volatile, no persistence yet','kernel':'native Darwin22; Goodix native HID retained'},indent=2)+'\n')
print('Prepared native APFS bootstrap, Apple jobs:',jobs)
