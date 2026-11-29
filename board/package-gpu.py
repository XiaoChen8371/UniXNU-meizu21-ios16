#!/usr/bin/env python3
"""Package a full Meizu native desktop boot image, offline only."""
from pathlib import Path
import argparse,hashlib,json,struct,zipfile,zlib,subprocess
p=argparse.ArgumentParser();p.add_argument('--name',required=True);p.add_argument('--revision',default='d16');p.add_argument('--mode',type=int,choices=(1,2,3,4,5),required=True);p.add_argument('--system-update',action='store_true');a=p.parse_args()
r=Path(__file__).resolve().parents[2];b=r/'build/native-v22';payload=(b/'payload.bin').read_bytes()
for flag in (f'meizu_gmu_start={a.mode}'.encode(),b'meizu_keys=1',b'cpus=8 ',b'meizu_native_apfs=1',b'meizu_ui_compat=1'):assert flag in payload
assert b'meizu_hardware_diag=1' not in payload
assert b'meizu_qemu_roots=1' not in payload
adt=(b/'phone.adt').read_bytes()
for flag in (b'meizu,gpu-power',b'meizu,gpu-zap-memory',b'meizu,owned-ram'):assert flag in adt
packed=(b/'root.packed').read_bytes();assert packed[:8]==b'DBRDISK1' and struct.unpack_from('<Q',packed,16)[0]>4096
image=(b/'meizu21-xnu-test-v22.img').read_bytes();assert image[:8]==b'ANDROID!' and struct.unpack_from('<I',image,40)[0]==4
assert struct.unpack_from('<I',image,12)[0]==0
n=struct.unpack_from('<I',image,8)[0];d=zlib.decompressobj(31);unpacked=d.decompress(image[4096:4096+n]);assert d.eof and payload in unpacked and d.unused_data==(r/'baselines/stock-firmware.dtb').read_bytes()
output=r/'build'/a.name;assert not output.exists(),'Published versions are immutable'
digest=hashlib.sha256(image).hexdigest()
readme=f'''Meizu21 native APFS desktop, {a.revision.upper()}.
Full boot image. Update-Boot.ps1 flashes boot_b only; slot must already be b.
Reuses existing APFS userdata. No userdata, super, GPT or slot changes.

D23 repairs the actual D22 phone failures. Backboardd's CoreAnimation aborts
at ogl-metal.mm:3308 because its metallib URL is nil. SpringBoard aborts in
MPSDeviceComputePipelineState.mm:156 because MPSImage/default.metallib is
missing. Chronod's abort stack is in RenderBox, whose default.metallib is
also absent. The system-root selector excluded framework .metallib files;
all three files exist in this same iOS 16.5/20F66 restore IPSW.

This boot includes 27 original resource files from QuartzCore, RenderBox,
MetalPerformanceShaders, CoreImage, CoreUI and MediaCoreUI. Byte hashes and
function counts are in shader-resources.json. No donor OS, invented shaders
or userdata rebuild is used. AIR libraries contain their original LLVM
bitcode. Optional Apple GPU Mach-O archives are preserved as original data;
they are not described as executable Adreno code.

The native Metal plugin installs a missing-resource resolver when its real
GPU device is discovered. Existing NSBundle resource URLs are preserved.
A missing .metallib under /System/Library is resolved only to its matching
original path inside the read-only boot resource directory. Direct native
Metal file loads use the same fallback. Libraries are passed to the real
Metal-to-Vulkan runtime and Turnip; compiler or GPU failures are not hidden.

D22's matching runtime scalar limits record and first-SIGABRT message/stack
capture remain. D21's compositor software recovery remains available after
an actual failed GPU process exit. No signal or process exit status changes.
Full desktop acceleration, wallpaper, WidgetKit and Metal3 are not yet
phone-verified; restoration of missing resources is not proof of rendering.

Hold VOL+ and VOL- together for about two seconds to show the static page;
release both and repeat to return to the desktop. The header now shows D23.
If GPU setup still fails, photograph its UI EXIT / ABORT BT / message rows.

Retained: native eight-core startup, native touch/keys, OLED off/on, display
producer-fence wait, uncompressed surfaces, GPU firmware and memory gates.
Power-off stays off with USB disconnected, as confirmed on D21. USB-connected
power-on still occurs; charger/wakeup/PMIC policy is unchanged in this update.

Full boot package, not a binary delta. Update-Boot.ps1 writes boot_b only.
No system-volume download or re-initialization is needed.
'''
if a.system_update:
 root_report=json.loads((r/'build/native-root-d24/root.json').read_text())
 readme=f"""Meizu21 native APFS desktop, {a.revision.upper()}.
Full small boot image plus a streamed offline patch for the existing system image.
Default Deploy-D24.ps1 rebuilds userdata-ios16-d24.img from the original
Downloads/meizu21-desktop/userdata-ios16.img, verifies SHA256, writes the new
system image to userdata, then flashes boot_b and reboots. Other partitions,
GPT and active-slot metadata are unchanged. Current slot must already be b.

D23 returned directly to fastboot on the phone. Its resource-heavy boot was
about 37 MB. D24 moves those resources into the APFS system volume and returns
the boot image to the size range of the working D22 build. The ABL rejection
cause has not been independently confirmed; file size alone is not boot proof.

The reproduced system retains the existing 62,262 files/directories/links and
their permission/owner metadata; it adds 27 original iOS 16.5/20F66 shader
resources omitted by the original system selector. CoreAnimation's nil
metallib URL, MPSImage's missing default.metallib, and RenderBox's missing
library are addressed at their original filesystem paths. Libraries and
functions are original AIR, not dummy shaders. No donor OS is used.
The downloaded update only carries changed blocks; the full 2.5 GB system
image is rebuilt locally with streamed file IO, not a multi-gigabyte array.
The original input image is preserved unchanged. No Python or external patch
program is required on Windows.

The kernel accepts exactly the pinned original and restored system identities;
both runtime views remain read-only. D22's scalar limit consistency fix and
abort reason/backtrace records remain, as does software recovery after an
actual compositor GPU abort. No signal or process exit status is changed.
GPU acceleration, wallpaper and WidgetKit rendering still need a phone test.

For a boot-only recovery without changing userdata:
  powershell -File Deploy-D24.ps1 -BootOnly
That can use the old system, whose shaders remain missing. The normal command
performs the system update and boot update together. No fastboot erase/format,
slot switch, super/GPT/misc/metadata write is included.

Hold VOL+ and VOL- for about two seconds for the static GPU page, whose header
shows D24. Release both and repeat to return. Screen off/on, native touch/keys,
native eight-core startup and the working unplugged PSCI shutdown are retained.
USB-connected power-on policy remains unresolved and unchanged.
"""
if a.revision == 'd26':
 readme='''Meizu21 D26 native APFS desktop GPU update. Boot-only full package.

Requires the shader-restored D24 userdata already installed. No system image
download or userdata reflash is included or needed. D25's complete 96 MiB
boot_b layout and original embedded signed vbmeta/footer are retained.
Update-Boot.ps1 verifies image SHA256, checks serial and current slot b,
flashes boot_b, explicitly resets current B-slot boot metadata with
set_active b, verifies slot-unbootable:b is no, and reboots.
No super/GPT/ABL/vendor_boot/vbmeta partition image, erase or format command.

The D25 phone capture establishes a working desktop and sustained GPU command
submissions/fences, with zero submit errors, but does not establish correct
whole-frame compositing or smooth animation. MobileSlideShow could not open
the GPU: the three generic clients were occupied by mediaserverd, SpringBoard
and chronod while a fifth slot was reserved for Preferences.

D26 preserves the existing five GPU address windows and adds three generic
windows in unused lower-4-GiB VA. The renderer and Preferences reservations,
queue ownership, boot-mapping overlap checks and failed-close quarantine
remain. Eight clients do not reserve eight windows' worth of physical RAM.

The Metal frontend explicitly reports no Apple lossless-compressed texture
compute writes or conditional load/store support. Its private threadgroup
memory limit uses the runtime's public threadgroup memory answer. Optional
unknown queries stay in the capability journal, separate from render failures.

Meizu's kernel publishes imported CPU writes before GPU submission and acquires
imported GPU writes when a fence retires. Its frontend keeps pre-commit CPU
input publication but omits the duplicate post-completion surface clean, which
could overlap a later command and repeats the driver's acquisition work.
Other frontend builds retain their previous cache path.

Turnip may select GMEM or sysmem with its normal autotuner, instead of forcing
every render pass into sysmem. Concurrent binning remains disabled. No panel
resolution, refresh-rate target or rendering quality is reduced.

Native touch, eight-core startup, OLED off/on and unplugged shutdown remain.
Desktop correctness/performance, wallpaper and WidgetKit still need a phone
test. This update does not claim those are fixed before that test. Hold VOL+
and VOL- for two seconds to show/leave the static D26 GPU diagnostic page.
'''
if a.revision in ('d27','d28'):
 readme="""Meizu21 D28 native APFS desktop update. Full boot_b image only.
Requires the existing D24 shader-restored userdata. Do not rewrite userdata.

Compared against UniXNU component catalogue AdrenoMetal a0f0287 and the
Meizu21 upstream status. The Meizu upstream has no completed GPU renderer;
its GPU diagnostic success is not a desktop acceleration qualification.

D27 ports AdrenoMetal's IOSurface lifetime import cache: a surface's GPU
mapping survives consecutive frames while its actual owner retains it.
Completed frames prune dead owners; memory pressure drops held imports.
The exact surface object retained by the runtime is used for pruning.
This avoids repeated wiring, GPU mapping and unmapping of reused windows.

Restores upstream's documented 8-bit BGRA render policy: sysmem,nocb.
D26's GMEM autotuning did not improve the phone and is withdrawn. The
Meizu kernel already publishes mapped CPU writes under the submission
lock and acquires GPU writes before fence completion. Duplicate userspace
surface cache walks before commit and after completion are omitted on
this kernel only. Other frontend builds keep both cache operations.

The same update keeps first and latest actual render errors per process
(up to 255 characters) on the static GPU page, separate from device-ready
and optional query status. Hold VOL+ and VOL- for two seconds to show it;
release and repeat to return. No separate diagnostic image is required.

Host compile/packaging checks do not verify on-phone frame correctness.
Wallpaper, WidgetKit, smooth animation and Metal3 remain UNVERIFIED.
D28 also restores six original PhotoImaging, PhotosUICore, PridePoster,
WeatherMaps and WeatherUI metallib files (about 170 KB) to the read-only
matching-path overlay. These files were excluded from the compact root and
were not among D24's 27 resources. Their presence is required by those
frameworks; it does not prove all wallpaper/widget failures are resolved.
No placeholder widget or replacement wallpaper image is inserted.
This package does not claim a fix for all three before a phone test.

The installer checks the phone serial, SHA256 and current slot b,
writes boot_b, explicitly resets B slot metadata with set_active b and
reboots. The full 96 MiB image preserves the original embedded AVB
metadata/footer. No userdata/super/ABL/vendor_boot/vbmeta image write.
"""
if a.revision == 'd29':
 readme="""Meizu21 D29 native APFS desktop GPU boot, paired with D29 system root.

Original framework .metallib files live in USERDATA's APFS system volume.
The boot contains no MeizuShaderResources overlay or original system libraries.
The added six photo/poster/weather resources are restored at native paths.
The original D24 system's files and metadata are retained.

GPU changes: upstream AdrenoMetal a0f0287 IOSurface lifetime import reuse,
pressure pruning, and sysmem,nocb for the 8-bit BGRA display path. Duplicate
userspace surface cache walks are omitted only for the Meizu kernel which
publishes and acquires imported memory under its GPU submission ordering.
The static VOL+/VOL- GPU page retains full per-process render failures.

Compiled and basic offline checks passed. Wallpaper/widgets, artifact removal
and full desktop acceleration remain subject to the next real phone test.
No claim of completed Metal3 or whole-frame correctness is made.

Full 96 MiB boot_b image retains the original embedded AVB metadata/footer.
Update-Boot.ps1 verifies SHA256/device/current B slot, writes boot_b, resets
B slot boot metadata with set_active b and reboots. No other image writes.
"""
if a.revision == 'd30':
 readme="""Meizu21 D30 native APFS desktop boot, paired with the D29 system root.
Boot-only package. Requires the D29 userdata that is already installed; do not
rewrite userdata. Update-Boot.ps1 verifies the serial, SHA256 and current slot
b, writes boot_b, resets B-slot metadata with set_active b and reboots. The
full 96 MiB image keeps the original embedded AVB metadata/footer. No other
partition, erase, format or slot change.

WHAT THIS CHANGES (wallpaper and widgets)
Finding: ExtensionKit asks AMFI (request 0x60, "boot-arg state"). The kernel's
AMFI stand-in answered ENOPOLICY, so ExtensionKit then required AMFI's IOKit
service to verify /System/Library/xpc/extensions.plist.sig. There is no such
service here, the table of extension points was never read, LaunchServices
knew no widget or poster extension point and refused every one of them. This
matches the black wallpaper and the widgets that never filled in.
Fix: the stand-in now answers request 0x60 with "not enforcing" (0x86); this
kernel enforces no signatures, so that is what it says. One log line
"SWEET AMFI: boot-arg state query ... answered not-enforcing" proves the path.
The same reference kernel (hakios, kern_minimac.c) records the same cause.

EVIDENCE AND ITS LIMITS
In QEMU (software emulation, no GPU) the same kernel now starts widget and
poster extension processes (WeatherWidget, CalendarWidgetExtension, the
CollectionsPoster and the other poster providers; none started before), the
home screen widget labels change from "Waiting..." to "Weather"/"Calendar",
and the wallpaper changes from black to white. NOT verified: what the
wallpaper and widgets actually look like. In QEMU the extension processes are
killed for EXTENSION_CHECK_IN_TIMEOUT because emulation is slow, and there is
no GPU, so their content cannot be judged there. This package is the first one
that can show whether wallpaper and widgets render. Nothing is claimed fixed.

ALSO IN THIS BOOT
PosterBoard joins the processes that load the compatibility library, with the
matching dyld path-variable allowance and system-container cache path, as
chronod and liveactivitiesd already have (evidence: compatibility loaded in
PosterBoard). The display log fix: the per-call log line of the framebuffer
selector 72 and the per-toggle notification line are gone, which removes log
work on every frame; no frame-rate measurement has been made.
GPU render policy, shaders and system root are unchanged from D29
(sysmem,nocb). No GPU speed claim is made by this package.

PLEASE PHOTOGRAPH
The home screen (wallpaper and the two widgets), and the lock screen. Hold
VOL+ and VOL- together for about two seconds for the static page (header
shows D30), photograph it, and repeat to return to the desktop.
"""
if a.revision == 'd42':
 readme="""Meizu21 D42 native APFS desktop boot, paired with the D29 system root.
Boot-only package. Requires the D29 userdata that is already installed; do not
rewrite userdata. Update-Boot.ps1 verifies the serial, SHA256 and current slot
b, writes boot_b, resets B-slot metadata with set_active b and reboots. The
full 96 MiB image keeps the original embedded AVB metadata/footer. No other
partition, erase, format or slot change.

WHAT D41 DID (phone, user: black screen after the boot text, no logo)
D41 did not reach the desktop. The most likely cause is the GPU submit change: it
let a submission skip the wait for an idle GPU also in the short window after a job
finished but before the GPU was idle. The GPU can power-collapse there and its page
table context is then restored differently, so the first frames failed. Everything
else in D41 is kept; this is a boot-fix revision.

WHAT CHANGED vs D41 (compiled only; not run in an emulator, not yet verified on the phone)
1. The pipelined submit is back to D40's rule: only while a job really is running.
2. A gamma table that is not a plausible display ramp is ignored, so a wrongly read
   table can never blacken the screen.
Still in (new since D40, never run on the phone): 120 Hz software vsync and copy,
beam-synchronised panel writes with the DPU line counter (probe one minute into the
session; BEAMP row says why it is not used), copy without holding the GPU lock,
gamma table for the system colour temperature, calls that need no idle GPU (BO
alloc/import/map, CPU map/unmap, queue create) never wait for it, PREP row.
If this build also stays black, flash the D42B package (identical, but 60 Hz), and if
that fails too, flash D40.

HOW TO READ
Use the phone about a minute, then hold VOL+ and VOL- for about two seconds:
page 1, again: page 2, again: page 3. Photograph pages 2 and 3. With Night Shift
(Settings > Display) set to warmest, photograph page 3 again and say whether the
screen turned warm. Say whether tearing and smoothness changed.
"""
if a.revision == 'd72':
 readme="""Meizu21 D72 native APFS desktop boot (boot-only package, same flashing as D58-D71).
Requires the D29 userdata already installed. Update-Boot.ps1 verifies serial and
SHA256, writes boot_b, set_active b, reboots. Original AVB footer kept.
Two packages from one kernel: D72 (safe) and D72D (adds meizu21_dispdiag=1, see below).
USB serial port stays off (boot arg meizu21_usb).

WHAT D71 SHOWED
FPS: presents reached 109 per second in the busiest second (swaps 108); the user sees
about 80. The compositor thread used 73.8 s of CPU for 7651 frames, about 9.6 ms per
frame at 1.5-2.1 GHz, so the frame rate is limited by CPU frequency as well.
HAP row: err=800 fail=1 again (the long vibration timeout, ringer effect only).

WHAT CHANGED (compiled only, not verified on the phone)
1) While frames are being drawn every CPU domain is held at 90% of its top frequency
(was 60%). More heat while animating; idle is unchanged.
2) A frame is retired before the wait for the next scan push, not after it.
3) Haptics: the variant test is back, 20 taps per variant. The HAP row says "LAST TAP
WAS VARIANT n (tap k of 20)": type 20 characters, open page 3, read n. 0 stock thud,
1 one resonant cycle, 2 shorter and higher, 3 one and a half cycles, 4 two 10-sample
half cycles. Boot arg meizu21_haptic_fx=0..4 pins one.
4) D72D only: boot arg meizu21_dispdiag=1 reads the DSI controller and DSC encoder
registers every frame (rows DSI and DSC0/DSC1). Never run on the phone: a read of a
gated block can hang the bus. If D72D does not reach the desktop, flash D72.
"""
if a.revision == 'd178':
 readme="""Meizu21 D178 native APFS desktop boot, boot_b only.
USB command: wifi ceall rxrings. Adds six firmware-managed HTT RX rings
and both MAC receive filters, using Linux ath12k WCN7850 wire layouts.
Finite passive scan capture reports DMA pointer progress and buffer writes.
REO data delivery, WPA2 and network interfaces remain unfinished.
"""
if a.revision == 'd177':
 readme="""Meizu21 D177 native APFS desktop boot, boot_b only.
Honor Linux WCN7850 pwrseq's 100ms PMU settling delay after WLAN_EN,
before PCIe reset release/enumeration. Includes D175 pinctrl correction
and D176 optional antenna request. Reception is not yet verified.
"""
if a.revision == 'd176':
 readme="""Meizu21 D176 native APFS desktop boot, boot_b only.
Includes D175 WLAN_EN pinctrl correction. New USB variant 'wifi ceall antenna'
tests the official cnss2 ANTENNA_SWITCH/GRANT sequence before mission mode.
No COEX client is registered: grant remains zero as in cnss2's default path.
Networking remains unverified; WPA2/data/IP are unfinished.
"""
if a.revision == 'd175':
 readme="""Meizu21 D175 native APFS desktop boot, boot_b only.
Match this phone's cnss WLAN_EN pinctrl: active GPIO16 pull-up/16mA,
sleep pull-down/2mA. Hold WLAN_EN low for 5ms before enabling rails/clock,
then assert it after supply setup. Replaces generic no-pull/4mA drive.
Includes D174. Wi-Fi reception/association still require hardware validation.
"""
if a.revision == 'd164':
 readme="""Meizu21 D164 native APFS desktop boot, boot_b only.
Initialize HTT uplink CE4 and perform HTT VERSION_REQ/CONF after WMI READY;
use promiscuous passive scanning for unassociated beacon reception.
Includes D163. Full RXDMA/REO data rings, WPA2 and IP are not yet completed.
"""
if a.revision == 'd163':
 readme="""Meizu21 D163 native APFS desktop boot, boot_b only.
Passive beacon scanning without probe transmission to bring up receive before TX.
Assert source lookup supports ELF32/ELF64 and physical load addresses.
Includes D162 regulatory channel configuration. Hardware validation pending.
"""
if a.revision == 'd162':
 readme="""Meizu21 D162 native APFS desktop boot, boot_b only.
D161 received SCAN_STARTED and the first channel event, then firmware asserted.
Match ath12k regulatory scan channel encoding: legacy 11g PHY with HT/VHT/HE
allow flags, half-dBm power units, channels 1..11 for reported US domain.
Includes D161 host on-demand memory support. Hardware validation pending.
"""
if a.revision == 'd161':
 readme="""Meizu21 D161 native APFS desktop boot, boot_b only.
Advertise QMI host on-demand memory support (TLV 0x33), as UniXNU/Ath12kWifi,
and service memory requests while awaiting WMI/scan events. Decode assert
source-name pointers through the firmware ELF after a crash. Includes D160.
Hardware Wi-Fi scan and data networking validation pending.
"""
if a.revision == 'd160':
 readme="""Meizu21 D160 native APFS desktop boot, boot_b only.
Reject firmware placeholder MAC prefix 00:03:7f for the scan vdev, following
UniXNU/Ath12kWifi's mac.c fix. Use a local unicast prefix with the firmware's
random suffix until board MAC retrieval is implemented. Includes D159 scan
request fixes and D158 HTC credit updates. Hardware validation pending.
"""
if a.revision == 'd159':
 readme="""Meizu21 D159 native APFS desktop boot, boot_b only.
Match ath12k scan ID 0xa000 / request ID 1, wildcard SSID and broadcast BSSID.
Keep D158 HTC credit-update fix; collect firmware crash on scan timeout.
Working Wi-Fi is not yet established; hardware scan/association validation pending.
"""
if a.revision == 'd158':
 readme="""Meizu21 D158 native APFS desktop boot, boot_b only.
D157 reached WMI READY on hardware. D158 requests HTC credit updates on WMI
commands, matching ath12k: INIT and CHAN_LIST previously exhausted both credits
and VDEV_CREATE could not be sent. Reset stale scan failure state on retry.
Scan/association/data networking still require hardware verification.
"""
if a.revision == 'd157':
 readme="""Meizu21 D157 native APFS desktop boot, boot_b only.
Wi-Fi: supply WCN7850 host MLO allocation fields even when PHY_CAP omits the
MLO flag, following UniXNU/Ath12kWifi host_cap_parse_mlo. This is an allocation
requirement, not a claim of multi-link association or working Wi-Fi.
Includes D156 firmware-family retry guard and raw RDDM record capture.
"""
if a.revision == 'd156':
 readme="""Meizu21 D156 native APFS desktop boot, boot_b only.
Wi-Fi: reject switching between cached stock and c7 firmware within one boot;
reboot before changing firmware family. Capture the first 1 KiB of RDDM as raw
words to distinguish crash records from embedded assert format strings.
D155 stock and fresh-boot c7 both still assert. This package does not claim
working Wi-Fi. Desktop, firmware partitions and userdata are retained.
"""
if a.revision == 'd155':
 readme="""Meizu21 D155 native APFS desktop boot (boot-only package, same flashing as D58-D154; rawdump stays as written for D153).
D154: the c7-00108 firmware asserts in cmnos_thread_patch.c (0x8) when mission mode starts, like the phone's own firmware at WMI_INIT; MSI
on changed nothing. UniXNU-sheng (WCN7850 working) does two things this port never did: (1) it switches on the PMU's 32 kHz sleep clock,
PMK8550 gpio3 func1 output (this phone's device tree: pinctrl@b800 default alt_sleep_clk_default, set by Linux pinctrl at boot), now done
in step 1 before the rails when it is not already on; (2) every DMA buffer at an address aligned to its size rounded up to a power of
two (dma-iommu), now so for all Wi-Fi buffers (M3 was only page aligned). The firmware's PMU voltage table is decoded into the log.
Test: "wifi c7ref", then "wifi".
"""
if a.revision == 'd154':
 readme="""Meizu21 D154 native APFS desktop boot (boot-only package, same flashing as D58-D153; rawdump stays as written for D153).
D153: with the linux-firmware WLAN.HMT.1.1.c7-00108 and the reference board data the firmware takes regdb, BDF, M3 and wlan_cfg, then gives
no answer to wlan_mode within 3 s. D154 follows ath12k_qmi_firmware_start: wlan_ini (firmware log on) before wlan_cfg, 10 s for wlan_mode
(ATH12K_QMI_WLANFW_TIMEOUT_MS), and on a failure the MHI state and the crash dump. With c7 the MLO host capability is sent whenever the
firmware reports single-chip MLO, as ath12k 6.18. Test: "wifi c7ref".
"""
if a.revision == 'd153':
 readme="""Meizu21 D153 native APFS desktop boot (boot-only package, same flashing as D58-D152). Wi-Fi: the linux-firmware WCN7850 firmware.
D150-D152: the phone's own Android firmware (WLAN.HMT.2.0) asserts right after WMI_INIT whatever the INIT, QMI or CE settings. UniXNU-sheng
(WCN7850, ath12k, working Wi-Fi) runs linux-firmware WLAN.HMT.1.1.c7-00108 instead. D153 reads that firmware from a FAT image in the LUN 0
partition rawdump (read only, GPT checked like modem_a; the image is written separately with fastboot flash rawdump wifi-rawdump.img).
Serial variants: "wifi c7" (amss.bin + m3.bin from rawdump, board data and regdb of the phone), "wifi c7ref" (the reference board data
qmi-board-id 82 from board-2.bin as well), "msi" with either (MSI on, sink page, as sheng). Plain "wifi" is unchanged.
"""
if a.revision == 'd152':
 readme="""Meizu21 D152 native APFS desktop boot (boot-only package, same flashing as D58-D151). Wi-Fi: the Android kiwi CE table as variants.
D151: the firmware asserts in cmnos_thread_patch.c:1239 after WMI_INIT even with every resource field 0, so the INIT values are not the
cause. The QMI CE table came from ath12k; Qualcomm's own (qca-wifi-host-cmn target_ce_config_wlan_kiwi with pineapple_gki_kiwi-v2_defconfig)
differs in three places, each now a serial variant: "wifi ce7" (CE7 target->host 32 x 2048 for WMI diag, service 0x107 on CE7, its shadow
registers, a host receive ring and the HTC connect), "wifi cesz" (CE2/CE3 3520 bytes, host CE2 buffers 4096), "wifi ce5" (CE5 0 entries),
"wifi ceall" (all three). Without a variant everything is as D151.
"""
if a.revision == 'd151':
 readme="""Meizu21 D151 native APFS desktop boot (boot-only package, same flashing as D58-D150). Wi-Fi: rerun in the same boot, INIT overrides.
D150: the firmware asserts in cmnos_thread_patch.c:1239 (0x8) right after WMI_INIT, the same with every QMI variant. D151: the serial
command "wifi" can now run again in the same boot: the chip is reset as ath12k does (force wake, sw_reset: BHIe vectors, debug registers,
SOC global reset, MHICTRL reset) and the bring-up runs again from step 9, reusing every buffer. "wifi set name=value ..." overrides WMI_INIT
resource config fields for the next runs, "wifi clear" drops them. Steps 1-8 run once per boot.
"""
if a.revision == 'd150':
 readme="""Meizu21 D150 native APFS desktop boot (boot-only package, same flashing as D58-D149). Wi-Fi: firmware crash dump and QMI variants.
D149: the firmware crashes about 6 ms after WMI_INIT (MHI SYS_ERR, EE RDDM) whatever the ABI or hw_mode. D150 arms the BHIe RX vector
(15 x 512 KB = wlan-ramdump-dynamic 0x780000) before the firmware can crash and searches the dump for assert / fatal strings (WIFI: RDDM|),
prints BHI ERRCODE, every QMI message received, the capability TLVs and the phy capability (single-chip MLO). Serial variants, one per boot:
"wifi" (as D149 + dump), "wifi cal" (cold boot calibration mode 7 instead of mission, waits for 0x3e), "wifi mlo" (ath12k MLO host_cap),
"wifi a12" (ath12k WCN7850 host_cap: MLO, nm_modem, PCIE_PERST_NO_PULL).
"""
if a.revision == 'd149':
 readme="""Meizu21 D149 native APFS desktop boot (boot-only package, same flashing as D58-D148). Wi-Fi: WMI_INIT diagnostics and variants.
D148: the firmware took WMI_INIT on CE3 and answered only with event 0x16005, never READY. D149 logs the whole service-ready, ext and ext2
events and the init command (32 bytes per line, WIFI: EVT / WIFI: INIT), and after an init timeout reads the MHI state and sends a WMI echo
to see whether the firmware is alive. Serial commands: "wifi" (as D148), "wifi abi" (host ABI = the firmware's reported one, as the Android
driver sends), "wifi hwmode" (zero hw_mode TLV: wlan-fw-api says all zero means no HW mode), "wifi abi hwmode". One run per boot.
"""
if a.revision == 'd148':
 readme="""Meizu21 D148 native APFS desktop boot (boot-only package, same flashing as D58-D147). USB serial commands; WMI on CE3.
USB serial now takes commands from the PC, one per line: wifi (runs the Wi-Fi bring-up in the background, every line to the log), pages
(all diagnostic pages now), fastboot (PMK8550 SDAM2 reboot reason = bootloader, then PSCI reset), reboot. Wi-Fi: WMI commands go on CE3
as ath12k maps WMI_CONTROL (D134-D147 sent them on CE0 after a misleading target-side register read), CE0 only as fallback with the CE3
registers logged; every WMI event and every non-WMI HTC message is logged; WMI ready wait 10 s.
"""
if a.revision == 'd147':
 readme="""Meizu21 D147 native APFS desktop boot (boot-only package, same flashing as D58-D146). USB serial port from boot.
The USB serial port now starts by itself when the UFS root is attached (before the root mount and launchd), with the nine stages D146
verified by hand; meizu21_usb=0 turns it off (then page 6's manual stages work as before). The PC gets the kernel log from its first line
and, from 20 s after boot, all diagnostic pages every 5 s. Bulk and interrupt endpoints now also report transfer complete (D146 sent one
4 KB block and then waited forever).
"""
if a.revision == 'd146':
 readme="""Meizu21 D146 native APFS desktop boot (boot-only package, same flashing as D58-D145). USB: eUSB2 PHY PLL for a 38.4 MHz reference.
D145's trace: no endpoint event at all, the link fell into early suspend after every connect: the device never received a high-speed packet.
The eUSB2 reference clock is 38.4 MHz (xo_board 76.8 MHz, RPMH_CXO_CLK = bi_tcxo_div2); D144 set the PLL for 19.2 MHz. Now FSEL 4, FB_DIV
0xc8 / 0 (phy-snps-eusb2.c, and what UEFI had left). The repeater keeps UEFI's tuning when UEFI left it enabled; its tuning registers are
shown before and after. The event trace page stays.
"""
if a.revision == 'd145':
 readme="""Meizu21 D145 native APFS desktop boot (boot-only package, same flashing as D58-D144). USB enumeration event trace.
D144: the PC saw the device (8 resets, 8 connects) but no SETUP request ever completed (Code 43). After stage 9, page 6 shows the event
trace instead of the stage log: live DCFG/DEVTEN/DALEPENA/DSTS/DEPCMD, the ep0 TRB and setup buffer, event counts per endpoint and type,
the first 96 raw events, and the ep0 TRB and setup bytes at each of the first 16 endpoint-0/1 events. Nothing else changed from D144.
"""
if a.revision == 'd144':
 readme="""Meizu21 D144 native APFS desktop boot (boot-only package, same flashing as D58-D143). USB: full SM8650 bring-up as Linux does it.
D139-D143 never powered or initialised the eUSB2 PHY, so the DWC_usb31 1.90a soft reset had no PHY clock and timed out. Page 6 now runs:
1 maps + boot state, 2 DMA, 3 RPMh rails L1I/L3I/L15B/L5B, GDSC, GCC clocks, TCSR reference clocks, 4 GCC_USB30_PRIM_BCR reset, UTMI clock
as PIPE clock, VBUS override, 5 PM8550B eUSB2 repeater (new SPMI write, EE 0 only) and eUSB2 PHY BCR + init (phy-snps-eusb2.c sequence,
19.2 MHz), 6 core soft reset, 7 SMMU translation (D141), 8 event buffer and ep0, 9 run. Every stage shows its registers.
"""
if a.revision == 'd143':
 readme="""Meizu21 D143 native APFS desktop boot (boot-only package, same flashing as D58-D142). USB core reset before the SMMU, PHY clock retry.
D142: the core soft reset never finished, then GSTS showed a register access timeout (CSRTIMEOUT); the SMMU had no faults. New stage order:
1 map, 2 DMA memory, 3 glue override, 4 core reset, 5 SMMU translation, 6 event buffer and ep0, 7 run. Stage 4 logs GSTS, version, GUSB2PHYCFG,
GUSB3PIPECTL and the glue registers before and after; on TIMEOUT, POWER retries with the UTMI clock as PIPE clock and no PHY suspend.
"""
if a.revision == 'd142':
 readme="""Meizu21 D142 native APFS desktop boot (boot-only package, same flashing as D58-D141). USB core reset diagnostics.
D141: translation on (bank 67, no faults) but the core soft reset at stage 5 never finished. Stage 3 now also moves the boot loader's event
buffer address to our I/O address before translation goes on. Stage 5 on TIMEOUT shows GSTS, GUSB2PHYCFG, the event buffer registers, the
SMMU global fault registers and every stream match for 0x40; pressing POWER again retries with PHY suspend off, then with the USB bank's
translation off during the reset. Nothing else changed from D141.
"""
if a.revision == 'd141':
 readme="""Meizu21 D141 native APFS desktop boot (boot-only package, same flashing as D58-D140). USB DMA through a translating SMMU context.
D140 powered off at stage 7 (core started): its DMA went through the bypass SMMU route, as Wi-Fi's did before D126. Stage 3 now routes stream
0x40 to its own bank, maps the 16 KB DMA buffer at I/O address 0x10000000 and switches translation on; the core only gets that address.
Page 6 shows the bank, faults, and after stage 7 the link state and event counts. Nothing else changed from D140.
"""
if a.revision == 'd140':
 readme="""Meizu21 D140 native APFS desktop boot (boot-only package, same flashing as D58-D139). USB DMA buffer fix.
D139's USB stage 2 panicked (unaligned kernel data abort): the 16 KB USB DMA buffer was mapped as Device memory (kIOMapInhibitCache) and
bzero's block stores fault there; D68's boot hang was most likely the same. The buffer is now write-combined (normal non-cacheable, as
Wi-Fi's) and cleared word by word. Same USB test page 6 (POWER = next stage).
"""
if a.revision == 'd139':
 readme="""Meizu21 D139 native APFS desktop boot (boot-only package, same flashing as D58-D138). USB test page.
D138's USB start (all stages at once from POWER) panicked. Diagnostic page 6 is now a USB test page: POWER runs ONE stage of the USB
bring-up (1 map and read the core, 2 DMA memory, 3 SMMU route for stream 0x40, 4 glue registers read + VBUS override, 5 core soft reset,
6 event buffer and control endpoint, 7 run). The page shows the next stage before the press, so a panic names the stage. Pages 1-4 no
longer start USB; page 5 is still the SMMU test.
"""
if a.revision == 'd138':
 readme="""Meizu21 D138 native APFS desktop boot (boot-only package, same flashing as D58-D137). USB serial port started by hand.
D67/D68's USB serial port (CDC-ACM on the DWC3 core) is back, but it never starts at boot: in the diagnostics, POWER on pages 1-4 starts
it at once (page 5's POWER is still the SMMU test). Connect the phone's USB to the PC (VMware: connect the device to the Linux VM). It sends
the kernel log and, every 5 s, all five diagnostic pages as text. Page 3's USBL row shows how far the start got (st 7 = running).
If the phone hangs right after POWER, the USB start is what hangs. Nothing else changed from D137.
"""
if a.revision == 'd137':
 readme="""Meizu21 D137 native APFS desktop boot (boot-only package, same flashing as D58-D136). Wi-Fi RECV_ALLOC; display SMMU write test.
Wi-Fi: the WMI connect now asks the target for 2 receive buffers (RECV_ALLOC, as ath12k); D123-D136 asked for 0, so the target posted none on
CE3 and never took WMI init.
Display: D136 powered the phone off when bank 3 of the display SMMU was switched to translation. Diagnostic page 5 now runs ONE write per
POWER press: 1 read-only list, 2-6 a bank register written back unchanged (MAIR1, CBA2R, TCR2/TCR/MAIR0, TTBR0, SCTLR), 7 our tables
programmed with translation off, 8 translation on, 9 off again. If it powers off, the NEXT STEP shown before the press is the culprit.
"""
if a.revision == 'd136':
 readme="""Meizu21 D136 native APFS desktop boot (boot-only package, same flashing as D58-D135). Zero-copy as a manual test on diagnostic page 5.
D135 switched the desktop to zero-copy at the first frame and the screen stayed black. Now the desktop uses the copy as in D134, and
zero-copy is tested by hand: diagnostics (hold VOL+ and VOL-), VOL+ to page 5, then POWER runs one step at a time:
 1 SMMU bank 3 translation on (the page stays on the splash buffer; the SMMU's own translation of e3940000 is shown)
 2 point the display at the last desktop surface (no copy), with its translated address and the flush latch time
 3 back to the splash buffer (the page shows again)   4 translation off.
If the screen goes black, press POWER until the page is back, or leave the diagnostics (that undoes everything).
Kept from D135: the cooler GPU/CPU governors and the Wi-Fi shadow register list. Boot arg m21zc=1 brings D135's automatic mode back.
"""
if a.revision == 'd135':
 readme="""Meizu21 D135 native APFS desktop boot (boot-only package, same flashing as D58-D134). ZERO-COPY SCANOUT; cooler governors.
Display: the display's SMMU bank (3, stream 0x1c00) gets page tables (2-4 GB identity, so the splash buffer stays readable; compositor
surfaces at 0x10000000+). Each desktop frame is shown by pointing VIG0 at the compositor's surface and flushing CTL0: no GPU copy. The
splash buffer is used again for diagnostics and unsuitable frames. An SMMU fault or flushes that never latch switch it off (bank back to
bypass); boot arg m21zc=0 keeps it off. Page 3 "ZC zero-copy" row: state (1 on, 2 off), flips, latch timeouts, restores, faults, surfaces;
the next row says why it is off, if it is.
Heat: GPU governor aims at 75% busy (was 55%), touch floor 40% of max (was 60%), wake boost x1.5 from 384 MHz (was x2 from 578);
CPU touch floor 50% (was 75%), headroom 25% (was 40%), frame floor 50% (was 75%).
Wi-Fi: wlan_cfg carries the CE shadow register list (shadow_reg_v3) as ath12k does for WCN7850.
"""
if a.revision == 'd134':
 readme="""Meizu21 D134 native APFS desktop boot (boot-only package, same flashing as D58-D133). Zero-copy probe; D133 reverted; WMI via CE0.
Display: D133's pipelined swap wait made the copy and the rendering fight over the GPU (copy 2.7 -> 5.5 ms, more stutter); it is off again
(boot arg m21eq2=1 turns it on). Zero-copy scanout, step 1, READ ONLY: page 3 "ZC" rows show the source pipe VIG0 (address, size, stride,
format) and CTL0, the apps SMMU route of the display stream 0x1c00 (bypass or translated, and the bank), and how the compositor's
surfaces lie in physical memory (first address, size, contiguous runs). Nothing is written to the display.
Wi-Fi: the target posts no receive buffers on CE3; WMI is now sent over CE0 then (the target's HTC demultiplexes by endpoint).
"""
if a.revision == 'd133':
 readme="""Meizu21 D133 native APFS desktop boot (boot-only package, same flashing as D58-D132). Pipelined swap wait.
Display: D132 showed each frame strictly in series: compositor CPU build 5.2 ms, its GPU render 6.8 ms, copy to the panel 2.7 ms (about
14.7 ms, 68-75 fps), because waitSwap returned only after the copy. The compositor draws frame N+1 into frame N-1's drawable, so the wait
now ends once frame N is queued and frame N-1 is copied (boot arg m21eq2=0 restores the old wait). D82's m21eq ended it at queue time
alone and flickered. Page 3 GOPC row: "early swaps" counts these returns.
Wi-Fi: a WMI init failure also lists the target-side receive rings (hp/tp) of all nine CE pipes.
"""
if a.revision == 'd132':
 readme="""Meizu21 D132 native APFS desktop boot (boot-only package, same flashing as D58-D131). Lazy WC fix; HTT before WMI; frame cycle split.
GPU: in D131 one "surprise" of the lazy write-combine check switched it off for good, and every submit walked 58504 pages (submit
954 us instead of 136). Now a surprise keeps the once-a-second full pass running instead.
Wi-Fi: D131 showed CE3 configured like CE0 but never consumed by the target. The HTT data service is now connected before WMI, as
ath12k does; a failure also shows the target-side CE rings.
Display: page 3 "GOPC" splits the frame cycle: queued to copy start, the copy (GOPT), copy done to the next frame queued.
"""
if a.revision == 'd131':
 readme="""Meizu21 D131 native APFS desktop boot (boot-only package, same flashing as D58-D130). Client close in pieces; CE3 diagnostics.
CPU: D130's frame floors are reverted (hot, no gain); the governor is D129's again.
GPU: when a GPU client process exited, its whole teardown ran under the issuer lock (D130: 500 ms hold, line 393), freezing the desktop.
Now each piece makes the GPU idle, frees for at most 2 ms and gives the lock back. Page 2 "client-close pieces" counts them.
Wi-Fi: D130 reached HTC ready; the first WMI send on CE3 was not taken. CE3 now waits 1 s and also accepts the register read pointer;
a failure shows CE3 and CE0 registers side by side.
Display: page 3 "GOPI" shows the gaps between frames handed to the display (<=10, 10-18, 18-26, 26-100 ms) and the moving fps.
"""
if a.revision == 'd130':
 readme="""Meizu21 D130 native APFS desktop boot (boot-only package, same flashing as D58-D129). QRTR flow control; CPU frame floor.
Wi-Fi: the BDF answer never came because our QRTR RESUME_TX named the firmware's address instead of ours (Linux qrtr_send_resume_tx uses
the packet's destination), so the firmware's flow control stayed closed after 10 unconfirmed packets (D129: data 10, then silence). Fixed;
the failure line also counts resumes.
CPU: the desktop ran at 70-80 fps with hitches while the mid clusters sat at 364-499 MHz. Frame mode now starts on the first submit sample
(was 2 of 4) and holds 500 ms; while it lasts every CPU domain gets an 85% floor (was 75%, and only domains busy in the last 240 ms); a touch
gives 90% on performance domains and 75% on the efficiency one. Thermal caps still apply.
"""
if a.revision == 'd129':
 readme="""Meizu21 D129 native APFS desktop boot (boot-only package, same flashing as D58-D128). QMI queue; BO lock split.
Wi-Fi: D128 got no answer to the first BDF segment although MHI was in M0 with no error. The QMI receive queue had 8 slots and kept
responses and indications nobody collected; once full, new messages (maybe the answer) were dropped silently. Now 16 slots, stale entries
are purged before each request, and a failure shows dropped/purged/left messages and the QRTR/MHI counters. MHI states are named (2 = M0).
GPU: page 2 "K BO hold split" divides the issuer-lock hold of BoMap and BoAlloc into gate+prepare, dispatch and the rest.
"""
if a.revision == 'd128':
 readme="""Meizu21 D128 native APFS desktop boot (boot-only package, same flashing as D58-D127). BDF download waits 10 s; GPU normalize fast path.
Wi-Fi: D127 passed the memory request, capabilities and the regdb, then got no answer to a BDF segment in 3 s. Now each regdb/BDF segment
waits 10 s (ath12k), the line shows the segment progress and where it stopped, and a failure shows the MHI state (SYSERR, environment).
GPU: before a submission to an idle GPU, the SMMU context check ran in full under the issuer lock (~0.74 ms). Now it reads TCR, SCTLR and
TTBR0 and skips the full check while they match the last full check (under one second old). Page 2: "normalize fast N full M".
"""
if a.revision == 'd127':
 readme="""Meizu21 D127 native APFS desktop boot (boot-only package, same flashing as D58-D126). Wi-Fi QMI memory answer as ath12k.
Wi-Fi: D126 reached step 14 (AMSS running, WLFW found) and got no answer to RESPOND_MEM in 3 s. Now: 10 s as ath12k, only the memory
types ath12k supports get memory (others address 0), I/O addresses aligned to the segment size, the requested segments are listed, and
on failure the MHI state (SYSERR, environment, BHI error code) is shown. SMMU FAULT is only shown for real fault bits (D126's were false).
GPU: page 2 "K submit hold split" divides a submit's issuer-lock hold into gate+prepare, dispatch and the rest.
"""
if a.revision == 'd126':
 readme="""Meizu21 D126 native APFS desktop boot (boot-only package, same flashing as D58-D125). Wi-Fi DMA through SMMU I/O addresses.
Wi-Fi: D125 ran out of contiguous memory below 4 GB at step 8. Now every Wi-Fi DMA buffer is allocated anywhere and mapped page by page
into a translating SMMU context at I/O addresses 0x10000000-0x7fffffff (the chip sees only those, inside ath12k's 32-bit mask). An access
outside the mapped pages is terminated and shown as "SMMU FAULT ...". Step 8 shows the mapped pages and the I/O range.
GPU: page 2 "K hold by method" lists the three methods holding the issuer lock longest in total (count, mean, max).
"""
if a.revision == 'd125':
 readme="""Meizu21 D125 native APFS desktop boot (boot-only package, same flashing as D58-D124). Wi-Fi DMA below 4 GB and through a translating SMMU.
Wi-Fi: the PMIC log of the step-12 power-offs shows PS_HOLD dropped with reset type shutdown (no OCP, no alarm): an SoC-side fatal error.
All Wi-Fi DMA memory is now below 4 GB (ath12k uses a 32-bit coherent mask; the BHIe tables were above 4 GB). The chip's streams go through
a translating SMMU context (identity 2 MB blocks of our own buffers only); an access elsewhere is terminated and shown as "SMMU FAULT ...".
The PON log lines are 16 bytes each (the 32-byte lines were cut).
GPU: page 2 "K longest hold" names the lock site (source line) and method of the longest issuer-lock hold.
"""
if a.revision == 'd124':
 readme="""Meizu21 D124 native APFS desktop boot (boot-only package, same flashing as D58-D123). GPU waits without spinning; PMIC power-off record.
GPU: the compositor's scheduler waits for "any of" several semaphores; Turnip's timelines are emulated, so Mesa spun zero-timeout waits,
each a kernel call that took the GPU issuer lock (the submissions queued behind it). Now: a pending fence polled with zero timeout is
answered without the lock (kernel), Mesa sleeps 20 us between rounds instead of spinning, Turnip's 200/100 us sleeps are 20 us. Turnip
(libvulkan_freedreno.dylib) is rebuilt for this. Page 2: "fast polls" counts the lock-free answers.
Wi-Fi: the page starts with what the PMIC kept from the last power-off (OCP log, alarm log, PON reasons, PON log), read before anything is
powered. Every Wi-Fi rail (SMPS too) is voted in high power mode.
TELL ME: if the phone powers off at step 12 again, boot, open the Wi-Fi page and photograph the PMIC lines at the top first.
"""
if a.revision == 'd123':
 readme="""Meizu21 D123 native APFS desktop boot (boot-only package, same flashing as D58-D122). Wi-Fi up to an open association; GPU waits.
Wi-Fi (page 4) after the firmware is running (steps 1-13 shown as one line):
14 QMI: indication registration, host capabilities, the firmware's memory request (allocated and answered), capabilities (chip, board,
   firmware build), regdb_m2461.bin and bdwlan_m2461.elf (this phone's own files), phy_ucode20.elf as M3, FW_READY, CE table, mission mode.
15 CE/HTC: copy engines 0-3 (polled rings), HTC ready, WMI service connected.
16 WMI: service ready, init (WCN7850 resource config), ready event with the MAC address.
17 SCAN: 2.4 GHz channel list, a station interface, active scan of channels 1-13; up to 10 networks listed, "test" marked.
18 CONNECT: peer, interface on the AP's channel, open authentication, association (11b/g rates), peer assoc, interface up.
   No data path yet: no IP address. Each step stops with its reason when something does not answer.
GPU: the D122 frame floor is removed (frequency did not shorten the GPU time). Waiting for the GPU now sleeps 25 us with no timer leeway
(the 100 us sleeps could be coalesced into milliseconds); page 2 shows the issuer lock wait and hold times.
TELL ME: one photo of the Wi-Fi page and one of the timing page.
"""
if a.revision == 'd122':
 readme="""Meizu21 D122 native APFS desktop boot (boot-only package, same flashing as D58-D121). Wi-Fi LDOs in high power mode; GPU frame floor.
Wi-Fi: D121 powered off the moment the firmware started (step 12 at 0 ms). Every Wi-Fi LDO (ldoi1, ldoi3, ldob15, ldoc3, ldok6) has
qcom,init-mode HPM in this phone's device tree and a 30 mA limit in low power mode; we never voted the mode. D122 votes high power mode (7).
GPU (your timing page): kernel checks cost ~0.2 ms a frame; a frame is a ~10 ms serial chain, the GPU's 3.7 ms at a low clock the longest link.
While frames are submitted (last 300 ms) the GPU stays at >= 75% of the allowed top clock. The write-combine full walk (a ~7 ms spike once a
second, never found anything) stops after 64 clean passes; the IB head log is sampled 1 in 64.
TELL ME: one photo of the Wi-Fi page, one of the timing page after some use, and how the frame rate feels.
"""
if a.revision == 'd121':
 readme="""Meizu21 D121 native APFS desktop boot (boot-only package, same flashing as D58-D120). GPU, CPU frequency and Wi-Fi step 13.
GPU: the frame rate fell with uptime while imports were refused (OutOfMemory(Device)) and the write-combine check walked thousands of pages per
submission. The full walk now runs at most once a second (was every 16th submission), a refused import or no-copy buffer is retried once after
the held imports are dropped, and page 1 shows the GPU address space use (objects/spans now, peak, and which limit refused).
CPU: frame/touch floor 60% -> 75%, 40% headroom instead of 25%, six low windows before a step down.
Wi-Fi: no fixed delay; step 0 waits until the ADSP start is over and the CPUs are quiet for 1 s (20 s at most, then "forced after timeout").
The AOP mailbox now has one owner at a time (before, an early Wi-Fi run had its mailbox handshake reset by the ADSP start). Rails come up one by
one 2 ms apart. All memory and all firmware reads happen in step 8 before the SMMU is written. New step 13 starts MHI channels 20/21 (QRTR),
sends HELLO and lists the firmware's services; WLFW (0x45) is the one QMI needs next.
TELL ME: one photo of the Wi-Fi page, one of page 1 after some use (the K vm line), and whether the frame rate still drops.
"""
if a.revision == 'd120':
 readme="""Meizu21 D120 native APFS desktop boot (boot-only package, same flashing as D58-D119). Wi-Fi step 12 without any chip register read.
D119 (your photo + report): the AOP took all 10 PDC entries, the firmware loaded, step 12 drew its 0 s line and the screen froze before the
0.5 s update; a few seconds later the phone powered off: a CPU hang and then the watchdog. Step 12 still read one chip register while the
link was up. D120 reads nothing on the chip after the firmware load, only the root port's link status (our side) and our event ring in
memory (the firmware posts its AMSS event there). Progress every 100 ms with the raw event words.
If it still freezes, the chip itself does it (most likely a DMA write somewhere: the SMMU lets it write anywhere); the next step is then to
open the SMMU only for our own buffers. TELL ME: one photo of the Wi-Fi page (the last 12 line shows the time of a freeze).
"""
if a.revision == 'd119':
 readme="""Meizu21 D119 native APFS desktop boot (boot-only package, same flashing as D58-D118). Wi-Fi: the PDC table goes to the AOP first.
D118 (your photo + report): the phone powered off again right after the full firmware loaded, before step 12 showed its first progress line.
A power-off (not a reboot or a panic screen) points to the power side: when the firmware starts, the chip itself raises and drops its rails
through its PDC request lines, and the PMIC takes the voltages for that from the wlan PDC table, which the vendor driver (cnss2
cnss_aop_pdc_reconfig) sends to the AOP before the chip is ever powered. We never sent it. D119 sends the phone's own table from its device
tree (s3c 916/612 mV, s1c 1316/944, s6c 1864/1820, s2c 976/512, s4i 940/420) through the AOP mailbox at the start of step 1; if the AOP does
not take all ten messages the chip is not powered at all. Step 12 also no longer reads a chip register before the link check and shows
progress twice a second from the start.
TELL ME: one photo of the Wi-Fi page.
"""
if a.revision == 'd118':
 readme="""Meizu21 D118 native APFS desktop boot (boot-only package, same flashing as D58-D117). D117 with a link-safe wait for the firmware.
D117 (your photo + report): chip version 2.0 (amss20.bin is right), ASPM was already off, the full firmware loaded in 320 ms, then the phone
powered off while step 12 waited. D116's error had come from my wrong window write (bit 31); with it fixed the boot loader went on, so the
firmware most likely started and retrained the PCIe link while step 12 kept reading a chip register every 20 ms: a read across a down link
never completes and the watchdog resets the phone.
Step 12 now reads the root port's own link status (our side, always safe) first and touches the chip only while the link is up; it also
watches our event ring in memory for the firmware's "AMSS" event, and redraws a progress line every second (time, link state, events).
TELL ME: one photo of the Wi-Fi page (if the phone stops again, the last progress line shows when and in which link state).
"""
if a.revision == 'd117':
 readme="""Meizu21 D117 native APFS desktop boot (boot-only package, same flashing as D58-D116). D116 with ASPM off during the firmware download.
D116 (your photo): the whole amss20.bin (6192 KB, 13 segments) went through BHIe in 320 ms (COMPLETE), but the chip stayed in SBL for 15 s
(BHI error 80000d) and never switched to AMSS. ath12k's power-up says "Disable ASPM during firmware download due to problems switching to
AMSS state"; we had allowed L1. Now step 6 clears the ASPM bits in the chip's and the root port's link control and blocks L1 in PARF.
Also the chip version read is fixed (window enable bit 30, as ath12k), so step 7 shows the real SOC_HW_VERSION.
TELL ME: one photo of the Wi-Fi page.
"""
if a.revision == 'd116':
 readme="""Meizu21 D116 native APFS desktop boot (boot-only package, same flashing as D58-D115). D115 with 36-bit DMA for the MHI and firmware buffers.
D115 (your photo): MHI READY and M0, MHI version 1.0, 128 channels, 2 event rings, and the chip wrote its first events (state M0, environment
SBL) into our ring. The full firmware load stopped at segment 7 of 13: no more 512 KB contiguous blocks below 4 GB. The chip addresses
36 bits (ath12k ATH12K_PCI_DMA_MASK 36), so the buffers now come from anywhere below 64 GB and the MHI address limit is set to 36 bits.
TELL ME: one photo of the Wi-Fi page.
"""
if a.revision == 'd115':
 readme="""Meizu21 D115 native APFS desktop boot (boot-only package, same flashing as D58-D114). D114 with the DMA memory fix.
D114 (your panic photo): "Unaligned kernel data abort", esr 0x96000061 (write, alignment fault), x0 = the new 64 KB MHI block, at the start
of step 10: the Wi-Fi DMA memory was mapped inhibit-cache, which ARM treats as Device memory (aligned accesses only), and bzero used
DC ZVA / paired stores on it. Now every Wi-Fi DMA buffer is mapped write-combined (Normal non-cacheable, any alignment) and is cleared
word by word. The chip sees the same memory. Steps 10-12 as D114 (MHI ready and M0, full firmware through BHIe, wait for AMSS).
TELL ME: one photo of the Wi-Fi page (or of the panic screen, top lines, if it panics again).
"""
if a.revision == 'd114':
 readme="""Meizu21 D114 native APFS desktop boot (boot-only package, same flashing as D58-D113). Wi-Fi: MHI and the full firmware.
D113 (your photo): link Gen2 x2, chip 17cb:1107 KIWI, SMMU bypass for streams 0x1400/0x1401, the boot loader stage (first 512 KB of
amss20.bin) accepted through BHI and the chip moved from PBL to SBL.
NEW STEPS (Linux drivers/bus/mhi host flow, ath12k WCN7850 configuration):
 10 MHI: wait for the device's MHI READY, build the channel/event/command contexts and rings in a 64 KB DMA block, program the MHI base
    registers, give the event rings their elements, wake doorbell, move MHI to M0; shows the MHI version and the events the chip sends.
 11 BHIe: the rest of amss20.bin (the second image after the boot loader, or the whole file) in 512 KB DMA segments with a vector table.
 12 FIRMWARE: waits up to 15 s for the execution environment AMSS (the Wi-Fi firmware running), lists the chip's events.
Interrupts are not used yet (everything polled). TELL ME: one photo of the Wi-Fi page.
"""
if a.revision == 'd113':
 readme="""Meizu21 D113 native APFS desktop boot (boot-only package, same flashing as D58-D112). Wi-Fi: PHY supplies, RF clock, PCIe pins.
D112 (your photo): the PCIe controller now answers (rc 11317cb) but link training never left Detect.Quiet (state 0): the far end was never seen.
Compared with upstream Linux for the SM8650 reference phone (sm8650-qrd.dts, same SoC and Wi-Fi chip), three things were missing:
 - the PCIe0 PHY's analog supplies ldoi1 (vdda-phy, voted 912 mV, phone range 880-912 mV) and ldoi3 (vdda-pll, 1.2 V);
 - RF_CLK1 (cmd-db clka1), the clock of the Wi-Fi chip's power unit (only reported if this phone has no such resource);
 - the PCIe pins: CLKREQ# gpio95 as pcie0_clk_req_n with pull-up, PERST# gpio94 pull-down, WAKE# gpio96 pull-up.
Also PERST# is held low before the chip is powered, and the link wait is 1 s with every link state seen listed.
Everything else as D112 (vendor PCIe order, SMMU mapping, BHI boot loader stage, PPS, FPS overlay, haptics).
TELL ME: one photo of the Wi-Fi page.
"""
if a.revision == 'd112':
 readme="""Meizu21 D112 native APFS desktop boot (boot-only package, same flashing as D58-D111). Wi-Fi: PCIe link fix, SMMU, firmware boot loader.
D111 (your photo): power, clocks and PHY worked; the link stayed down and the controller's own registers read ffffffff. Cause: the DBI base was
written as the physical address 0x60000000 (upstream Linux style); the vendor driver (pci-msm.c) writes 0 (relative to the slave space) and
configures the controller BEFORE the PHY. D112 follows the vendor order and values exactly and checks link-up with ELBI_SYS_STTS bit 10.
NEW STEPS (Wi-Fi page, runs once per boot when opened):
 8 SMMU: D111 showed the SMMU faults unmatched streams (cr0 bit 10). A 512 KB DMA buffer below 4 GB is allocated and PCIe0's streams 0x1400 and
   0x1401 are mapped to free context banks with translation off, with the same planner the UFS and USB drivers use on this phone.
 9 BHI: the first 512 KB of amss20.bin or amss.bin (chosen by the chip version from step 7) go to the chip through BHI; success = BHI status
   SUCCESS and the execution environment leaving PBL. That proves link, DMA and firmware download.
TELL ME: one photo of the Wi-Fi page.
"""
if a.revision == 'd111':
 readme="""Meizu21 D111 native APFS desktop boot (boot-only package, same flashing as D58-D109). Display diagnostics removed, Wi-Fi page.
DISPLAY: the streak fix stays (PPS sent by the driver after boot and after every screen-on, RC model size 8192); all display test pages
(path test, streak lab with its images, DSC/CTL/mixer views and knobs, dual encoder trial, manual PPS key) and the DSI/DSC/TOP debug rows are gone.
Also kept: FPS overlay fix, haptics on Android's waveform.
WI-FI: the diagnostic pages are now 4 (hold both volume keys to open, VOL+ next page). Page 4 is Wi-Fi: opening it the first time after boot
runs the whole bring-up once and keeps every result on the page, redrawn after each step:
 1 power (8 rails by RPMh, completion now checked per command), 2 PCIe0 clocks and power domains, 3 PHY init, 4 link training,
 5 chip ID (KIWI is 17cb:1107), 6 link speed/width, BAR0 size and address, interrupt capabilities, 7 MHI/BHI registers and the chip
 version (picks amss.bin or amss20.bin), 8 the Wi-Fi firmware files on modem_a, 9 the SMMU entry for PCIe0 (stream 0x1400, reads only).
If the phone stops, the page shows the step it was in. Reboot (nothing runs at boot) and send me the photo.
TELL ME: one photo of page 4 after it finished (or froze).
"""
if a.revision == 'd110':
 readme="""Meizu21 D110 native APFS desktop boot (boot-only package, same flashing as D58-D109). D109 with the Wi-Fi step 1 completion fixed.
D109 (your photo): step 1 stopped with RPMH err=-60 after 0 rails: the request was sent but its completion was never seen. The code waited for
TCS 2's bit in the RSC IRQ_STATUS register, which this DRV only sets when that TCS's interrupt is enabled (it is not, on purpose). Now it
waits, like Linux rpmh-rsc for a polled request, for every command's own status word to show COMPLETED and for the TCS to be idle again.
On a failure the WIFI line shows the raw registers (irq enable, irq status, TCS status, command enable, the four command status words).
Everything else as D109 (Wi-Fi steps 2-5 unchanged, automatic PPS send, FPS overlay, haptics).
USE: page 5, VOL- to K=7, VOL+ runs the next step. TELL ME the WIFI line after each step, or the step that froze the phone.
"""
if a.revision == 'd109':
 readme="""Meizu21 D109 native APFS desktop boot (boot-only package, same flashing as D58-D108). D108 plus Wi-Fi stages W1 (power) and W2 (PCIe link).
Everything of D108 is kept (automatic PPS send, FPS overlay fix, haptics on Android's waveform).
WI-FI STEPS (nothing runs at boot): diagnostic page 5, VOL- until K=7 (the header's last line starts with WIFI), then every VOL+ runs ONE step
and shows its result in that line. Steps:
 1 power: RPMh votes for the 8 Wi-Fi rails at the device tree voltages (ldob15 1.8 V, ldoc3 1.2 V, smpc2 0.976 V, smpc3 0.916 V, smpi4 0.94 V,
   smpc6 1.864 V, smpc1 1.316 V, ldok6 1.8 V), WLAN_EN (gpio16) high, waits for SW_CTRL (gpio19).
 2 clocks: PCIe0 reference clock, the two PCIe0 power domains, aux/rate-change clocks, the bus clocks.
 3 PHY: PCIe0 resets, PERST# low, the phone's own 114 entry PHY init table, waits for PHY ready.
 4 link: controller to root complex mode, PERST# released, link training.
 5 ID: reads the Wi-Fi chip's PCI ID; KIWI is 17cb:1107.
The register offsets are from the Linux drivers for this SoC (gcc-sm8650, pcie-qcom, rpmh-regulator) and this phone's device tree, but they
were never run on this phone: a step may hang the phone. Then reboot (the steps never run at boot) and tell me WHICH step hung.
TELL ME: the WIFI line after each step (type it, or one photo per step), or which step froze the phone.
"""
if a.revision == 'd108':
 readme="""Meizu21 D108 native APFS desktop boot (boot-only package, same flashing as D58-D107). D107 plus haptics on Android's waveform.
HAPTICS: iOS plays its haptics as audio waveforms on the "Actuator" device; the audio plug-in turned every one of them into the same short
synthetic pulse at a fixed strength (variant 4). Now every tap is Android's own click (101_Haptic.bin, the stock RTP effect from this phone's
vendor firmware) scaled by the strength iOS asked for: the pulse's peak gives level 1..10 (selection tick light, impact heavy), level 1 =
35 %, level 10 = 100 % of the stock amplitude. A new tap starts after 20 ms of quiet (was 40 ms), so double/triple patterns (success,
error, keyboard) give separate taps. The long vibration (ringer, alerts) stays Android's 100_Haptic.bin. Page 3 HAP row shows lvl=.
Everything of D107 is kept (automatic PPS send, FPS overlay fix).
TELL ME: taps stronger/weaker/right? light vs heavy feedback distinguishable? anything that should vibrate and does not?
"""
if a.revision == 'd107':
 readme="""Meizu21 D107 native APFS desktop boot (boot-only package, same flashing as D58-D106). Automatic PPS send that really runs, FPS overlay flicker fix.
D106 MISTAKE: the automatic send hung on the CPU present path, but desktop frames are copied by the GPU and leave present() early, so it never
ran. D107 drives it from the 1 Hz tick of the vsync timer: 3 s after the desktop starts drawing, and 1 s after every screen-on. It takes the
present lock and waits until no GPU frame copy is in flight (the PPS borrows the last scanout row for the DMA), then sends; DSI busy or the
diagnostic page open: retry every second, at most 60 times. Log: "MEIZU21 PPS: sent (n, tries t)". The send itself is D105's (it cured the streaks).
FPS OVERLAY: the GPU copy rewrites the whole scanout including the overlay corner, and the overlay was only redrawn once a second: it blinked.
Now it is redrawn after every finished GPU frame, and GPU frames are counted (the number was CPU frames only).
PAGE 5 small DSC line: PPS SENT=n WANT=1 while waiting WAIT=s TRY=t; the last line shows the last send's result. K=7 still sends by hand.
TELL ME: streaks gone after boot without touching anything? after screen off/on? FPS overlay steady? PPS SENT value.
"""
if a.revision == 'd106':
 readme="""Meizu21 D106 native APFS desktop boot (boot-only package, same flashing as D58-D105). FIX for the desktop streaks.
CAUSE (found with D105): the panel's DSC parameter set (PPS, sent by the boot firmware) did not match the DPU's DSC encoder. DSC sends no QP;
encoder and panel decoder each run the rate model, so a mismatch made the panel decode busy lines wrong from that point to the line end.
Sending a PPS built from the encoder's own registers (Qualcomm layout, DSI long packet 0x0A by command DMA, auto-refresh paused) removed
the streaks completely.
D106: the same send runs by itself: once after boot (about 90 desktop frames after the desktop starts drawing) and after every screen-on
(10 frames later). If the DSI is busy (backlight command) it retries every 30 frames, at most 40 times. Kernel log: "MEIZU21 PPS: sent (n)".
Page 5 shows "PPS SENT=n" in the small DSC line, the last line shows the last send's result; K=7 still sends by hand.
Also kept: the D104 RC model size 0x2000 (the PPS uses it too). The dual encoder trial and the clock probe are no longer reachable.
TELL ME: streaks after boot gone? after screen off/on gone? the PPS SENT number on page 5.
"""
if a.revision == 'd105':
 readme="""Meizu21 D105 native APFS desktop boot (boot-only package, same flashing as D58-D104). D104 plus a PPS resend on a key.
D104: the RC model size fix (RCM=20000>2000) did not change the streaks. All encoder registers equal the Qualcomm driver's values for this
panel. What we cannot see is the panel decoder's parameter set (PPS), sent by the boot firmware. DSC sends no QP; if any PPS field differs
from the encoder, the two sides diverge on busy lines.
NEW: page 5, VOL- past K=6 to K=7 = SEND PPS: the kernel builds the 128 byte PPS from the encoder's registers (Qualcomm layout) and sends it
to the panel as one DSI long packet (data type 0x0A) by command DMA, with the auto-refresh push paused. K goes back to 0 and the header's
last line shows: PPS SENT|DSI-ERR|TIMEOUT st=<DSI int status> ack=<ack error> and the main fields (x delay, d delay, i/dec intervals,
n nfl, b slice bpg, o initial/final offset, m model size).
TELL ME: that line (type it), and whether the desktop streaks are gone / fewer / same after the send (leave the page to see the desktop).
If the screen garbles or freezes: reboot (power key); the send never runs at boot.
"""
if a.revision == 'd104':
 readme="""Meizu21 D104 native APFS desktop boot (boot-only package, same flashing as D58-D103). FIX ATTEMPT for the desktop streaks.
FINDINGS (Qualcomm display driver source + this phone's device tree): the panel's default topology is 1 mixer, 1 DSC, 1 interface, so the
stock driver uses ONE encoder with two 540 wide slices, the same as now: no dual encoder needed. Every encoder register we read matches what
the Qualcomm driver computes for this panel (initial lines 4, output buffer 599, CMN 0x100, CFG 0x801, MAIN, sizes, delays, RC config,
flatness) except RC_MODEL_SIZE (encoder offset 0x60): 0x20000 instead of 8192 (0x2000), the panel PPS value. In DSC the QP is not sent;
encoder and decoder run the same rate model, so a different model size makes them diverge on busy lines: decoding goes wrong from that point
to the end of the line. That matches the streaks (start at text, run right, more with blur/noise, none on solid colours).
CHANGE: at every frame end the kernel checks that register and writes 0x2000 when it differs. Nothing else changes. The DSC readout on page 5
(line under the two big lines) starts with RCM=<boot value>><now> W=<writes>: expect RCM=20000>2000 W=1.
TELL ME: streaks on the desktop gone / fewer / same; and the RCM= part. If the screen is garbled, flash D100.
"""
if a.revision == 'd103':
 readme="""Meizu21 D103 native APFS desktop boot (boot-only package, same flashing as D58-D102). D102 with a safe probe first.
D101/D102 froze the whole phone at K=7 (not only the display: nothing recovered, not even the 4 second revert). Most probable cause: VIG1, the
second source pipe, is clock gated and any read or write to a gated DPU block hangs the bus (known from the early D45/D46 reboots). Linux forces a
pipe's clock on first: MDP top register CLK_CTRL (VIG1: 0xae01000 + 0x2b4, bit 0; offsets from memory).
NEW K VALUES (page 5, VOL- cycles K=0..9): K=7 PROBE: force the VIG1 clock, read three VIG1 words, release the clock, then show
 "PROBE CK=a,b>c VIG1=w0 w2 w3" in the header's last line (a,b = the CLK_CTRL registers 0x2ac, 0x2b4 before, c = 0x2b4 while forced).
 K=8 DUAL-A and K=9 DUAL-B: the dual encoder trial of D102 (4 seconds then self revert) with the VIG1 clock forced first.
DO K=7 FIRST. If K=7 freezes the phone, tell me (reboot with the power key); do not try K=8 or K=9. If K=7 comes back, type the PROBE line
and try K=8; tell me the last line and what the screen did for the 4 seconds.
"""
if a.revision == 'd102':
 readme="""Meizu21 D102 native APFS desktop boot (boot-only package, same flashing as D58-D101). D101 with a self-reverting dual encoder trial.
D101 FINDING (your report): K=7 froze the display and no key brought it back. So the trial now (1) stops the DPU auto-refresh push before it
touches the registers and starts it afterwards, (2) holds the trial for 4 seconds and then restores every register by itself, and (3) after that
shows what it wrote and the pingpong line counters (PPL=pp0,pp1) read at the end of the trial in the header's last line.
USE: page 5, VOL- until K=7 (then K=8 the same way). The screen may look wrong for 4 seconds; then it should go back and the page redraws.
If the screen is still frozen after 10 seconds, hold the power key to reboot (the trial never runs at boot).
TELL ME: the header's last line (type it); what the screen looked like during the 4 seconds (video or photo is welcome); whether it came back.
"""
if a.revision == 'd101':
 readme="""Meizu21 D101 native APFS desktop boot (boot-only package, same flashing as D58-D100). D100 views plus the DUAL ENCODER TRIAL.
WHAT D100 MEASURED: CTL0 layer word0 = 1000005 (only VIG0 staged on mixer 0), LM0 = 1080x2340, LM1 empty, one DSC (CTL DSC active 1), INTF1.
THEORY: the streaks are line buffer overflows of the single encoder that carries both 540 wide slices; stock uses two encoders, one slice each.
TRIAL (page 5, VOL- cycles K = 0..8; K=0..6 are the read-only views and put everything back to the boot values):
 K=7 DUAL-A: VIG0 left half (x 0..539), VIG1 right half (copy of VIG0's registers, source x 540), LM0/LM1 540 wide, CTL layer word 1 = VIG1,
     DSC0 and DSC1 as a merged pair (CFG 0x23801, CMN 0x83, DF_CTRL max address 2399, 2 initial lines, DSC1 bound to pingpong 1, DSC active = 3),
     encoders keep picture size 1080.  K=8 DUAL-B: same, both encoders get picture size 540.
 Before writing anything the code checks that the registers look like D100 measured them; if not it writes nothing and shows GUARD with the
 values it found. Everything it changes is saved and restored by any K from 0..6 (VOL- 7 or 2 more times) and when you leave the page.
 The header's last line shows what was written / read back. A wrong guess may show a garbled, half or black screen: keep pressing VOL- until K=0
 (the keys work with the screen broken); if the phone hangs, reboot: the trial never runs at boot.
TELL ME for K=7 and K=8: the header's last line (type it), and what the screen looks like (normal / half / garbled / black) and, if normal,
whether the streaks are gone on image 1 (real desktop).
"""
if a.revision == 'd100':
 readme="""Meizu21 D100 native APFS desktop boot (boot-only package, same flashing as D58-D99). D99 images kept, encoder knob removed, read-only views.
WHAT D99 SHOWED: adding noise (+-1, +-3) made the streaks MORE; the blurred frame also had more; the pure noise image and synthetic images
are clean; gray fewest; no encoder register knob (D93, D94, D98) changed anything. The streaks start at a point in a row and run to the
right: the signature of a compressed line that overflows its buffer, after which the panel decoder loses sync until the line ends.
The more mid-level detail (text on gradients, dither), the more rows overflow.
THEORY: the firmware drives BOTH 540-wide slices through ONE encoder, which then shares its line/output buffers between them; stock uses
TWO encoders, one slice each. That is the one configuration difference left. A two-encoder mode needs a split mixer (two 540 wide
mixers), two pingpongs and the DSC merge in the DPU: first I need to know the current mixer / layer setup. D96 read the layer words at the
wrong offsets (old 0x40 layout); Linux uses CTL_LAYER(lm) = lm * 4 and the extension words at 0x40...
PAGE 5 VOL- cycles views V=0..6 (read only, left side of the header): V=0..3 as D95; the new ones:
 V=4: C0 L=w0 w1 w2 w3 (CTL0 layer words for mixers 0..3) / EXT=e0 e1 e2 e3 (CTL0 words 0x40..0x4c)
 V=5: LM0 op size border / LM1 op size border (mixer 0 and 1: op mode, output size, border colour)
 V=6: I1 w0..w3 / I1 words 8..11 (INTF1 base words)
TELL ME V=4, V=5, V=6 as typed numbers. A read of a gated block may hang the phone (mixer pages are new): then reboot, flash D90, tell me.
"""
if a.revision == 'd99':
 readme="""Meizu21 D99 native APFS desktop boot (boot-only package, same flashing as D58-D98). D98 plus two images on page 5.
WHAT D98 SHOWED (your photos): none of the encoder knobs (MAIN bit 7, MAIN bit 4, FLAT cleared) removed the streaks; bit 4 only made the
gradients look banded. The artifacts sit in the same places at every K, so the encoder registers are not the lever.
Facts so far: noise image clean, synthetic images clean, blurred real image WORSE, gray real image fewest. The artifacts occur on smooth
areas (gradients) next to sharp edges (text). Idea: the compressor misbehaves on very smooth content where many pixel groups are
"flat" and cost nothing; small random noise (dither) makes smooth areas non-flat. The noise image was clean.
NEW IMAGES (VOL+ after the eleven): 12 REAL DITHER +-1, 13 REAL DITHER +-3: the real desktop frame with random noise of +-1 or +-3 per colour channel.
TELL ME for image 1, 12, 13: streaks gone / fewer / same / worse. If dither cures it, a dither pass in the present path is a real fix
(its cost: one pass over the frame; I would do it with NEON and only on changed rows).
"""
if a.revision == 'd98':
 readme="""Meizu21 D98 native APFS desktop boot (boot-only package, same flashing as D58-D97). D97 plus an encoder knob on page 5.
WHAT D97 SHOWED (your photo): the streaks are horizontal lines that start at text rows (app labels, widget text) and run to the right
through the flat blue gradient next to the text; the left bar is red at those rows. The blurred image has MORE streaks. So it is not
the number of bits (smooth content costs few) but how the encoder handles a flat area right after a complex stretch in the same line:
the prediction mode (block prediction, flatness) or the rate control state. The encoder MAIN register is 10120258 (layout unverified).
KNOB (VOL- on page 5, 0..3, effect on the next push; hold both keys to leave: boot values return). It writes encoder 0 only:
 K=1 MAIN bit 7 toggled   K=2 MAIN bit 4 toggled   K=3 FLAT register (offset 0x5c) cleared
Tell me, for image 1 (real desktop) and each K: streaks gone / fewer / same / worse / picture broken. The header shows E0 MAIN, FLAT=.
RISK: guessed bit meanings; a wrong one can garble the screen until reboot (nothing is written to flash). Flash D90 if it misbehaves.
"""
if a.revision == 'd97':
 readme="""Meizu21 D97 native APFS desktop boot (boot-only package, same flashing as D58-D96). D96 plus two images on page 5 (rendering side study).
D95/D96 showed the encoder registers equal the stock DT and the pipeline has one mixer, one pingpong, one encoder (two slices). So
we look at WHICH rows of the real frame are streaked. Open page 5 while the desktop has streaks; VOL+ goes on past the old nine:
10 REAL RULER+LOAD  the real frame; left edge: a bar per row = how much that row changes from pixel to pixel (red bar = busiest tenth
   of the rows); right edge: a ruler, tick every 50 rows, a yellow number every 100 rows. The header's last line gives the median, the
   90th percentile and the maximum of that row load and the three busiest rows.
11 REAL BLURRED     the real frame blurred horizontally (1-2-1 over three pixels, alpha 0): much less change per pixel.
TELL ME: (a) in image 10 at which ruler values (y) do you see streak lines (a rough list: near 300, 800 ...) and do they sit on red bars
or on long white bars; (b) is image 11 clean, fewer, or the same as image 1? (c) the header numbers. No photo needed.
"""
if a.revision == 'd96':
 readme="""Meizu21 D96 native APFS desktop boot (boot-only package, same flashing as D58-D95). D95 plus three read-only DPU views for the dual encoder work.
D95 showed the encoder 0 registers match the stock device tree (picture 1080x2340, slice 540x117, chunk 540, delay 512); encoder 1 is idle.
The stock panel uses TWO encoders (one slice each). Going there needs the pipeline pieces around the encoders, not only the DSC registers:
which CTL activates which DSC (CTL_DSC_ACTIVE), which pingpong feeds which encoder, and whether the mixer is split. These views read them
(nothing is written). Page 5, VOL- now cycles V=0..6; the new ones, left side of the header:
 V=4 two lines: C0 MRG= DSC=  /  INTF= PER=     (CTL0: merge-3D active, DSC active, INTF active, peripheral flush)
 V=5 two lines: C0 L0= L1=  /  C1 DSC= INTF=     (CTL0 layer words, CTL1 DSC and INTF active)
 V=6 two lines: P0 a b c  /  P1 a b c           (pingpong 0 and 1: DSC mode, data-in swap, data-out swap)
TELL ME the numbers of V=4, 5, 6 (type them). A read of a gated block could hang the phone; if it hangs flash D90 and tell me which view.
"""
if a.revision == 'd95':
 readme="""Meizu21 D95 native APFS desktop boot (boot-only package, same flashing as D58-D94). D94 with a READ-ONLY encoder register view; nothing is written.
D94: the DSC CFG bit 17, output max address and initial lines made no difference. The streaks follow the content (they move when you scroll),
so the encoder's rate control and the panel decoder's PPS probably disagree on a parameter we have not compared. The stock DT says: 2 encoders
(qcom,mdss-dsc-encoders = 2), 2 slices per packet, slice 540x117, 8 bpp, 8 bpc, DSC 1.1, block prediction; the firmware drives both slices
through encoder 0 and leaves encoder 1 idle.
PAGE 5, VOL- cycles the view (V=0..3), left side of the header; the small line under it shows DF0, DF1, CMN (two blocks), CTL (four words):
 V=0 E0 MAIN PIC / SLC MISC   V=1 E1 MAIN PIC / SLC MISC   V=2 E0 HRD RCM / RCC SCL   V=3 E1 HRD RCM / RCC SCL
TELL ME the numbers (type them, no photo needed): V=0, 1, 2, 3 and the DF0.. line. Then I can decode picture/slice sizes, bpp, chunk size,
initial delay and offsets, compare them with the DT values and write the right ones in D96.
"""
if a.revision == 'd94':
 readme="""Meizu21 D94 native APFS desktop boot (boot-only package, same flashing as D58-D93). D93 with a different DSC knob.
WHAT D93 SHOWED (your readings, knob at 1): DF_CTRL = 12bc0004 -> initial lines 4 (Linux would use 2, larger is harmless), output buffer
max address 1199 after the knob (599 at boot: the firmware sized it as if there were four slices); neither made a difference. CFG = 801.
Linux dpu_hw_dsc_config_1_2 writes CFG = 0x20801 for command mode panels: bit 17 is set when the interface is NOT video mode. The
firmware's value lacks it although this panel is a command mode panel. If that bit changes how the encoder packs the compressed lines
for a command mode DSI packet, it would only show on content that needs the rate control, the look of the strips.
D94 KNOB (VOL- on page 5, 0..3, takes effect with the next push; hold both keys to leave, boot values come back):
 0 boot values; 1 CFG bit 17 set; 2 as 1 plus max address 1199; 3 as 1 plus initial lines 2.
The DSC readout is now in two short lines at the left (DF= L= MAX= / CMN= CFG= K=) so the camera does not hide it.
TELL ME: the CMN value (K=0), then for image 1 (real desktop) at K=1, 2, 3: streaks gone / fewer / same / worse / screen broken.
RISK: a wrong value can garble or blank the screen until reboot (nothing is written to flash). If it behaves strangely flash D90.
"""
if a.revision == 'd93':
 readme="""Meizu21 D93 native APFS desktop boot (boot-only package, same flashing as D58-D92). D92 plus a DSC encoder knob on page 5.
WHAT WE KNOW: the desktop streaks are made after the pixels (the position moves when only the pixel values are changed, images 8 and 9),
only complex real content triggers them, the auto-refresh count does not matter (you tested), the DPU/DSI report no underrun, the DSC rate
control tables equal the stock PPS. NOT yet compared: the encoder's DF_CTRL (initial lines and output buffer size), CMN and CFG.
Linux (dpu_hw_dsc_config_1_2 and dpu_encoder_dsc_initial_line_calc), for ONE encoder carrying TWO 540-wide slices, programs initial_lines = 2,
output buffer max address = 2400/2 - 1 = 1199 (the encoder's output memory is shared by its slices), CMN = 0x100, CFG = 0x20801. If the
firmware set max address 2399 (the one-slice value) the two slices' output buffers overlap, which only corrupts when a buffer fills, that
is, on complex content: the look of the strips.
WHAT D93 SHOWS (page 5, header, any image): DSC DF=<DF_CTRL> L=<initial lines> MAX=<max address> CMN=<..> CFG=<..> K=<knob>, and the wanted values.
KNOB (VOL- on page 5, cycles 0..3; every change takes effect at the next push, hold both keys to leave: the boot values come back):
 0 boot values; 1 max address = 1199; 2 as 1 plus initial lines = 2; 3 as 1 plus initial lines = boot + 4.
TELL ME: the DSC line you see at knob 0 (DF=, L=, MAX=, CMN=, CFG=), then for image 1 (the real desktop, open the pages while it has
streaks) and knob 1, 2, 3: streaks gone / fewer / same / worse / screen broken. RISK: a wrong value can garble or blank the screen until
you reboot (nothing is written to flash); flash D90 to be safe afterwards if it behaves strangely.
"""
if a.revision == 'd92':
 readme="""Meizu21 D92 native APFS desktop boot (boot-only package, same flashing as D58-D91). D90 plus four more images on page 5.
D91T and D91D (QuartzCore tile shaders off, partial repaints off) did not change the desktop streaks. D90's lab showed that only the
real desktop frame has them. You described them as "like too little bit rate". So the question is now WHICH property of the real
frame makes the panel path break, or whether the pixels are wrong themselves.
NEW IMAGES on page 5 (after the five of D90; VOL+ goes on): all are the same saved desktop frame, written by the CPU, changed in one way:
6 REAL ALPHA=0      the unused high byte of every pixel set to 0
7 REAL ALPHA=FF     the high byte set to 255
8 REAL LOW BITS OFF the low 3 bits of every colour cleared (smoother for the compressor), alpha 0
9 REAL GRAY         gray version of the frame, alpha 0
Image 1's header also shows how many pixels have alpha 0, 255 and something else. Open page 5 while the desktop has streaks.
TELL ME for each of 1, 6, 7, 8, 9: streaks yes/no (fewer or the same shape is also useful). READING: gone in 6 or 7 = the byte the
compositor leaves in the high byte reaches the display path; gone in 8 = bit depth/compressor; gone in 9 = colour related; in none =
the pixels themselves are wrong (a rendering fault).
"""
if a.revision == 'd91':
 readme="""Meizu21 D91 native APFS desktop boot (boot-only package, same flashing as D58-D90). TWO packages from one build, each D90 plus ONE
boot argument (and meizu_triple=1 left out: the command line was 5 characters too long; it was an unproven trial); flash one, look at the desktop, flash the other if you want. No CPU/GPU frequency change.

WHAT D90 SHOWED (page 5, streak lab)
Only the REAL DESKTOP image shows streaks. The same pixels written back by the CPU still show them; the synthetic images (home-like,
noise, gradient, lines) are clean through the same display path. So the display link, DSC and the panel are cleared: the streaks are
already in the pixels the iOS compositor rendered (the panel memory equals that surface, and the CPU and GPU copies agree). They are
therefore born in rendering, before the display driver sees the frame.

WHAT THE TWO PACKAGES DO (QuartzCore has two debug switches for exactly this, found in the system image)
D91T  meizu_ca_tile=1   CA_DISABLE_TILE_SHADERS: the compositor draws without Metal tile shaders. Tile shaders are the part of Metal that
                        has no direct Vulkan counterpart; strips that are tile-shaped and near blurred labels point at them.
D91D  meizu_ca_dirty=1  CA_DISABLE_DIRTY_REGIONS: every frame is repainted whole instead of only the changed rectangles. If a repaint of a
                        changed rectangle onto an old buffer is what leaves stale strips, they disappear. Frame rate will drop (more
                        drawing per frame); that is expected, only the strips matter here.
HOW TO READ
Use the desktop a minute (open a folder, swipe pages). Tell me: strips gone / fewer / the same, for each package you try. Page 3 is not
needed. The log line "NativeAdrenoMetal: CA_DISABLE_... set (option n)" says whether the option was found (not shown on the pages).
If the desktop is slow or wrong in a new way, flash D90 again.
"""
if a.revision == 'd90':
 readme="""Meizu21 D90 native APFS desktop boot (boot-only package, same flashing as D58-D89).
Requires the D29 userdata already installed. Update-Boot.ps1 verifies serial and SHA256, writes boot_b, set_active b, reboots.
D89 (tear-free GPU hand-off, lazy write-combine) plus a NEW diagnostic page 5, the "streak lab", for the desktop streaks.
No CPU/GPU frequency change, nothing new runs unless you open page 5.

WHY
The streaks come from the display path (panel memory read back exact, no DPU or DSI underrun, DSC rate tables equal to the stock PPS)
and show only with iOS content, never in the boot stages. Either some pixel content makes the DSC encoder / DSI link / panel break, or
how iOS frames are written does. Page 5 separates the two: the kernel draws still images with plain CPU writes (no GPU, no
compositor, no changed-rows logic).

HOW (no photo needed, just tell me the answers)
Hold VOL+ and VOL- about 1 s (diagnostic pages), VOL+ until page 5. Images (VOL+ = next, after the last one back to page 1):
1 REAL DESKTOP  the iOS desktop that was on screen when you opened the pages, written back unchanged
2 HOME-LIKE     synthetic: white gradient, rounded icons with rings, labels with soft shadows
3 NOISE         random pixels (the hardest content for the compressor)
4 GRADIENT      smooth colour gradient
5 LINES         1-pixel lines and checkerboard
VOL- on page 5 cycles the DPU auto-refresh frame count 1 -> 2 -> 4 (the register value is shown in green); 1 = a push every refresh
(stock), 2 = every second. The header says which image and count is shown. Hold both keys to leave (the count returns to normal).
Tell me for each image: streaks yes/no, and whether a count of 2 or 4 changes it. Open page 5 while the desktop shows streaks, so REAL
DESKTOP contains them.
READING: streaks only on REAL/HOME-LIKE but not on NOISE = specific pixel patterns (flat areas after edges, shadows); on NOISE and
GRADIENT too = the compressed link; on none = the way the desktop is written (then I look at the copy/diff path); count 2 or 4 curing
it = load on the push.
"""
if a.revision == 'd89':
 readme="""Meizu21 D89 native APFS desktop boot (boot-only package, same flashing as D58-D88).
Requires the D29 userdata already installed. Update-Boot.ps1 verifies serial and SHA256, writes boot_b, set_active b, reboots.
D88 (meizu_inline=1, GPU hand-off ring) plus two changes, both switchable by boot argument. No CPU/GPU frequency change.
1) TEAR-FREE HAND-OFF. D86/D87 retired a frame when it was OFFERED to the GPU, so the compositor could draw its next frame into the
same drawable while the GPU still copied it (the GPU copy takes 8-11 ms from the offer, more than one refresh): torn frames. Now the frame
stays queued, and its drawable stays with the display driver, until the GPU copy completed; then it is retired and its surfaces released
(the ring still keeps 3 copies in flight). Frames at the GPU are never overtaken by a CPU copy (the driver waits for them first). Boot arg
fb-gpu-early=1 gives the old behaviour. D85 (same retire point, one frame at a time) ran at the same rate as D86, so this costs no frames.
2) LAZY WRITE-COMBINE RE-ASSERTION. Every kernel GPU submission walked all mapped BO pages (58830 per submit, 0.9 of the 1.0 ms submit)
to set back the write-combined attribute XNU resets when a user view is unmapped. Now a BO is walked only for 3 submissions after a user
view event of it (map/unmap) and every BO on every 16th submission; a full pass that finds pages reset WITHOUT such an event switches
the scheme off for good. Boot arg meizu_wc_lazy=0 turns it off. Page 2 K reassert row: per submit should fall from 58830 to a few
thousand; lazy-skip = BO walks saved; surprise must stay 0 (if not 0 the lazy scheme switched itself off).
READ: page 2 K submit mean (was 1039 us), L1 pickup/sched/kstart and G commit-to-complete mean (was 10.9 ms); page 3 swap busiest second
(was 107), GOP row done/fail, GOPT inflight-peak, and the picture: torn frames should be gone. RISK: a GPU hang from a page that was reset
without an event (then the surprise counter or a frozen picture); a frame rate lower than D88 because the drawable is held longer. If
frozen or worse, flash D88.
"""
if a.revision == 'd88':
 readme="""Meizu21 D88 native APFS desktop boot (boot-only package, same flashing as D58-D87).
Requires the D29 userdata already installed. Update-Boot.ps1 verifies serial and SHA256, writes boot_b, set_active b, reboots.
D87 plus ONE change: boot arg meizu_inline=1 (scheduler pass made by the committing thread). No CPU/GPU frequency change.
WHAT D87 SHOWED: the 3-frame ring ran (inflight-peak 3) and the rate did not move (busiest second swap 107): the hand-off is not
the limit any more. Every frame's GPU job (render, and now the copy too) takes about 10.9 ms from commit to completion although
the GPU needs 3.8 ms; the rest is the chain: L1 pickup 1.4 ms (the scheduler thread is woken and must get a core), sched 4.2 ms,
kstart 2.3 ms, kernel end to GPU start 2.0 ms. A frame needs the whole chain within one 8.3 ms refresh, else it is shown a refresh
later, which gives the rates between 60 and 120 (about 107 on average).
WHAT CHANGED: after a commit the committing thread (the encoding thread, and the hand-off client's thread for the copy) now takes the
scheduler's inbox and submits plain batches itself, as a thread about to wait for a completion already does (Scheduler::submit_before_waiting,
which runs none of the program's code). The scheduler thread is woken only when this thread did not make the pass or left work.
EXPECTED page 2: L1 pickup falls from 1.4 ms towards 0.1 ms and sched from 4.2 ms, commit-to-complete mean from 10.9 ms towards 8 ms;
page 3: busiest second swap above 107. RISK: a deadlock if a commit runs with a lock the pass needs (the screen would freeze); the encoding
thread's own time per frame (THW1) rises by the pass. If it freezes or gets worse, flash D87.
"""
if a.revision == 'd87':
 readme="""Meizu21 D87 native APFS desktop boot (boot-only package, same flashing as D58-D86).
Requires the D29 userdata already installed. Update-Boot.ps1 verifies serial and SHA256, writes boot_b, set_active b, reboots.
D86 plus ONE change: the GPU hand-off is pipelined (3 frames in flight).
WHAT D86 SHOWED: swap busiest second 114 (D85 107). GOPT: offer>done mean 10.8 ms, max 60 ms. The hand-off took one frame at a
time (the copy thread waited for each GPU copy, the client waited for each copy before taking the next), so its speed was about
1 / 10.8 ms = 93 frames per second, which is the ceiling we keep meeting. The 10.8 ms is mostly the Metal-over-Vulkan chain
(scheduler thread, kernel submit, GPU start) that every GPU job pays, not the 3.7 ms copy itself.
WHAT CHANGED: the kernel keeps a ring of 3 offered frames, the client starts the GPU copy of a frame and takes the next one at once
(the swap is completed from the GPU completion handler; the GPU import of each surface is cached by id). A frame retires at the offer
as in D86. If the ring stays full 40 ms or the client is gone, the ring is dropped and the frame is copied on the CPU after the older
ones have finished. EXPECTED: swap busiest second well above 114, GOPT inflight-peak 2-3. Page 3 GOPT row also shows ringfull
(offers that had to wait for a free slot). RISK: a frame is shown late or lost when the GPU is slow (the next frame is a whole one, so it
heals); tearing as in D86. If the picture is wrong, flash D86.
"""
if a.revision == 'd86':
 readme="""Meizu21 D86 native APFS desktop boot (boot-only package, same flashing as D58-D85).
Requires the D29 userdata already installed. Update-Boot.ps1 verifies serial and SHA256, writes boot_b, set_active b, reboots.
D85 plus ONE change: a frame offered to the GPU is retired at the offer, not after the GPU copy.
WHAT D85 SHOWED: the GPU hand-off works: offers=2121 done=2121 fail=0, commit-to-complete fell from 10.7 to 7.3 ms and
the GPU span from 6.3 to 3.6 ms. The swap rate stayed at 107 per second (busiest). Reason: the CPU copy retired a frame when
its copy STARTED (fEarly); the GPU path retired it only after the offer, the GPU blit and the completion, i.e. later than before,
so the drawable came back later. Now it retires at the offer (surfaces stay referenced until the GPU copy is over; a failed offer
falls back to the CPU copy, which then keeps the early retire). EXPECTED: swap busiest second above 107, waitSwap blocked falls.
Page 3 GOPT row: mean/max time from the offer to the GPU completion. If the picture flickers or shows torn frames, flash D85.
"""
if a.revision == 'd85':
 readme="""Meizu21 D85 native APFS desktop boot (boot-only package, same flashing as D58-D84).
Requires the D29 userdata already installed. Update-Boot.ps1 verifies serial and SHA256, writes boot_b, set_active b, reboots.
D84 plus: GPU hand-off eligibility fix and a reject-reason row.
WHAT D84 SHOWED: GOP waits=155 tmo=154 (the client runs and waits) but offers=0: the display driver never offered a frame.
Likely the surface pitch (the compositor's surfaces are 64-byte aligned, 4352 bytes, not 4320): the check demanded equal pitch.
The presenter copes with a different pitch, so that check is relaxed. Page 3 GOPR row says why a frame was not offered:
mask = not a single layer, surf = no surface, fmt = size/pitch/format (w/bpr and off/bpe/ew/eh show the first such surface),
rect = not full screen at 0,0. offers rising and done rising = the GPU copies frames.
If the picture is wrong or black, flash D80.
"""
if a.revision == 'd84':
 readme="""Meizu21 D84 native APFS desktop boot (boot-only package, same flashing as D58-D83).
Requires the D29 userdata already installed. Update-Boot.ps1 verifies serial and SHA256, writes boot_b, set_active b, reboots.
D83 without m21eq=1, and the hand-off client fixed.
WHAT D83 SHOWED: GOP offers=0 waits=0: the GPU hand-off never ran (the plugin read the boot arguments into a 512 byte
buffer, the command line is longer, so fb-gpu=1 was never seen). The flicker and the unchanged rate came from m21eq=1
alone (commit-to-complete rose from 11 to 14 ms, waitSwap blocked fell from 40 to 12 percent and the rate stayed 98-103).
So m21eq is removed. The client buffer is now 1100 bytes: GOP row waits>0 means the client runs; offers/done show the GPU copy.
If the picture is wrong or black, flash D80.
"""
if a.revision == 'd83':
 readme="""Meizu21 D83 native APFS desktop boot (boot-only package, same flashing as D58-D82).
Requires the D29 userdata already installed. Update-Boot.ps1 verifies serial and
SHA256, writes boot_b, set_active b, reboots. Original AVB footer kept.
D82 (m21eq=1) plus the GPU hand-off of the display frames (boot arg fb-gpu=1), taken from how UniXNU's
GopFramebuffer + AdrenoMetal fix the frame rate. No CPU frequency change.

WHAT IT DOES
Until now every frame was copied from the compositor's surface to the panel memory by a CPU core of the
display driver. With fb-gpu=1 the driver instead OFFERS a full-screen frame to a thread in backboardd (the
plugin), which maps the surface pages and lets the GPU blit them into the scanout and completes the frame
(kernel: MeizuGopHandoff.inc, plugin: GpuScanoutClient.h). A refused offer, a GPU failure or a 60 ms
timeout falls back to the old CPU copy of the same frame, so the picture cannot stay wrong.
NOT VERIFIED ON THE PHONE. The scanout is device memory; the GPU write path to it is untested here.
READ (page 3, GOP row): offers = frames offered, done = completed by the GPU, fail/aband = failed,
waits/tmo = client waits and timeouts, frames = frames the display driver took from the GPU,
late = offers the client still held at the timeout. frames rising with the picture correct = it works;
the FPS rows (busiest second) show whether the rate moves. offers=0: the client never started (plugin
or sandbox); offers>0, done=0: the GPU copy fails. If the picture is wrong or black, flash D82.
"""
if a.revision == 'd82':
 readme="""Meizu21 D82 native APFS desktop boot (boot-only package, same flashing as D58-D81).
Requires the D29 userdata already installed. Update-Boot.ps1 verifies serial and
SHA256, writes boot_b, set_active b, reboots. Original AVB footer kept.
D80 plus boot arg m21eq=1 (ONE change). No CPU frequency change.

WHY (from the D80 numbers and the code, no guess about CPU)
Per frame: commit to GPU start about 3.3 ms, GPU 6.0 ms, GPU end to the completion callback 1.2 ms, so
about 11 ms from commit to completion. The compositor presents the drawable in the completion handler
(NBCommandBuffer presentDrawable) and waits in waitSwap for the swap to retire; waitSwap blocked in 1455 of
3587 calls (40%). A swap retires when its panel copy STARTS, and a copy starts only after the previous copy
ended (one copy thread, one push of 6.0 ms per frame) and at the start of a push (up to 2.1 ms gap). With
two drawables a drawable is free again only after that retire, so the drawable cycle is (11 ms + present
+ the wait for the copy slot) / 2, about 9 ms: the roughly 100 frames per second we see, with one frame
in flight most of the time.
WHAT m21eq=1 DOES
waitSwap treats a swap as complete as soon as it is QUEUED (the surfaces stay referenced until the copy
is over, as before, and the queue still holds back a producer that is more than the queue depth ahead),
so the drawable is released about one copy slot earlier. EXPECTED: swap and present rows of page 3 (busiest
second 101 now) rise toward 120, waitSwap blocked falls. RISK: the producer may reuse the drawable before
its copy started: occasional tearing or a partly new frame on the panel (VER bad would rise). If the
picture shows it, flash D80.
"""
if a.revision == 'd81':
 readme="""Meizu21 D81 native APFS desktop boot (boot-only package, same flashing as D58-D80).
Requires the D29 userdata already installed. Update-Boot.ps1 verifies serial and
SHA256, writes boot_b, set_active b, reboots. Original AVB footer kept.
D81F  boot arg m21cf=90 : CPU frame floor 90% (frame rate test)
D81R  boot arg m21ar=2  : DPU auto-refresh every second TE (display test)
Both are D80 (telemetry rows, DSC diagnostics m21dd=1, encoding thread, triple buffer trial) plus ONE change.

WHAT D80 SHOWED (phone)
FRAME RATE. The per frame chain is CPU bound: encoding thread 5.6 ms busy per frame (526 calls) with
2.1 ms drain wait of the compositor, commit-to-kernel 6.3 ms (L1: pickup 1.08, runtime commit 0.11,
scheduler thread 3.66 ms for 3.1 ms of CPU = 85% busy, kernel start 1.42), GPU 6.2 ms, commit-to-complete
11.0 ms. Frame period about equals the latency (one frame in flight): 1/11 ms = 91 fps. The CPU domains
sit at 1.1-1.9 GHz while animating. The compositor thread itself fell from 22-31 s to 7.3 s of CPU.
D81F: if the legs are CPU bound, a higher frequency floor while frames are drawn shortens them.
LOOK AT page 2: L1 sched and kstart, ENC per commit busy, G commit-to-complete (11.0 ms), page 3 FPS
rows (busiest second 101 presents / 102 swaps). Costs heat while animating; idle is unchanged.
DISPLAY. The DSC encoder 0 rate control tables (all of them) are identical to the panel's PPS: the
mismatch theory is wrong. Encoder 1 is unused. Encoder 0 raised bits 4 and 5 together in 30 of 1987 frames
(DSCB0 row), the normal slice/frame done bits 7 and 8 in every frame. DSI FIFO flags 0, DPU underrun 0.
D81R halves the push rate (auto-refresh frame count 2): if the streaks go away or the DSCB0 counts fall,
the fault depends on the load of the push (DDR reads, encoder, link); if nothing changes it does not.
Never run on the phone; the register is the one the firmware programs (0x80000001 -> 0x80000002).
"""
if a.revision == 'd80':
 readme="""Meizu21 D80 native APFS desktop boot (boot-only package, same flashing as D58-D79).
Requires the D29 userdata already installed. Update-Boot.ps1 verifies serial and
SHA256, writes boot_b, set_active b, reboots. Original AVB footer kept.

WHAT D79 SHOWED (phone)
DSC encoder 0 is configured like the panel's PPS: picture 1080x2340, slice 540x117, chunk 540, initial
transmit delay 512, decode delay 526, rc model size 8192, scale 32. DSC encoder 1 is NOT configured (all
zero): the firmware drives both slices through encoder 0 (the stock Android device tree has 2 encoders).
Encoder 0 reports interrupt status 0x180 in EVERY frame (probably the normal slice/frame done flags) and
the OR of all seen bits is 0x1b0, so bits 4 and 5 were seen at least once. The DSI timeout status word
0x4ea60 comes back in every frame even after it is written back (probably not write-to-clear).
The panel's PPS (from the stock device tree on-command) carries the rate control tables: rc_buf_thresh
0e 1c 2a 38 46 54 62 69 70 77 79 7b 7d 7e, range min_qp/max_qp/bpg_offset standard 8 bpc 8 bpp values,
flatness 3..12, edge factor 6, quant incr limits 11/11, tgt offsets 3/3, first line bpg 12, nfl 212, slice
bpg 223, initial offset 6144, final offset 4336, scale interval 2916 / 7. A DSC decoder must reproduce
the encoder's rate control exactly, so a table that differs between the encoder registers and the PPS
corrupts only complex content (edges, text) and leaves flat colour clean: the look of the strips.

WHAT D80 DOES (boot arg m21dd=1; read only)
Adds the encoder 0 rate control registers to page 3 (rows DSCR: offsets, scale, flatness, thresholds,
min/max qp, bpg offsets) and counts, per interrupt bit, the frames where encoder 0 and 1 raised it (rows
DSCB0 and DSCB1: which bit comes only occasionally is the error). Then the registers can be compared with
the PPS above offline and the encoder reprogrammed if they differ.
ALSO IN D80 (plugin telemetry, no behaviour change; page 2/3)
- page 3: THW1-3 = CPU per committed frame of the busiest threads over the last report window (the compositor
  thread's CPU per frame), THR1 = lifetime CPU; they no longer need a sampler build.
- page 2: L1 (from commit(): pickup / rtcommit / sched / kstart), L2 (kernel end > GPU start, GPU end >
  callback), L3 (GPU gap to the previous job, idle and queued share), ENC rows (per commit too).
- page 2 K: "reassert walked N pages = M per submit" (pages the write-combine re-assertion walks per submit).
- the plugin streams 44 rows (was 40); rarely read rows moved to the end.
Otherwise D79 (D76 settings, sysmem).
"""
if a.revision == 'd79':
 readme="""Meizu21 D79 native APFS desktop boot (boot-only package, same flashing as D58-D78).
Requires the D29 userdata already installed. Update-Boot.ps1 verifies serial and
SHA256, writes boot_b, set_active b, reboots. Original AVB footer kept.

WHAT D78B SHOWED (phone, GMEM + display diagnostics)
1) GMEM (TU_DEBUG=gmem,nocb) changed nothing: GPU timestamp-span 6.6 ms (6.2-6.5 before), commit-to-complete
   11.7 ms (10.5-11.4), K submit reassert-wc doubled; 98 presents / 112 swaps. So D79 is back on the sysmem
   default. The frame rate is not limited by render target memory.
2) The picture shows streaks that start at sharp edges (icon and text edges) and trail along the line
   (colours of the icon run on): the look of a DSC bitstream that lost sync, not of memory corruption (memory
   verified equal, DPU underrun 0, DSI FIFO flags 0). Flat colour bars are clean, detailed content is not,
   and only once iOS draws it.
3) DSI timeout status read 0x4ea60 in every frame (sticky); the DSC register read of D78B used the wrong
   layout (DSC 1.2 hardware has the encoders at +0x100/+0x200 of the block).

WHAT D79 DOES (boot arg m21dd=1; compiled only; never run on the phone)
Reads the right DSC encoder registers of the block at 0xae81000 every frame and keeps the encoder interrupt
status (rate-control buffer overflow / underflow would truncate the bitstream on complex content): rows
DSCC (common/control), DSC0 and DSC1 (int count, or of all bits, general/slice/output status, and the
configuration: main, picture size, slice size, misc, hrd delays, rc model size, rc config, scale). The DSI
status words are cleared after the read (as the Linux DSI driver does), so "dsi to-count" says whether the
timeout comes back. Expected values for this panel (stock device tree): 2 encoders, 8 bpp, 8 bpc, slice
540x117, picture 1080x2340, DSC 1.1.
Otherwise D76 (encoding thread, triple buffer trial, GPU ceiling 12).
"""
if a.revision == 'd78':
 readme="""Meizu21 D78 native APFS desktop boot (boot-only package, same flashing as D58-D77).
Requires the D29 userdata already installed. Update-Boot.ps1 verifies serial and
SHA256, writes boot_b, set_active b, reboots. Original AVB footer kept.

WHY D78: the D77G test was void. Its page 2 said "TU mode=sysmem flags=sysmem,nocb": the plugin that
went into D77G was the old one (the freshly linked NativeAdrenoMetal was never copied into
NativeAdrenoMetal.bundle, so prepare-desktop-volume.py packed the D75 binary). The build now copies the
binary into the bundle and refuses to continue if the two differ.

Two packages, both with the D76 settings (encoding thread, triple buffer trial):
D78G  boot arg meizu_tu=gmem : Turnip renders every pass in tile memory (TU_DEBUG=gmem,nocb)
D78A  boot arg meizu_tu=auto : Turnip chooses the render mode per pass (TU_DEBUG=nocb)
D78B = D78G + m21dd=1 and D78C = D78A + m21dd=1 (m21dd=1 reads the DSI controller and DSC encoder registers
every frame, never run on the phone: a read of a gated block could hang the first frame, then flash D76).
D78B/D78C need 8 more command-line characters, so the kernel's meizu21_fb_nolock default is now 1 and
the argument is no longer in the command line (same behaviour, 587 characters instead of 607).
LOOK AT page 2: the row "TU mode ... flags=" MUST show gmem,nocb (D78G) or nocb (D78A); if it still
says sysmem,nocb the option did not take. Then GPU timestamp-span (6.2-6.5 ms in D76/D77), G
commit-to-complete (10.5-11.4 ms), and the FPS rows on page 3. RISK: our own GMEM trial D26 was slower
and upstream needed colour-order fixes; if the desktop has wrong colours, corruption or is slower,
flash D76.
"""
if a.revision == 'd77':
 readme="""Meizu21 D77 native APFS desktop boot (boot-only package, same flashing as D58-D76).
Requires the D29 userdata already installed. Update-Boot.ps1 verifies serial and
SHA256, writes boot_b, set_active b, reboots. Original AVB footer kept.
Two packages from one build, both with the D76 settings (encoding thread, triple buffer trial):
D77G  boot arg meizu_tu=gmem : Turnip renders every pass in tile memory (TU_DEBUG=gmem,nocb)
D77D  boot arg m21dd=1       : reads the DSI controller and DSC encoder registers every frame

WHAT D76 SHOWED (phone)
Busiest second 114 swaps / 99 presents, 100 or less sustained. Per frame: commit-to-complete 10.5 ms,
GPU timestamp span 6.2 ms (59% of it), kernel submit 0.94 ms (reassert-wc 0.8 ms), job scheduled wait
2.45 ms. 120 fps needs 8.3 ms per frame, so the 6.2 ms of GPU time, rendered through system memory
(TU mode sysmem,nocb), is the biggest piece. PTR tmo=173: the beam wait of the panel copy timed out
173 times (it was 0 before).

D77G (evidence: upstream AdrenoMetal 20be9f9 moved every pass to tile memory; our GPU span is the
largest part of the frame; a lower DDR traffic is also the main suspect of the display strips).
LOOK AT page 2: "TU mode ... flags=gmem,nocb", GPU timestamp-span (was 6.2 ms), G commit-to-complete
(was 10.5 ms), then the FPS rows on page 3. RISK: our own GMEM trial D26 was slower and upstream needed
colour-order fixes; if the desktop is wrong (colours, corruption) or slower, flash D76.

D77D (evidence: DSI command-mode FIFO underflow would displace the rest of a line: the strips; Linux
treats DSI_FIFO_STATUS bit 7 as an error). Page 3 rows DSI (frames err fifo or phy ack to) and DSC0/DSC1.
NEVER RUN ON THE PHONE: the DSI controller (0xae94000) and DSC encoder (0xae81000/0xae82000) registers are
read once per frame; a read of a gated block would hang the screen at the first frame. If D77D does not
reach the desktop, flash D76.
"""
if a.revision == 'd76':
 readme="""Meizu21 D76 native APFS desktop boot (boot-only package, same flashing as D58-D75).
Requires the D29 userdata already installed. Update-Boot.ps1 verifies serial and
SHA256, writes boot_b, set_active b, reboots. Original AVB footer kept.

WHY D76: D75ET hung in the boot text ("NATIVE: incomplete payload"). Its command line was exactly
608 characters, the limit (D75E: 592, D74: 577). The build now refuses a command line over 600.

WHAT CHANGED VS D75E
The D75 graphics plugin with BOTH trial switches on: meizu_encode=1 (encoding thread, proven on the
phone with D75E: API draw/pass/commit/end 21 s -> 0.6 s) and meizu_triple=1 (QuartzCore triple
buffer option; unknown whether iOS 16 honours it on this path, the log says set / not found).
The kernel changed in ONE line: the GPU efficiency ceiling default is now 12 (was 9, and the
command line carried meizu_gpu_dvfs_eff=12 to lift it), which saves 22 characters of command line.
Same behaviour as D73-D75E. If the screen stays black or the desktop crashes, flash D75E or D73.
"""
if a.revision == 'd75':
 readme="""Meizu21 D75 native APFS desktop boot (boot-only package, same flashing as D58-D74).
Requires the D29 userdata already installed. Update-Boot.ps1 verifies serial and
SHA256, writes boot_b, set_active b, reboots. Original AVB footer kept.
Kernel identical to D73/D74. Only the graphics plugin (MeizuGPU volume) changed from D74.
WITHOUT ANY BOOT ARGUMENT D75 BEHAVES LIKE D74 (every new path below is off).

NEW IN D75 (compiled only, never run on the phone; each is a trial switch, default OFF)
1) Encoding thread: boot arg  meizu_encode=1  (backboardd only).
   The runtime half of every encoder call (binding, draws, pass end, encoder making, the command
   buffer commit) runs on one thread of the plugin's own, in call order; the compositor thread only
   records the call. Upstream AdrenoMetal 1353601/b59dbd0 (+241f355 priority) measured the render
   server main thread busy 90% of a home-screen drag, 60% of it in the runtime half.
   LOOK AT page 2/3: compositor THR1 CPU per frame (was 9.6 ms), API draw / pass / commit / end
   (these fall: they time only the recording), G commit-to-complete, FPS rows, and the new row
   ENC calls= batches= busy= drains= drain-wait= (busy = CPU of the encoding thread; drain-wait =
   time the compositor waited for it). The switch off again: boot without the argument.
2) Lowering thread / warm pass (from D74): meizu_flow=1 / 4 / 5. Try meizu_encode=1 and meizu_flow=1
   one at a time first (they offload overlapping work); not both in the first run.
3) Triple buffering: boot arg  meizu_triple=1  (backboardd only). Sets QuartzCore's
   CA_FORCE_TRIPLE_BUFFERED_LATENCY by name (upstream f8fbee7). Unknown whether iOS 16 honours it on
   this display path: the log line "CA_FORCE_TRIPLE_BUFFERED_LATENCY set/not found (option n)" says
   whether the option exists; FPS rows say whether anything changed.
If the screen stays black or the desktop crashes with an argument, flash/boot without it
(or flash D73/D74).
NOT INCLUDED: submit at commit (needs CommandBuffer::commit_and_submit, in runtime 555b13d5 only; it
moves work onto the committing thread, so it would raise compositor CPU), relaxed half arithmetic
and Turnip driver facts (a 665-line patch against runtime 555b13d5; GPU time, not CPU).
"""
if a.revision == 'd74':
 readme="""Meizu21 D74 native APFS desktop boot (boot-only package, same flashing as D58-D73).
Requires the D29 userdata already installed. Update-Boot.ps1 verifies serial and
SHA256, writes boot_b, set_active b, reboots. Original AVB footer kept.
Kernel identical to D73. Only the graphics plugin (MeizuGPU volume) changed.

WHAT CHANGED (compiled only, not run on the phone)
1) Pipeline creation on the asking thread (upstream AdrenoMetal c135133 + runtime patch 0041,
on by default). Turnip compiles inside vkCreate*Pipelines; the runtime used to hand each call to a
thread of its own and wait. Now a thread with at least 2 MiB of stack makes the call itself.
Upstream measured on the render server main thread: 42 creations 755 ms wall (longest 168 ms)
against 17 creations 34 ms (longest 8 ms). LOOK AT: page 2/3 V row (pipeline making time) and
whether first opening of an app/menu hitches less. It does not change steady per-frame CPU.
2) Trial switch, OFF by default: boot arg meizu_flow=<bits>. 1 = the runtime lowers render encoder
calls on its own lowering thread (target: compositor THR1 CPU 9.6 ms per frame), 4 = warm pass over
pipelines of earlier processes, 5 = both. Upstream found no frame rate gain on its device and one boot
with these on stopped at the logo, so it is not on. TO TRY: flash D74, then (after a baseline run)
boot with meizu_flow=1 and compare THR1 CPU per frame, API draw/pass/commit/end and FPS rows.
If the screen stays black at the logo, flash without the argument.
NOT INCLUDED: submission at commit (needs a newer runtime), encode thread priority and triple
buffer (no such code in our plugin), relaxed half arithmetic (runtime patch, GPU time only).
"""
if a.revision == 'd73':
 readme="""Meizu21 D73 native APFS desktop boot (boot-only package, same flashing as D58-D71).
Requires the D29 userdata already installed. Update-Boot.ps1 verifies serial and
SHA256, writes boot_b, set_active b, reboots. Original AVB footer kept.
Identical to D71 except ONE kernel GPU driver change.

WHAT CHANGED
The kernel GPU driver no longer compares the IB cache lines with DRAM (the write-combine
audit) on every eighth submission; it does so only for the first 16 submissions and only
with boot arg gpu-audit=1 (same as upstream Adreno740 c4dcd53). The audit cost about 2 ms
under the publish lock (one frame in eight waited; K submit max spikes up to 20 ms).
The write-combine re-assertion, which is the correction, still runs at every submission.
EVIDENCE: the audit found no dirty line in 133798 audited submissions on this phone
(int-141) and in every upstream run (i566, run67, run68); its cost of 2 ms each is measured.
WHAT TO LOOK AT: page 2 K submit max (was up to 20 ms) and WC audits (now at most 16).
Smoothness is NOT expected to change much: the compositor thread (9.6 ms CPU per frame) is
not touched by this package.
"""
if a.revision == 'd71':
 readme="""Meizu21 D71 native APFS desktop boot (boot-only package, same flashing as D58-D70).
Requires the D29 userdata already installed. Update-Boot.ps1 verifies serial and
SHA256, writes boot_b, set_active b, reboots. Original AVB footer kept.
USB serial port and DSI/DSC reads stay off (boot args meizu21_usb, meizu21_dispdiag).

WHAT D70 SHOWED
Haptic variant 4 (two 10-sample half cycles, very short and sharp) is the one that
feels right: now the fixed default (meizu21_haptic_fx=0..4 still pins another one).
FPS: presents peaked at 62 per second while swaps reached 94: the producer (iOS) is
held back by the panel copy. A frame was retired only after its copy ended, about
6 ms of beam-chasing plus up to 2 ms waiting for the next push, so the next frame was
rendered after that and missed the next push, which gives a 60 per second cadence.
GPU timestamp span fell from 7.7 to 4.5 ms with the lifted clock ceiling.

WHAT CHANGED (compiled only, not verified on the phone)
A frame is now retired (the producer is told it is complete) when its copy to the panel
starts, not when it ends; its surfaces stay referenced until the copy is over. The next
frame renders while the previous one is still being copied behind the scan, so the
cadence can reach the push rate (120 per second). Risk: if the producer reuses the
buffer too early the picture can tear or flicker; boot arg meizu21_fb_early=0 restores
the old behaviour.
"""
if a.revision == 'd70':
 readme="""Meizu21 D70 native APFS desktop boot (boot-only package, same flashing as D58-D69).
Requires the D29 userdata already installed. Update-Boot.ps1 verifies serial and
SHA256, writes boot_b, set_active b, reboots. Original AVB footer kept.
USB serial port and DSI/DSC reads stay off (boot args meizu21_usb, meizu21_dispdiag).

WHAT D69 SHOWED
Keyboard haptic still not crisp. Swaps per second reached 91 (so iOS is not capped at
60), waits=4165 blocked=1696. The 8-sample-wide synthesized pulse was probably too short
for the motor (about 175 Hz resonance, if the stream runs at 8 kHz).

WHAT CHANGED (compiled only, not verified on the phone)
1) Haptic test mode (default): the tap effect changes every 8 taps through 5 variants,
shown on the page 3 HAP row as fx=9/<variant> (taps a-b): 0 = stock thud, 1 = one resonant
cycle, 2 = shorter/higher, 3 = one and a half cycles, 4 = very short and sharp. Type
8 characters per variant, note which feels best, tell the assistant its number.
Boot arg meizu21_haptic_fx=0..4 pins one variant.
2) FPS rows: busiest second and last active second for presents and swaps (so they can
be read after the animation), waits, blocked, queue full.
"""
if a.revision == 'd69':
 readme="""Meizu21 D69 native APFS desktop boot (boot-only package, same flashing as D58-D68).
Requires the D29 userdata already installed. Update-Boot.ps1 verifies serial and
SHA256, writes boot_b, set_active b, reboots. Original AVB footer kept.

D68 did not get past the boot text. Its two risky additions are switched off here:
the USB serial port (boot arg meizu21_usb, absent) and the DSI/DSC register reads
(boot arg meizu21_dispdiag, absent). Everything else of D68 is included: synthesized
haptic tap (meizu21_haptic_fx), GPU ceiling lifted (meizu_gpu_dvfs_eff=12), 1 Hz vsync
2 s after screen off. The USB driver logs "MEIZU21 USB: stage n" lines to the kernel log
when it is switched on.
"""
if a.revision == 'd68':
 readme="""Meizu21 D68 native APFS desktop boot (boot-only package, same flashing as D58-D67).
Requires the D29 userdata already installed. Update-Boot.ps1 verifies serial and
SHA256, writes boot_b, set_active b, reboots. Original AVB footer kept.
D68 replaces D67 (never flashed): it is D67 plus the changes below.
THIS IS A USB TEST BUILD (USB serial port, see D67). If the phone does not boot, flash D66.

WHAT D66 SHOWED
Keyboard haptic: the stock tap effect is a 3-cycle resonant thud, "muffled"; at 50% it
was only weaker. FPS about 57 while animating. TOP underrun = 0 in 3157 frames, so the
DPU does not underrun. Screen off: PosterBoard used 11.9 s of CPU in 25 s (the vsync
notifications at 15 Hz kept the lock screen rendering). The panel uses DSC (2 encoders,
8 bit per pixel, slices 540x117): a lossy link that fits the displaced-strip look.

WHAT CHANGED (compiled only, not verified on the phone)
1) Haptics: the keyboard/UI tap is now a short synthesized pulse (push + opposite brake)
at full strength. Boot arg meizu21_haptic_fx=0 stock thud, 1 tick (default), 2 double
tick, 3 soft tick; meizu21_haptic_gain=10..100.
2) FPS: the GPU efficiency ceiling (level 9, 720 MHz) is lifted (meizu_gpu_dvfs_eff=12),
so the governor may use the top levels. More heat; the thermal cap still applies.
3) Screen off: the vsync notifications drop to 1 Hz after 2 s off (was 15 Hz), so
PosterBoard and the other renderers should stop burning CPU. OFFK skips idle threads.
4) Display: new rows DSI (controller FIFO under/overflow, PHY, ack and timeout error
flags, accumulated every frame) and DSC0/DSC1 (first registers of the two DSC encoders)
to look for link or compression faults.
5) USB serial port as in D67.
"""
if a.revision == 'd67':
 readme="""Meizu21 D67 native APFS desktop boot (boot-only package, same flashing as D58-D66).
Requires the D29 userdata already installed. Update-Boot.ps1 verifies serial and
SHA256, writes boot_b, set_active b, reboots. Original AVB footer kept.

THIS IS A USB TEST BUILD. If the phone does not boot or hangs, flash D66.

WHAT CHANGED (compiled only, not verified on the phone)
A USB serial port (CDC-ACM, USB 2.0 high speed) is started 15 s after boot with
the boot argument meizu21_usb=1: a polled driver for the Synopsys DWC3 core that the
bootloader left in device mode. It streams the kernel log and the diagnostic pages
(every 5 s) to the host. Page 3 gets a USBL row: st = init stage (7 = running), err,
ev = events seen, rst = USB resets, conn = connect-done events, spd = speed (0 = high),
setup = control requests answered, cfg = configured, tx = bytes sent / chunks, smmu =
result of the SMMU stream setup for the USB core, cmd = endpoint command failures,
fifo = TX FIFO size registers.
D66 content (FPS box, softer haptic tap, D65 rows) is included.

HOW TO USE
Flash, boot, wait 20 s, connect the USB cable to the PC. Windows 10/11 should show a
new COM port ("USB Serial Device"). Open it at any speed, or run the PowerShell
snippet the assistant gives; the log lines then appear. If no port appears, photograph
page 3 (the USBL row says how far the driver got).
"""
if a.revision == 'd66':
 readme="""Meizu21 D66 native APFS desktop boot (boot-only package, same flashing as D58-D65).
Requires the D29 userdata already installed. Update-Boot.ps1 verifies serial and
SHA256, writes boot_b, set_active b, reboots. Original AVB footer kept.

WHAT CHANGED (compiled only, not verified on the phone)
1) FPS overlay: a green "FPS n" box in the top-left corner of the iOS screen =
frames presented per second, refreshed every second (0 when the screen is static).
Boot arg meizu21_fps=0 turns it off.
2) Haptics: the tap (keyboard clicks, UI feedback) is scaled to 50% strength (boot
arg meizu21_haptic_gain=10..100); the long ringer vibration is unchanged. Latency:
the motor thread wakes at once instead of polling every 15 ms, and the preload
before the motor starts is 256 bytes instead of 640 (bit-banged bus).
3) D65: real DPU interrupt block in TOP, OFFK row (kernel threads busy while the
screen is off), FPS row. D64 and older rows are included.
"""
if a.revision == 'd65':
 readme="""Meizu21 D65 native APFS desktop boot (boot-only package, same flashing as D58-D64).
Requires the D29 userdata already installed. Update-Boot.ps1 verifies serial and
SHA256, writes boot_b, set_active b, reboots. Original AVB footer kept.

WHAT D64 SHOWED
Screen off for 50 s: core 2 was 85% busy (OFFC 1 1 85 5 1 0 0 0), but no process
used more than 422 ms of CPU: the busy core is a kernel thread. TOP enable stayed 0
and underrun 0: the interrupt block read was the MDSS top (0xae00000), the DPU
registers start at 0xae01000. USB: power domain and clock on, DWC3 id=33313130,
gctl=0x102000 (device mode), dctl run/stop off: the bootloader left a device-mode
controller that is stopped, so a USB log gadget is feasible.

WHAT CHANGED (compiled only, not verified on the phone)
1) TOP reads the real DPU interrupt block (0xae01000 +0x10 enable, +0x14 status).
2) OFFK row: the three kernel threads (name#id) with the most CPU time during the
last screen-off, to find the thread that spins on core 2.
3) FPS row: frames presented per second (valid while the page is redrawn).
HOW TO READ
Screen off 1-2 minutes, wake, page 3: OFFK names the spinning kernel thread. With
the streaks visible: TOP underrun count.
"""
if a.revision == 'd64':
 readme="""Meizu21 D64 native APFS desktop boot (boot-only package, same flashing as D58-D63).
Requires the D29 userdata already installed. Update-Boot.ps1 verifies serial and
SHA256, writes boot_b, set_active b, reboots. Original AVB footer kept.

WHAT D63 SHOWED
Battery fine this boot (raw 79.50, voltage 4227 mV = 82.7 on the rough curve; the
charge/full counters read 0 and are unavailable). VER chk=114587 bad=0 again: the
panel memory always equals the source. TOP underrun=0 but its interrupt enable was
0, so the bit was probably masked. Screen-off busy was 2.12 cores for 26 s.

WHAT CHANGED (compiled only, not verified on the phone)
1) Page 3 is much shorter: Wi-Fi, gamma, selector, matrix, DPU, TE, TEAR, VFY, SELS,
GATE, LAT, PROF, PC rows and the coherence/prep rows are gone; 4 THR rows remain.
2) TOP: the DPU top interrupt enable now includes bit 26 (INTF1 underrun) so the
status can latch; read it after the streaks show.
3) OFFC row: busy percent of each of the 8 cores during the last screen-off, and the
three processes that used the most CPU time during it (name=ms).
4) Battery: when the charge/full counters are unavailable, a capacity more than 45
points away from the voltage curve is replaced by the curve value (pick=C).
5) USB stage 0 row (reads only): GCC power domain and master clock of the USB
controller, and the DWC3 id/control registers when they are powered and clocked.

HOW TO READ
Streaks visible: TOP underrun > 0 means the DPU starves the DSI. Screen off 10-15 min
(not charging): OFFC shows whether one core spins or all are lightly busy, and which
process did it.
"""
if a.revision == 'd63':
 readme="""Meizu21 D63 native APFS desktop boot (boot-only package, same flashing as D58-D62).
Requires the D29 userdata already installed. Update-Boot.ps1 verifies serial and
SHA256, writes boot_b, set_active b, reboots. Original AVB footer kept.

PROBLEM
After a reboot the battery level can be very different (99% on one boot, 10% on
the next). Nothing in the code cross-checked the one capacity number from the PMIC.

WHAT CHANGED (compiled only, not verified on the phone)
Battery capacity is now compared with two other values: charge/full counters and
a rough voltage curve. If the capacity disagrees by more than 20 points with the
charge/full ratio, the value nearer the voltage curve is used. The first reading of
a boot needs two agreeing samples; a later step of more than 15 points is held
until it repeats three times. New page 3 row BATC: raw = capacity from the PMIC,
chg/full = ratio of the charge counters, volt = battery voltage, est = voltage
curve estimate, pick = A (raw used) / B (ratio used) / a (disagree, raw kept),
hold = held steps, ok = agreeing samples, wait = 1 while still waiting. The D62 TOP
row and the D61 OFF/VER rows are included. Page 3 shows 4 PC rows instead of 6.

HOW TO READ
When the level is wrong again, photograph page 3 (hold both volume keys, VOL+ to
page 3): the BAT and BATC rows show which of the three numbers was wrong.
"""
if a.revision == 'd62':
 readme="""Meizu21 D62 native APFS desktop boot (boot-only package, same flashing as D58-D61).
Requires the D29 userdata already installed. Update-Boot.ps1 verifies serial and
SHA256, writes boot_b, set_active b, reboots. Original AVB footer kept.

WHAT D61 SHOWED
VER chk=55575 bad=0: the panel memory always equals the source, so the strips are
not wrong writes. The INT row read the INTF block, whose bit 0x800 is not an
underrun (the DPU catalog puts INTF1 underrun in the top-level interrupt, bit 26).

WHAT CHANGED (compiled only, not verified on the phone)
Page 3 gets a TOP row: the DPU top-level interrupt status (MDP base 0xae00000,
status +0x14, clear +0x18) is read and cleared after every frame. underrun = frames
with bit 26 (INTF1 DSI underrun), or/last = all bits seen. D61 content is included.

HOW TO READ
underrun > 0: the DPU runs out of data for the DSI (memory bandwidth / fetch).
underrun = 0 with the strips present: the fault is in the DSI link or the panel.
"""
if a.revision == 'd61':
 readme="""Meizu21 D61 native APFS desktop boot (boot-only package, same flashing as D58-D60).
Requires the D29 userdata already installed. Update-Boot.ps1 verifies serial and
SHA256, writes boot_b, set_active b, reboots. Original AVB footer kept.

PROBLEM
After the screen goes off and the phone is left alone it gets warm and drains the
battery. Until now "screen off" only set the backlight to 0: the DPU kept pushing
the 10 MB frame to the panel every 8.3 ms, the 120 Hz vsync timer kept waking the
CPU and the CPU governor kept its normal 20 ms polling and frequencies.

WHAT CHANGED (compiled only, not verified on the phone)
While the screen is off: (1) after 0.4 s the DPU auto-refresh is stopped (the
panel keeps its own memory; it is restored before the backlight comes on again);
(2) the vsync timer runs at 15 Hz instead of 120 Hz; (3) every CPU domain is held
at its lowest frequency and the governor polls every 100 ms. Page 3 OFF row:
n = screen-off count, last/tot = last and total off seconds, busy = average
number of busy cores during the last off period, ticks = vsync ticks while off,
ar-stop = auto-refresh now stopped / times stopped, bat = battery percent*100 at
off start > at the next on. The BEAM/BEAMP rows were dropped to make room.
D60 content (VER/INT rows) is included.

HOW TO READ
Turn the screen off with the power key, leave the phone 10-15 minutes (alone, not
charging), touch the phone: is it warm? Then open page 3 (hold both volume keys):
OFF row. busy near 0.0x cores and battery change small: the idle phone is quiet.
busy above about 0.3 cores: something in iOS keeps running while off (tell me the
numbers). If the screen does not come back, or comes back black, tell me
(auto-refresh restore) and reflash D60.
"""
if a.revision == 'd60':
 readme="""Meizu21 D60 native APFS desktop boot (boot-only package, same flashing as D58/D59).
Requires the D29 userdata already installed. Update-Boot.ps1 verifies serial and
SHA256, writes boot_b, set_active b, reboots. Original AVB footer kept.

WHAT D59 SHOWED
STALE sampled=70518 stale=0: the CPU does not read stale cache lines of the
rendered surface. The user's screenshots of the desktop look correct. So the
rendered pixels are right; the broken strips appear after that: either the
panel memory differs from what we meant to write (the changed-rows shadow copy
or a lost write), or the DPU / DSI path to the panel corrupts or underruns.

WHAT CHANGED (compiled only, not verified on the phone)
1) Every 8th chunk, a quarter of the rows (also the rows the changed-rows logic
skipped) are read back from the panel memory and compared with the source. A
mismatch is counted and rewritten (healed). Page 3 VER row: chk = rows checked,
bad = rows that did not match, row = first bad row.
2) After every frame the DPU interface interrupt status (underrun etc.) and the
tear status are read, accumulated and cleared. Page 3 INT row: n = frames with
any bit set, or = all bits seen, first = first value, tear, en = enable mask.
3) The D59 cache invalidation is off again (it did not matter).

HOW TO READ
Use the phone a minute (open folders, swipe) and photograph the desktop if
strips appear and page 3. bad > 0: the panel memory was wrong and is now healed
(strips should be gone or shorter). bad = 0 and INT n > 0: the DPU/DSI link
reports underruns. bad = 0 and INT n = 0: the memory is right and the link
reports nothing; then the fault is in the panel/DSI setup.
"""
if a.revision == 'd59':
 readme="""Meizu21 D59 native APFS desktop boot (boot-only package, same flashing as D58).
Requires the D29 userdata already installed. Update-Boot.ps1 verifies serial and
SHA256, writes boot_b, set_active b, reboots. Original AVB footer kept.

WHAT D58 SHOWED
Vibration works in iOS (plug=1 reqs=2 plays=8 fail=0). The desktop still shows
short horizontal strips of displaced or smeared content (seen on a static open
folder), while the panel copy verifies exact (panel-bad=0). So the pixels given
to the panel are already wrong: either the CPU reads stale cache lines of the
GPU-written surface, or the GPU output itself is wrong.

WHAT CHANGED (compiled only, not verified on the phone)
Before every row is read for the panel copy, its cache lines are cleaned and
invalidated (boot arg meizu21_fb_inval=0 turns this off). Rows with y mod 16 = 8
are the probe: they are read once cached, their lines invalidated, read again,
and compared. Page 3 gets a STALE row: inval flag, sampled rows, stale rows
(cached read differed from memory), rows invalidated.

HOW TO READ
Use the phone a minute, open the folder or swipe pages. Strips gone: stale
cache was the cause. stale=0 and strips remain: the GPU output itself is wrong
(rendering side). Photograph the desktop and pages 3 and 2.
"""
if a.revision == 'd58':
 readme="""Meizu21 D58 native APFS desktop boot, paired with the D29 system root.
Boot-only package. Requires the D29 userdata that is already installed; do not
rewrite userdata. Update-Boot.ps1 verifies the serial, SHA256 and current slot
b, writes boot_b, resets B-slot metadata with set_active b and reboots. The
full 96 MiB image keeps the original embedded AVB metadata/footer. No other
partition, erase, format or slot change.

WHAT D57 SHOWED (phone, user)
Page 4: the green bars (start inside a push, trail the controller) stay clean, the white ones (plain writes) still tear: the
synchronisation is the cure and it works (PTR ok=1, 54953 chunks, 33079 waits, 0 late, 0 timeouts). Vibration from the earlier test
works; one long vibration at boot timed out (HAP err=800).

WHAT CHANGED (compiled only; not run in an emulator, not yet verified on the phone)
1. Vibration for iOS: Darwin plays its haptics (keyboard and system feedback, CoreHaptics, the ringer vibration) as a waveform on an
   audio device called "Actuator". New audio plug-in MeizuAudio.driver (adapted from HakiOS's audio plug-in, MIT) provides it and passes
   each waveform to the kernel through the new sysctl kern.meizu_haptic: a tap for a short waveform, the long vibration for one that goes
   on for more than 90 ms, stop when it ends. The plug-in is delivered as a new read-only union volume at /System/Library/Audio/Plug-Ins/HAL
   in the boot image's bootstrap (no userdata change), and the device tree gets product/haptics (closed-loop = 1) so that Darwin uses
   the Actuator at all. The speaker and microphone devices of the plug-in only exist for the audio server's routing: they play to nowhere
   and record silence (no sound yet).
2. Page 3 HAP row: plug=1 means the plug-in loaded in the audio server and said so; reqs = requests received (taps, long vibrations, stops,
   the hello); plays/fail = effects played by the motor; dbg = where a failed play stopped (fifo position and last irq status).
3. The boot vibration is now one short click (was one second); the long effect is played only on request. A play that does not finish
   is stopped after 2.5 s.
Everything else as D57 (synchronised panel writes, page keys, brightness).

HOW TO READ
Use the phone: type in a text field (Settings > search), long-press an icon, pull Control Center. Do you feel feedback? Open page 3 and photograph
the HAP row (plug=, reqs=, plays=). If plug=0 the audio server did not load the plug-in (tell me, I will need the mount message); if plug=1 and
reqs does not grow while you use the phone, Darwin is not sending haptics to the Actuator.
"""
if a.revision == 'd57':
 readme="""Meizu21 D57 native APFS desktop boot, paired with the D29 system root.
Boot-only package. Requires the D29 userdata that is already installed; do not
rewrite userdata. Update-Boot.ps1 verifies the serial, SHA256 and current slot
b, writes boot_b, resets B-slot metadata with set_active b and reboots. The
full 96 MiB image keeps the original embedded AVB metadata/footer. No other
partition, erase, format or slot change.

WHAT D56 SHOWED (phone, user)
Vibration works. Two different kinds of fault: (1) in the test bars everything is clean at first and breaks up after a while;
(2) the iOS desktop shows thin horizontal streaks with displaced pieces. Reading it: the test loop runs at 8.333 ms and the
display controller pushes a frame every 8.318 ms, so the write point slowly slides through the controller's read window: clean
while it sits in the gap, broken when it overlaps. The earlier pointer synchronisation had a hole: it let a frame start in the gap
after a push, then the next push began while the frame was still being written (mixed frames or a split row). The desktop streaks
are the same race on a smaller scale (a few rows crossing the push).

WHAT CHANGED (compiled only; not run in an emulator, not yet verified on the phone)
1. The pointer synchronisation is on by default (boot argument meizu21_fb_ptr=0 turns it off) with a new start rule: a frame's writes
   begin only while the controller is pushing, never in the gap, and then trail the controller's write counter. The push in progress
   shows the old frame whole, the next push the new frame whole. A present can wait up to one frame period for the next push, so the
   frame rate may drop a little; PTR row on page 3 shows waits, late frames and timeouts.
2. Page 4: 6 s white plain writes, 6 s green bars with the same rule (the tear-check threshold sweep of D56 is gone).
Everything else as D56 (vibration, page keys, brightness).

HOW TO READ
Page 4 for 30 s: do the green bars stay clean? Then use the desktop (scroll, open folders): are the streaks gone or fewer? Photograph page 3
(PTR row) and tell me how the smoothness feels compared with D56.
"""
if a.revision == 'd56':
 readme="""Meizu21 D56 native APFS desktop boot, paired with the D29 system root.
Boot-only package. Requires the D29 userdata that is already installed; do not
rewrite userdata. Update-Boot.ps1 verifies the serial, SHA256 and current slot
b, writes boot_b, resets B-slot metadata with set_active b and reboots. The
full 96 MiB image keeps the original embedded AVB metadata/footer. No other
partition, erase, format or slot change.

WHAT D55 SHOWED (phone)
The test bars break up in both the plain and the pointer-synchronised phase, like tearing with vsync off. The desktop's
"low bitrate" look is a different problem (rendering). The tearing therefore comes after the scanout memory: the display
controller pushes the frame to the panel while the panel is scanning its own memory.

WHAT CHANGED (compiled only; not run in an emulator, not yet verified on the phone)
1. Vibration (new): driver for the ICS RT6010 haptic chip (I2C address 0x5f; this phone's device tree: SDA GPIO56,
   SCL GPIO57, reset/enable GPIO6). The I2C bus is driven by software on the pins, like the touch controller. The
   register sequence follows the stock Android module's init and its real-time-playback stream; the chip configuration and
   the two waveform files come from this phone's own firmware (not part of any public source). On a good start the phone buzzes
   once for about a second after the logo (boot argument meizu21_haptic=1), and every volume-key page turn and every open/close of the
   diagnostic pages gives a short click. Page 3 has a new HAP row: st=3 means the chip answered and was set up (st=90 pins,
   st=91 chip init failed, err = code, id = chip id read back, nack = I2C errors, plays/fail = effects played/failed).
2. Tearing experiment: diagnostic page 4 now changes the display controller's tear-check sync threshold (the register that
   decides when the controller may push the next lines to the panel) through six values, 6 s each; the label under the text
   shows the set. White bars, plain writes. Leaving the page restores the original value.
Everything else as D55.

HOW TO READ
Boot, wait for the buzz (or none). Hold VOL+ and VOL-, VOL+ to page 3: photograph the HAP row. VOL+ again to page 4 and watch
the bars for 40 s: tell me which SET numbers look clean (no displaced pieces) and which still tear. If the screen blanks or
freezes on a set, say which set number it was.
"""
if a.revision == 'd55':
 readme="""Meizu21 D55 native APFS desktop boot, paired with the D29 system root.
Boot-only package. Requires the D29 userdata that is already installed; do not
rewrite userdata. Update-Boot.ps1 verifies the serial, SHA256 and current slot
b, writes boot_b, resets B-slot metadata with set_active b and reboots. The
full 96 MiB image keeps the original embedded AVB metadata/footer. No other
partition, erase, format or slot change.

WHAT D54 SHOWED (phone)
VOL+/VOL- page turning works. VFY again panel-bad=0 src-changed=0 (rows=9524): what is written to the scanout equals
the source and the scanout memory is mapped write-combined, so stale CPU cache lines are not the cause either. Together with D52
(writing behind the read pointer did not help) this leaves two places for the fault: what the compositor/GPU delivers, or the
display path after the scanout memory (display controller, DSI link, panel). Nothing so far separates the two.

WHAT CHANGED (compiled only; not run in an emulator, not yet verified on the phone)
New diagnostic page 4 "display path test": a vertical bar and a horizontal bar move across the screen, drawn only by the CPU
straight into the scanout memory: no GPU, no compositor, no IOSurface. First 6 s a white bar with plain writes, then 6 s a green
bar where every block of 64 rows is written only after the display controller has read past it (the pointer probe from D52), then
white again, and so on. Page count is 4 now; the page turn closes the test cleanly.
Everything else as D54 (brightness 80%, working page keys).

HOW TO READ
Open the pages (hold VOL+ and VOL-), VOL+ until page 4. Look at the bars for 20 s. Tell me: do the white bars break into displaced
pieces (yes/no), do the green bars (yes/no). If both stay clean while the desktop tears, the fault is in what the compositor/GPU
delivers; if both break, it is the display path; if only white breaks, the writes race with the controller and the pointer
synchronisation is the fix.
"""
if a.revision == 'd54':
 readme="""Meizu21 D54 native APFS desktop boot, paired with the D29 system root.
Boot-only package. Requires the D29 userdata that is already installed; do not
rewrite userdata. Update-Boot.ps1 verifies the serial, SHA256 and current slot
b, writes boot_b, resets B-slot metadata with set_active b and reboots. The
full 96 MiB image keeps the original embedded AVB metadata/footer. No other
partition, erase, format or slot change.

WHAT D53 SHOWED (phone)
1. The VOL+/VOL- page turning did not work because it was never in D53: the source change was lost, only the footer
   text was updated (honest correction). D54 has the real implementation.
2. VFY rows=31180 panel-bad=0 src-changed=0: what is written to the panel memory is exactly the source, and the source
   is not changing while it is copied. So the streaks are not caused by the CPU copy, by pointer racing or by a stale
   cache (the last two were already ruled out in D52). Remaining suspects: the DSI link or panel refresh itself, or
   the compositor delivering partly drawn frames.
3. GPU governor: 264 level changes in 144 s (under 2 per second), level 7, thermal ok.

WHAT CHANGED (compiled only; not run in an emulator, not yet verified on the phone)
1. Diagnostic pages: hold VOL+ and VOL- together for about one second to open (page 1) and again to close. While open,
   a short press of VOL+ goes to the next page and VOL- to the previous page (3 pages, cyclic); volume keys are not
   sent to the system while it is open and releasing the two keys after the chord does not turn a page.
2. Maximum brightness is 80% of the previous maximum: panel level 1637 (was 2047). The curve shape is unchanged,
   slider 100% = 1637.
Everything else as D53.

HOW TO READ
Open the pages, check that VOL+/VOL- turn them, say whether the brightness at 100 is acceptable.
"""
if a.revision == 'd53':
 readme="""Meizu21 D53 native APFS desktop boot, paired with the D29 system root.
Boot-only package. Requires the D29 userdata that is already installed; do not
rewrite userdata. Update-Boot.ps1 verifies the serial, SHA256 and current slot
b, writes boot_b, resets B-slot metadata with set_active b and reboots. The
full 96 MiB image keeps the original embedded AVB metadata/footer. No other
partition, erase, format or slot change.

WHAT D52 SHOWED (phone, user: display fault not improved; boot brightness at 50 is too dark; the diagnostic page keys should be nicer)
Writing behind the display controller's read pointer worked as designed (PTR ok=1, 19 frames seen in 160 ms, push
6.2 ms per 8.3 ms panel frame, 64898 chunks of which 23452 waited, no late push, no timeout) and the fault did not go
away: it is not a race between the CPU writing the panel memory and the controller reading it. The remaining suspects
are what is written (the source surfaces still being drawn, or stale cache lines) and the link to the panel.

WHAT CHANGED (compiled only; not run in an emulator, not yet verified on the phone)
1. Brightness curve: 40% linear + 60% quadratic (was pure quadratic). Slider 50% now sets 35% of the panel's normal
   maximum (was 25%), 20% sets 10%, 100% is unchanged (the normal maximum 2047). Boot brightness 50 is clearly brighter.
2. Diagnostic page keys: hold VOL+ and VOL- together for about two seconds to open it (page 1) and again to close it.
   Inside, a short press of VOL+ shows the next page, VOL- the previous one (3 pages, cyclic). The volume keys are not
   sent to the system while it is open. The footer line says so.
3. The pointer racing is off by default now (boot argument meizu21_fb_ptr=1 turns it on); PTR row shows valid/ok.
4. New VFY row: every 128th row is read back from the panel memory (panel-bad) and its source row is read twice
   (src-changed). panel-bad > 0 means the panel memory does not hold what was written; src-changed > 0 means the source
   surface was still being modified while copied (the picture was not finished). Both zero points at the display link.
Everything else as D52.

HOW TO READ
Scroll a lot, open the folder with the blurred background, then hold VOL+ and VOL- for about two seconds, use VOL+/VOL-
to turn the pages, photograph page 3 (VFY row) and page 2. Say how the brightness at 50 looks now.
"""
if a.revision == 'd52':
 readme="""Meizu21 D52 native APFS desktop boot, paired with the D29 system root.
Boot-only package. Requires the D29 userdata that is already installed; do not
rewrite userdata. Update-Boot.ps1 verifies the serial, SHA256 and current slot
b, writes boot_b, resets B-slot metadata with set_active b and reboots. The
full 96 MiB image keeps the original embedded AVB metadata/footer. No other
partition, erase, format or slot change.

WHAT D51 SHOWED (phone, user: tearing hardly better; the screen shows streaks and displaced fragments in horizontal bands during animation)
The changed-rows copy skipped only 28% of the rows (rows written 3.9 million, skipped 1.5 million): scrolling and
the blurred wallpaper change nearly every row, so it cannot help there. The probe explains why: the display
controller pushes the whole frame to the panel on its own at every panel vsync (TE line 120.2 Hz, period 8317 us;
tear check on, auto-refresh every frame), so it is reading the panel memory most of the time and any write to it is
seen half-done.

WHAT CHANGED (compiled only; not run in an emulator, not yet verified on the phone)
The controller's own write pointer (the line count of the push in progress, INTF tear line counter) is read, and
the copy writes a block of rows only after the controller has read past it; the block then belongs to the next
push, which reads it complete. The pointer is calibrated 5 s after the first frame; if it does not count like a
frame counter (10 frames in 160 ms, reaching 90% of the height), nothing changes. If it stops while the driver waits
for it, the driver stops using it. Page 3 PTR row: ok, frames seen, min/max, push time, hold share, rows waited for,
late (a push began while writing), timeouts. Changed-rows copy and everything of D51 and D50 stay.

HOW TO READ
Use the phone about a minute (scroll a lot, open the folder with the blurred background), then hold VOL+ and VOL-
for about two seconds: page 1, again: page 2, again: page 3. Photograph pages 2 and 3 (wait a minute after boot).
Say whether the streaks and displaced fragments are gone or fewer, and whether scrolling is still smooth.
"""
if a.revision == 'd51':
 readme="""Meizu21 D51 native APFS desktop boot, paired with the D29 system root.
Boot-only package. Requires the D29 userdata that is already installed; do not
rewrite userdata. Update-Boot.ps1 verifies the serial, SHA256 and current slot
b, writes boot_b, resets B-slot metadata with set_active b and reboots. The
full 96 MiB image keeps the original embedded AVB metadata/footer. No other
partition, erase, format or slot change.

CONTENT (compiled only; not run in an emulator, not yet verified on the phone)
Everything of D50 (GPU efficiency ceiling at level 9 = 720 MHz with a turbo above it, dwell times
against frequent level changes, brightness ceiling 2047, 12-level range) and, for the tearing:
1. Changed-rows copy: the driver keeps a copy of what it last wrote to the panel memory and
   writes only the rows that changed. Static parts of the screen are no longer rewritten
   every frame, so the display controller has far less time in which it can read a half
   written frame. A full-screen animation still rewrites everything. Boot argument
   meizu21_fb_diff=0 switches it off. Page 3 DIFF row: rows written / rows skipped.
2. What drives the panel (reads only, display controller blocks at their correct addresses
   per Linux dpu_hw_intf.c): the tear-check and auto-refresh words of the DSI interfaces
   (TEAR rows) and the panel's own TE (vsync) line on GPIO86 measured for 120 ms (TE row: edges,
   duty, period). They show whether the controller pushes frames in step with the panel and
   how long the panel frame is; the next step (a push synchronised to the panel) depends on them.
This package does not claim to fix the tearing: part 1 reduces it, part 2 gathers what is
needed to remove it.

HOW TO READ
Use the phone about a minute (scroll a lot), then hold VOL+ and VOL- for about two seconds:
page 1, again: page 2, again: page 3. Photograph pages 2 and 3 (wait a minute after boot for the
display probe). Say whether the tear lines are fewer or less visible than before, and whether
scrolling is as smooth.
"""
if a.revision == 'd50':
 readme="""Meizu21 D50 native APFS desktop boot, paired with the D29 system root.
Boot-only package. Requires the D29 userdata that is already installed; do not
rewrite userdata. Update-Boot.ps1 verifies the serial, SHA256 and current slot
b, writes boot_b, resets B-slot metadata with set_active b and reboots. The
full 96 MiB image keeps the original embedded AVB metadata/footer. No other
partition, erase, format or slot change.

WHAT CHANGED vs D49 (compiled only; not run in an emulator, not yet verified on the phone)
The top GPU levels are not efficient (power per MHz rises steeply), so the governor now keeps
ordinary use at or below level 9 (720 MHz). Levels 10-12 (770, 834, 903 MHz) open only after
the GPU has been 95% busy at level 9 for about 100 ms (sustained heavy load) and close again
once the load stays below 60% for about 160 ms. Boot argument meizu_gpu_dvfs_eff sets the
ordinary ceiling (1..12, default 9). Page 3 GPUF row shows eff=9 turbo=0/1. The dwell times of
D49 and the brightness ceiling 2047 are kept.

HOW TO READ
Use the phone about a minute, then hold VOL+ and VOL- for about two seconds: page 1, again:
page 2, again: page 3. Photograph pages 2 and 3 (GPUF chg and turbo, GPUT seconds per level).
Say whether the animation is still smooth and whether the phone is cooler.
"""
if a.revision == 'd49':
 readme="""Meizu21 D49 native APFS desktop boot, paired with the D29 system root.
Boot-only package. Requires the D29 userdata that is already installed; do not
rewrite userdata. Update-Boot.ps1 verifies the serial, SHA256 and current slot
b, writes boot_b, resets B-slot metadata with set_active b and reboots. The
full 96 MiB image keeps the original embedded AVB metadata/footer. No other
partition, erase, format or slot change.

WHAT D48 SHOWED (phone, user: the GPU changes level far too often)
The governor ran over all 12 levels without a failure, but changed level 1428 times in 256
seconds (5.6 a second): the UI is bursty (a frame, a pause, a frame) and the policy raised
and lowered the clock with every burst.

WHAT CHANGED (compiled only; not run in an emulator, not yet verified on the phone)
Dwell times: after a level change a single step up waits 40 ms and any fall waits 250 ms; the
drop to the lowest level only comes after 400 ms without any GPU work. A jump of three or more
levels, the wake boost after idle and the touch boost are still immediate. Page 3 GPUF row:
chg is the number of changes; with the same use it should be a small fraction of D48's.
Everything else as D48 (brightness ceiling 2047, full 12-level range).

HOW TO READ
Use the phone about a minute, then hold VOL+ and VOL- for about two seconds: page 1, again:
page 2, again: page 3. Photograph pages 2 and 3 (GPUF chg, GPUT seconds per level). Say whether
the animation is still as smooth as D48 and whether the phone is cooler.
"""
if a.revision == 'd48':
 readme="""Meizu21 D48 native APFS desktop boot, paired with the D29 system root.
Boot-only package. Requires the D29 userdata that is already installed; do not
rewrite userdata. Update-Boot.ps1 verifies the serial, SHA256 and current slot
b, writes boot_b, resets B-slot metadata with set_active b and reboots. The
full 96 MiB image keeps the original embedded AVB metadata/footer. No other
partition, erase, format or slot change.

WHAT D47 SHOWED (phone, user: frame rate much better; tearing and colour temperature unchanged; warm; the screen at maximum is much brighter than on Android)
The GPU governor works: 867 level changes in 243 s, no failure, time spent at levels 5..8;
commit-to-complete 9.1 ms, 48 commits a second. The D46 reboot was therefore the display
register probe, not the governor.
The brightness: this phone's panel is a Samsung AMB655CY02. Its device tree says the
normal maximum is 0x07ff (the "HBM off" command sends brightness 0x07ff) and the high
brightness range lies above it (0x0a5f at 60 Hz). The kernel used the full 12-bit range of the
panel's logical level (0x0fff), so the top of the brightness slider drove this panel into its
high-brightness range.

WHAT CHANGED (compiled only; not run in an emulator, not yet verified on the phone)
1. Brightness ceiling 0x0fff (4095) -> 0x07ff (2047), the panel's own normal maximum. The slider's
   top is now the normal maximum, as on Android; the high-brightness range is never used.
2. GPU governor range widened to the full 12 levels (231..903 MHz). Idle now falls to the
   lowest level, which should also help the heat. Levels 1-4 and 9-12 have not been used on
   this phone yet: if the screen freezes or the phone reboots, flash D47 (500..834 MHz).
Everything else as D47.

HOW TO READ
Use the phone about a minute, then hold VOL+ and VOL- for about two seconds: page 1, again:
page 2, again: page 3. Photograph pages 2 and 3 (GPUT shows seconds at each GPU level). Say
whether the brightness at the top of the slider now matches Android, whether the phone is
cooler, and whether anything freezes.
"""
if a.revision == 'd47':
 readme="""Meizu21 D47 native APFS desktop boot, paired with the D29 system root.
Boot-only package. Requires the D29 userdata that is already installed; do not
rewrite userdata. Update-Boot.ps1 verifies the serial, SHA256 and current slot
b, writes boot_b, resets B-slot metadata with set_active b and reboots. The
full 96 MiB image keeps the original embedded AVB metadata/footer. No other
partition, erase, format or slot change.

WHAT D46 DID (phone, user: logo, then black screen, then reboot)
Two things in D45/D46 had never run on the phone. (1) A display probe that reads the
display controller's source-pipe and control-block registers five seconds after the first
frame: a read of a block that is not clocked hangs the bus and the phone reboots, which
matches the timing. (2) The GPU governor: its first votes can jump to levels the GMU has
never been asked for (the boot level 500 MHz and 834 MHz are the only ones seen so far).

WHAT CHANGED (compiled only; not run in an emulator, not yet verified on the phone)
1. The source-pipe/control-block register reads are removed (SSPP/CTL rows are gone).
2. The GPU governor stays, but only between level 5 and level 11 (500..834 MHz) for now;
   boot arguments meizu_gpu_dvfs_min / meizu_gpu_dvfs_max set the range (1..12 is
   231..903 MHz). Page 3 GPUF row shows range=5..11. If this boots and the GPUT row shows
   time at several levels, the range is widened next.
D47B (same, governor off): flash it if D47 also reboots. If D47B boots and D47 does not,
the governor is the cause; if both reboot, it was something else in D45.

HOW TO READ
Use the phone about a minute (swipe a lot), then hold VOL+ and VOL- for about two seconds:
page 1, again: page 2, again: page 3. Photograph pages 2 and 3.
"""
if a.revision == 'd46':
 readme="""Meizu21 D46 native APFS desktop boot, paired with the D29 system root.
Boot-only package. Requires the D29 userdata that is already installed; do not
rewrite userdata. Update-Boot.ps1 verifies the serial, SHA256 and current slot
b, writes boot_b, resets B-slot metadata with set_active b and reboots. The
full 96 MiB image keeps the original embedded AVB metadata/footer. No other
partition, erase, format or slot change.

WHAT CHANGED vs D45 (compiled only; not run in an emulator, not yet verified on the phone)
The GPU clock is no longer fixed. D45 pinned the GPU at 834 MHz; D46 starts at the 500 MHz
boot level and then follows the load from the lowest (231 MHz) to the highest (903 MHz) of
the phone's 12 levels. The governor reads the GPU busy time (the GMU XO counter that the GPU
init already enables) about every 16 ms and asks the firmware for a level with the same HFI
performance vote that set the boot level: a rising load raises the level at once, four low
windows are needed before it falls (at most two levels), an idle GPU goes to the lowest
level, and the temperature sensors cap the top. The first frames after idle and the first
touch are boosted. If a vote fails or the counter is invalid the governor stops and leaves
the last level (page 3 GPUF row: bad=1). Boot argument meizu_gpu_dvfs=0 would keep the fixed
level. Everything else is as D45 (coherence scatter writes, 0.4 ms touch polling, identity gamma,
SSPP/CTL rows, Wi-Fi stage 0, battery).
PAGE 3: GPUF row (state, level and MHz, busy, number of changes), GPUT row (seconds spent at
each of the 12 levels).
RISK: the first time this phone's GPU changes its level while running the desktop. A GPU
hang is possible; then flash D44 (fixed 500 MHz).

HOW TO READ
Use the phone about a minute (swipe a lot), then hold VOL+ and VOL- for about two seconds:
page 1, again: page 2, again: page 3. Photograph pages 2 and 3, and say whether the animation
is as smooth as D45 or better, and whether the phone is cooler.
"""
if a.revision == 'd45':
 readme="""Meizu21 D45 native APFS desktop boot, paired with the D29 system root.
Boot-only package. Requires the D29 userdata that is already installed; do not
rewrite userdata. Update-Boot.ps1 verifies the serial, SHA256 and current slot
b, writes boot_b, resets B-slot metadata with set_active b and reboots. The
full 96 MiB image keeps the original embedded AVB metadata/footer. No other
partition, erase, format or slot change.

WHAT D44 SHOWED (phone, user: about 40-50 frames, can still improve; swipe has no momentum; colour temperature and tearing unchanged)
commit-to-complete 15.8 ms, GPU 6.8 ms per job, the GPU path is no longer the long pole of
the frame but still at 500 MHz. The cache coherence proof failed again (COH st=11, dirty
0/64 after 64 attempts): K cache-publish cost 3.1 ms per submit. The touch row showed
only 41-47 sensor reads per second (TCH loops): the 6 ms sleep of the touch thread wakes
about every 20 ms, so swipe speed at lift-off was measured from a few samples. The
display controller registers are readable (DPU hw=a0000000) and every interface has its
timing engine off (command-mode panel); no colour call of any kind reaches the
framebuffer (only IOMFBBrightnessLevel is set as a property).

WHAT CHANGED (compiled only; not run in an emulator, not yet verified on the phone)
1. Coherence proof: the "new" words are written in a scattered order instead of line by
   line, so the core's write-streaming mode cannot write them straight to memory (the
   likely cause of dirty 0/64). COH st=0 on page 3 means it passed.
2. Touch: while a finger is down the controller is read every 0.4 ms (spin), asleep again
   2 s after the last frame. Swipe velocity at lift-off comes from dense samples.
3. GPU clock: boot level 11, 834 MHz, fixed (was 500 MHz; D34 ran this level without
   problems). Heat and battery use rise; if it gets hot or unstable flash D44.
4. Colour: until a real table was set the system now reads an identity gamma table (10-bit
   ramp, 12-byte zero header, planar) instead of zeros, in case the zero table keeps its
   colour-temperature path off. The layout is a guess; an implausible table written back is
   still ignored.
5. Display diagnostics: SSPP rows (source pipe addresses: which pipe reads the panel
   memory) and CTL rows (control block words). They decide how the tear fix can work on a
   command-mode panel.

HOW TO READ
Use the phone about a minute, swipe pages quickly (does it keep moving after the finger
lifts?), then hold VOL+ and VOL- for about two seconds: page 1, again: page 2, again: page 3.
Photograph pages 2 and 3. Turn Night Shift on at the warmest setting, wait ten seconds, and
photograph page 3 again.
"""
if a.revision == 'd44':
 readme="""Meizu21 D44 native APFS desktop boot, paired with the D29 system root.
Boot-only package. Requires the D29 userdata that is already installed; do not
rewrite userdata. Update-Boot.ps1 verifies the serial, SHA256 and current slot
b, writes boot_b, resets B-slot metadata with set_active b and reboots. The
full 96 MiB image keeps the original embedded AVB metadata/footer. No other
partition, erase, format or slot change.

WHAT D43 SHOWED (phone, user: frame rate somewhat better; tear lines and colour temperature unchanged; swipe does not respond to acceleration)
The table audit throttle worked: a submit/free preparation fell from 12.2 ms to 0.9 ms,
commit to complete from 26 ms to 16.7 ms. But in that boot the cache coherence proof
was inconclusive (COH st=11: no dirty cache lines after 8 attempts), so coherence
stayed off and every submit paid 3.4 ms of cache publishing again. The display
interfaces' timing engines are all off (a command-mode panel) and the pingpong probe
read zeros. No colour call reached the framebuffer: selector 17 once with an all-zero
table, selectors 50 and 55 about 9 times a second (55 starts with a changing 64-bit
value), nothing that changes with Night Shift.

WHAT CHANGED (compiled only; not run in an emulator, not yet verified on the phone)
1. The coherence proof tries 64 times instead of 8 before giving up (when it passes:
   COH st=0 on page 3; then the cache publish costs 20 microseconds again).
2. Touch: the touch controller is read every 2 ms while a finger is down and every 6 ms
   otherwise (it was 8 ms and 16 ms), so swipe speed at lift-off is measured from
   dense, evenly spaced samples (fling momentum). Page 3: TCH row.
3. Display diagnostics: DPU version registers and the interface config words (to see
   whether the display controller registers are readable at all, DPU row), and the
   property keys any client sets on the framebuffer (SETP row; a colour-temperature
   client may use properties instead of the gamma call).
4. Wi-Fi, stage 0, reads only: page 3 WIFI rows show whether the kiwi (WCN7850)
   firmware files are on the modem_a partition (sizes, file errors), the state of the
   PCIe0 power domains, and the WLAN_EN pin. Nothing is powered or started. Real
   Wi-Fi (WPA2, WPA3, 2.4 and 5 GHz) needs the PCIe link, the MHI firmware boot, the
   WMI/HTT protocol and an 802.11 interface for iOS: far more than one package; the
   rows decide the next step.

HOW TO READ
Use the phone about a minute (swipe a lot), then hold VOL+ and VOL- for about two
seconds: page 1, again: page 2, again: page 3. Photograph pages 2 and 3. Say whether a
swipe keeps moving after the finger lifts.
"""
if a.revision == 'd43':
 readme="""Meizu21 D43 native APFS desktop boot, paired with the D29 system root.
Boot-only package. Requires the D29 userdata that is already installed; do not
rewrite userdata. Update-Boot.ps1 verifies the serial, SHA256 and current slot
b, writes boot_b, resets B-slot metadata with set_active b and reboots. The
full 96 MiB image keeps the original embedded AVB metadata/footer. No other
partition, erase, format or slot change.

WHAT D42 SHOWED (phone, user)
It boots to the desktop at 120 Hz and the GPU is much better. It does not reach 120
frames, the screen still shows tear lines, and the system colour temperature
(Night Shift) has no effect.

WHAT CHANGED (compiled only; not run in an emulator, not yet verified on the phone)
Colour temperature: the colour path now also takes selector 55 of the framebuffer
(72 bytes, read as a 3x3 matrix of doubles, else floats; only a plausible matrix is
used). A near-diagonal matrix (white point gains) is folded into the per-channel
table, a general matrix is applied per pixel. The gamma table (selector 17) stays.
Page 3 shows MAT (sets, accepted, active, diagonal and off-diagonal values in
thousandths) and SELS (every framebuffer selector the system called, with counts), so
the next step can be exact. Display probe: besides the four display interfaces the
probe now reads the six pingpong blocks (tear check, auto refresh and their line
counters) and page 3 prints them (PPn rows), to see whether the panel is in command
or video mode. GPU: the page-table audit that ran on every submit and every free cost 11.4 ms per call
(D42 PREP row: wait 2, drain 27, normalize 734, audit 11419 microseconds) and is the
10-12 ms wait seen in the submit and free calls. It now runs only when the tables changed
and at least one second after the last audit (each table update is still proven by its
own transaction). Expected: shorter commit-to-complete (26 ms in D42), more frames.
Boot arguments are those of D42 (120 Hz).

HOW TO READ
Use the phone about a minute, then hold VOL+ and VOL- for about two seconds:
page 1, again: page 2, again: page 3. Photograph pages 2 and 3 (wait a minute after
boot for the display probe). Then turn Night Shift on (Settings > Display) at the
warmest setting, wait ten seconds, and photograph page 3 again, and say whether the
screen turned warm.
"""
if a.revision == 'd40':
 readme="""Meizu21 D40 native APFS desktop boot, paired with the D29 system root.
Boot-only package. Requires the D29 userdata that is already installed; do not
rewrite userdata. Update-Boot.ps1 verifies the serial, SHA256 and current slot
b, writes boot_b, resets B-slot metadata with set_active b and reboots. The
full 96 MiB image keeps the original embedded AVB metadata/footer. No other
partition, erase, format or slot change.

WHAT D39 SHOWED (phone)
Throughput is up: 3935 commits in 222 s (D38: 1863 in 404 s), commit-to-complete
28.8 ms (D38 39.0 ms), GPU busy about 15%. 800 of 4227 submits were pipelined.
Still slow and the cause of the occasional stalls: buffer free (m4, 957 calls)
waits about 10.5 ms for the GPU to drain and, while it waits, every later submit
and buffer call queues behind it (m17 gate 9.9 ms, m2/m3/m13/m16 gate 6.5-6.8 ms).

WHAT CHANGED (compiled only; not run in an emulator, not yet verified on the phone)
GPU: 1) buffer create/import/map and CPU map/unmap calls no longer queue behind a
mutation that is waiting for the GPU to drain. 2) A submit may go ahead while a
free/unmap is waiting, if a job is really running, for up to 8 ms after that
mutation took its turn; after that the old ordering is enforced so a free cannot
starve. Free and unmap themselves still wait for an idle GPU.
Power: the battery and charger path is switched on (boot argument
meizu21_battery_probe=4). The kernel reads the ADSP firmware from the phone's own
modem_a partition (read-only, UFS LUN 4, as in the stock layout), starts the audio
DSP and reads the battery over PMIC GLINK: capacity, battery present, charging
status, USB online, voltage, temperature, cycles and charge counters. It
publishes a real power source to iOS, so the status bar and Settings can show
the level and charging state. No charger SET command is ever sent (no charge
current/voltage/PD changes); the current is not published because its sign is not
verified on this phone. Missing or stale readings withdraw the power source
instead of showing a fake 0% or 100%. The ADSP memory size now matches this phone's
device tree (adspslpi_region 0x4080000; the code had the other phone's 0x4680000).
Page 3 gets two rows: ADSP (stage, error, firmware KiB, ready time, GLINK rx/tx) and
BAT (state 4 = published, capacity, status, USB online, valid mask, replies,
errors, timeouts).
RISK: this is the first time the ADSP is started on the Meizu 21 by this kernel.
It is a separate boot thread; if the firmware is missing or does not match, the
ADSP row shows the failing stage and the phone behaves as in D39. If the boot
hangs or the screen stays black, reflash D39.

HOW TO READ
Use the phone about a minute, then hold VOL+ and VOL- for about two seconds:
page 1, again: page 2, again: page 3. Photograph pages 2 and 3, say whether the
battery level and charging state show in the status bar / Settings, and whether
unplugging and plugging the cable changes them.
"""
if a.revision == 'd39':
 readme="""Meizu21 D39 native APFS desktop boot, paired with the D29 system root.
Boot-only package. Requires the D29 userdata that is already installed; do not
rewrite userdata. Update-Boot.ps1 verifies the serial, SHA256 and current slot
b, writes boot_b, resets B-slot metadata with set_active b and reboots. The
full 96 MiB image keeps the original embedded AVB metadata/footer. No other
partition, erase, format or slot change.

WHAT D38 SHOWED (phone, user: clearly better, frame rate still low)
Commit-to-complete fell from 48.5 ms to 39.0 ms. GATE light=886: BO alloc, import
and map calls skipped the GPU drain wait. Still waiting about 8-12 ms for the GPU
to drain: submit (m17, 2084 calls, gate 12.0 ms), BO CPU map (m13, 1020 calls,
gate 9.8 ms, although it only counts a lease), and part of m2/m3 (they queue
behind a heavy call that holds the turn).

WHAT CHANGED (compiled only; not run in an emulator, not yet verified on the phone)
1. BO CPU map, BO CPU unmap and queue create join the calls that do not wait for
   the GPU (they are pure bookkeeping in the driver).
2. Pipelined submit: when the previous job is still really executing (its fence is
   not written yet) and fewer than four jobs are outstanding, a new submit no
   longer waits for the GPU to drain. The GPU is awake then, so the drain and the
   SMMU context re-normalisation that follow a power-up are skipped. If the
   previous job has already finished, the full path runs as before. Unmap/free
   still wait for an idle GPU.
3. Page 3: GATE row shows light=N pipe=N; LAT rows are one line each and show 7
   methods (n, mean, lock, gate, core in microseconds).
RISK: a submit that overlaps the previous job. If the SMMU context were changed by
the GPU while it runs, the second job could fault: the screen freezes or shows
garbage. Then reflash D38. Expected: m17 gate falls from 12 ms toward 0, commit to
complete falls further.

HOW TO READ
Use the phone about a minute, then hold VOL+ and VOL- for about two seconds:
page 1, again: page 2, again: page 3. Photograph pages 2 and 3, and say whether the
picture is right and whether it feels faster than D38.
"""
if a.revision == 'd38':
 readme="""Meizu21 D38 native APFS desktop boot, paired with the D29 system root.
Boot-only package. Requires the D29 userdata that is already installed; do not
rewrite userdata. Update-Boot.ps1 verifies the serial, SHA256 and current slot
b, writes boot_b, resets B-slot metadata with set_active b and reboots. The
full 96 MiB image keeps the original embedded AVB metadata/footer. No other
partition, erase, format or slot change.

WHAT D37 SHOWED (phone)
The GPU cache coherence proofs all passed at boot (COH st=0, dirty 64/64,
GPU read 1024/0, CPU write 1024, DRAM write 1024, 8/8 renders) and coherence
was enabled (CO mode=2). The cache publish per submit fell from 3.0 ms to 12 us
and the submit call from 3.7 ms to 0.8 ms. The frame did not get faster: the
commit-to-complete time stayed at about 48 ms because every buffer call (alloc
m2, map m3, import m16, about 4 per frame) and every submit still waits about
9-11 ms for the GPU to drain.

WHAT CHANGED (compiled only; not run in an emulator, not yet verified on the phone)
BO alloc, import and map no longer wait for the GPU to drain when earlier GPU work
is in flight. These calls only add valid page-table leaves for previously invalid
pages (no TLB invalidation, no SMMU register access in the steady state; the code
itself says so) and imported buffers are coherent now. The periodic SMMU route
audit (every 64th table operation) is skipped during such a call and runs at the
next normal one. Submit, unmap and free still wait for the GPU exactly as before,
and a draining unmap/free still keeps its place ahead of later calls. The CPU can
now prepare the next frame's buffers while the GPU draws the previous one.
Page 3 GATE row now starts with light=N (calls that skipped the wait).
RISK: a page-table leaf is written while the GPU may walk the table. This is a
single aligned 64-bit store of a previously invalid entry, as in Linux. If it goes
wrong the picture shows corruption or the GPU faults and the screen freezes:
reflash D37. Expected: much shorter m2/m3/m16 gate times, a higher frame rate;
the submit wait remains.

HOW TO READ
Use the phone about a minute, then hold VOL+ and VOL- for about two seconds:
page 1, again: page 2, again: page 3. Photograph pages 2 and 3, and say whether
the picture is right and whether it feels faster than D37.
"""
if a.revision == 'd37':
 readme="""Meizu21 D37 native APFS desktop boot, paired with the D29 system root.
Boot-only package. Requires the D29 userdata that is already installed; do not
rewrite userdata. Update-Boot.ps1 verifies the serial, SHA256 and current slot
b, writes boot_b, resets B-slot metadata with set_active b and reboots. The
full 96 MiB image keeps the original embedded AVB metadata/footer. No other
partition, erase, format or slot change.

WHAT D36 SHOWED
The wait in front of every GPU submit and buffer call is the real length of the
previous GPU job, not a timer problem. Every submit cleans and invalidates the
CPU caches of every mapped buffer first (about 3 ms) and must not overlap earlier
GPU writes; the page-table updates of buffer calls also need an idle GPU. The
page-3 row CO mode=0 on the phone shows the cache coherence mode was never on.

WHAT CHANGED (compiled only; not run in an emulator, not yet verified on the phone)
At boot, after the existing GPU mapping test, the kernel now runs the two-way
cache coherence qualification (adapted from the upstream Adreno 740 probe) on
the current GPU path: the GPU must read lines that are only dirty in the CPU
cache, the CPU must read GPU writes without invalidating, and 8 renders into
write-back pages must read back exactly (CPU and DRAM views). Only if every
proof passes this boot (boot argument meizu_gpu_coherent=2) the kernel switches
imported buffers (IOSurface and no-copy Metal buffers) to write-back
inner-shareable GPU mappings and skips the cache clean/invalidate for them.
Buffers the GPU allocates itself stay as before. If any step fails or is
inconclusive, nothing changes and the phone behaves as in D36.
Page 3 gets a COH row (st=0 means every proof passed, on=1 means enabled; dirty
must reach at least 48/64, gpu-rd=1024/0, cpu-wr=1024, dram-wr=1024, rnd=8/8) and
the existing CO row shows mode=2 and the skipped maintenance counts.
RISK: wrong cache coherence shows as corrupted pixels or stale content, or a GPU
hang during the boot test. If the screen is wrong or the phone hangs, reflash D36.
Expected gain is modest (about 3 ms of the 45 ms commit-to-complete): this
removes the cache maintenance, it does not yet remove the wait for the previous
GPU job.

HOW TO READ
Use the phone about a minute, then hold VOL+ and VOL- for about two seconds:
page 1, again: page 2, again: page 3. Photograph pages 2 and 3, and say whether
the picture looks right and whether the animation feels faster than D36.
"""
if a.revision == 'd36':
 readme="""Meizu21 D36 native APFS desktop boot, paired with the D29 system root.
Boot-only package. Requires the D29 userdata that is already installed; do not
rewrite userdata. Update-Boot.ps1 verifies the serial, SHA256 and current slot
b, writes boot_b, resets B-slot metadata with set_active b and reboots. The
full 96 MiB image keeps the original embedded AVB metadata/footer. No other
partition, erase, format or slot change.

WHAT D35 SHOWED
Neither the render thread nor the runtime scheduler thread is CPU-bound (about
5% of one core each over 312 s). The GPU is busy about 1.6% of the time. The
kernel call that submits work (m17) takes 15 ms on average, and 10.8 ms of that
is the "gate" phase: the call waits until the GPU has drained everything before
it (submissions and all buffer create/map calls wait this way). The buffer
calls (m2, m3, m13) wait 8.5 ms in that phase as well, almost the same value
every time, although the GPU needs only about 3.7 ms per buffer. The wait is a
loop of 100 us timer sleeps, so the suspicion is that each sleep wakes up much
later than requested.

WHAT CHANGED (compiled only; not run in an emulator, not yet verified on the phone)
While a call waits for the GPU to drain, the kernel now polls the fence (a CPU
read, no lock held) for up to 2.5 ms before it falls back to the old 100 us
sleep. Nothing else changes: the same quiesce, SMMU check and ordering run
after the wait as before; the GPU still starts at 500 MHz; CPU governor as D32.
Page 3 gets one GATE row: spin = times the poll was used, hit = times the GPU
finished during the poll, avg = mean poll time, sleeps = remaining timer sleeps
with requested and real mean sleep time (real much larger than requested
confirms the timer suspicion). The LAT rows show whether the gate phase fell.
Cost: a CPU core spins for up to 2.5 ms per wait; expect more CPU use.

HOW TO READ
Use the phone about a minute, then hold VOL+ and VOL- for about two seconds:
page 1, again: page 2, again: page 3. Photograph pages 2 and 3, and say whether
the animation feels faster, the same or worse than D35.
"""
if a.revision == 'd35':
 readme="""Meizu21 D35 native APFS desktop boot, paired with the D29 system root.
Boot-only package. Requires the D29 userdata that is already installed; do not
rewrite userdata. Update-Boot.ps1 verifies the serial, SHA256 and current slot
b, writes boot_b, resets B-slot metadata with set_active b and reboots. The
full 96 MiB image keeps the original embedded AVB metadata/footer. No other
partition, erase, format or slot change.

WHAT D34 SHOWED
The GPU was started at 834 MHz (page 3 GPUF boot-request=834MHz) and the GPU
time per command buffer stayed at about 3.6 ms (3.8 ms at 500 MHz): the GPU
clock is not the limit, and the GPU is busy about 2 s in 125 s. The CPU
governor did speed the encoder up (about 0.37 ms per draw in D31, 0.2 ms now)
without the frame rate improving. Each commit takes about 40 ms from commit to
completion: about 21 ms until the runtime has submitted it to the kernel
(waitUntilScheduled) and about 20 ms from kernel submit to the runtime seeing
it complete, of which the GPU executes 3.6 ms. Where the rest goes is not yet
known.

WHAT CHANGED (display only; compiled, not run in an emulator, not yet verified on the phone)
The GPU goes back to the 500 MHz boot level and the CPU governor stays as in
D32. Page 3 gets two new groups of rows, both read-only:
  THR rows: CPU time per thread of the compositor (backboardd) since start:
            which threads really burn CPU (render thread, scheduler thread ...).
  LAT rows: kernel user-client call latency by method (m5 submit, m6 fence
            wait, m17 batch submit ...): mean/max microseconds and the split
            lock/gate/core/other (waiting for the issuer lock, the gate, the
            core).
No change to scheduling, memory or power. It only names the next suspect.

HOW TO READ
Use the phone about a minute (scroll, swipe pages), then hold VOL+ and VOL- for
about two seconds: page 1, again: page 2, again: page 3. Photograph pages 2 and 3.
"""
if a.revision == 'd34':
 readme="""Meizu21 D34 native APFS desktop boot, paired with the D29 system root.
Boot-only package. Requires the D29 userdata that is already installed; do not
rewrite userdata. Update-Boot.ps1 verifies the serial, SHA256 and current slot
b, writes boot_b, resets B-slot metadata with set_active b and reboots. The
full 96 MiB image keeps the original embedded AVB metadata/footer. No other
partition, erase, format or slot change.

WHAT D33 SHOWED
D33 changed nothing on the phone: GPUF showed gov=0. The GPU frequency governor
is only started by the older live-handoff path, which this boot does not use,
so meizu21_dvfs=3 had no effect on the GPU (the GPU stayed at its 500 MHz boot
request, 231..903 MHz available). Numbers in D33 vs D32 differ only by how much
the phone was used; do not read them as a regression caused by D33.

WHAT CHANGED (compiled only; not run in an emulator, not yet verified on the phone)
The GPU is started at 834 MHz instead of 500 MHz (boot argument
meizu_gpu_boot_level=11, index into the common 231..903 MHz table). It uses the
same boot-time host vote the GMU already accepted at 500 MHz, with the voltage
and bandwidth entries of that level from the phone's own resource database. It
is a FIXED frequency for the whole session: no governor, no temperature cap on
the GPU (the CPU governor and its cap stay as in D32). Page 3 row GPUF shows the
frequency that was requested at boot.
Purpose: find out whether GPU time per command buffer (3.8 ms at 500 MHz)
scales with the GPU clock. If page 2 'GPU timestamp-span mean' falls to about
2.3 ms the GPU clock is the lever; if it stays near 3.8 ms the limit is
elsewhere (memory/bandwidth or sysmem rendering).
RISK: the phone has not run the GPU above 500 MHz before. A hang or a frozen
screen is possible; then reflash D32. Do not leave it running hot.

HOW TO READ
Use the phone about a minute, then hold VOL+ and VOL- for about two seconds:
page 1, again: page 2, again: page 3. Photograph pages 2 and 3, and say whether
the animation feels faster, the same or worse than D32.
"""
if a.revision == 'd33':
 readme="""Meizu21 D33 native APFS desktop boot, paired with the D29 system root.
Boot-only package. Requires the D29 userdata that is already installed; do not
rewrite userdata. Update-Boot.ps1 verifies the serial, SHA256 and current slot
b, writes boot_b, resets B-slot metadata with set_active b and reboots. The
full 96 MiB image keeps the original embedded AVB metadata/footer. No other
partition, erase, format or slot change.

WHAT D32 SHOWED (phone, page 2 and 3)
The CPU was not the bottleneck: the render thread spends most samples waiting
inside the kernel, and the translation layer's own compute is a few samples.
The GPU needs about 3.8 ms per command buffer and about 4 buffers per frame,
i.e. roughly 16 ms of GPU time per frame, and the GPU has been fixed at its
500 MHz boot request (the factory table goes up to 903 MHz). The GPU frequency
governor exists in the kernel but was never switched on: boot argument
meizu21_dvfs bit 1 is the CPU governor, bit 2 is the GPU governor, and D32 only
set bit 1.

WHAT CHANGED (compiled only; not run in an emulator, not yet verified on the phone)
meizu21_dvfs=3: GPU governor on as well. It asks the GMU for a level between
231 and 903 MHz from measured GPU busy time, with an input pre-warm and the
temperature cap. Page 3 has a new GPUF row: requested MHz, cap, thermal level,
busy permille, number of changes and failures.
RISK: the GPU votes (ARC/bandwidth) come from the factory table but have never
been run on this phone above 500 MHz. If the governor's HFI request fails it
marks itself bad and stops voting (GPUF bad=1), leaving the GPU where it was.
A GPU hang or a frozen screen is possible; then reflash D32 or D31.

HOW TO READ
Use the phone about a minute (scroll, swipe pages, open an app), then hold VOL+
and VOL- for about two seconds: page 1, again: page 2, again: page 3 (GPUF and
CPUF rows), again: back. Photograph pages 2 and 3, and say whether the
animation feels faster, the same or worse than D32.
"""
if a.revision == 'd32':
 readme="""Meizu21 D32 native APFS desktop boot, paired with the D29 system root.
Boot-only package. Requires the D29 userdata that is already installed; do not
rewrite userdata. Update-Boot.ps1 verifies the serial, SHA256 and current slot
b, writes boot_b, resets B-slot metadata with set_active b and reboots. The
full 96 MiB image keeps the original embedded AVB metadata/footer. No other
partition, erase, format or slot change.

WHAT CHANGED (compiled only; not run in an emulator, not yet verified on the phone)
1. CPU frequency governor is started (boot argument meizu21_dvfs=1). Until now
   the governor existed in the kernel but nothing called it. It writes the
   desired performance level per CPU cluster through the EPSS registers and is
   capped by the TSENS temperature reading (95 C). If the temperature sensors
   do not read as valid, the cap falls back to the LOWEST level, so the CPU can
   end up slower than before. Page 3 shows which case you got.
2. Page 3 of the static diagnostic page: requested frequency per cluster
   (CPUF rows), governor and thermal snapshot, and a CPU profile of the Metal
   translation layer (PROF / PC rows: where the CPU time of one frame goes).
3. Internal names no longer carry the previous device codename.
GPU hypothesis: the measured GPU time per command buffer is about 4 ms but the
translation layer spends about 47 ms of CPU per frame, so raising the CPU
frequency should raise the frame rate. This is a hypothesis until page 3 shows
the clusters really running faster.

HOW TO READ
Use the phone about a minute, then hold VOL+ and VOL- for about two seconds:
page 1, again: page 2 (timing), again: page 3 (CPU frequency and profile),
again: back to the desktop. Photograph all three pages. If the phone gets
unusually hot, or touch/animation becomes worse than D31, reflash D31.
"""
if a.revision == 'd31':
 readme="""Meizu21 D31 native APFS desktop boot, paired with the D29 system root.
Boot-only package. Requires the D29 userdata that is already installed; do not
rewrite userdata. Update-Boot.ps1 verifies the serial, SHA256 and current slot
b, writes boot_b, resets B-slot metadata with set_active b and reboots. The
full 96 MiB image keeps the original embedded AVB metadata/footer. No other
partition, erase, format or slot change.

WHAT THIS IS
A measurement package. Nothing about rendering, caching or scheduling changes
compared with D30 (wallpaper and widgets fixed there stay as they are). It adds
a second page to the static GPU diagnostic page, because until now the page
never showed a single time: every timing row the Metal plugin keeps was
filtered out, so the low GPU frame rate could not be explained.

HOW TO READ THE NUMBERS
1. Use the phone for about a minute first, so the counters have something to
   count: swipe between home pages, pull down the notification area, open and
   close two or three applications (Settings, Safari), scroll a list.
2. Hold VOL+ and VOL- together for about two seconds: page 1 (as before,
   header shows D31). Hold again for about two seconds: page 2, the timing
   page. Hold once more to return to the desktop. Photograph both pages.
Page 2 shows: UP (seconds since boot, divide the totals by it); the kernel's
cost of each GPU submission (whole submit, cache maintenance, write-combine
reset: count, mean, peak); whether the GPU proved cache-coherent this boot and
how many cache operations were skipped; fence waits and timeouts; and the
compositor's own timings (command buffer to completion, GPU timestamp span,
host submit span, encode time, waits, surface cache flushes).

LIMITS
Counters are cumulative since boot and include idle time, so use them as
ratios (mean time per frame, busy fraction), not as a frame rate. No claim is
made about why the GPU is slower than CPU rendering until these rows are read.
"""
kernel=r/'native/xnu-meizu21/BUILD/obj/DEVELOPMENT_ARM64_SWEET/kernel.development.sweet.unstripped'
symbol=next(line for line in subprocess.check_output(['llvm-nm',str(kernel)],text=True).splitlines() if line.endswith(' __ZN19SweetPlatformExpert11haltRestartEj'))
address=int(symbol.split()[0],16)
disassembly=subprocess.check_output(['llvm-objdump','-d',f'--start-address={address}',f'--stop-address={address+160}',str(kernel)],text=True)
assert 'd4000003' in disassembly and 'd5033fdf' in disassembly,'Terminal power SMC/ISB absent from compiled kernel'
(r/'evidence/native-gpu'/f'{a.revision}-shutdown-disassembly.txt').write_text(disassembly)
report={'revision':a.revision,'mode':a.mode,'kernel_build':'PASS','compiled_shutdown_smc_isb':'PASS','boot_payload_roundtrip':'PASS','hardware_diag':False,'apfs_bootstrap_bytes':struct.unpack_from('<Q',packed,16)[0],'phone_tested':False,'prior_d15_gpu_2d_and_dynamic_vm_phone_verified':True,'d17_oled_off_on_phone_verified':True,'desktop_gpu_verified':False,'wallpaper_widgets_verified':False,'shutdown_phone_verified':True,'shutdown_usb_disconnected':True,'usb_connected_reboot_unresolved':True,'metal3_verified':False,'writes':['boot_b'],'boot_sha256':digest}
if a.system_update:
 report.update(writes=['userdata','boot_b'],system_image_sha256=root_report['image_sha256'],system_image_bytes=root_report['image_bytes'],system_image_offline_rebuild_tested=True,shader_location='original framework paths on userdata APFS',abl_boot_rejection_cause_confirmed=False)
