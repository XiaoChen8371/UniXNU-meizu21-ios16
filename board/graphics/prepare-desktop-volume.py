#!/usr/bin/env python3
"""Two read-only APFS boot volumes: process-1 resources and GPU extensions.
No phone, userdata rebuild, or fake GPU service. Service requires hardware gates.
"""
from pathlib import Path
import os,shutil, subprocess, json, hashlib
r=Path(__file__).resolve().parents[3];out=r/'build/native-gpu';stage=out/'desktop-boot';gpu=out/'desktop-extensions'
subprocess.run(['python3',str(r/'native/meizu21/prepare-apfs-bootstrap.py')],check=True)
if stage.exists():shutil.rmtree(stage)
shutil.copytree(r/'build/native-apfs/bootstrap',stage)
(stage/'gpu-volume').write_text('second APFS volume, read-only union\n')
# Experiment: the sealed system volume lacks System/Library/xpc/launchd.plist, whose AppExtensions table
# registers the system extensions. MEIZU21_SYSTEM_LAUNCHD_PLIST=1 adds the original file as a third volume.
xpc=out/'desktop-xpc'
if xpc.exists():shutil.rmtree(xpc)
extra_volumes=[]
if os.environ.get('MEIZU21_SYSTEM_LAUNCHD_PLIST')=='1':
 xpc.mkdir()
 shutil.copyfile(r/'sources/hakios-reference/sysimage/rootfs/System/Library/xpc/launchd.plist',xpc/'launchd.plist')
 (stage/'xpc-volume').write_text('third APFS volume, read-only union at /System/Library/xpc\n')
 extra_volumes=['MeizuXpc='+str(xpc)]
# Audio plug-in volume (native/meizu21/audio): a read-only union at /System/Library/Audio/Plug-Ins/HAL carrying MeizuAudio.driver, whose
# "Actuator" device receives Darwin's haptics for the vibration motor. The marker file holds the volume number for /dev/md1,v=N.
hal=out/'desktop-hal'
hal_volumes=[]
# D283: getattrlistbulk does not descend into the covered directory of a union mount, so the audio server's plug-in scan saw only MeizuAudio.driver and never
# loaded the system's BTAudioHALPlugin.driver (bluetoothd: "no available xpc client connections", no A2DP stream). Copy the stock plug-in into the volume.
def _apfs_copy(src,dst):
 tool=str(out/'apfs-tool');img='@IOS_ROOT_APFS@'
 dst.mkdir(parents=True,exist_ok=True)
 for line in subprocess.run([tool,'ls',img,src],check=True,capture_output=True,text=True).stdout.splitlines():
  f=line.split()
  if len(f)<6:continue
  kind,name=f[0],' '.join(f[5:])
  if kind=='d':_apfs_copy(src+'/'+name,dst/name)
  elif kind=='-':(dst/name).write_bytes(subprocess.run([tool,'cat',img,src+'/'+name],check=True,capture_output=True).stdout)
if (hal/'MeizuAudio.driver').exists():
 bthal=hal/'BTAudioHALPlugin.driver'
 if bthal.exists():shutil.rmtree(bthal)
 _apfs_copy('/System/Library/Audio/Plug-Ins/HAL/BTAudioHALPlugin.driver',bthal)
 assert (bthal/'BTAudioHALPlugin').stat().st_size>500000 and (bthal/'Info.plist').exists()
if (hal/'MeizuAudio.driver').exists():
 (stage/'hal-volume').write_text(str(2+len(extra_volumes))+'\n')
 extra_volumes.append('MeizuHal='+str(hal));hal_volumes=[hal]
