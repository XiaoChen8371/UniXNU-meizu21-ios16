/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef MEIZU_ZAP_REPORT_H
#define MEIZU_ZAP_REPORT_H
#include <stdint.h>
#include <stddef.h>
#define MEIZU_ZAP_PROPERTY "meizu,gpu-zap-memory"
#define MEIZU_ZAP_REPORT_BYTES 88u
#define MEIZU_ZAP_READY 1u
struct MeizuZapReport {
 uint32_t magic,version,bytes,flags;
 uint64_t raw_base,raw_bytes,metadata;
 uint64_t target_page,target_gpu,target_bytes;
 uint64_t kernel_base,kernel_bytes;
 uint32_t status,crc;
};
static inline uint32_t meizuZapReportCrc(const struct MeizuZapReport *r){
 const uint8_t *p=(const uint8_t*)r;uint32_t c=~0u;
 for(size_t i=0;i<offsetof(struct MeizuZapReport,crc);i++){c^=p[i];for(unsigned j=0;j<8;j++)c=(c>>1)^(0xedb88320u&(0u-(c&1)));}
 return ~c;
}
static inline int meizuZapReportValid(const struct MeizuZapReport *r){
 if(!r || sizeof(*r)!=MEIZU_ZAP_REPORT_BYTES || r->magic!=0x31525a4d || r->version!=1 || r->bytes!=sizeof(*r) || r->crc!=meizuZapReportCrc(r))return 0;
 if(r->status || r->flags!=MEIZU_ZAP_READY || !r->raw_base || r->raw_bytes!=7*4096 || r->raw_base>UINT64_C(0x100000000)-r->raw_bytes || (r->metadata&16383) || r->metadata<r->raw_base || r->metadata-r->raw_base>r->raw_bytes-16384)return 0;
 if(r->target_page!=0x9b098000 || r->target_gpu!=0x9b09a000 || r->target_bytes!=8192)return 0;
 if(r->metadata<r->target_page+16384 && r->target_page<r->metadata+16384)return 0;
 if(!r->kernel_bytes || r->kernel_base>UINT64_MAX-r->kernel_bytes)return 0;
 return !(r->metadata<r->kernel_base+r->kernel_bytes && r->kernel_base<r->metadata+16384);
}
#endif
