/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef MEIZU_RAM_H
#define MEIZU_RAM_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
extern unsigned meizu_ram_enabled;
uint64_t meizu_ram_bytes(void);
uint64_t meizu_ram_extra_bytes(void);
int meizu_ram_contains(uint64_t);
int meizu_ram_span(uint64_t,uint64_t);
int meizu_ram_intersects(uint64_t,uint64_t);
uint64_t meizu_ram_index(uint64_t);
uint64_t meizu_ram_address(uint64_t);
uint64_t meizu_ram_limit(uint64_t);
uint64_t meizu_ram_vm_ppnum(uint64_t,uint64_t);
unsigned meizu_ram_memmap(const void **map);
unsigned meizu_ram_bank(unsigned i,uint64_t *base,uint64_t *bytes);
#ifdef __cplusplus
}
#endif
#endif
