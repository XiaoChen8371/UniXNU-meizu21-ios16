// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
enum class Meizu21SurfaceUseResult { Updated, Underflow, Overflow };
static inline Meizu21SurfaceUseResult meizu21SurfaceUseAdjust(volatile uint64_t *value,
                                                         bool up,uint64_t &after) {
    uint64_t old=__atomic_load_n(value,__ATOMIC_ACQUIRE);
    for(;;){
        if(up && old==UINT64_MAX){after=old;return Meizu21SurfaceUseResult::Overflow;}
        if(!up && old==0){after=0;return Meizu21SurfaceUseResult::Underflow;}
        uint64_t next=up?old+1:old-1;
        if(__atomic_compare_exchange_n(value,&old,next,true,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE)){
            after=next;return Meizu21SurfaceUseResult::Updated;
        }
    }
}
