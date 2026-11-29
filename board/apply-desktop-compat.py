#!/usr/bin/env python3
"""Allow the development-root UI library in four explicit native executables."""
from pathlib import Path
r=Path(__file__).resolve().parents[2];p=r/'native/xnu-meizu21/bsd/kern/sweet_amfi.c'
s=p.read_text()
if '#include <pexpert/pexpert.h>' not in s:s=s.replace('#include <kern/debug.h>','#include <kern/debug.h>\n#include <pexpert/pexpert.h>')
if 'int error;\n\tint meizu_ui = 0;' not in s:s=s.replace('int32_t ignored = 0;\n\tint error;', 'int32_t ignored = 0;\n\tint error;\n\tint meizu_ui = 0;')
old='''\tif (proc_pidpathinfo_internal(p, 0, path, sizeof(path), &ignored) != 0 ||
\t    memchr(path, '\\0', sizeof(path)) == NULL ||
\t    !meizu21_system_app_path(path)) return ENOPOLICY;'''
new='''\tif (proc_pidpathinfo_internal(p, 0, path, sizeof(path), &ignored) != 0 ||
\t    memchr(path, '\\0', sizeof(path)) == NULL) return ENOPOLICY;
\t/* Local development root: path variables only for the four UI jobs whose
\t * bootstrap plists specify our image-bound compatibility library. */
\tPE_parse_boot_argn("meizu_ui_compat", &meizu_ui, sizeof(meizu_ui));
\tmeizu_ui = meizu_ui == 1 &&
\t    (!strcmp(path,"/usr/libexec/backboardd") ||
\t     !strcmp(path,"/usr/libexec/containermanagerd") ||
\t     !strcmp(path,"/usr/libexec/containermanagerd_system") ||
\t     !strcmp(path,"/System/Library/CoreServices/SpringBoard.app/SpringBoard"));
\tif (!meizu21_system_app_path(path) && !meizu_ui) return ENOPOLICY;
\tif (meizu_ui) permissions |= 2; /* dyld1042: ALLOW_PATH_VARS; no failed-insert allowance */'''
if old in s:s=s.replace(old,new)
elif 'if (meizu_ui) permissions |= 2;' not in s:raise SystemExit('AMFI insertion point differs')
s=s.replace('permissions=1\\n", name','permissions=%llu\\n", name, permissions')
p.write_text(s)
print('Native development-root UI dyld permission applied; other processes unchanged.')

import shutil
shutil.copyfile(r/'native/meizu21/components/MeizuContainerPath.h',p.parent/'MeizuContainerPath.h')
s=p.read_text()
if '#include "MeizuContainerPath.h"' not in s:s=s.replace('#include "Meizu21TccCompatibility.h"','#include "Meizu21TccCompatibility.h"\n#include "MeizuContainerPath.h"')
anchor='\tswitch (call) {\n\tcase 5:'
new='''\tint meizu_ui = 0;
\tPE_parse_boot_argn("meizu_ui_compat", &meizu_ui, sizeof(meizu_ui));
\tif (meizu_ui == 1 && call == 4) return meizu_container_path(arg);
\tif (meizu_ui == 1 && call == 0x43) return 0;
\tswitch (call) {
\tcase 5:'''
if 'call == 4) return meizu_container_path' not in s:
 if anchor not in s:raise SystemExit('Native sandbox insertion point differs')
 s=s.replace(anchor,new)
p.write_text(s)

# Add the library after argv/env extraction: launchd rejects DYLD entries in job plists.
p=r/'native/xnu-meizu21/bsd/kern/kern_exec.c';s=p.read_text()
if 'const char *names[] = {"backboardd"' not in s:
 anchor='\t/* Save space for envv[] NULL terminator */'
 assert s.count(anchor)==1
 s=s.replace(anchor,(r/'native/meizu21/components/MeizuExecUi.inc').read_text()+anchor)
 p.write_text(s)

# The media server also loads the image-bound HEIC compatibility hook.
p=r/'native/xnu-meizu21/bsd/kern/sweet_amfi.c';s=p.read_text()
needle='!strcmp(path,"/usr/libexec/containermanagerd_system") ||'
if '!strcmp(path,"/usr/sbin/mediaserverd") ||' not in s:
 assert needle in s;s=s.replace(needle,needle+'\n\t     !strcmp(path,"/usr/sbin/mediaserverd") ||',1)
p.write_text(s)
p=r/'native/xnu-meizu21/bsd/kern/kern_exec.c';s=p.read_text()
a=s.index('#if defined(ARM64_BOARD_CONFIG_SWEET)\n\tint meizu_ui = 0;');b=s.index('#endif',a)+len('#endif')
s=s[:a]+(r/'native/meizu21/components/MeizuExecUi.inc').read_text().rstrip()+s[b:];p.write_text(s)

# The exec injection and dyld path-variable gates must cover the same jobs.
p=r/'native/xnu-meizu21/bsd/kern/sweet_amfi.c';s=p.read_text()
needle='!strcmp(path,"/usr/sbin/mediaserverd") ||'
extra=['/System/Library/PrivateFrameworks/ChronoCore.framework/Support/chronod','/System/Library/PrivateFrameworks/SessionCore.framework/Support/liveactivitiesd','/Applications/PosterBoard.app/PosterBoard']
for path in extra:
 if '!strcmp(path,"'+path+'") ||' not in s:
  s=s.replace(needle,needle+'\n\t     !strcmp(path,"'+path+'") ||',1)
p.write_text(s)

# ExtensionKit asks AMFI op 0x60 ("query boot-arg state", amfi_interface_query_bootarg_state in libamfi).
# Unless one of the bits 0x86 comes back it wants AMFI's IOKit service to verify the signature of
# /System/Library/xpc/extensions.plist(.sig). There is no such service here, so the table of extension
# points is never read: LaunchServices knows no NSExtension point and refuses every widget and poster
# extension at registration, pkd builds no point records (QEMU d31-d34: 0 widgetkit/posterkit extensions,
# one ExtensionKit plug-in only). This kernel enforces no signatures, so "not enforcing" is the true answer.
# Same finding as the hakios reference kernel (xnu/files/bsd/kern/kern_minimac.c).
p=r/'native/xnu-meizu21/bsd/kern/sweet_amfi.c';s=p.read_text()
needle='\tif (call != 0x5a) return ENOPOLICY;\n'
handler=('\tif (call == 0x60) { /* boot-arg state: AMFI not enforcing (bits 0x86) */\n'
 '\t\tstatic int logged;\n'
 '\t\tuint64_t state = 0x86;\n'
 '\t\tif (!logged) { logged = 1; printf("SWEET AMFI: boot-arg state query from %s answered not-enforcing (0x86)\\n", p->p_name); }\n'
 '\t\treturn copyout(&state, arg, sizeof(state));\n'
 '\t}\n')
if handler not in s:
 assert s.count(needle)==1
 s=s.replace(needle,handler+needle,1)
p.write_text(s)
