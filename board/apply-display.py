#!/usr/bin/env python3
"""Meizu M2461 display integration; build-time edits only."""
from pathlib import Path
import shutil
r=Path(__file__).resolve().parents[2];arm=r/'native/xnu-meizu21/iokit/Kernel/arm';c=r/'native/meizu21/components'
# Keep the proven Qualcomm command FIFO transaction/restoration, but bind
# limits and wire order to this phone's saved M2461 panel node.
s=(arm/'Meizu21BacklightProtocol.h').read_text().replace('HBL_MIN=25, HBL_MAX=2866','HBL_MIN=4, HBL_MAX=4095')
s=s.replace('meizu21 n3 panel uses high-byte-first DCS 0x51, normal maximum 0xb32.','Meizu M2461 inverted DBV uses high-byte-first DCS 0x51, maximum4095.')
(c/'MeizuBacklightProtocol.h').write_text(s);shutil.copyfile(c/'MeizuBacklightProtocol.h',arm/'MeizuBacklightProtocol.h')
s=(arm/'Meizu21Backlight.inc').read_text().replace('Meizu21Backlight','MeizuBacklight').replace('"MeizuBacklightProtocol.h"','"MeizuBacklightProtocol.h"').replace('MEIZU21 BACKLIGHT','MEIZU BACKLIGHT').replace('n3 DSI0','M2461 DSI0').replace('valid?level:307','valid?level:858')
s=s.replace('bool failed=false;', 'bool failed=false,displayOn=true;\n    unsigned savedFraction=0;')
s=s.replace('    static OSNumber *numberValue(','''    bool power(bool on) {
        if(__atomic_load_n(&failed,__ATOMIC_ACQUIRE))return false;
        displayOn=on;
        unsigned level=on?(savedFraction?savedFraction:meizu21BacklightFraction(858)):0;
        __atomic_store_n(&request,(1ull<<63)|((uint64_t)level<<32),__ATOMIC_RELEASE);
        timer->setTimeoutUS(1);
        setProperty("DisplayPowerState",on?1u:0u,32);
        IOLog("MEIZU PANEL: display request=%u brightness=%u; DCS51, no DSI power collapse\\n",on,level);
        return true;
    }
    static OSNumber *numberValue(''')
s=s.replace('        MeizuBacklightTrace::set(MeizuBacklightTrace::Requested,level);','        if(level)savedFraction=level;\n        if(!displayOn)level=0;\n        MeizuBacklightTrace::set(MeizuBacklightTrace::Requested,level);')
s+='\nstatic bool meizu_panel_power(bool on){return meizu21_backlightService && meizu21_backlightService->power(on);}\n'
# Service variable had a lowercase legacy name, retain external compatibility hooks.
s=s.replace('meizu21_backlightService','meizu21BacklightService') if 'meizu21BacklightService' in s else s
# The original service pointer is named houjiBacklightService.
s=s.replace('return meizu21_backlightService && meizu21_backlightService->power(on);','return meizu21BacklightService && meizu21BacklightService->power(on);')
(c/'MeizuBacklight.inc').write_text(s);shutil.copyfile(c/'MeizuBacklight.inc',arm/'MeizuBacklight.inc')
p=arm/'SweetFramebuffer.cpp';s=p.read_text().replace('#include "Meizu21Backlight.inc"','#include "MeizuBacklight.inc"')
s=s.replace('/* Meizu panel/backlight remains in its inherited firmware state. */','meizu21_backlight_start(this);')
if 'bool          fDisplayOn=true;' not in s:s=s.replace('int           fGpuSync=0,fGpuCache=0;','int           fGpuSync=0,fGpuCache=0;\n\tbool          fDisplayOn=true;')
needle='\tcase kSweetFBGetID:'
if 'case 12: /* iOS16.5 RequestPowerChange' not in s:
 s=s.replace(needle,'''    case 12: /* iOS16.5 RequestPowerChange -> scalar method12 */
        if(args->scalarInputCount!=1){ret=kIOReturnBadArgument;break;}
        if(!meizu_panel_power(args->scalarInput[0]!=0)){ret=kIOReturnNotReady;break;}
        __atomic_store_n(&fFB->fDisplayOn,args->scalarInput[0]!=0,__ATOMIC_RELEASE);
        fFB->setProperty("DisplayPowerState",args->scalarInput[0],32);
        break;
'''+needle)
needle=' struct UnlockGpu {int token;~UnlockGpu(){if(token>0)native_adreno_present_end();}} unlock{token};'
if 'if(!__atomic_load_n(&fDisplayOn' not in s:s=s.replace(needle,needle+'\n if(!__atomic_load_n(&fDisplayOn,__ATOMIC_ACQUIRE))return true;')
p.write_text(s)
print('Meizu M2461 OLED brightness-off/on and framebuffer power selector12 integrated')

# Selector72 is notification registration and can run twice per frame.
# Log each selector once, including selectors beyond the old 64-bit mask.
p=arm/'SweetFramebuffer.cpp';s=p.read_text()
s=s.replace('static uint64_t sweet_fb_logged;        /* selectors already logged (< 64) */','static uint64_t sweet_fb_logged[4]; /* first call per selector */')
s=s.replace('''\t\t\tchar name[32];
\t\t\tproc_selfname(name, sizeof(name));
\t\t\tIOLog("SWEET FB: %s notifications type %u %s\\n", name, type,
\t\t\t    args->scalarInput[0] ? "on" : "off");''','')
s=s.replace('''\tif (selector >= 64 || !(sweet_fb_logged & (1ULL << selector))) {
\t\tif (selector < 64) {
\t\t\tsweet_fb_logged |= 1ULL << selector;
\t\t}''','''\tif (selector < 256 && !(sweet_fb_logged[selector >> 6] & (1ULL << (selector & 63)))) {
\t\tsweet_fb_logged[selector >> 6] |= 1ULL << (selector & 63);''')
p.write_text(s)
