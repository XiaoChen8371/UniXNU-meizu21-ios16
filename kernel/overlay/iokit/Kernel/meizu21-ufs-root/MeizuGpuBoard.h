/* SPDX-License-Identifier: MIT */
#ifndef MEIZU_GPU_BOARD_H
#define MEIZU_GPU_BOARD_H
class NativeAdrenoStatus;
namespace MeizuProvider {
bool selected();bool running();bool window(uint64_t,uint64_t);bool fencePending(uint32_t);
const NativeAdrenoStatus *status();IOReturn quiesce();IOReturn prepare();unsigned outstanding();bool inFlight();
void teardown(const char*,uint32_t,uint32_t);static void start();
}
#endif
