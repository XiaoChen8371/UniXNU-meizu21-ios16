/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Read-only SMEM metadata walker. Layout follows pinned QcomSmem.c; unrelated
 * partition bodies and item payloads are never read. No allocation or writes. */
#ifndef MEIZU21_SMEM_SURVEY_H
#define MEIZU21_SMEM_SURVEY_H
#include <stdint.h>

enum {Meizu21SmemOk=0, Meizu21SmemNoTable=-1, Meizu21SmemMissing=-2,
      Meizu21SmemInvalid=-3, Meizu21SmemReadFailed=-4, Meizu21SmemChanged=-5,
      Meizu21SmemBudget=-6};
typedef int (*Meizu21SmemRead32)(void *, uint32_t, uint32_t *);
typedef struct {
    Meizu21SmemRead32 read;
    void *context;
    uint32_t size, reads, limit, last_offset;
    int error;
} Meizu21SmemReader;
typedef struct {
    uint32_t offset, size, hosts, cacheline, uncached, cached;
} Meizu21SmemPart;

static int meizu21_smem_read(Meizu21SmemReader *r,uint32_t offset,uint32_t *value) {
    if(r->error)return 0;
    if(!r->read || !value || (offset&3) || r->size<4 || offset>r->size-4) {
        r->error=Meizu21SmemInvalid;return 0;
    }
    if(r->reads>=r->limit){r->error=Meizu21SmemBudget;return 0;}
    r->reads++;r->last_offset=offset;
    if(!r->read(r->context,offset,value)){r->error=Meizu21SmemReadFailed;return 0;}
    return 1;
}
static int meizu21_smem_part_header(Meizu21SmemReader *r,Meizu21SmemPart *p) {
    uint32_t magic,hosts,size,uncached,cached;
    if(!meizu21_smem_read(r,p->offset,&magic) || !meizu21_smem_read(r,p->offset+4,&hosts) ||
       !meizu21_smem_read(r,p->offset+8,&size) || !meizu21_smem_read(r,p->offset+12,&uncached) ||
       !meizu21_smem_read(r,p->offset+16,&cached))return r->error;
    if(magic!=0x54525024u || hosts!=p->hosts || size!=p->size ||
       uncached<32 || uncached>cached || cached>size || (uncached&7) || (cached&3))
        return Meizu21SmemInvalid;
    p->uncached=uncached;p->cached=cached;return Meizu21SmemOk;
}
static int meizu21_smem_partition_ro(Meizu21SmemReader *r,uint16_t host,uint16_t remote,Meizu21SmemPart *out) {
    if(!r||!out||r->size<0x2000||(r->size&0xfff))return Meizu21SmemNoTable;
    uint32_t toc=r->size-0x1000,magic,version,count;
    if(!meizu21_smem_read(r,toc,&magic)||!meizu21_smem_read(r,toc+4,&version)||
       !meizu21_smem_read(r,toc+8,&count))return r->error;
    if(magic!=0x434f5424u||version!=1||count>(0x1000u-32)/48)return Meizu21SmemNoTable;
    for(uint32_t i=0;i<count;i++) {
        uint32_t e=toc+32+i*48,hosts,offset,size,line;
        if(!meizu21_smem_read(r,e+12,&hosts))return r->error;
        uint16_t h0=(uint16_t)hosts,h1=(uint16_t)(hosts>>16);
        if(!((h0==host&&h1==remote)||(h1==host&&h0==remote)))continue;
        if(!meizu21_smem_read(r,e,&offset)||!meizu21_smem_read(r,e+4,&size)||
           !meizu21_smem_read(r,e+16,&line))return r->error;
        if(!offset||!size)continue;
        if(offset>toc||size>toc-offset||size<64||(offset&7)||(size&3))return Meizu21SmemInvalid;
        if(!line)line=8;
        if(line<8||line>size||(line&(line-1)))return Meizu21SmemInvalid;
        Meizu21SmemPart p={offset,size,hosts,line,0,0};
        int rc=meizu21_smem_part_header(r,&p);if(rc)return rc;
        uint32_t again;
        if(!meizu21_smem_read(r,toc+8,&again))return r->error;
        if(again!=count)return Meizu21SmemChanged;
        *out=p;return Meizu21SmemOk;
    }
    return Meizu21SmemMissing;
}
static int meizu21_smem_same_header(Meizu21SmemReader *r,const Meizu21SmemPart *p) {
    Meizu21SmemPart now=*p;int rc=meizu21_smem_part_header(r,&now);
    if(rc)return rc;
    return now.uncached==p->uncached&&now.cached==p->cached?Meizu21SmemOk:Meizu21SmemChanged;
}
static int meizu21_smem_item_ro(Meizu21SmemReader *r,const Meizu21SmemPart *p,uint16_t item,
                              uint32_t *offset,uint32_t *size) {
    if(!r||!p||!offset||!size||r->size<0x1000||p->offset>r->size-0x1000||
       p->size>r->size-0x1000-p->offset||p->size<64||(p->offset&7)||
       p->uncached<32||p->uncached>p->cached||p->cached>p->size||
       p->cacheline<8||p->cacheline>p->size||(p->cacheline&(p->cacheline-1)))return Meizu21SmemInvalid;
    int rc=meizu21_smem_same_header(r,p);if(rc)return rc;
    uint32_t at=32;
    while(at<p->uncached) {
        uint32_t tag,bytes,pads;
        if((at&7)||p->uncached-at<16)return Meizu21SmemInvalid;
        if(!meizu21_smem_read(r,p->offset+at,&tag)||!meizu21_smem_read(r,p->offset+at+4,&bytes)||
           !meizu21_smem_read(r,p->offset+at+8,&pads))return r->error;
        uint32_t pad_header=pads>>16,pad_data=pads&0xffff;
        uint64_t end=(uint64_t)at+16+pad_header+bytes;
        if((tag&0xffff)!=0xa5a5||pad_data>bytes||end>p->uncached||(end&7))return Meizu21SmemInvalid;
        if((tag>>16)==item) {
            uint32_t data=p->offset+at+16+pad_header;
            if(data&3)return Meizu21SmemInvalid;
            rc=meizu21_smem_same_header(r,p);if(rc)return rc;
            *offset=data;*size=bytes-pad_data;return Meizu21SmemOk;
        }
        at=(uint32_t)end;
    }
    uint32_t header=(16+p->cacheline-1)&~(p->cacheline-1);
    if(header>p->size)return Meizu21SmemInvalid;
    at=p->size-header;
    while(at>p->cached) {
        uint32_t tag,bytes,pads;
        if((at&3)||p->size-at<16)return Meizu21SmemInvalid;
        if(!meizu21_smem_read(r,p->offset+at,&tag)||!meizu21_smem_read(r,p->offset+at+4,&bytes)||
           !meizu21_smem_read(r,p->offset+at+8,&pads))return r->error;
        if((tag&0xffff)!=0xa5a5||bytes>at-p->cached||(pads&0xffff)>bytes)return Meizu21SmemInvalid;
        if((tag>>16)==item) {
            if((at-bytes)&3)return Meizu21SmemInvalid;
            rc=meizu21_smem_same_header(r,p);if(rc)return rc;
            *offset=p->offset+at-bytes;*size=bytes-(pads&0xffff);return Meizu21SmemOk;
        }
        if((uint64_t)bytes+header>at)return Meizu21SmemInvalid;
        at-=bytes+header;
    }
    return Meizu21SmemMissing;
}
#endif
