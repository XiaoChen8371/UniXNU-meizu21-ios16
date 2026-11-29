/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * A self-directed pthread SIGABRT bypasses Mach exception_triage. Record the
 * caller before delivering the signal. Never change the signal or user state.
 */
#if defined(ARM64_BOARD_CONFIG_SWEET)
#include "MeizuUiExit.h"
#include <arm/thread.h>
static void meizu_ui_self_abort(proc_t p){
 if(!meizu_ui_abort_wanted(p->p_comm,proc_getpid(p)))return;
 arm_saved_state_t *regs=find_user_regs(current_thread());
 if(!regs || !is_saved_state64(regs))return;
 struct MeizuUiExit note={0};
 note.pc=get_saved_state_pc(regs);note.lr=get_saved_state_lr(regs);
 note.slide=meizu_ui_shared_cache_slide();
 uint64_t fp=get_saved_state_fp(regs),frame[2];
 while(note.frame_count<12 && fp && !(fp&15)){
  if(copyin((user_addr_t)fp,frame,sizeof(frame)))break;
  note.frames[note.frame_count++]=frame[1];
  if(frame[0]<=fp || frame[0]-fp>1048576)break;
  fp=frame[0];
 }
 /* iOS 16.5 arm64 cache, verified from __crash_info sections. libc abort()
  * stores its message at +8; libc++abi may hold a more specific terminate
  * message. Read only annotations with the CrashReporter v5 layout. */
 static const uint64_t annotations[]={0x1defad9d0ULL,0x1dd13d928ULL};
 for(unsigned i=0;i<2;i++){
  uint64_t info[2]={0};size_t length=0;
  if(copyin((user_addr_t)(annotations[i]+note.slide),info,sizeof(info)) ||
     info[0]!=5 || !info[1])continue;
  int result=copyinstr((user_addr_t)info[1],note.description,sizeof(note.description),&length);
  note.description[sizeof(note.description)-1]=0;
  if((!result || result==ENAMETOOLONG) && note.description[0])break;
  note.description[0]=0;
 }
 note.description[sizeof(note.description)-1]=0;
 meizu_ui_abort_note(p->p_comm,proc_getpid(p),&note);
}
#endif
