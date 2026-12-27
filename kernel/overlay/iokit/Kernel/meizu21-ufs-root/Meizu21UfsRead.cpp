#if defined(ARM64_BOARD_CONFIG_SWEET)
// SPDX-License-Identifier: BSD-2-Clause-Patent
// Read transport from pinned UniXNU Ace 5/NativeUfs; houji-specific GPT-only probe.
// No IOBlockStorageDevice bindings. Optional preallocated-file diagnostic writer.
#include <IOKit/IOService.h>
#include <IOKit/IOPlatformExpert.h>
#include <libkern/crypto/sha2.h>
#include <vm/vm_kern.h>
#include <vm/vm_map.h>
#include <sys/param.h>
#include <sys/msgbuf.h>
#include <sys/memdev_ops.h>
#include <sys/errno.h>
#if defined(NATIVE_VERIFIED_BLOCK) && NATIVE_VERIFIED_BLOCK
#include "verified_root.h"
#include "VerifiedBlockPolicy.h"
extern "C" {
extern const struct vr_crypto vr_xnu_crypto;
extern const uint8_t verified_root_key[];
}
#endif
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSIterator.h>
#include <IOKit/IOBSD.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSString.h>
#include <libkern/libkern.h>
#include <pexpert/pexpert.h>
#include <kern/debug.h>
#include "GccUfs.h"
#include "RootDiagnostics.h"
#include "TransferPoll.h"
#include "GiuliaSmmuTakeover.h"
#include "Meizu21CpuFrequency.h"
#include "Meizu21BatterySurvey.inc"

extern "C" void meizu_splash_hold(void);
static UfsRootDiagnostics gRootDiagnostic;
static bool gRootDiagnosticEnabled;
extern unsigned long gPhysBase, gPhysSize;
extern "C" void meizu21_smp_report(void);
extern "C" void meizu21_cpu_dvfs_start(void);
extern "C" bool meizu21_smp_preflight(void);
static IOLock *gCheckpointLock;
static void rootDiagnosticFailure (const char *reason);
static char gNativeText[4096];
static unsigned gNativeTextBytes;
static void nativeStage(const char *stage) {
  gRootDiagnostic.stage=stage;
  IOLog("MEIZU21 NATIVE UFS: %s\n",stage);
  if(gNativeTextBytes<sizeof(gNativeText)-1) {
    int n=snprintf(gNativeText+gNativeTextBytes,sizeof(gNativeText)-gNativeTextBytes,
                   "MEIZU21 NATIVE UFS: %s\n",stage);
    if(n>0)gNativeTextBytes+=unsigned(n)<sizeof(gNativeText)-gNativeTextBytes ?
      unsigned(n) : sizeof(gNativeText)-gNativeTextBytes-1;
  }
}

static uint32_t read32 (uintptr_t base, unsigned offset)
{
  return *reinterpret_cast<volatile uint32_t *> (base + offset);
}

static void write32 (uintptr_t base, unsigned offset, uint32_t value)
{
  *reinterpret_cast<volatile uint32_t *> (base + offset) = value;
}

static uintptr_t mapPhys (uint64_t phys, uint64_t length, OSSharedPtr<IOMemoryMap> &keep)
{
  IODeviceMemory *memory = IODeviceMemory::withRange (phys, length);
  if (!memory) {
    return 0;
  }
  keep = OSSharedPtr<IOMemoryMap> (memory->map (kIOMapAnywhere | kIOMapInhibitCache), OSNoRetain);
  memory->release ();
  return keep ? static_cast<uintptr_t> (keep->getVirtualAddress ()) : 0;
}

static void smmuBypassStream (uint16_t stream, OSSharedPtr<IOMemoryMap> &keep, uint32_t *report,
                              uint64_t dma, uint64_t bytes, uintptr_t host)
{
  if ((read32(host, 0x60) & 1) || read32(host, 0x58) || read32(host, 0x78))
    panic("MEIZU21 NATIVE UFS: queue not quiescent before SMMU takeover");
  uintptr_t smmu = mapPhys (0x15000000ULL, 0xd0000, keep);
  if (!smmu) {
    panic ("NATIVE_UFS smmu: map failed");
  }
  GiuliaSmmuPlan selection = planGiuliaSmmu (stream, dma, bytes, [smmu](unsigned offset) { return read32 (smmu, offset); });
  const UfsSmmuPlan &plan = selection.target;
  gRootDiagnostic.smmuId1 = read32 (smmu, 0x24);
  gRootDiagnostic.smmuId2 = read32 (smmu, 0x28);
  gRootDiagnostic.smmuSlot = plan.slot;
  if (plan.error) {
    nativeStage("SMMU planning");
    gRootDiagnostic.result = static_cast<uint32_t> (kIOReturnNotReady);
    gRootDiagnostic.smr = plan.smr; gRootDiagnostic.s2cr = plan.s2cr;
    rootDiagnosticFailure (plan.error);
    panic ("NATIVE_UFS smmu: %s slot=%u smr=%x s2cr=%x", plan.error, plan.slot, plan.smr, plan.s2cr);
  }
  unsigned bank = plan.bank, index = plan.slot;
  uintptr_t cb = smmu + (plan.pages + bank) * 4096;
  const char *failure = configureGiuliaSmmu (selection, stream, true,
    [smmu](unsigned offset) { return read32 (smmu, offset); },
    [smmu](unsigned offset, uint32_t value) {
      write32 (smmu, offset, value);
      __asm__ volatile ("dsb sy" ::: "memory");
    });
  uint32_t smr = read32 (smmu, 0x800 + 4 * index), s2cr = read32 (smmu, 0xc00 + 4 * index);
  uint32_t cbar = read32 (smmu, 0x1000 + 4 * bank), sctlr = read32 (cb, 0x0);
  gRootDiagnostic.smr = smr; gRootDiagnostic.s2cr = s2cr;
  gRootDiagnostic.cbar = cbar; gRootDiagnostic.sctlr = sctlr;
  gRootDiagnostic.smmuId2 = read32 (smmu, 0x28);
  gRootDiagnostic.cba2r = read32 (smmu, 0x1800 + 4 * bank);
  if (failure) {
    nativeStage("SMMU readback");
    gRootDiagnostic.result = static_cast<uint32_t> (kIOReturnNotReady);
    rootDiagnosticFailure (failure);
    panic ("NATIVE_UFS smmu: %s idx=%u bank=%u cba2r=%x", failure, index, bank,
           gRootDiagnostic.cba2r);
  }
  report[0] = index | (bank << 16);
  report[1] = cbar;
  report[2] = sctlr;
}

