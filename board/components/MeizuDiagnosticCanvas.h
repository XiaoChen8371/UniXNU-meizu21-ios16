/* SPDX-License-Identifier: MIT
 * Direct scanout text. No console/logger output can overwrite this canvas.
 * Uses XNU's ISO Latin-1 bitmap (Ka-Ping Yee, freely usable for any purpose).
 */
#pragma once
#include <stdint.h>
static inline void meizuDiagnosticCanvas(uint32_t *pixels,unsigned width,unsigned height,
                                        unsigned rowBytes,const unsigned char *font,const char *text){
 const unsigned scale=2,margin=24,cellW=8*scale,cellH=16*scale;
 for(unsigned y=0;y<height;y++){
  uint32_t *row=(uint32_t*)((uintptr_t)pixels+(uintptr_t)y*rowBytes);
  for(unsigned x=0;x<width;x++)row[x]=0x00101820;
 }
 unsigned x=margin,y=margin;
 for(const unsigned char *p=(const unsigned char*)text;*p;p++){
  if(*p=='\r')continue;
  if(*p=='\n' || x+cellW>width-margin){x=margin;y+=cellH;if(*p=='\n')continue;}
  if(y+cellH>height-margin)break;
  for(unsigned gy=0;gy<16;gy++)for(unsigned gx=0;gx<8;gx++)if(font[(unsigned)*p*16+gy]&(1u<<gx))
   for(unsigned dy=0;dy<scale;dy++){
    uint32_t *row=(uint32_t*)((uintptr_t)pixels+(uintptr_t)(y+gy*scale+dy)*rowBytes);
    for(unsigned dx=0;dx<scale;dx++)row[x+gx*scale+dx]=0x00ffffff;
   }
  x+=cellW;
 }
}