with zipfile.ZipFile(output,'w',zipfile.ZIP_STORED) as z:
 z.writestr('meizu21-xnu-test-v22.img',image,compress_type=zipfile.ZIP_DEFLATED,compresslevel=6);z.writestr('image.sha256',digest+'\n');z.writestr('README.txt',readme)
 z.writestr('Update-Boot.ps1',(r/'native/meizu21/Update-Boot.ps1').read_text().replace('v21.img','v22.img'))
 z.writestr('verification.json',json.dumps(report,indent=2)+'\n')
 z.write(r/'build/native-gpu/shader-resources.json','shader-resources.json')
 if a.system_update:
  for name in ('Apply-SystemPatch.ps1','Deploy-D24.ps1','Flash-NativeRootParts.ps1'):
   z.write(r/'native/meizu21'/name,name)
  for name in ('root-patch.json','system-literal.gz'):
   z.write(r/'build/native-root-d24'/name,name)
  for name in ('apply-system-root-images.py','graphics/rebuild-system-shaders.py','package-system-patch.py'):
   z.write(r/'native/meizu21'/name,'source/'+name)
  z.write(r/'native/meizu21/components/MeizuSystemImages.h','source/MeizuSystemImages.h')

 # The licence text comes from the ui-fix2 package, which the 2026-11-11 cleanup removed; the D29 boot package carries the same file.
 baseline_zip=next(x for x in (r/'build/license-baseline.zip',r/'build/meizu21-native-v22-ui-fix2.zip',r/'build/meizu21-native-desktop-gpu-d29-boot.zip') if x.exists())
 with zipfile.ZipFile(baseline_zip) as baseline:
  for name in baseline.namelist():
   if 'license' in name.lower():z.writestr(name,baseline.read(name))
 for name in ('MeizuGpuPower.h','MeizuGpuPowerPolicy.h','MeizuGpuClockCheck.h','MeizuGmuStart.inc','MeizuGpuCp.inc','MeizuGpuSubmit.inc','MeizuGpuVm.inc','MeizuGpuProvider.inc','MeizuBacklight.inc','MeizuBacklightProtocol.h','MeizuDesktopCompat.c','MeizuApfsInit.c','MeizuMetalSnapshot.inc','MeizuDisplayDiagnostics.inc','MeizuDiagnosticCanvas.h','MeizuKeys.inc','MeizuUiExit.h','MeizuUiExit.inc','MeizuUiAbort.inc'):
  z.write(r/'native/meizu21/components'/name,'source/'+name)
 for name in ('apply-gpu-client-recovery.py','apply-ui-exit-recovery.py','graphics/metal/NativeAdrenoMetalPlugin.mm','graphics/metal/ExceptionDiag.h','graphics/metal/NativeBridgeMetalFrontend.mm','graphics/metal/NativeDeviceLimits.h','graphics/metal/NativeMetalResourceLookup.h','graphics/prepare-shader-resources.py'):
  z.write(r/'native/meizu21'/name,'source/'+name)
 if a.revision in ('d26','d27','d28','d29','d30','d31','d32','d33','d34','d35','d36','d37','d38','d39','d40','d41','d42','d43','d44','d45','d46','d47','d48','d49','d50','d51','d52','d53','d54','d55','d56','d57','d58','d59','d60','d61','d62','d63','d64','d65','d66','d67','d68','d69','d70','d71','d73','d74','d75','d76','d77','d78','d79','d80','d81','d82','d83','d84','d85','d86','d87','d88','d89','d90','d91','d92','d93','d94','d95','d96','d97','d98','d99','d100','d101','d102','d103','d104','d105','d106','d107','d108','d109','d110','d111','d112','d113','d114','d115','d116','d117','d118','d119','d120','d121','d122','d123','d124','d125','d126','d127','d128','d129','d130','d131','d132','d133','d134','d135','d136','d137','d138','d139','d140','d141','d142','d143','d144','d145','d146','d147','d148','d149','d150','d151','d152','d153','d154','d155','d80','d72'):
  for name in ('components/MeizuGpuClientLayout.h','apply-desktop-gpu.py','graphics/metal/NativeDevicePolicy.h','graphics/build-plugin.sh','boot_avb.py','apply-gpu-client-report.py','graphics/prepare-desktop-volume.py','graphics/extra-system-shaders.json') + (('apply-desktop-compat.py','apply-display.py','components/MeizuExecUi.inc') if a.revision=='d30' else (('apply-desktop-diagnostics.py','components/MeizuMetalSnapshot.inc','components/MeizuDisplayDiagnostics.inc') if a.revision in ('d31','d32','d33','d34','d35','d36','d37','d38','d39','d40','d41','d42','d43','d44','d45','d46','d47','d48','d49','d50','d51','d52','d53','d54','d55','d56','d57','d58','d59','d60','d61','d62','d63','d64','d65','d66','d67','d68','d69','d70','d71','d72') else ())):
   z.write(r/'native/meizu21'/name,'source/'+name)
report.update(file=str(output),bytes=output.stat().st_size,sha256=hashlib.sha256(output.read_bytes()).hexdigest())
(r/'evidence/native-gpu'/(output.stem+'.json')).write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report,indent=2))
