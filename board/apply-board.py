#!/usr/bin/env python3
"""Apply explicit Meizu touch changes to the pinned assembled native kernel."""
from pathlib import Path
def put(p,s):
 if not p.exists() or p.read_text()!=s:p.write_text(s)

import shutil,json
root=Path(__file__).resolve().parents[2];tree=root/'native/xnu-meizu21';comp=root/'native/meizu21/components/MeizuGoodixTouch';driver=tree/'iokit/Kernel/meizu21-ufs-root'
for name in ('MeizuGoodix.h','MeizuGoodixDriver.inc','MeizuGoodix.cpp','MeizuTouchProbe.inc'):shutil.copyfile(comp/name,driver/name)
p=driver/'Meizu21UfsRead.cpp';s=p.read_text().replace('#include "MeizuGoodixDriver.inc"','#include "Meizu21TouchDriver.inc"');put(p,s)
p=tree/'iokit/Kernel/arm/hid/SweetHID.cpp';s=p.read_text().replace('physical 1200x2670 panel','physical Meizu 1080x2340 panel').replace('/ 1200','/ 1080').replace('/ 2670','/ 2340').replace('x >= 1200 -','x >= 1080 -').replace('y >= 2670 -','y >= 2340 -');put(p,s)
policy={'board':'Meizu21 M2461','DT_compatible':'goodix,brl-d-m2461','spi_base':0xa90000,'spi_pins':{'miso':48,'mosi':49,'clock':50,'cs':51},'reset':161,'irq':162,'width':1080,'height':2340,'iovdd':{'resource':'ldob12','millivolts':1800},'avdd':{'resource':'ldob9','millivolts':2960},'kernel_boot_args':['meizu_goodix=1','meizu21_touch_probe=1'],'notes':['UEFI native rail and clock handoff must succeed before physical driver qualification.','Native SPI/HID integration is implemented but not yet built as a complete Meizu kernel.','Reference native kernel HFSX root path still needs integration with the installed MZIOSR01/APFS root.']}
(root/'native/meizu21/touch-board.json').write_text(json.dumps(policy,indent=2)+'\n')
print('Applied Meizu Goodix core/IOHID adapter and panel scale; no phone operations.')

p=tree/'iokit/conf/files';s=p.read_text();entry='iokit/Kernel/meizu21-ufs-root/MeizuGoodix.cpp optional iokitcpp'
if entry not in s:s+='\n'+entry+'\n'
put(p,s)
p=tree/'iokit/Kernel/arm/hid/SweetHID.cpp';s=p.read_text().replace('x > 1199 ? 1199','x > 1079 ? 1079').replace('y > 2669 ? 2669','y > 2339 ? 2339')
marker='IOLog("SWEET HID: touch registered\\n");'
if 'meizu_goodix_start();' not in s:s=s.replace(marker,marker+'\n\textern void meizu_goodix_start(void);\n\tmeizu_goodix_start();')
# Declaration at file scope preserves the native C linkage.
s=s.replace('\textern void meizu_goodix_start(void);\n','')
if 'extern "C" void meizu_goodix_start' not in s:s='extern "C" void meizu_goodix_start(void);\n'+s
put(p,s)
p=tree/'iokit/Kernel/arm/SweetFramebuffer.cpp';s=p.read_text().replace('1200','1080').replace('2670','2340').replace('4800','4320').replace('0xfc400000ULL','0xe3940000ULL')
s=s.replace('meizu21_backlight_start(this);','/* Meizu panel/backlight remains in its inherited firmware state. */')
put(p,s)
p=tree/'iokit/KernelConfigTables.cpp';s=p.read_text().replace("'xiaomi,meizu21'","'meizu,meizu21'");put(p,s)
p=tree/'iokit/Kernel/arm/SweetCPU.cpp';s=p.read_text().replace('if (((midr >> 24) & 0xff) != 0x41 ||\n      ((midr >> 4) & 0xfff) != meizu21CpuPart(id))','''// CPU0 is already running under XNU's architectural feature checks.
  // Keep the board-specific secondary-core qualification for SMP.
  if (id != 0 && (((midr >> 24) & 0xff) != 0x41 ||
      ((midr >> 4) & 0xfff) != meizu21CpuPart(id)))''');put(p,s)

p=tree/'iokit/Kernel/arm/SweetFramebuffer.cpp';s=p.read_text()
start=s.index('AppleCLCD::present(')
a=s.index('\tif (!fConsolePaused) {',start)
loop=s.index('\tfor (uint32_t layer',start)
if a<loop:
 b=s.index('\n\tfor (uint32_t layer',a);block=s[a:b];s=s[:a]+s[b:]
 s=s.replace('\t\t\tcopied += (uint64_t)w * h * 4;',block+'\n\t\t\tcopied += (uint64_t)w * h * 4;',1)
s=s.replace('MEIZU21 FB: first present; muting panel text only','MEIZU FB: valid pixel copy; panel handed to desktop')
put(p,s)

# Native read-only SPMI key input; no PMIC policy writes.
shutil.copyfile(root/'native/meizu21/components/MeizuKeys.inc',tree/'iokit/Kernel/arm/hid/MeizuKeys.inc')
p=tree/'iokit/Kernel/arm/hid/SweetHID.cpp';s=p.read_text()
if '#include "MeizuKeys.inc"' not in s:s=s.replace('extern "C" uint64_t mach_absolute_time(void);','extern "C" uint64_t mach_absolute_time(void);\n#include "MeizuKeys.inc"')
if '\tmeizu_keys_start();' not in s:s=s.replace('gSweetButtons = this;','gSweetButtons = this;\n\tmeizu_keys_start();')
put(p,s)

# iOS distinguishes built-in side/volume keys from external keyboard events.
p=tree/'iokit/Kernel/arm/hid/SweetHID.cpp';s=p.read_text()
needle='\tif (event) {\n\t\tIOLog("SWEET HID: key'
if 'event->setIntegerValue(kIOHIDEventFieldIsBuiltIn, 1);' not in s:
 assert needle in s
 s=s.replace(needle,'\tif (event) {\n\t\tevent->setIntegerValue(kIOHIDEventFieldIsBuiltIn, 1);\n\t\tIOLog("SWEET HID: key',1)
p.write_text(s)
