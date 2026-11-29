/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Passive, bounded RAM records. A failed compositor exit permits its next
 * incarnation to use the existing software path; successful discovery closes
 * never trigger this policy. No signal, exception or exit status is changed.
 */
#include "MeizuUiExit.h"
static LCK_GRP_DECLARE(meizu_ui_exit_group,"meizu-ui-exit");
static LCK_SPIN_DECLARE(meizu_ui_exit_lock,&meizu_ui_exit_group);
static const char *const meizu_ui_names[]={"backboardd","SpringBoard","chronod","mediaserverd"};
static struct MeizuUiExit meizu_ui_exits[4],meizu_ui_pending[4];
static int meizu_ui_attempt_pid[4];
static int meizu_ui_role(const char *name){
 for(unsigned i=0;i<4;i++)if(!strcmp(name,meizu_ui_names[i]))return (int)i;
 return -1;
}
void meizu_ui_gpu_attempt(const char *name,int pid){
 int role=meizu_ui_role(name);if(role<0)return;
 lck_spin_lock(&meizu_ui_exit_lock);
 if(meizu_ui_attempt_pid[role]!=pid){meizu_ui_attempt_pid[role]=pid;memset(&meizu_ui_pending[role],0,sizeof(meizu_ui_pending[role]));}
 lck_spin_unlock(&meizu_ui_exit_lock);
}
int meizu_ui_gpu_disabled(const char *name){
 int role=meizu_ui_role(name);return role>=0 && __atomic_load_n(&meizu_ui_exits[role].disabled,__ATOMIC_ACQUIRE);
}
int meizu_ui_abort_wanted(const char *name,int pid){
 int role=meizu_ui_role(name);if(role<0)return 0;
 lck_spin_lock(&meizu_ui_exit_lock);
 int wanted=meizu_ui_attempt_pid[role]==pid && !meizu_ui_pending[role].frame_count;
 lck_spin_unlock(&meizu_ui_exit_lock);return wanted;
}
void meizu_ui_abort_note(const char *name,int pid,const struct MeizuUiExit *note){
 int role=meizu_ui_role(name);if(role<0 || !note)return;
 lck_spin_lock(&meizu_ui_exit_lock);
 if(meizu_ui_attempt_pid[role]==pid && !meizu_ui_pending[role].frame_count){
  struct MeizuUiExit *e=&meizu_ui_pending[role];
  e->pc=note->pc;e->lr=note->lr;e->slide=note->slide;
  e->frame_count=note->frame_count<12?note->frame_count:12;
  memcpy(e->frames,note->frames,sizeof(e->frames));
  strlcpy(e->description,note->description,sizeof(e->description));
 }
 lck_spin_unlock(&meizu_ui_exit_lock);
}
void meizu_ui_exception_note(const char *name,int pid,uint64_t exception,uint64_t code,
                              uint64_t address,uint64_t pc,uint64_t lr,uint64_t slide){
 int role=meizu_ui_role(name);if(role<0)return;
 lck_spin_lock(&meizu_ui_exit_lock);
 if(meizu_ui_attempt_pid[role]==pid && !meizu_ui_pending[role].exception){
  struct MeizuUiExit *e=&meizu_ui_pending[role];
  e->exception=exception;e->code=code;e->address=address;e->pc=pc;e->lr=lr;e->slide=slide;
 }
 lck_spin_unlock(&meizu_ui_exit_lock);
}
static void meizu_ui_exit_note(proc_t p,int status,const struct os_reason *reason){
 int mode=0;PE_parse_boot_argn("meizu_gmu_start",&mode,sizeof(mode));if(mode!=5)return;
 int role=meizu_ui_role(p->p_comm);if(role<0)return;
 // Exit reason storage belongs to the still-live proc at this hook.
 char text[160]={0};const char *description=exit_reason_get_string_desc((os_reason_t)reason);
 if(description)strlcpy(text,description,sizeof(text));
 lck_spin_lock(&meizu_ui_exit_lock);
 if(meizu_ui_attempt_pid[role]==proc_getpid(p)){
  struct MeizuUiExit *e=&meizu_ui_exits[role];
  if(!e->pid || (!e->status && status)){
   unsigned count=e->count;*e=meizu_ui_pending[role];e->count=count;
   e->pid=proc_getpid(p);e->status=(uint32_t)status;
   e->reason_namespace=reason?reason->osr_namespace:0;e->reason_code=reason?reason->osr_code:0;
   if(text[0])strlcpy(e->description,text,sizeof(e->description));
  }
  e->count++;
  if(status && role<2)__atomic_store_n(&e->disabled,1,__ATOMIC_RELEASE);
 }
 lck_spin_unlock(&meizu_ui_exit_lock);
}
int meizu_ui_exit_snapshot(unsigned index,struct MeizuUiExit *out){
 if(index>=4 || !out)return 0;
 lck_spin_lock(&meizu_ui_exit_lock);*out=meizu_ui_exits[index];lck_spin_unlock(&meizu_ui_exit_lock);
 return out->count!=0;
}
