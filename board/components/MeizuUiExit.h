/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef MEIZU_UI_EXIT_H
#define MEIZU_UI_EXIT_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
struct MeizuUiExit {
 uint32_t count,pid,status,reason_namespace,disabled;
 uint64_t reason_code,exception,code,address,pc,lr,slide;
 uint32_t frame_count;
 uint64_t frames[12];
 char description[384];
};
void meizu_ui_gpu_attempt(const char *,int);
int meizu_ui_gpu_disabled(const char *);
void meizu_ui_exception_note(const char *,int,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t);
int meizu_ui_abort_wanted(const char *,int);
void meizu_ui_abort_note(const char *,int,const struct MeizuUiExit *);
uint64_t meizu_ui_shared_cache_slide(void);
int meizu_ui_exit_snapshot(unsigned,struct MeizuUiExit *);
#ifdef __cplusplus
}
#endif
#endif