static bool meizu21NativeGpuFsAllowed(void);
namespace {
#include "RootTransportLayout.h"

struct UfsHost {
  OSSharedPtr<IOMemoryMap> hcMap, smmuMap;
  uintptr_t hc;
  IOBufferMemoryDescriptor *dma;
  uint8_t *virt;
  uint64_t phys;
  IOLock *lock;
  bool ready;
  bool poisoned = false;
  uintptr_t smmu = 0, cb = 0;
};
UfsHost gHost = { OSSharedPtr<IOMemoryMap> (), OSSharedPtr<IOMemoryMap> (), 0, nullptr, nullptr, 0, nullptr, false };
static bool gLogEnabled, gLogArmed, gRootEnabled, gRootArmed, gReturnRecovery, gRecoveryArmed;
static bool gGptVerified, gFlagsInitialized;
static uint32_t gLogExpectedCrc;

static IOReturn recordTransport (IOReturn result, uint32_t ocs)
{
  gRootDiagnostic.result = static_cast<uint32_t> (result);
  gRootDiagnostic.ocs = ocs;
  if (result != kIOReturnSuccess && gRootDiagnosticEnabled) {
    // Read only the already mapped HC's status/registers used by this driver.
    gRootDiagnostic.hcs = read32 (gHost.hc, 0x30);
    gRootDiagnostic.hce = read32 (gHost.hc, 0x34);
    gRootDiagnostic.doorbell = read32 (gHost.hc, 0x58);
    gRootDiagnostic.interrupt = read32 (gHost.hc, 0x20);
    gRootDiagnostic.list = uint64_t (read32 (gHost.hc, 0x50)) |
                          (uint64_t (read32 (gHost.hc, 0x54)) << 32);
    gRootDiagnostic.runStop = read32 (gHost.hc, 0x60);
    gRootDiagnostic.ahit = read32 (gHost.hc, 0x18);
    for (unsigned i = 0; i < 5; ++i) gRootDiagnostic.uic[i] = read32 (gHost.hc, 0x38 + 4 * i);
    if (gHost.smmu && gHost.cb) {
      gRootDiagnostic.gfsr = read32 (gHost.smmu, 0x48);
      gRootDiagnostic.gsyn = read32 (gHost.smmu, 0x54);
      gRootDiagnostic.fsr = read32 (gHost.cb, 0x58);
      gRootDiagnostic.fsyn = read32 (gHost.cb, 0x68);
      gRootDiagnostic.far = uint64_t (read32 (gHost.cb, 0x60)) |
                            (uint64_t (read32 (gHost.cb, 0x64)) << 32);
    }
  }
  return result;
}

static void cacheCivac (const void *start, size_t length)
{
  uintptr_t address = reinterpret_cast<uintptr_t> (start) & ~uintptr_t (63);
  uintptr_t end = reinterpret_cast<uintptr_t> (start) + length;
  for (; address < end; address += 64) {
    __asm__ volatile ("dc civac, %0" :: "r" (address) : "memory");
  }
  __asm__ volatile ("dsb sy" ::: "memory");
}

// Device-owned cache lines must not be written back over DMA results. All
// callers use complete 64-byte lines from the dedicated page-aligned buffer.
static void cacheInvalidate (const void *start, size_t length)
{
  __asm__ volatile ("dsb sy" ::: "memory");
  uintptr_t address = reinterpret_cast<uintptr_t> (start);
  for (uintptr_t end = address + length; address < end; address += 64) {
    __asm__ volatile ("dc ivac, %0" :: "r" (address) : "memory");
  }
  __asm__ volatile ("dsb sy" ::: "memory");
}

static void hostWrite (unsigned offset, uint32_t value)
{
  __asm__ volatile ("dsb sy" ::: "memory");
  write32 (gHost.hc, offset, value);
  __asm__ volatile ("dsb sy" ::: "memory");
}

#include "RootQueue.h"

#define MEIZU21_GPU_FILESYSTEM_GATE 1
#include "RootCommands.h"

// Bring the live controller up for reading: map, SMMU pass-through for the UFS stream, take over
// the request list, wake the device from UFS-PowerDown and wait for LUN 0 to be ready.
// `why` receives a short reason on failure.
static bool hostBringUp (const char **why)
{
  if (gHost.poisoned) {
    *why = "transport quarantined";
    return false;
  }
  if (gHost.ready) {
    return true;
  }
  nativeStage("controller map");
  gHost.hc = mapPhys (UFS_HC_BASE, UFS_HC_SIZE, gHost.hcMap);
  if (!gHost.hc) {
    *why = "controller map";
    return false;
  }
  if (gRootDiagnosticEnabled) {
    gRootDiagnostic.cap = read32 (gHost.hc, 0x00);
    gRootDiagnostic.version = read32 (gHost.hc, 0x08);
    gRootDiagnostic.hcs = read32 (gHost.hc, 0x30);
    gRootDiagnostic.hce = read32 (gHost.hc, 0x34);
  }
  nativeStage("DMA allocation");
  gHost.dma = IOBufferMemoryDescriptor::inTaskWithOptions (
    kernel_task, static_cast<IOOptionBits> (kIODirectionInOut) | static_cast<IOOptionBits> (kIOMemoryPhysicallyContiguous) |
    static_cast<IOOptionBits> (kIOMemoryMapperNone),
    kDmaBytes, 4096);
  gHost.lock = IOLockAlloc ();
  if (!gHost.dma || !gHost.lock) {
    *why = "dma buffer";
    return false;
  }
  gHost.virt = static_cast<uint8_t *> (gHost.dma->getBytesNoCopy ());
  IOByteCount contiguous = 0;
  gHost.phys = gHost.dma->getPhysicalSegment (0, &contiguous, kIOMemoryMapperNone);
  gRootDiagnostic.dma = gHost.phys;
  gRootDiagnostic.contiguous = contiguous;
  if (!gHost.virt || !gHost.phys || (gHost.phys & 4095) || contiguous < kDmaBytes ||
      (!(read32 (gHost.hc, 0) & 0x01000000) && gHost.phys + kDmaBytes > 0x100000000ULL)) {
    *why = "DMA address/contiguity";
    return false;
  }
  bzero (gHost.virt, kDmaBytes);
  cacheCivac (gHost.virt, kDmaBytes);
  uint32_t report[3] = { 0, 0, 0 };
  nativeStage("SMMU and request list");
  if (!hostStopQueue (why)) return false;
  smmuBypassStream (0x60, gHost.smmuMap, report, gHost.phys, kDmaBytes, gHost.hc);
  gHost.smmu = gHost.smmuMap->getVirtualAddress ();
  uint32_t idr1 = read32 (gHost.smmu, 0x24);
  gHost.cb = gHost.smmu + ((1U << (((idr1 >> 28) & 7) + 1)) + (report[0] >> 16)) * 4096;
  if (gRootDiagnosticEnabled) {
    gRootDiagnostic.gfsrBefore = read32 (gHost.smmu, 0x48);
    gRootDiagnostic.fsrBefore = read32 (gHost.cb, 0x58);
    gRootDiagnostic.smmuId2 = read32 (gHost.smmu, 0x28);
    gRootDiagnostic.cba2r = read32 (gHost.smmu, 0x1800 + 4 * (report[0] >> 16));
  }
  if (!hostStartQueue (why)) return false;
  nativeStage("NOP OUT");
  // NOP OUT proves the transport before touching the SCSI layer.
  if (hostNop () != kIOReturnSuccess) {
    gHost.ready = false;
    *why = "NOP OUT";
    return false;
  }
  uint32_t power = 0;
  nativeStage("power mode query");
  if (hostQueryRead (0x03, 0x02, &power) != kIOReturnSuccess) {
    gHost.ready = false;
    *why = "power mode query";
    return false;
  }
  gRootDiagnostic.power = power;
  if ((power & 0xff) != 0x11) {
    nativeStage("device wake");
    // START STOP UNIT, power condition ACTIVE, to the UFS Device well-known LU (as Linux resumes).
    uint8_t ssu[6] = { 0x1b, 0, 0, 0, 0x10, 0 };
    uint32_t scsi = 0;
    if (hostScsi (0xd0, ssu, 6, false, 0, 500000, &scsi) != kIOReturnSuccess) {
      gHost.ready = false;
      *why = "wake (START STOP UNIT)";
      return false;
    }
    IODelay (50000);
  }
  nativeStage("LUN ready");
  for (unsigned attempt = 0; attempt < 20; attempt++) {
    uint8_t tur[6] = { 0, 0, 0, 0, 0, 0 };
    uint32_t scsi = 0;
    if (hostScsi (0, tur, 6, false, 0, 200000, &scsi) == kIOReturnSuccess) {
      gHost.ready = true;
      return true;
    }
    if (gHost.poisoned) break;
    IODelay (10000);
  }
  gHost.ready = false;
  *why = "LUN 0 not ready";
  return false;
}
}

