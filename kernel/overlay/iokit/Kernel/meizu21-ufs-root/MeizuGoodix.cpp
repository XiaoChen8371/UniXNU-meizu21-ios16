// SPDX-License-Identifier: BSD-2-Clause-Patent
// Standalone native Meizu touch. No UFS root or userdata dependency.
#include <IOKit/IOLib.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSSharedPtr.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <pexpert/pexpert.h>
static uintptr_t mapPhys(uint64_t physical,uint64_t length,OSSharedPtr<IOMemoryMap> &keep) {
  IODeviceMemory *memory=IODeviceMemory::withRange(physical,length);
  if(!memory)return 0;
  keep=OSSharedPtr<IOMemoryMap>(memory->map(kIOMapAnywhere|kIOMapInhibitCache),OSNoRetain);
  memory->release();return keep?static_cast<uintptr_t>(keep->getVirtualAddress()):0;
}
#include "MeizuTouchProbe.inc"
#include "MeizuGoodixDriver.inc"
