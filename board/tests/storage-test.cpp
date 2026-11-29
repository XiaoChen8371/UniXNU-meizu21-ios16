// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <stdint.h>
#include <string.h>
#include <assert.h>
#include <stdio.h>
#include <initializer_list>
#include "../components/MeizuGpt.h"
#include "../../xnu-meizu21/iokit/Kernel/meizu21-ufs-root/Meizu21RootPolicy.h"
static void le32(uint8_t *p,uint32_t v){for(unsigned i=0;i<4;i++)p[i]=v>>(8*i);}
static void le64(uint8_t *p,uint64_t v){for(unsigned i=0;i<8;i++)p[i]=v>>(8*i);}
static void crc(uint8_t *h,uint8_t *e){le32(h+88,mzCrc(e,4096));le32(h+16,mzCrc(h,92,true));}
static void be32(uint8_t *p,uint32_t v){for(unsigned i=0;i<4;i++)p[i]=v>>(24-8*i);}
int main(){
 uint8_t h[4096]={},e[16384]={};memcpy(h,"EFI PART",8);le32(h+8,0x10000);le32(h+12,92);le64(h+24,1);le64(h+40,6);le64(h+48,61000000);le64(h+72,2);le32(h+80,32);le32(h+84,128);
 e[0]=1;le64(e+32,2580000);le64(e+40,2580000+58301843ULL-1);const char *name="userdata";for(unsigned i=0;name[i];i++)e[56+2*i]=name[i];crc(h,e);
 uint32_t first=0;assert(!meizuUserdata(h,e,sizeof(e),&first)&&first==2580000);kMeizu21RootFirst=first;
 uint8_t command[32]={1,0x20};be32(command+12,4096);command[16]=0x2a;command[24]=1;
 be32(command+18,first);assert(meizu21UfsRootCommandAllowed(command,32,1,4096,true,true));
 be32(command+18,first+kMeizu21RootBlocks-1);assert(meizu21UfsRootCommandAllowed(command,32,1,4096,true,true));
 for(uint32_t lba:{0u,1024u,first-1,first+kMeizu21RootBlocks}){be32(command+18,lba);assert(!meizu21UfsRootCommandAllowed(command,32,1,4096,true,true));}
 be32(command+18,first);assert(!meizu21UfsRootCommandAllowed(command,32,1,4096,true,false));
 e[64]^=1;assert(meizuUserdata(h,e,sizeof(e),&first));e[64]^=1;
 e[128]=1;le64(e+128+32,2580001);le64(e+128+40,2580010);crc(h,e);assert(meizuUserdata(h,e,sizeof(e),&first));
 puts("PASS: GPT CRC/userdata identity, overlap rejection and real native write policy bounded to userdata root");
}
