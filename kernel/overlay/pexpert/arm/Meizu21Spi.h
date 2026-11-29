/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef MEIZU21_SPI_H
#define MEIZU21_SPI_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
enum {Meizu21SpiOk=0,Meizu21SpiNotReady=-1,Meizu21SpiArgument=-2,Meizu21SpiBusy=-3,
      Meizu21SpiTimeout=-4,Meizu21SpiReadback=-5};
int meizu21_spi_attach(uint32_t intid,int edge,void (*handler)(void *),void *context,
                     uint32_t *readback,uint64_t *router);
int meizu21_spi_dispatch(uint32_t intid);
uint64_t meizu21_spi_count(uint32_t intid);
#ifdef __cplusplus
}
#endif
#endif