#include "Meizu21GptCheck.h"
#include "MeizuGpt.h"
#include "Meizu21LogFile.h"
#include "Meizu21LogCommit.h"
#include "Meizu21RootWindow.h"
#include "Meizu21FirmwareUfs.inc"
#include "Meizu21FirmwareProbe.inc"

extern "C" bool bsd_log_lock(bool);
extern "C" void bsd_log_unlock(void);

// Normal BSD initialization context only. Never invoked from a panic handler,
// interrupt, or while owning the log lock. No allocation/I/O while locked.
static unsigned copyKernelMessages(char *dst,unsigned capacity) {
  unsigned done=0;
  bsd_log_lock(true);
  const struct msgbuf *m=msgbufp;
  if(m && m->msg_magic==MSG_MAGIC && m->msg_bufc && m->msg_size>0 &&
     m->msg_bufx>=0 && m->msg_bufx<m->msg_size) {
    unsigned size=unsigned(m->msg_size), count=size<capacity?size:capacity;
    unsigned at=(unsigned(m->msg_bufx)+size-count)%size;
    for(unsigned i=0;i<count;i++) {
      char c=m->msg_bufc[at];at=(at+1)%size;
      if(c)dst[done++]=c;
    }
  }
  bsd_log_unlock();
  return done;
}

