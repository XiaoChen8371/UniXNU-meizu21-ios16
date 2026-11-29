/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * PSCI warm-reset CNTKCTL event fields are not a known-zero boot contract.
 * XNU requests an unscaled CNTVCT bit; replace EVENTI and clear ECV EVNTIS.
 * All unrelated timer access controls are preserved.
 */
#ifndef MEIZU_CPU_TIMER_H
#define MEIZU_CPU_TIMER_H
#include <stdint.h>
static inline uint64_t meizuCpuEventControl(uint64_t previous,unsigned bit){
 return (previous & ~(UINT64_C(0xf0)|UINT64_C(1)<<17)) |
        ((uint64_t)bit<<4) | UINT64_C(0xc);
}
#endif
