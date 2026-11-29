// SPDX-License-Identifier: MIT
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace meizu21_device_limits {
// The target's Objective-C _limits metadata defines layout; values must come
// from the same runtime answers used by the device's scalar selectors.
// Collect writes first: a mismatched ABI cannot leave a half-written record.
template<class Answer>
inline bool populateCounts(void *record,size_t bytes,const char *encoding,
                           Answer answer,unsigned *written=nullptr){
 if(!record || !encoding || *encoding++!='{')return false;
 while(*encoding && *encoding!='=' && *encoding!='}')++encoding;
 if(*encoding++!='=')return false;
 struct Write {size_t offset;uint64_t value;unsigned size;};
 Write writes[96];unsigned count=0;
 size_t offset=0,alignment=1;
 while(*encoding && *encoding!='}'){
  if(*encoding++!='"')return false;
  const char *name=encoding;
  while(*encoding && *encoding!='"')++encoding;
  if(*encoding++!='"')return false;
  size_t length=size_t(encoding-name-1);
  const char type=*encoding++;
  if(type!='I' && type!='f' && type!='Q')return false;
  size_t size=type=='Q'?8:4;
  if(size>alignment)alignment=size;
  if(offset>SIZE_MAX-(size-1))return false;
  offset=(offset+size-1)&~(size-1);
  if(offset>bytes || size>bytes-offset)return false;
  if(type!='f'){
   char selector[128];
   if(length>=sizeof(selector))return false;
   memcpy(selector,name,length);selector[length]=0;
   uint64_t value=0;
   if(answer(selector,value)){
    if((type=='I' && value>UINT32_MAX) || count==96)return false;
    writes[count++]={offset,value,(unsigned)size};
   }
  }
  offset+=size;
 }
 if(*encoding!='}' || encoding[1] || offset>SIZE_MAX-(alignment-1) ||
    ((offset+alignment-1)&~(alignment-1))!=bytes)return false;
 for(unsigned i=0;i<count;i++){
  uint8_t *dest=static_cast<uint8_t*>(record)+writes[i].offset;
  if(writes[i].size==8)memcpy(dest,&writes[i].value,8);
  else {uint32_t value=(uint32_t)writes[i].value;memcpy(dest,&value,4);}
 }
 if(written)*written=count;
 return true;
}
}