# D254: BlueTool override scripts. iOS 16.5 BlueTool boots a Broadcom chip from its built-in scripts keyed by the platform hash and the Wi-Fi
# vendor; for this device it finds none and waits for a Wi-Fi vendor that never comes. It looks for /etc/bluetool/<platform>.boot.script first,
# so a read-only union at /private/etc supplies one that opens the transport the kernel exposes (power, device -D, a wake pulse, HCI Reset),
# the controller having its firmware from the kernel bring-up already. The marker holds the volume number for /dev/md1,v=N.
bt=out/'desktop-bt'
if bt.exists():shutil.rmtree(bt)
(bt/'bluetool').mkdir(parents=True)
platform='fd079b298144a7deb4d7c87fef3eb474d8f0e7eb'
(bt/'bluetool'/(platform+'.boot.script')).write_text('power on\ndevice -D\nwake on\nmsleep 100\nhci reset\nwake off\n')
(bt/'bluetool'/(platform+'.init.script')).write_text('msleep 1\n')
(bt/'bluetool'/(platform+'.deepsleep.script')).write_text('wake off\n')
(stage/'bt-volume').write_text(str(2+len(extra_volumes))+'\n')
extra_volumes.append('MeizuBt='+str(bt))
# D264: BlueTool reads SystemVersion.plist through a kernel redirect (openat_internal) to /etc/meizu-sysver.plist, a copy of the iOS 16.5 plist with ReleaseType=Vendor.
shutil.copyfile(r/'native/meizu21/sysver/CoreServices/SystemVersion.plist',bt/'meizu-sysver.plist')
# D369: the iPhone X speaker chain (virtual bass, compressors, tone meisters, EQ, speaker protection) thins this phone's sound out: the amplifiers' own firmware already
# does the tuning and the protection. d22_speaker_*.austrip are opened through a kernel redirect (bsd/vfs/vfs_syscalls.c) to this copy of d22_speaker_general with every
# effect bypassed except the DC blocker and the volume.
import plistlib
_raw=subprocess.run([str(out/'apfs-tool'),'cat','@IOS_ROOT_APFS@','/Library/Audio/Tunings/D22/VAD/d22_speaker_general.austrip'],check=True,capture_output=True).stdout
_d=plistlib.loads(_raw)
for _s in _d['strips']:
 for _e in _s['effects']:
  _e['bypass']=0 if _e['displayname'] in ('Apple: AUDCBlocker','Apple: AUVolume') else 1
assert sum(1 for _s in _d['strips'] for _e in _s['effects'] if _e['bypass']==0)==2
(bt/'meizu-spk.austrip').write_bytes(plistlib.dumps(_d,fmt=plistlib.FMT_BINARY))
gpu.mkdir(exist_ok=True)
if os.environ.get('MEIZU21_SHADERS_ON_SYSTEM')=='1':
 resources=gpu/'MeizuShaderResources'
 if resources.exists():shutil.rmtree(resources)
else:
 subprocess.run(['python3',str(r/'native/meizu21/graphics/prepare-shader-resources.py')],check=True)
shutil.copytree(out/'NativeAdrenoMetal.bundle',gpu/'NativeAdrenoMetal.bundle',dirs_exist_ok=True)
(gpu/'NativeAdrenoMetal.publish').write_text('Meizu native hardware-gated desktop\n')
# Metal is also required in SpringBoard and WidgetKit extension processes.
# Each process still opens its own native GPU client and address window.
(gpu/'NativeAdrenoMetal.clients').write_text('* !FitnessWidget !CollectionsPoster !PassbookWidgetsExtension-iPhone !WidgetRenderer !com.apple.MapKit.SnapshotService !com.apple.WebKit.WebContent !com.apple.WebKit.Networking\n')   # D387: PosterBoard needs a device for its wallpaper thumbnails (it aborts without one); D369: eight slots; background widget, extension and web-content processes no longer hold them
for root in (stage,gpu,bt,*([xpc] if xpc.exists() else []),*hal_volumes):
 for p in [root,*root.rglob('*')]:
  p.chmod(0o755 if p.is_dir() or p.name in ('NativeAdrenoMetal','libvulkan_freedreno.dylib','meizu-ui-register','MeizuAudio','BTAudioHALPlugin','wpa_supplicant','netprobe','scdump','libMeizuDesktopCompat.dylib') else 0o644)
# Preserve stage0 executable and compatibility dylib execution modes.
(stage/'sbin/init').chmod(0o755);(stage/'lib/libMeizuDesktopCompat.dylib').chmod(0o755)
image=out/'desktop-bootstrap.apfs'
# The small-image writer capped nx_max_file_systems by size alone (1).
# APFS's count must also cover both actually populated fs_oid slots.
writer=(r/'sources/hakios-reference/tools/apfs/mkapfs.py').read_text()
old='min(100, div_up(bc * BS, 512 * 1024 * 1024)))'
assert writer.count(old)==1
writer=writer.replace(old,'max(len(self.vols), min(100, div_up(bc * BS, 512 * 1024 * 1024))))')
writer_path=out/'mkapfs-multivol.py';writer_path.write_text(writer)
subprocess.run(['python3',str(writer_path),'-z','-o',str(image),'MeizuBoot='+str(stage),'MeizuGPU='+str(gpu),*extra_volumes],check=True)
# Keep the bootstrap page-aligned and never truncate populated APFS blocks.
image_bytes=max(64*1024*1024,(image.stat().st_size+0xffffff)&~0xffffff)
with image.open('r+b') as f:f.truncate(image_bytes)
report={'image':str(image),'bytes':image.stat().st_size,'sha256':hashlib.sha256(image.read_bytes()).hexdigest(),'volumes':['MeizuBoot','MeizuGPU']+[x.split('=')[0] for x in extra_volumes],'mount':'/dev/md1,v=1 at /System/Library/Extensions read-only union','phone_tested':False,'desktop_gpu_verified':False}
(out/'desktop-volume.json').write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report,indent=2))
