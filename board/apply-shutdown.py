#!/usr/bin/env python3
from pathlib import Path
r=Path(__file__).resolve().parents[2];p=r/'native/xnu-meizu21/iokit/Kernel/arm/SweetPlatformExpert.cpp';s=p.read_text()
if 'int haltRestart(unsigned int type)' not in s:s=s.replace('\tbool start(IOService *provider) APPLE_KEXT_OVERRIDE;','\tbool start(IOService *provider) APPLE_KEXT_OVERRIDE;\n\tint haltRestart(unsigned int type) APPLE_KEXT_OVERRIDE;')
if 'SweetPlatformExpert::haltRestart' not in s:
 marker='void\nSweetPlatformExpert::getUTCTimeOfDay'
 s=s.replace(marker,'''/* Actual Meizu FDT: arm,psci-1.0, SMC conduit. Terminal requests must
 * not fall through the unimplemented generic PE_halt_restart callback. */
int SweetPlatformExpert::haltRestart(unsigned int type) {
 bool off=type==kPEHaltCPU || type==kPEUPSDelayHaltCPU;
 bool reset=type==kPERestartCPU || type==kPEPanicRestartCPU || type==kPEPanicRestartCPUNoCallouts;
 if(!off && !reset)return IODTPlatformExpert::haltRestart(type);
 IOLog("MEIZU POWER: %s via PSCI after OS shutdown notifications\\n",off?"SYSTEM_OFF":"SYSTEM_RESET");
 register uint64_t x0 __asm__("x0")=off?0x84000008u:0x84000009u;
 __asm__ volatile("dsb sy\\n\\tsmc #0\\n\\tisb" : "+r"(x0) ::
  "x1","x2","x3","x4","x5","x6","x7","x8","x9","x10","x11","x12","x13","x14","x15","x16","x17","cc","memory");
 IOLog("MEIZU POWER: terminal PSCI call returned %llx; stopped, no restart fallback\\n",x0);
 for(;;)__asm__ volatile("wfi");
}

'''+marker)
p.write_text(s)

# Repair older generated trees as well: ';' starts an assembler comment on
# the Darwin target, so the old one-line string silently omitted SMC/ISB.
s=p.read_text().replace('"dsb sy; smc #0; isb"','"dsb sy\\n\\tsmc #0\\n\\tisb"')
p.write_text(s)

p=r/'native/xnu-meizu21/iokit/Kernel/IOPlatformExpert.cpp';s=p.read_text()
anchor='''#if !defined(__x86_64__)
	/* 30 seconds has elapsed - panic */'''
replacement='''#if !defined(__x86_64__)
    // On this Meizu development platform, a stalled PM notification must
    // preserve the user's terminal request. BSD has already shut down the
    // filesystem before PEHaltRestart arms this watchdog. Leave the standard
    // panic policy unchanged for every other platform.
    int meizuTerminal=0;
    PE_parse_boot_argn("meizu_native_apfs",&meizuTerminal,sizeof(meizuTerminal));
    unsigned requested=(unsigned)(uintptr_t)p0;
    if(meizuTerminal==1 && gIOPlatform &&
       (requested==kPEHaltCPU || requested==kPEUPSDelayHaltCPU || requested==kPERestartCPU)) {
        IOLog("MEIZU POWER: PM notifications timed out; completing requested %s, no panic/reset substitution\\n",
              requested==kPERestartCPU?"restart":"power-off");
        gIOPlatform->haltRestart(requested);
    }
	/* 30 seconds has elapsed - panic */'''
if 'PM notifications timed out; completing requested' not in s:
 assert s.count(anchor)==1
 s=s.replace(anchor,replacement)
p.write_text(s)

p=r/'native/xnu-meizu21/iokit/Kernel/IOPMrootDomain.cpp';s=p.read_text()
if 'PM queue did not quiesce in 5s' not in s:
 assert s.count('\t\t\twhile (!gPMQuiesced) {\n\t\t\t\tIOLockSleep(gPMHaltLock, &gPMQuiesced, THREAD_UNINT);\n\t\t\t}')==1
 s=s.replace('\t\t\twhile (!gPMQuiesced) {\n\t\t\t\tIOLockSleep(gPMHaltLock, &gPMQuiesced, THREAD_UNINT);\n\t\t\t}','            int meizuTerminal=0;PE_parse_boot_argn("meizu_native_apfs",&meizuTerminal,sizeof(meizuTerminal));\n            AbsoluteTime meizuDeadline;clock_interval_to_deadline(5,kSecondScale,&meizuDeadline);\n            while (!gPMQuiesced) {\n                if(meizuTerminal==1){\n                    int waited=IOLockSleepDeadline(gPMHaltLock,&gPMQuiesced,meizuDeadline,THREAD_UNINT);\n                    if(waited==THREAD_TIMED_OUT){\n                        IOLog("MEIZU POWER: PM queue did not quiesce in 5s; retained memory, continuing terminal platform shutdown\\n");\n                        break;\n                    }\n                }else IOLockSleep(gPMHaltLock,&gPMQuiesced,THREAD_UNINT);\n            }')
p.write_text(s)
