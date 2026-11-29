/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Generated from this Meizu FDT. Values are requests, not measured clocks.
 * ARC/BCM packed words must be supplied by the live Meizu command database. */
#ifndef MEIZU_GPU_PROFILE_DATA_H
#define MEIZU_GPU_PROFILE_DATA_H
#include <stdint.h>
struct MeizuGpuOpp {uint32_t khz,level,bw;};
static const struct MeizuGpuOpp meizuGpuBin0[]={
 {231000u,52u,1u},
 {310000u,56u,1u},
 {366000u,60u,3u},
 {422000u,64u,5u},
 {500000u,80u,5u},
 {578000u,128u,5u},
 {629000u,144u,6u},
 {680000u,192u,7u},
 {720000u,224u,7u},
 {770000u,256u,7u},
 {834000u,320u,8u},
 {903000u,384u,8u},
 {950000u,416u,8u},
 {1000000u,416u,9u},
};
static const struct MeizuGpuOpp meizuGpuBin1[]={
 {231000u,52u,1u},
 {310000u,56u,1u},
 {366000u,60u,3u},
 {422000u,64u,5u},
 {500000u,80u,5u},
 {578000u,128u,5u},
 {629000u,144u,6u},
 {680000u,192u,7u},
 {720000u,224u,7u},
 {770000u,256u,7u},
 {834000u,320u,8u},
 {903000u,384u,9u},
};
static const struct MeizuGpuOpp meizuGmuOpps[]={
 {260000u,64u,0},
 {625000u,128u,0},
};
static const uint32_t meizuDdrBw[]={0u,2136718u,3000000u,6074218u,6671875u,8171875u,10687500u,12449218u,14398437u,16500000u};
static const uint32_t meizuCnocBw[]={0u,100u};
#endif
