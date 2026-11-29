// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef MEIZU21_SMP_GIC_H
#define MEIZU21_SMP_GIC_H
#include <stdint.h>
struct Meizu21GicSnapshot {
  uint64_t group1, pmr, sre, daif, vbar, timer_control, control;
  uint64_t highest_pending;
};
#ifdef __cplusplus
extern "C" {
#endif
extern struct Meizu21GicSnapshot meizu21_gic_snapshot[8];
extern uint32_t meizu21_gic_snapshot_ready[8];
void meizu21_smp_capture_gic(void);
#ifdef __cplusplus
}
#endif
#endif