static IOReturn writeLogBlock(unsigned index,const uint8_t *data) {
  if(!gLogArmed || !gHost.ready || gHost.poisoned || index>=16 || !data) return kIOReturnNotPermitted;
  IOLockLock(gHost.lock);
  if(!hostClearUcd()) {IOLockUnlock(gHost.lock);return kIOReturnNotReady;}
  memcpy(gHost.virt+kDataOffset,data,4096);
  uint32_t lba=kMeizu21LogLbas[index],scsi=0;
  uint8_t cdb[10]={0x2a,0,uint8_t(lba>>24),uint8_t(lba>>16),uint8_t(lba>>8),uint8_t(lba),0,0,1,0};
  IOReturn r=hostScsiDir(0,cdb,10,1,4096,1000000,&scsi);
  IOLockUnlock(gHost.lock);
  return r;
}
static IOReturn flushLog(void) {
  if(!gLogArmed || !gHost.ready || gHost.poisoned) return kIOReturnNotPermitted;
  IOLockLock(gHost.lock);
  uint8_t cdb[10]={0x35,0,0,0,0,0,0,0,0,0};uint32_t scsi=0;
  IOReturn r=hostScsiDir(0,cdb,10,0,0,1000000,&scsi);
  IOLockUnlock(gHost.lock);
  return r;
}
extern "C" unsigned meizu21_gpu_cached_timing(char *,unsigned);
extern "C" unsigned meizu21_framebuffer_snapshot(char *,unsigned);
extern "C" unsigned meizu21_display_timing_snapshot(char *,unsigned);
extern "C" unsigned meizu21_sample_snapshot(char *,unsigned);
extern "C" unsigned meizu21_network_stack_snapshot(char *,unsigned);
extern "C" unsigned meizu21_cpu_dvfs_snapshot(char *,unsigned);
extern "C" unsigned meizu21_adsp_snapshot(char *,unsigned);
static const char *saveNativeLog(void) {
  static uint8_t metadata[7*4096],image[65536];
  constexpr unsigned gpuCapacity=20480,displayCapacity=4096,sampleCapacity=12800;
  constexpr unsigned networkCapacity=512,cpuCapacity=1024,batteryCapacity=2048,panelCapacity=4096;
  static_assert(sizeof(gNativeText)+gpuCapacity+displayCapacity+sampleCapacity+
    networkCapacity+cpuCapacity+batteryCapacity+panelCapacity+128<sizeof(image)-4096,"snapshot prefixes exceed existing log file");
  nativeStage("logfs metadata read");
  for(unsigned i=0;i<7;i++)
    if(hostRead4k(0,4096+i,1,metadata+i*4096)!=kIOReturnSuccess) return "log metadata read failed";
  const char *why=meizu21LogFatError(metadata,sizeof(metadata));
  if(why)return why;
  nativeStage("reserved file allocation verified");
  for(unsigned i=0;i<16;i++)
    if(hostRead4k(0,kMeizu21LogLbas[i],1,image+i*4096)!=kIOReturnSuccess) return "initial log file read failed";
  if(meizu21Crc32(image,sizeof(image))!=(gLogExpectedCrc?gLogExpectedCrc:kMeizu21LogInitialCrc))return "log file ownership/run ID changed";
  nativeStage("READ PASS; saving XNU snapshot before diagnostic stop");
  bzero(image,sizeof(image));
  unsigned used=gNativeTextBytes;
  memcpy(image+4096,gNativeText,used);
  used+=meizu21_gpu_cached_timing(reinterpret_cast<char *>(image+4096+used),gpuCapacity);
  used+=meizu21_framebuffer_snapshot(reinterpret_cast<char *>(image+4096+used),displayCapacity);
  used+=meizu21_display_timing_snapshot(reinterpret_cast<char *>(image+4096+used),panelCapacity);
  used+=meizu21_sample_snapshot(reinterpret_cast<char *>(image+4096+used),sampleCapacity);
  used+=meizu21_network_stack_snapshot(reinterpret_cast<char *>(image+4096+used),networkCapacity);
  used+=meizu21_cpu_dvfs_snapshot(reinterpret_cast<char *>(image+4096+used),cpuCapacity);
  unsigned batteryUsed=meizu21BatterySurveySnapshot(reinterpret_cast<char *>(image+4096+used),batteryCapacity);
  used+=batteryUsed;
  unsigned fwUsed=meizu21FwProbeSnapshot(reinterpret_cast<char *>(image+4096+used),batteryCapacity-batteryUsed);
  used+=fwUsed;batteryUsed+=fwUsed;
  used+=meizu21_adsp_snapshot(reinterpret_cast<char *>(image+4096+used),batteryCapacity-batteryUsed);
  static const char marker[]="\n--- XNU kernel message buffer (tail; NULs removed) ---\n";
  memcpy(image+4096+used,marker,sizeof(marker)-1);used+=sizeof(marker)-1;
  used+=copyKernelMessages(reinterpret_cast<char *>(image+4096+used),sizeof(image)-4096-used);
  meizu21LogHeader(image,image+4096,used);
  // The armed window contains only the 16 preallocated file data sectors.
  // Commit header last, with a cache flush at each boundary. No FAT writes.
  gLogArmed=true;
  why=meizu21CommitLog(image,sizeof(image),
    [](unsigned i,const uint8_t *p){return writeLogBlock(i,p)==kIOReturnSuccess;},
    [](){return flushLog()==kIOReturnSuccess;},
    [](unsigned i,uint8_t *p){return hostRead4k(0,kMeizu21LogLbas[i],1,p)==kIOReturnSuccess;});
  gLogArmed=false;
  if(why)return why;
  gLogExpectedCrc=meizu21Crc32(image,sizeof(image));
  IOLog("MEIZU21 XNU LOG: COMMIT/FLUSH/READBACK PASS bytes=%u crc=%08x\n",used,meizu21Le32(image+36));
  return nullptr;
}
static const char *setRecoveryBoot(void);
static void logTrialReset(void) {
  const char *why=setRecoveryBoot();
  if(why)rootDiagnosticFailure(why);
  // Real houji FDT /soc/psci: compatible arm,psci-1.0, method smc.
  // Only after successful log and recovery-BCB readback; no active-slot changes.
  IOLog("MEIZU21 XNU LOG: verified snapshot; resetting through PSCI (recovery BCB requested)\n");
  __asm__ volatile("dsb sy" ::: "memory");
  register uint64_t x0 __asm__("x0")=0x84000009U;
  __asm__ volatile("smc #0" : "+r"(x0) :: "x1","x2","x3","x4","x5","x6","x7",
                   "x8","x9","x10","x11","x12","x13","x14","x15","x16","x17","cc","memory");
  panic("MEIZU21 XNU LOG: saved, PSCI reset unexpectedly returned %llx",x0);
}
static void usbHoldBeforePanic(const char *why);   /* D379: defined after Meizu21Usb.inc */
static void rootDiagnosticFailure(const char *why) {
  char text[2048];
  formatUfsRootDiagnostics(text,sizeof(text),gRootDiagnostic,why);
  usbHoldBeforePanic(text);
  panic("MEIZU21 NATIVE UFS READ FAILED\n%s",text);
}
static void initializeNativeFlags(void) {
  if(gFlagsInitialized)return;
  // The first call precedes launchd and its observer. Keep the reusable log
  // buffers and expected-file CRC under one lock once those threads can run.
  gCheckpointLock=IOLockAlloc();
  if(!gCheckpointLock)panic("MEIZU21 checkpoint lock allocation");
  gFlagsInitialized=true;gRootDiagnosticEnabled=true;
  int v=0;gLogEnabled=false; // No fixed-offset log writes on Meizu.
  v=0;PE_parse_boot_argn("meizu21_native_root",&v,sizeof(v));gRootEnabled=v==1;
  gReturnRecovery=false; // Never modify misc/bootloader slot metadata.
}
static void ensureNative(void) {
  initializeNativeFlags();
  if(gGptVerified)return;
  const char *why="unknown";
  if(!hostBringUp(&why))rootDiagnosticFailure(why);
  IOLog("MEIZU21 MEMORY: XNU physical base=%llx bytes=%llu; UFS DMA=%llx bytes=%u\n",
        (uint64_t)gPhysBase,(uint64_t)gPhysSize,gHost.phys,(unsigned)kDmaBytes);
  static uint8_t header[4096],entries[16384];
  nativeStage("read primary GPT header");
  if(hostRead4k(0,1,1,header)!=kIOReturnSuccess)rootDiagnosticFailure("primary GPT read");
  nativeStage("read all 64 GPT entries");
  if(hostRead4k(0,2,4,entries)!=kIOReturnSuccess)rootDiagnosticFailure("GPT entry array read");
  why=meizuUserdata(header,entries,sizeof(entries),&kMeizu21RootFirst);
  if(why)rootDiagnosticFailure(why);
  gGptVerified=true;
  nativeStage("Meizu userdata discovered; GPT untouched");
}
static IOReturn writeNativeBlocks(uint32_t lba,unsigned blocks,const uint8_t *data) {
  if(!gHost.ready || gHost.poisoned || !data || !blocks || blocks>32)return kIOReturnNotReady;
  IOLockLock(gHost.lock);
  if(!hostClearUcd()){IOLockUnlock(gHost.lock);return kIOReturnNotReady;}
  memcpy(gHost.virt+kDataOffset,data,blocks*4096U);
  uint32_t scsi=0;
  uint8_t cdb[10]={0x2a,0,uint8_t(lba>>24),uint8_t(lba>>16),uint8_t(lba>>8),uint8_t(lba),0,uint8_t(blocks>>8),uint8_t(blocks),0};
  IOReturn r=hostScsiDir(0,cdb,10,1,blocks*4096U,1000000,&scsi);
  IOLockUnlock(gHost.lock);return r;
}
static IOReturn flushNative(void) {
  if(!gHost.ready || gHost.poisoned)return kIOReturnNotReady;
  IOLockLock(gHost.lock);
  uint8_t cdb[10]={0x35,0,0,0,0,0,0,0,0,0};uint32_t scsi=0;
  IOReturn r=hostScsiDir(0,cdb,10,0,0,1000000,&scsi);
  IOLockUnlock(gHost.lock);return r;
}
#include "Meizu21RecoveryRecord.h"
static const char *setRecoveryBoot(void) {
  if(!gReturnRecovery)return nullptr;
  static uint8_t before[4096],after[4096],back[4096];
  if(hostRead4k(0,1024,1,before)!=kIOReturnSuccess)return "BCB read";
  memcpy(after,before,sizeof(after));
  if(!meizu21RecoveryRecord(after,sizeof(after)))return "BCB build";
  gRecoveryArmed=true;
  IOReturn r=writeNativeBlocks(1024,1,after);
  if(r==kIOReturnSuccess)r=flushNative();
  gRecoveryArmed=false;
  if(r!=kIOReturnSuccess)return "BCB write/flush";
  if(hostRead4k(0,1024,1,back)!=kIOReturnSuccess || memcmp(after,back,sizeof(back)))return "BCB readback";
  IOLog("MEIZU21 RECOVERY: BCB verified; no wipe arguments; reserved/A-B data preserved\n");
  return nullptr;
}
extern "C" void meizu21_ufs_checkpoint(const char *stage,unsigned stopId) {
  initializeNativeFlags();
  if(!gLogEnabled && !gRootEnabled)return;
  IOLockLock(gCheckpointLock);
  ensureNative();nativeStage(stage);
  int target=0;PE_parse_boot_argn("meizu21_checkpoint_stop",&target,sizeof(target));
  bool panicProbeArmed=false;
  if(stopId==3 && target==3 && gLogEnabled && gReturnRecovery) {
    int probe=0;
    if(PE_parse_boot_argn("meizu21_panic_probe",&probe,sizeof(probe)) && probe==1) {
      // Normal initialization context: finish the existing no-wipe BCB RMW
      // and full readback before the log commit or deliberate panic.
      const char *why=setRecoveryBoot();
      if(why)rootDiagnosticFailure(why);
      nativeStage("panic recovery self-test armed; verified BCB, panic after successful log commit");
      panicProbeArmed=true;
    }
  }
  if(gLogEnabled){const char *why=saveNativeLog();if(why)rootDiagnosticFailure(why);}
  if(panicProbeArmed) {
    // The saved intent is not evidence that panic happened. Only reach this
    // distinct panic after successful commit/flush/readback; panic does no I/O.
    IOLockUnlock(gCheckpointLock);
    panic("MEIZU21 PANIC RECOVERY SELF-TEST: checkpoint3 log commit/readback passed");
  }
  if(stopId && target==int(stopId))logTrialReset();
  IOLockUnlock(gCheckpointLock);
}
static bool gMeizuNativeApfs;
static IOLock *gRootWindowLock;
static uint8_t *gRootBounce;
static void reportCpuFrequencyReadOnly(void) {
  // Captured houji FDT: CPU0 -> EPSS domain 0, 0x17d91000 + 0x1000.
  // Register facts cross-checked with MiCode shennong-u-oss cpufreq driver:
  // EPSS cycle base 0x3c4 + (core_id + 1)*4, hence CPU0 at 0x3c8.
  OSSharedPtr<IOMemoryMap> keep;
  uintptr_t base = mapPhys(0x17d91000ULL, 0x1000, keep);
  if (!base) { IOLog("MEIZU21 CPU FREQ: EPSS map unavailable\n"); return; }
  uint32_t enable = read32(base,0), control = read32(base,0xb0);
  uint32_t state = read32(base,0x20), index = read32(base,0x320);
  uint64_t midr, mpidr, reference, start, finish;
  __asm__ volatile("mrs %0, midr_el1" : "=r"(midr));
  __asm__ volatile("mrs %0, mpidr_el1" : "=r"(mpidr));
  __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(reference));
  IOLog("MEIZU21 CPU FREQ: RO MIDR=%llx MPIDR=%llx enable=%x control=%x state=%x requested_index=%u reference_hz=%llu\n",
        midr,mpidr,enable,control,state,index,reference);
  if ((mpidr & 0xff00ffffffULL) || !(enable & 1) || index >= 40 ||
      reference < 1000000 || reference > 1000000000) {
    IOLog("MEIZU21 CPU FREQ: RO sample refused; domain/core/state not validated\n"); return;
  }
  uint32_t lut = read32(base,0x100 + index*4);
  clock_get_uptime(&start);
  uint32_t before = read32(base,0x3c8);
  do {
    __asm__ volatile("yield" ::: "memory");
    clock_get_uptime(&finish);
    if (finish < start) {
      IOLog("MEIZU21 CPU FREQ: RO kernel reference moved backwards; refusing sample\n");
      return;
    }
  } while (finish - start < reference/10);
  uint32_t after = read32(base,0x3c8), khz = 0;
  clock_get_uptime(&finish);
  if (meizu21CpuFrequencyKHz(before,after,finish-start,reference,&khz))
    IOLog("MEIZU21 CPU FREQ: RO CPU0 busy-average=%u kHz cycles=%u ticks=%llu LUT=%08x; no frequency/voltage writes\n",
          khz,uint32_t(after-before),finish-start,lut);
  else
    IOLog("MEIZU21 CPU FREQ: RO counter sample unavailable before=%x after=%x ticks=%llu LUT=%08x\n",
          before,after,finish-start,lut);
}
static int nativeRootTransfer(void *,uint64_t offset,void *data,size_t bytes,int write) {
  if(gMeizuNativeApfs && write)return EROFS;
  if((write!=0 && write!=1) || (!data && bytes) || offset>kMeizu21RootBytes || bytes>kMeizu21RootBytes-offset ||
     ((offset|bytes)&511))return EINVAL;
  if(!gRootArmed || !gRootWindowLock || !gRootBounce)return ENXIO;
  struct Operations {
    bool read(uint32_t lba,unsigned blocks,uint8_t *p){return hostRead4k(0,lba,blocks,p)==kIOReturnSuccess;}
    bool write(uint32_t lba,unsigned blocks,const uint8_t *p){return writeNativeBlocks(lba,blocks,p)==kIOReturnSuccess;}
  } ops;
  IOLockLock(gRootWindowLock);
  int result=meizu21RootTransfer(ops,offset,data,bytes,write!=0,gRootBounce);
  IOLockUnlock(gRootWindowLock);
  return result==0?0:result==1?EINVAL:EIO;
}
// D374: the persistent Data volume. md3 is a window of userdata that only this code writes; the HFSX on it is mounted at /private/var by process 1.
static IOLock *gDataLock;static uint8_t *gDataBounce;
static int nativeDataTransfer(void *,uint64_t offset,void *data,size_t bytes,int write) {
  const uint64_t total=(uint64_t)kMeizu21DataBlocks*4096;
  if((write!=0 && write!=1) || (!data && bytes) || offset>total || bytes>total-offset || ((offset|bytes)&511))return EINVAL;
  if(!gRootArmed || !gDataLock || !gDataBounce || !kMeizu21DataBlocks)return ENXIO;
  IOLockLock(gDataLock);
  uint8_t *cursor=static_cast<uint8_t *>(data);int result=0;
  while(bytes){
    const uint32_t lba=kMeizu21DataFirst+uint32_t(offset/4096);const unsigned skip=unsigned(offset&4095);
    const bool partial=skip || bytes<4096;unsigned blocks,n;
    if(partial){blocks=1;n=unsigned(bytes<4096-skip?bytes:4096-skip);}
    else{const uint64_t m=bytes<131072?bytes:131072;blocks=unsigned(m/4096);n=blocks*4096;}
    if(!write || partial){if(hostRead4k(0,lba,blocks,gDataBounce)!=kIOReturnSuccess){result=EIO;break;}}
    if(write){memcpy(gDataBounce+skip,cursor,n);if(writeNativeBlocks(lba,blocks,gDataBounce)!=kIOReturnSuccess){result=EIO;break;}}
    else memcpy(cursor,gDataBounce+skip,n);
    cursor+=n;offset+=n;bytes-=n;
  }
  IOLockUnlock(gDataLock);return result;
}
static int nativeDataSynchronize(void *) {
  if(!gRootArmed || !gDataLock)return ENXIO;
  IOLockLock(gDataLock);IOReturn r=flushNative();IOLockUnlock(gDataLock);
  return r==kIOReturnSuccess?0:EIO;
}
static int nativeRootSynchronize(void *) {
  if(!gRootArmed || !gRootWindowLock)return ENXIO;
  IOLockLock(gRootWindowLock);IOReturn r=flushNative();IOLockUnlock(gRootWindowLock);
  return r==kIOReturnSuccess?0:EIO;
}
#include "Meizu21TouchProbe.inc"
#include "Meizu21TouchDriver.inc"
#include "MeizuHaptic.inc"
#include "MeizuAicyRing.inc"
#include "MeizuMBack.inc"
#include "MeizuAmp.inc"
#include "Meizu21Usb.inc"
/* D379: the USB log port starts at touch registration, so a failure before root attach still reaches the host serial port. */
extern "C" void meizu21_usb_early_start(void){
  int phone=0;PE_parse_boot_argn("meizu21_native_root",&phone,sizeof(phone));
  if(phone!=1)return;   /* same gate as root attach: never on QEMU */
  IOLog("MEIZU USB: D379 early serial start (before SMP finishes and before root attach)\n");
  meizu21UsbSerialStart();
}
static void usbHoldBeforePanic(const char *why){
  if(!gUsbThreadStarted || !gUsbAuto)return;
  IOLog("MEIZU21 ROOT FAILURE (held 20 s for the USB log before panic):\n%s\n",why);
  for(unsigned i=0;i<20000 && !__atomic_load_n(&gUsbSettled,__ATOMIC_ACQUIRE);i++)IOSleep(1);
  IOSleep(8000);
}
#include "Meizu21GpuProbe.inc"
#include "Meizu21CpuPageProbe.inc"
#include "Meizu21GpuMemoryProbe.inc"
#include "Meizu21GpuTableProbe.inc"
#include "Meizu21GpuHandoffProbe.inc"
#include "Meizu21GpuHeldTcmProbe.inc"
#include "Meizu21GpuInternalExecProbe.inc"
#include "Meizu21GpuExternalCanaryProbe.inc"
#include "Meizu21GpuFirmwareMemoryProbe.inc"
#include "Meizu21GpuSecureCxProbe.inc"
#include "Meizu21GpuStockFirmwareProbe.inc"
#include "MeizuGpuBoard.h"
#include "Meizu21GpuFullHostProbe.inc"
#include "MeizuGpuMemory.inc"
extern "C" void meizu_keys_start(void);
#include "MeizuSystemImages.h"
extern "C" void meizu21_ufs_root_attach(void) {
  int diag=0;PE_parse_boot_argn("meizu_hardware_diag",&diag,sizeof(diag));
  if(diag==1){
    IOLog("\nMEIZU HARDWARE DIAG: GPU + POWER/VOLUME KEYS ONLY\nNo system root mount, no launchd, no userdata access.\n");
    meizu_keys_start();
    meizuGpuMemoryStart();
    IOLog("GPU RESULT: memory=%u CP-writebacks=%u image=%u frames=%u VM-phase=%u\n",gMeizuGpu.ready,MeizuCp::ring.writebacks,MeizuCp::imageDone,MeizuSubmit::frames,MeizuVm::phase);
    IOLog("\n=== GPU TEST RETURNED: END OF STARTUP ===\nPress POWER / VOL+ / VOL-: each must produce DOWN and UP.\nThis screen stays here; no iOS boot or automatic reboot.\n");
    for(;;)IOSleep(1000);
  }
  initializeNativeFlags();if(!gRootEnabled)return;
  static bool attached;if(attached)return;
  meizu21UsbSerialStart();   /* D379: no-op when touch registration already started it */
  { unsigned waited=0;   /* D379: UFS and USB both pick a free SMMU group from hardware state; let USB finish its SMMU stage first */
    while(waited<5000 && !__atomic_load_n(&gUsbSettled,__ATOMIC_ACQUIRE) && __atomic_load_n(&gUsbStep,__ATOMIC_ACQUIRE)<3){IOSleep(1);++waited;}
    IOLog("MEIZU USB: root attach after %u ms wait, USB stage %u%s\n",waited,__atomic_load_n(&gUsbStep,__ATOMIC_ACQUIRE),__atomic_load_n(&gUsbSettled,__ATOMIC_ACQUIRE)?" (settled)":""); }
  ensureNative();nativeStage("native root identity read");
  const uint32_t userdataFirst=kMeizu21RootFirst;   // D374: before the MZIOSR01 header is skipped
  static uint8_t page[4096];
  int native_apfs=0;PE_parse_boot_argn("meizu_native_apfs",&native_apfs,sizeof(native_apfs));
  gMeizuNativeApfs=native_apfs==1;
  if(hostRead4k(0,kMeizu21RootFirst,1,page)!=kIOReturnSuccess)rootDiagnosticFailure("root header read");
  if(gMeizuNativeApfs){
    uint64_t systemBytes=meizuSystemRootBytes(page);
    if(!systemBytes)rootDiagnosticFailure("installed MZIOSR01/APFS identity differs");
    ++kMeizu21RootFirst;kMeizu21RootBytes=systemBytes;kMeizu21RootBlocks=uint32_t(kMeizu21RootBytes/4096);
    if(hostRead4k(0,kMeizu21RootFirst,1,page)!=kIOReturnSuccess || memcmp(page+32,"NXSB",4) || mzLe32(page+36)!=4096)
      rootDiagnosticFailure("APFS container NXSB identity differs");
    IOLog("MEIZU ROOT: native APFS view; MZIOSR01 header excluded; disk writes disabled\n");
  }else if(!meizu21HfsRootHeader(page,sizeof(page)))rootDiagnosticFailure("root HFSX geometry/volume ID does not match installed image");
  gRootWindowLock=IOLockAlloc();gRootBounce=static_cast<uint8_t *>(IOMalloc(131072));
  if(!gRootWindowLock || !gRootBounce)rootDiagnosticFailure("root buffer allocation");
  static const struct mdev_ops ops={nativeRootTransfer,nativeRootSynchronize};
  dev_t device=mdevadd_ops(0,kMeizu21RootBytes,&ops,nullptr);
  if(device==(dev_t)-1)rootDiagnosticFailure("native block registration");
  gRootArmed=true;attached=true;
  {   // D374: mzdata=1: 64 GiB of userdata, 8 GiB behind its start, are the iOS Data volume (md3)
    int persist=0;PE_parse_boot_argn("mzdata",&persist,sizeof(persist));
    if(persist==1){
      const uint64_t first=(uint64_t)userdataFirst+2097152ULL,blocks=16777216ULL;
      if(first+blocks-1>gMzRootEnd || first>0xffffffffULL)IOLog("MEIZU DATA: userdata is too small for the Data window; Data stays in RAM\n");
      else{
        gDataLock=IOLockAlloc();gDataBounce=static_cast<uint8_t *>(IOMalloc(131072));
        if(!gDataLock || !gDataBounce)IOLog("MEIZU DATA: buffer allocation failed; Data stays in RAM\n");
        else{
          kMeizu21DataFirst=(uint32_t)first;kMeizu21DataBlocks=(uint32_t)blocks;
          static const struct mdev_ops dataOps={nativeDataTransfer,nativeDataSynchronize};
          static uint8_t head[4096];
          const bool readable=hostRead4k(0,kMeizu21DataFirst,1,head)==kIOReturnSuccess;
          const bool hfsx=readable && head[1024]=='H' && head[1025]=='X';
          if(mdevadd_ops(3,blocks*4096ULL,&dataOps,nullptr)==(dev_t)-1){kMeizu21DataBlocks=0;IOLog("MEIZU DATA: md3 registration failed; Data stays in RAM\n");}
          else IOLog("MEIZU DATA: md3 is userdata LBA [%u,%u), %s\n",kMeizu21DataFirst,kMeizu21DataFirst+kMeizu21DataBlocks,
                     hfsx?"HFSX volume found":(readable?"no HFSX volume there yet (Data stays in RAM until it is flashed)":"first block unreadable"));
        }
      }
    }
  }
  meizuGpuMemoryStart();
  meizu21UsbStart(); /* USB log serial port (meizu21_usb=1); no-op without the argument */
  meizu21AmpStart(); /* D302: CS35L43 amplifier probe over GPIO I2C */
  meizu21HapticStart(); /* ICS RT6010 haptic chip over GPIO I2C (meizu21_haptic=1: init and one buzz, =2: init only); no-op without the argument */
  meizu21AicyRingStart(); /* AW20072 16-LED Aicy Ring on GPIO78/79, RST GPIO100 */
  meizu21MBackStart();    /* CS_PRESS M68 hardware mBack -> physical Home key + mEngine haptic */
  meizu21FwProbeStart(); /* battery/charger: modem_a firmware check, ADSP start, PMIC GLINK (meizu21_battery_probe=2..4); no-op without that argument */
  meizu_splash_hold(); /* D440: the splash for 1.5 s, then the boot goes on */
  IOLog("MEIZU21 ROOT: md0 is native UFS LUN0 [%u,%u), bytes=%llu; no RAM root backing\n",
        kMeizu21RootFirst,kMeizu21RootFirst+kMeizu21RootBlocks,kMeizu21RootBytes);
  IOLog("MEIZU ROOT: %s backend ready; touch starts through native HID\n",gMeizuNativeApfs?"APFS read-only":"HFSX");
}

#endif
