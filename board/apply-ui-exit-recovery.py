#!/usr/bin/env python3
"""Keep actual UI faults across restart and permit compositor software recovery."""
from pathlib import Path
import shutil
r=Path(__file__).resolve().parents[2];x=r/'native/xnu-meizu21';c=r/'native/meizu21/components'
for folder in (x/'bsd/kern',x/'osfmk/kern',x/'iokit/Kernel/meizu21-ufs-root'):
 shutil.copyfile(c/'MeizuUiExit.h',folder/'MeizuUiExit.h')
shutil.copyfile(c/'MeizuUiExit.inc',x/'bsd/kern/MeizuUiExit.inc')
shutil.copyfile(c/'MeizuUiAbort.inc',x/'bsd/kern/MeizuUiAbort.inc')
p=x/'bsd/kern/kern_sig.c';s=p.read_text()
if '#include "MeizuUiAbort.inc"' not in s:
 anchor='int\n__pthread_kill('
 assert s.count(anchor)==1
 s=s.replace(anchor,'#include "MeizuUiAbort.inc"\n\n'+anchor)
 anchor='\tif (signum) {\n\t\tpsignal_uthread(target_act, signum);'
 hook='''#if defined(ARM64_BOARD_CONFIG_SWEET)
    if(signum==SIGABRT && target_act==current_thread())meizu_ui_self_abort(p);
#endif
'''
 assert s.count(anchor)==1;s=s.replace(anchor,hook+anchor)
p.write_text(s)
p=x/'bsd/kern/kern_exit.c';s=p.read_text()
if '#include "MeizuUiExit.inc"' not in s:
 s=s.replace('#include "Meizu21ExitObserver.inc"','#include "Meizu21ExitObserver.inc"\n#include "MeizuUiExit.inc"')
 s=s.replace('    meizu21_location_exit_observe(p, rv, exit_reason);','    meizu21_location_exit_observe(p, rv, exit_reason);\n    meizu_ui_exit_note(p, rv, exit_reason);')
p.write_text(s)
p=x/'osfmk/kern/exception.c';s=p.read_text()
if '#include "MeizuUiExit.h"' not in s:
 s=s.replace('int debug4k_panic_on_exception = 0;','#if defined(ARM64_BOARD_CONFIG_SWEET)\n#include "MeizuUiExit.h"\n#include <vm/vm_shared_region.h>\n#include <arm/thread.h>\n#endif\nint debug4k_panic_on_exception = 0;')
 anchor='\treturn exception_triage_thread(exception, code, codeCnt, thread);'
 hook='''#if defined(ARM64_BOARD_CONFIG_SWEET) && defined(MACH_BSD)
    void *meizuProc=get_bsdtask_info(task);
    arm_saved_state_t *meizuRegs=find_user_regs(thread);
    if(meizuProc && meizuRegs && is_saved_state64(meizuRegs)) {
        uint64_t meizuSlide=0;vm_shared_region_t meizuSr=vm_shared_region_get(task);
        if(meizuSr){meizuSlide=meizuSr->sr_slide;vm_shared_region_deallocate(meizuSr);}
        meizu_ui_exception_note(proc_name_address(meizuProc),proc_pid(meizuProc),exception,
            code[0],codeCnt>1?code[1]:0,get_saved_state_pc(meizuRegs),get_saved_state_lr(meizuRegs),meizuSlide);
    }
#endif
'''
 assert s.count(anchor)==1;s=s.replace(anchor,hook+anchor)
p.write_text(s)
p=x/'osfmk/kern/exception.c';s=p.read_text()
if 'meizu_ui_shared_cache_slide(void)' not in s:
 anchor='int debug4k_panic_on_exception = 0;'
 helper='''#if defined(ARM64_BOARD_CONFIG_SWEET)
uint64_t meizu_ui_shared_cache_slide(void){
 uint64_t slide=0;vm_shared_region_t sr=vm_shared_region_get(current_task());
 if(sr){slide=sr->sr_slide;vm_shared_region_deallocate(sr);}return slide;
}
#endif
'''
 assert s.count(anchor)==1;s=s.replace(anchor,helper+anchor)
p.write_text(s)
p=x/'iokit/Kernel/meizu21-ufs-root/Adreno740/NativeAdrenoPublish.cpp';s=p.read_text()
if '#include "../MeizuUiExit.h"' not in s:
 s=s.replace('#include "NativeAdrenoIssuerTrace.h"','#include "NativeAdrenoIssuerTrace.h"\n#include "../MeizuUiExit.h"\nextern "C" int proc_selfpid(void);')
 anchor='    shiftName(native_adreno_metal_diag.opener);'
 hook='''    if(type==NativeAdrenoPluginOpenType){
        int mode=0;PE_parse_boot_argn("meizu_gmu_start",&mode,sizeof(mode));
        if(mode==5){
            char name[20]={};proc_selfname(name,sizeof(name));
            if(meizu_ui_gpu_disabled(name))return kIOReturnNotReady;
            meizu_ui_gpu_attempt(name,proc_selfpid());
        }
    }
'''
 assert s.count(anchor)==1;s=s.replace(anchor,hook+anchor)
s=s.replace('            extern int proc_selfpid(void);\n','')
if 'extern "C" int proc_selfpid(void);' not in s:s=s.replace('#include "../MeizuUiExit.h"','#include "../MeizuUiExit.h"\nextern "C" int proc_selfpid(void);')
p.write_text(s)
