from pathlib import Path
r=Path(__file__).resolve().parents[2];p=r/'native/xnu-meizu21/iokit/Kernel/meizu21-ufs-root/Meizu21UfsRead.cpp';s=p.read_text()
needle='extern "C" void meizu21_ufs_root_attach(void) {\n'
if 'meizu_hardware_diag' not in s:
 s=s.replace(needle,'extern "C" void meizu_keys_start(void);\n'+needle+(r/'native/meizu21/components/MeizuHardwareDiag.inc').read_text(),1)
p.write_text(s)
