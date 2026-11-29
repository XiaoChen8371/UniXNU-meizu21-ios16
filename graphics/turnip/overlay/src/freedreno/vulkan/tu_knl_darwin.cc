/*
 * Native Darwin kernel backend for Turnip: talks to the NativeAdreno IOKit user client (NativeAdrenoABI.h, version 1).
 * Modelled on tu_knl_kgsl.cc (no libdrm) and tu_knl_drm_msm.cc (the client chooses GPU addresses).
 * SPDX-License-Identifier: MIT
 */

#include <sys/sysctl.h>
#include <errno.h>
#include <atomic>
#include <pthread.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include <IOKit/IOKitLib.h>
#include <mach/mach.h>

#include "NativeAdrenoABI.h"

#include "util/os_time.h"
#include "util/timespec.h"
#include <dispatch/dispatch.h>
#include "util/u_debug.h"
#include "util/u_vector.h"
#include "vk_util.h"

#include "tu_cmd_buffer.h"
#include "tu_cs.h"
#include "tu_device.h"
#include "tu_dynamic_rendering.h"
#include "tu_knl.h"
#include "tu_queue.h"
#include "tu_rmv.h"

/* 'NTNL': first word of a tunnelled call, as served by the driver (NativeAdrenoPublish.cpp). */
#define DW_TUNNEL_MAGIC 0x4e544e4cu

/* One GPU per process: the kernel service has a single connection slot, so the connection and the fence bookkeeping are
 * process state rather than per tu_device state. */
static struct {
   io_connect_t conn;
   bool open;
   pthread_mutex_t lock;
   /* Fences of the submissions still possibly in flight, oldest first (the kernel keeps at most eight jobs). */
   uint32_t inflight[8];
   unsigned inflight_count;
   /* Transport. On the tablet a sandboxed process (the Metal plugin inside SpringBoard) reaches the driver through the AGX accelerator
    * service with open type 0x4147, and the sandbox profile decides which external-method selector numbers are admitted, so every ABI
    * method travels as {magic, method, payload} through one admitted selector (the same tunnel the plugin's own test uses). Direct
    * selectors (selector = ABI method) stay available for an unrestricted process that opens NativeAdrenoGpuPublished. */
   bool tunnel;
   uint32_t selector;
   uint32_t last_fence;
   NativeAdrenoAbiDeviceInfo info;
   NativeAdrenoAbiParams params;
} dw = { .lock = PTHREAD_MUTEX_INITIALIZER };

/* Preserve the native handle, CPU view and IOVA until the captured ring fence
 * actually completed. An unrelated later submission never extends this lease.
 * The queue is bounded; pressure may wait, but ordinary destruction does not. */
enum { DARWIN_RETIRED_BOS = 256 };
struct darwin_retired_bo {
   uint64_t handle, iova, size;
   void *mapping;
   uint32_t token, fence;
   bool cacheable, read_only;
};
/* UniXNU's whole-BO reuse keeps the SMMU mapping and CPU lease, not only the
 * physical pages. Houji bounds it: idle reuse must not grow wired memory without
 * limit. Size classes and access permissions must match. Imports, shareable and
 * replayable BOs never enter this cache. Completed entries remain until pressure
 * or bounded LRU eviction, so an idle interval does not force every map anew. */
enum { DARWIN_CACHED_BOS = 128 };
static constexpr uint64_t DARWIN_CACHE_BYTES = 64ull << 20;
static constexpr uint64_t DARWIN_CACHE_MAX_BO = 8ull << 20;
struct darwin_cached_bo {
   struct darwin_retired_bo bo;
   uint64_t stamp;
   bool releasing;
};
static std::atomic<uint64_t> darwin_cache_stats[8];
/* Rounded requests, larger-cache hits, new allocations, new bytes. Separate
 * ABI so the existing eight-word statistics reader remains valid. */
static std::atomic<uint64_t> darwin_cache_fit_stats[4];
static std::atomic<uint32_t> darwin_memory_pressure;
struct darwin_retire_state {
   pthread_mutex_t lock;
   struct darwin_retired_bo entries[DARWIN_RETIRED_BOS];
   unsigned head, count;
   VkResult failure;
   uint64_t enqueued, reaped, pressure_waits;
   struct darwin_cached_bo cache[DARWIN_CACHED_BOS];
   unsigned cache_count;
   uint64_t cache_bytes, cache_stamp;
   uint32_t pressure_seen;
   /* Timeline WAIT_ANY support (protected by dev->submit_mutex): avoids Mesa's busy-spin fallback
    * when waiting on GPU timeline fences alongside host-signaled wake semaphores. */
   uint64_t timeline_seq;
   bool fence_watcher_started;
   bool fence_watcher_stop;
   bool fence_watcher_has_done;
   VkResult fence_watcher_error;
   uint32_t fence_watcher_target;
   uint32_t fence_watcher_done;
   pthread_t fence_watcher_thread;
   pthread_cond_t fence_watcher_cond;
   struct tu_device *fence_watcher_dev;
};

/* Process totals: lookups, hits, inserts, evictions, flushes, retained bytes,
 * peak retained bytes and entries. Atomics do not dereference a closing device. */
extern "C" __attribute__((visibility("default"))) void tu_darwin_bo_cache_stats(uint64_t out[8]);
extern "C" __attribute__((visibility("default"))) void
tu_darwin_bo_cache_stats(uint64_t out[8])
{
   if (!out) return;
   for (unsigned i = 0; i < 8; ++i)
      out[i] = darwin_cache_stats[i].load(std::memory_order_relaxed);
}

extern "C" __attribute__((visibility("default"))) void tu_darwin_bo_cache_fit_stats(uint64_t out[4]);
extern "C" __attribute__((visibility("default"))) void
tu_darwin_bo_cache_fit_stats(uint64_t out[4])
{
   if (!out) return;
   for (unsigned i = 0; i < 4; ++i)
      out[i] = darwin_cache_fit_stats[i].load(std::memory_order_relaxed);
}

static kern_return_t
dw_call(uint32_t method, const void *in, size_t in_size, void *out,
        size_t out_size)
{
   size_t out_bytes = out_size;
   if (!dw.tunnel)
      return IOConnectCallStructMethod(dw.conn, method, in, in_size, out_size ? out : NULL,
                                       out_size ? &out_bytes : NULL);
   uint8_t buffer[8 + sizeof(NativeAdrenoAbiSubmitBatch)];
   if (in_size > sizeof(NativeAdrenoAbiSubmitBatch))
      return kIOReturnBadArgument;
   const uint32_t header[2] = {DW_TUNNEL_MAGIC, method};
   memcpy(buffer, header, sizeof(header));
   if (in_size)
      memcpy(buffer + sizeof(header), in, in_size);
   return IOConnectCallStructMethod(dw.conn, dw.selector, buffer, sizeof(header) + in_size, out_size ? out : NULL,
                                    out_size ? &out_bytes : NULL);
}

/* Finds an admitted selector: the driver answers a tunnel probe (method 0xffffffff) with success for every selector the sandbox lets through. */
static bool
dw_probe_selector(void)
{
   const uint32_t header[2] = {DW_TUNNEL_MAGIC, 0xffffffffu};
   for (uint32_t s = 0; s < 256; s++) {
      if (IOConnectCallStructMethod(dw.conn, s, header, sizeof(header), NULL, NULL) == KERN_SUCCESS) {
         dw.selector = s;
         return true;
      }
   }
   return false;
}

/* Meizu21 D413: the reason a process got no GPU, in the kernel log. */
static void
dw_open_note(const char *step, unsigned status)
{
   char text[128];
   snprintf(text, sizeof(text), "D413 turnip open %s failed 0x%x (%s)", step, status, getprogname());
   sysctlbyname("kern.meizu_ui_log", NULL, NULL, (void *)text, strlen(text));
}

static VkResult
dw_open_connection(struct tu_instance *instance)
{
   /* TU_DARWIN_SERVICE names the IOKit service (default: the AGX accelerator the original Metal discovery finds), TU_DARWIN_OPEN_TYPE its open
    * type (default 0x4147, the type the driver serves to the plugin). NativeAdrenoGpuPublished with type 0 is the unsandboxed direct form. */
   const char *service_name = getenv("TU_DARWIN_SERVICE");
   if (!service_name || !*service_name)
      service_name = "IOAcceleratorES";
   const char *type_text = getenv("TU_DARWIN_OPEN_TYPE");
   uint32_t open_type = type_text && *type_text ? (uint32_t)strtoul(type_text, NULL, 0) : 0x4147u;
   const bool direct = !strcmp(service_name, "NativeAdrenoGpuPublished");
   if (direct && !(type_text && *type_text))
      open_type = 0;
   io_service_t service = IOServiceGetMatchingService(
      kIOMainPortDefault, IOServiceMatching(service_name));
   if (!service)
      return VK_ERROR_INCOMPATIBLE_DRIVER;

   kern_return_t kr = IOServiceOpen(service, mach_task_self(), open_type, &dw.conn);
   IOObjectRelease(service);
   if (kr != KERN_SUCCESS) {
      dw_open_note("IOServiceOpen", kr);
      return vk_startup_errorf(instance, VK_ERROR_INITIALIZATION_FAILED,
                               "IOServiceOpen(%s, 0x%x) failed: 0x%x", service_name, open_type, kr);
   }
   dw.tunnel = !direct;
   if (dw.tunnel && !dw_probe_selector()) {
      IOServiceClose(dw.conn);
      dw.conn = 0;
      dw_open_note("selector", 0);
      return vk_startup_errorf(instance, VK_ERROR_INITIALIZATION_FAILED, "no external-method selector is admitted for this process");
   }

   kr = dw_call(NativeAdrenoMethodQuery, NULL, 0, &dw.params, sizeof(dw.params));
   if (kr == KERN_SUCCESS && dw.params.abi_version != NativeAdrenoAbiVersion)
      kr = kIOReturnUnsupported;
   if (kr == KERN_SUCCESS)
      kr = dw_call(NativeAdrenoMethodGetDeviceInfo, NULL, 0, &dw.info, sizeof(dw.info));
   if (kr != KERN_SUCCESS) {
      IOServiceClose(dw.conn);
      dw.conn = 0;
      dw_open_note("query", kr);
      return vk_startup_errorf(instance, VK_ERROR_INITIALIZATION_FAILED,
                               "NativeAdreno query failed: 0x%x", kr);
   }
   dw.open = true;
   dw.inflight_count = 0;
   dw.last_fence = 0;
   return VK_SUCCESS;
}

static void
dw_close_connection(void)
{
   if (dw.open) {
      IOServiceClose(dw.conn);
      dw.conn = 0;
      dw.open = false;
   }
}

static VkResult
dw_status_to_vk(struct tu_device *dev, kern_return_t kr, const char *what)
{
   if (kr == KERN_SUCCESS)
      return VK_SUCCESS;
   if (kr == kIOReturnTimeout)
      return VK_TIMEOUT;
   return vk_device_set_lost(&dev->vk, "%s failed: 0x%x", what, kr);
}

/* Waits for a fence in short kernel waits so the connection lock is never held for long. */
static VkResult
dw_wait_fence_raw(struct tu_device *dev, uint32_t fence, uint64_t abs_timeout_ns)
{
   for (;;) {
      uint64_t now = os_time_get_nano();
      uint64_t slice = 1000000; /* 1 ms */
      if (abs_timeout_ns != UINT64_MAX && abs_timeout_ns <= now)
         slice = 0;
      NativeAdrenoAbiWaitFence req = {.fence = fence, .timeout_ns = slice};
      kern_return_t kr = dw_call(NativeAdrenoMethodWaitFence, &req, sizeof(req), NULL, 0);
      if (kr == KERN_SUCCESS)
         return VK_SUCCESS;
      if (kr != kIOReturnTimeout)
         return dw_status_to_vk(dev, kr, "wait fence");
      if (slice == 0)
         return VK_TIMEOUT;
      if (abs_timeout_ns != UINT64_MAX && os_time_get_nano() >= abs_timeout_ns)
         return VK_TIMEOUT;
   }
}

static VkResult darwin_collect_retired(struct tu_device *dev, bool opportunistic = false);

static VkResult
dw_wait_fence_locked_free(struct tu_device *dev, uint32_t fence, uint64_t abs_timeout_ns)
{
   VkResult result = dw_wait_fence_raw(dev, fence, abs_timeout_ns);
   /* Fence observation is also a retirement opportunity, so a quiet application
    * need not allocate another BO to release completed deferred storage. */
   /* D409 (upstream): a sweep another thread is running is this opportunity taken; do not wait behind its kernel calls. */
   return result == VK_SUCCESS ? darwin_collect_retired(dev, true) : result;
}

static VkResult
darwin_queue_wait_fence(struct tu_queue *queue, uint32_t fence, uint64_t timeout_ns)
{
   uint64_t abs = timeout_ns == UINT64_MAX ? UINT64_MAX : os_time_get_nano() + timeout_ns;
   return dw_wait_fence_locked_free(queue->device, fence, abs);
}

static int
darwin_submitqueue_new(struct tu_device *dev, struct tu_queue *queue)
{
   /* The kernel client has queue 0 from open(); every submission rides the one shared ring. */
   queue->msm_queue_id = 0;
   return 0;
}

static void
darwin_submitqueue_close(struct tu_device *dev, struct tu_queue *queue)
{
}

/* ---- GPU address space: the client picks addresses out of [va_start, va_start + va_size). ---- */

static VkResult
darwin_allocate_iova(struct tu_device *dev, uint64_t size, uint64_t client_iova,
                     enum tu_bo_alloc_flags flags, uint64_t *iova)
{
   /* Meizu21 D418: every process shares one GPU address range, so the kernel places each mapping: 0 asks for that, and BoMap
    * answers the address. An address the application names itself (capture replay) is passed on; the kernel refuses a taken one. */
   *iova = client_iova;
   return VK_SUCCESS;
}

static void
darwin_free_iova(struct tu_device *dev, uint64_t iova, uint64_t size)
{
   /* Meizu21 D418: unmapping returns the address to the kernel. */
}

/* A partially released or busy entry retains its IOVA and native handle. The
 * caller must never hand it to an allocator again after release was attempted. */
static VkResult
darwin_release_native(struct tu_device *dev, struct darwin_retire_state *retire,
                      struct darwin_retired_bo *bo)
{
   if (bo->token) {
      if (bo->mapping) {
         kern_return_t kr = IOConnectUnmapMemory64(dw.conn, bo->token, mach_task_self(),
                                                  (mach_vm_address_t)(uintptr_t)bo->mapping);
         if (kr != KERN_SUCCESS)
            return retire->failure = vk_device_set_lost(&dev->vk, "deferred CPU unmap failed: 0x%x", kr);
         bo->mapping = NULL;
      }
      NativeAdrenoAbiBoCpuUnmap undo = {.handle = bo->handle, .token = bo->token};
      kern_return_t kr = dw_call(NativeAdrenoMethodBoCpuUnmap, &undo, sizeof(undo), NULL, 0);
      if (kr != KERN_SUCCESS)
         return retire->failure = vk_device_set_lost(&dev->vk, "deferred CPU lease release failed: 0x%x", kr);
      bo->token = 0;
   }
   NativeAdrenoAbiBoFree release = {.handle = bo->handle};
   kern_return_t kr = dw_call(NativeAdrenoMethodBoFree, &release, sizeof(release), NULL, 0);
   if (kr == kIOReturnBusy)
      return VK_NOT_READY;
   if (kr != KERN_SUCCESS)
      return retire->failure = vk_device_set_lost(&dev->vk, "deferred BoFree failed: 0x%x", kr);
   darwin_free_iova(dev, bo->iova, bo->size);
   return VK_SUCCESS;
}

static void
darwin_cache_remove(struct darwin_retire_state *retire, unsigned at)
{
   const uint64_t bytes = retire->cache[at].bo.size;
   retire->cache_bytes -= bytes;
   retire->cache[at] = retire->cache[--retire->cache_count];
   retire->cache[retire->cache_count] = {};
   darwin_cache_stats[5].fetch_sub(bytes, std::memory_order_relaxed);
   darwin_cache_stats[7].fetch_sub(1, std::memory_order_relaxed);
}

static VkResult
darwin_cache_evict(struct tu_device *dev, struct darwin_retire_state *retire, unsigned at)
{
   struct darwin_cached_bo *entry = &retire->cache[at];
   entry->releasing = true;
   VkResult result = darwin_release_native(dev, retire, &entry->bo);
   if (result == VK_SUCCESS) {
      darwin_cache_remove(retire, at);
      darwin_cache_stats[3].fetch_add(1, std::memory_order_relaxed);
   }
   return result;
}

static bool
darwin_cache_flush(struct tu_device *dev, struct darwin_retire_state *retire)
{
   const unsigned before = retire->cache_count;
   if (before) darwin_cache_stats[4].fetch_add(1, std::memory_order_relaxed);
   for (unsigned i = before; i-- > 0 && retire->failure == VK_SUCCESS;)
      darwin_cache_evict(dev, retire, i);
   return retire->cache_count < before;
}

/* Called only after the recorded fence completed, under retire->lock. */
static bool
darwin_cache_put(struct tu_device *dev, struct darwin_retire_state *retire,
                 const struct darwin_retired_bo *bo)
{
   if (!bo->cacheable || !bo->size || bo->size > DARWIN_CACHE_MAX_BO)
      return false;
   while (retire->cache_count == DARWIN_CACHED_BOS ||
          retire->cache_bytes > DARWIN_CACHE_BYTES - bo->size) {
      unsigned oldest = 0;
      for (unsigned i = 1; i < retire->cache_count; ++i)
         if (retire->cache[i].stamp < retire->cache[oldest].stamp) oldest = i;
      if (darwin_cache_evict(dev, retire, oldest) != VK_SUCCESS)
         return false;
   }
   retire->cache[retire->cache_count++] = {*bo, ++retire->cache_stamp, false};
   retire->cache_bytes += bo->size;
   darwin_cache_stats[2].fetch_add(1, std::memory_order_relaxed);
   const uint64_t total = darwin_cache_stats[5].fetch_add(bo->size, std::memory_order_relaxed) + bo->size;
   uint64_t peak = darwin_cache_stats[6].load(std::memory_order_relaxed);
   while (peak < total && !darwin_cache_stats[6].compare_exchange_weak(peak, total, std::memory_order_relaxed)) {}
   darwin_cache_stats[7].fetch_add(1, std::memory_order_relaxed);
   return true;
}

static bool
darwin_cache_get(struct darwin_retire_state *retire, uint64_t size, bool read_only,
                 bool need_mapping, struct darwin_retired_bo *out)
{
   darwin_cache_stats[0].fetch_add(1, std::memory_order_relaxed);
   int best = -1;
   for (unsigned i = 0; i < retire->cache_count; ++i) {
      const struct darwin_cached_bo *entry = &retire->cache[i];
      /* Upstream best fit: at most a quarter larger, smallest first, newest
       * among equal sizes. Subtraction avoids an overflowing upper bound. */
      if (!entry->releasing && size && entry->bo.size >= size && entry->bo.size - size <= size / 4 &&
          entry->bo.read_only == read_only &&
          (!need_mapping || (entry->bo.mapping && entry->bo.token)) &&
          (best < 0 || entry->bo.size < retire->cache[best].bo.size ||
           (entry->bo.size == retire->cache[best].bo.size && entry->stamp > retire->cache[best].stamp))) best = i;
   }
   if (best < 0) return false;
   *out = retire->cache[best].bo;
   darwin_cache_remove(retire, best);
   darwin_cache_stats[1].fetch_add(1, std::memory_order_relaxed);
   if (out->size > size) darwin_cache_fit_stats[1].fetch_add(1, std::memory_order_relaxed);
   return true;
}

/* UniXNU size classes: 4 KiB through 16 KiB, then quarter-power-of-two
 * steps. Only bounded owned BOs use this rounding; imports keep their extent. */
static uint64_t
darwin_size_class(uint64_t size)
{
   if (!size || size > DARWIN_CACHE_MAX_BO) return size;
   size = (size + 4095) & ~uint64_t(4095);
   if (size <= 16384) return size;
   const uint64_t step = (uint64_t(1) << (63 - __builtin_clzll(size - 1))) / 4;
   return (size + step - 1) / step * step;
}

static void
darwin_watch_memory_pressure(void)
{
   static pthread_once_t once = PTHREAD_ONCE_INIT;
   pthread_once(&once, [] {
      dispatch_source_t source = dispatch_source_create(DISPATCH_SOURCE_TYPE_MEMORYPRESSURE, 0,
         DISPATCH_MEMORYPRESSURE_WARN | DISPATCH_MEMORYPRESSURE_CRITICAL,
         dispatch_get_global_queue(QOS_CLASS_UTILITY, 0));
      if (!source) return;
      dispatch_source_set_event_handler_f(source, [](void *) {
         darwin_memory_pressure.fetch_add(1, std::memory_order_relaxed);
      });
      dispatch_activate(source);
   });
}

/* Called under retire->lock. All fence polls are nonblocking. Failed/uncertain
 * releases retain the record and the IOVA; a busy BO is retried by a later sweep. */
static VkResult
darwin_reap_locked(struct tu_device *dev, struct darwin_retire_state *retire)
{
   if (retire->failure != VK_SUCCESS)
      return retire->failure;
   /* Cache only within this sweep. Persisting a bare 32-bit fence across sweeps
    * could mistake a later wrapped value for an old observed completion. */
   uint32_t completed_fence = 0;
   bool have_completed_fence = false;
   while (retire->count) {
      struct darwin_retired_bo *bo = &retire->entries[retire->head];
      if (bo->fence && (!have_completed_fence || bo->fence != completed_fence)) {
         VkResult result = dw_wait_fence_raw(dev, bo->fence, 0);
         if (result == VK_TIMEOUT)
            return VK_SUCCESS;
         if (result != VK_SUCCESS)
            return retire->failure = result;
         have_completed_fence = true;
         completed_fence = bo->fence;
      }
      if (!darwin_cache_put(dev, retire, bo)) {
         if (retire->failure != VK_SUCCESS) return retire->failure;
         /* Once release started, a busy entry may no longer re-enter the cache. */
         bo->cacheable = false;
         VkResult result = darwin_release_native(dev, retire, bo);
         if (result == VK_NOT_READY) return VK_SUCCESS;
         if (result != VK_SUCCESS) return result;
      }
      *bo = {};
      retire->head = (retire->head + 1) % DARWIN_RETIRED_BOS;
      --retire->count;
      ++retire->reaped;
   }
   return VK_SUCCESS;
}

static VkResult
darwin_collect_retired(struct tu_device *dev, bool opportunistic)
{
   struct darwin_retire_state *retire = (struct darwin_retire_state *)dev->darwin_retire;
   if (opportunistic) {
      if (pthread_mutex_trylock(&retire->lock))
         return VK_SUCCESS;
   } else {
      pthread_mutex_lock(&retire->lock);
   }
   VkResult result = darwin_reap_locked(dev, retire);
   const uint32_t pressure = darwin_memory_pressure.load(std::memory_order_relaxed);
   if (result == VK_SUCCESS && pressure != retire->pressure_seen) {
      retire->pressure_seen = pressure;
      darwin_cache_flush(dev, retire);
      result = retire->failure;
   }
   pthread_mutex_unlock(&retire->lock);
   return result;
}

static VkResult
darwin_map_failure(struct tu_device *dev, uint64_t handle, uint64_t iova,
                   uint64_t size, kern_return_t map_error)
{
   NativeAdrenoAbiBoFree release = {.handle = handle};
   kern_return_t cleanup = dw_call(NativeAdrenoMethodBoFree, &release, sizeof(release), NULL, 0);
   if (cleanup == KERN_SUCCESS) {
      darwin_free_iova(dev, iova, size);
      return vk_errorf(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY, "BoMap failed: 0x%x", map_error);
   }
   /* A failed map may have modified tables. Unknown cleanup never authorizes
    * reusing its IOVA, even though no tu_bo could be published to the caller. */
   struct darwin_retire_state *retire = (struct darwin_retire_state *)dev->darwin_retire;
   pthread_mutex_lock(&retire->lock);
   retire->failure = vk_device_set_lost(&dev->vk, "BoMap cleanup failed: 0x%x; retaining native allocation and IOVA", cleanup);
   VkResult result = retire->failure;
   pthread_mutex_unlock(&retire->lock);
   return result;
}

/* ---- buffer objects ---- */

static VkResult
darwin_bo_init(struct tu_device *dev, struct vk_object_base *base,
               struct tu_bo **out_bo, uint64_t size, uint64_t client_iova,
               VkMemoryPropertyFlags mem_property,
               enum tu_bo_alloc_flags flags, struct tu_sparse_vma *lazy_vma,
               const char *name)
{
   MESA_TRACE_FUNC();
   if (lazy_vma)
      return vk_error(dev, VK_ERROR_FEATURE_NOT_PRESENT);

   struct darwin_retire_state *retire = (struct darwin_retire_state *)dev->darwin_retire;
   static const bool enabled = debug_get_bool_option("TU_DARWIN_BO_CACHE", true);
   const unsigned reusable_flags = TU_BO_ALLOC_ALLOW_DUMP | TU_BO_ALLOC_GPU_READ_ONLY | TU_BO_ALLOC_INTERNAL_RESOURCE;
   const bool cacheable = enabled && !client_iova && !(flags & ~reusable_flags) && size && size <= DARWIN_CACHE_MAX_BO;
   const bool read_only = !!(flags & TU_BO_ALLOC_GPU_READ_ONLY);
   uint64_t alloc_size = cacheable ? darwin_size_class(size) : size;
   if (alloc_size != size) darwin_cache_fit_stats[0].fetch_add(1, std::memory_order_relaxed);
   struct darwin_retired_bo hit = {};
   bool reused = false;
   if (!cacheable) {
      VkResult collected = darwin_collect_retired(dev);
      if (collected != VK_SUCCESS)
         return collected;
   } else {
      /* D409 (upstream): sweep retired BOs (kernel calls under the lock every allocating thread takes) only when the cache
       * has nothing for this allocation. */
      pthread_mutex_lock(&retire->lock);
      VkResult swept = retire->failure;
      reused = swept == VK_SUCCESS &&
               darwin_cache_get(retire, alloc_size, read_only, !!(flags & TU_BO_ALLOC_INTERNAL_RESOURCE), &hit);
      if (swept == VK_SUCCESS && !reused && retire->count) {
         swept = darwin_reap_locked(dev, retire);
         if (swept == VK_SUCCESS)
            reused = darwin_cache_get(retire, alloc_size, read_only, !!(flags & TU_BO_ALLOC_INTERNAL_RESOURCE), &hit);
      }
      const bool pressed = darwin_memory_pressure.load(std::memory_order_relaxed) != retire->pressure_seen;
      pthread_mutex_unlock(&retire->lock);
      if (swept != VK_SUCCESS)
         return swept;
      if (pressed && !reused) {
         swept = darwin_collect_retired(dev);
         if (swept != VK_SUCCESS)
            return swept;
      }
   }
   uint64_t iova = reused ? hit.iova : 0;
   NativeAdrenoAbiBoAllocReply reply = {};
   reply.handle = hit.handle;
   if (reused) alloc_size = hit.size;
   if (reused && (flags & TU_BO_ALLOC_INTERNAL_RESOURCE))
      memset(hit.mapping, 0, alloc_size);
   for (bool flushed = false; !reused;) {
      VkResult result = darwin_allocate_iova(dev, alloc_size, client_iova, flags, &iova);
      if (result == VK_ERROR_OUT_OF_DEVICE_MEMORY && !flushed) {
         flushed = true;
         pthread_mutex_lock(&retire->lock);
         bool released = darwin_cache_flush(dev, retire);
         VkResult failure = retire->failure;
         pthread_mutex_unlock(&retire->lock);
         if (failure != VK_SUCCESS) return failure;
         if (released) continue;
      }
      if (result != VK_SUCCESS) return result;
      NativeAdrenoAbiBoAlloc alloc = {.bytes = alloc_size, .align_log2 = 12, .contiguous = 0};
      kern_return_t kr = dw_call(NativeAdrenoMethodBoAlloc, &alloc, sizeof(alloc), &reply, sizeof(reply));
      if (kr != KERN_SUCCESS) {
         darwin_free_iova(dev, iova, alloc_size);
         if (!flushed) {
            flushed = true;
            pthread_mutex_lock(&retire->lock);
            bool released = darwin_cache_flush(dev, retire);
            VkResult failure = retire->failure;
            pthread_mutex_unlock(&retire->lock);
            if (failure != VK_SUCCESS) return failure;
            if (released) continue;
         }
         return vk_errorf(dev, VK_ERROR_OUT_OF_DEVICE_MEMORY, "BoAlloc failed: 0x%x", kr);
      }
      NativeAdrenoAbiBoMap map = {
         .handle = reply.handle, .iova = iova, .permissions = read_only ? 1u : 3u,
         .writeback = 0, .shareability = 2,
      };
      NativeAdrenoAbiBoMapReply mapped = {};
      kr = dw_call(NativeAdrenoMethodBoMap, &map, sizeof(map), &mapped, sizeof(mapped));
      if (kr != KERN_SUCCESS) return darwin_map_failure(dev, reply.handle, iova, alloc_size, kr);
      iova = mapped.iova;
      if (cacheable) {
         darwin_cache_fit_stats[2].fetch_add(1, std::memory_order_relaxed);
         darwin_cache_fit_stats[3].fetch_add(alloc_size, std::memory_order_relaxed);
      }
      break;
   }

   uint32_t gem_handle = (uint32_t)reply.handle;
   struct tu_bo *bo = tu_device_lookup_bo(dev, gem_handle);
   assert(bo && bo->gem_handle == 0);

   name = tu_debug_bos_add(dev, size, name);

   *bo = (struct tu_bo) {
      .gem_handle = gem_handle,
      .size = size,
      .iova = iova,
      .name = name,
      .refcnt = 1,
      .implicit_sync = !!(flags & TU_BO_ALLOC_IMPLICIT_SYNC),
      .base = base,
      .unique_id = reply.handle,
   };
   bo->darwin_handle = reply.handle;
   bo->darwin_cacheable = cacheable;
   bo->darwin_alloc_size = cacheable ? alloc_size : 0;
   bo->darwin_read_only = read_only;
   if (reused && hit.mapping) {
      bo->map = hit.mapping;
      bo->darwin_token = hit.token;
      bo->never_unmap = true;
   }


   tu_dump_bo_init(dev, bo);
   TU_RMV(bo_allocate, dev, bo);

   *out_bo = bo;
   if (flags & TU_BO_ALLOC_INTERNAL_RESOURCE) {
      TU_RMV(internal_resource_create, dev, bo);
      TU_RMV(resource_name, dev, bo, name);
   }
   return VK_SUCCESS;
}

/* VK_EXT_external_memory_host: the kernel pins the caller's pages (an IOSurface's) as a BO, which is then mapped into the GPU like any
 * other. The CPU keeps the caller's own mapping, so there is no CPU-map token and the BO is "mapped" at the caller's pointer. */
static VkResult
darwin_bo_init_host(struct tu_device *dev, struct tu_bo **out_bo, void *pointer, uint64_t size)
{
   if (!(dw.params.flags & NativeAdrenoParamsHostImport))
      return vk_error(dev, VK_ERROR_INVALID_EXTERNAL_HANDLE);
   VkResult collected = darwin_collect_retired(dev);
   if (collected != VK_SUCCESS)
      return collected;
   uint64_t iova;
   VkResult result = darwin_allocate_iova(dev, size, 0, TU_BO_ALLOC_NO_FLAGS, &iova);
   if (result != VK_SUCCESS)
      return result;

   NativeAdrenoAbiBoImport import = {.address = (uint64_t)(uintptr_t)pointer, .bytes = size};
   NativeAdrenoAbiBoAllocReply reply = {};
   kern_return_t kr = dw_call(NativeAdrenoMethodBoImport, &import, sizeof(import), &reply, sizeof(reply));
   if (kr != KERN_SUCCESS) {
      darwin_free_iova(dev, iova, size);
      return vk_errorf(dev, VK_ERROR_INVALID_EXTERNAL_HANDLE, "BoImport failed: 0x%x", kr);
   }
   NativeAdrenoAbiBoMap map = {.handle = reply.handle, .iova = iova, .permissions = 3u, .writeback = 0, .shareability = 2};
   NativeAdrenoAbiBoMapReply mapped = {};
   kr = dw_call(NativeAdrenoMethodBoMap, &map, sizeof(map), &mapped, sizeof(mapped));
   if (kr != KERN_SUCCESS) {
      return darwin_map_failure(dev, reply.handle, iova, size, kr);
   }
   iova = mapped.iova;

   uint32_t gem_handle = (uint32_t)reply.handle;
   struct tu_bo *bo = tu_device_lookup_bo(dev, gem_handle);
   assert(bo && bo->gem_handle == 0);
   *bo = (struct tu_bo) {
      .gem_handle = gem_handle,
      .size = size,
      .iova = iova,
      .name = tu_debug_bos_add(dev, size, "host import"),
      .refcnt = 1,
      .unique_id = reply.handle,
   };
   bo->darwin_handle = reply.handle;
   bo->darwin_token = 0;
   bo->map = pointer;
   bo->never_unmap = true;
   tu_dump_bo_init(dev, bo);
   TU_RMV(bo_allocate, dev, bo);
   *out_bo = bo;
   return VK_SUCCESS;
}

static VkResult
darwin_bo_init_dmabuf(struct tu_device *dev, struct tu_bo **out_bo,
                      uint64_t size, enum tu_bo_alloc_flags flags, int prime_fd)
{
   /* Darwin has no dmabuf; the later equivalent is an IOSurface import. */
   return vk_error(dev, VK_ERROR_FEATURE_NOT_PRESENT);
}

static int
darwin_bo_export_dmabuf(struct tu_device *dev, struct tu_bo *bo)
{
   return -1;
}

static VkResult
darwin_bo_map(struct tu_device *dev, struct tu_bo *bo, void *placed_addr)
{
   NativeAdrenoAbiBoCpuMap req = {.handle = bo->darwin_handle};
   NativeAdrenoAbiBoCpuMapReply reply = {};
   kern_return_t kr = dw_call(NativeAdrenoMethodBoCpuMap, &req, sizeof(req), &reply, sizeof(reply));
   if (kr != KERN_SUCCESS)
      return vk_errorf(dev, VK_ERROR_MEMORY_MAP_FAILED, "BoCpuMap failed: 0x%x", kr);

   mach_vm_address_t address = (mach_vm_address_t)(uintptr_t)placed_addr;
   mach_vm_size_t length = 0;
   /* IOUserClient::mapClientMemory64 takes the cache mode from THESE flags, not from the descriptor the driver returns, so a plain
    * kIOMapAnywhere would give a cached mapping of memory the GPU reads non-cacheable. Write combine is Normal non-cacheable: the
    * GPU sees CPU writes after a barrier, and memcpy/unaligned stores stay legal (device-memory mappings fault on those). */
   uint32_t options = (placed_addr ? 0 : kIOMapAnywhere) | kIOMapWriteCombineCache;
   kr = IOConnectMapMemory64(dw.conn, reply.token, mach_task_self(), &address, &length, options);
   const uint64_t map_size = bo->darwin_alloc_size ? bo->darwin_alloc_size : bo->size;
   if (kr != KERN_SUCCESS || !address || length < map_size) {
      NativeAdrenoAbiBoCpuUnmap undo = {.handle = bo->darwin_handle, .token = reply.token};
      dw_call(NativeAdrenoMethodBoCpuUnmap, &undo, sizeof(undo), NULL, 0);
      return vk_errorf(dev, VK_ERROR_MEMORY_MAP_FAILED, "IOConnectMapMemory64 failed: 0x%x", kr);
   }

   bo->map = (void *)(uintptr_t)address;
   bo->darwin_token = reply.token;
   /* The mapping belongs to the kernel descriptor; tu_bo_unmap() must not munmap() it. It goes away in bo_finish. */
   bo->never_unmap = true;
   TU_RMV(bo_map, dev, bo);
   return VK_SUCCESS;
}

static void
darwin_bo_allow_dump(struct tu_device *dev, struct tu_bo *bo)
{
}

static void
darwin_bo_set_metadata(struct tu_device *dev, struct tu_bo *bo, void *metadata,
                       uint32_t metadata_size)
{
   if (metadata_size > NativeAdrenoAbiMetadataBytes)
      return;
   NativeAdrenoAbiMetadata req = {.handle = bo->darwin_handle, .bytes = metadata_size};
   memcpy(req.text, metadata, metadata_size);
   dw_call(NativeAdrenoMethodSetMetadata, &req, sizeof(req), NULL, 0);
}

static int
darwin_bo_get_metadata(struct tu_device *dev, struct tu_bo *bo, void *metadata,
                       uint32_t metadata_size)
{
   NativeAdrenoAbiMetadata req = {.handle = bo->darwin_handle,
                                  .bytes = MIN2(metadata_size, NativeAdrenoAbiMetadataBytes)};
   NativeAdrenoAbiMetadata reply = {};
   if (dw_call(NativeAdrenoMethodGetMetadata, &req, sizeof(req), &reply, sizeof(reply)) != KERN_SUCCESS)
      return -1;
   memcpy(metadata, reply.text, MIN2(reply.bytes, metadata_size));
   return 0;
}

/* Waits until every submission made so far has retired, so a freed buffer cannot still be in flight. The kernel also
 * retires completed jobs itself; this only covers the window before the GPU passes the last fence. */
static VkResult
darwin_wait_idle(struct tu_device *dev)
{
   pthread_mutex_lock(&dw.lock);
   uint32_t last = dw.last_fence;
   pthread_mutex_unlock(&dw.lock);
   if (last)
      return dw_wait_fence_locked_free(dev, last, os_time_get_nano() + 5000000000ull);
   return VK_SUCCESS;
}

static void
darwin_bo_finish(struct tu_device *dev, struct tu_bo *bo)
{
   assert(bo->gem_handle);

   u_rwlock_rdlock(&dev->dma_bo_lock);

   if (!p_atomic_dec_zero(&bo->refcnt)) {
      u_rwlock_rdunlock(&dev->dma_bo_lock);
      return;
   }

   tu_debug_bos_del(dev, bo);
   tu_dump_bo_del(dev, bo);

   if (bo->map && bo->darwin_token)
      TU_RMV(bo_unmap, dev, bo);
   TU_RMV(bo_destroy, dev, bo);

   struct darwin_retire_state *retire = (struct darwin_retire_state *)dev->darwin_retire;
   pthread_mutex_lock(&retire->lock);
   darwin_reap_locked(dev, retire);
   if (retire->count == DARWIN_RETIRED_BOS && retire->failure == VK_SUCCESS) {
      ++retire->pressure_waits;
      pthread_mutex_unlock(&retire->lock);
      VkResult waited = darwin_wait_idle(dev);
      pthread_mutex_lock(&retire->lock);
      if (waited != VK_SUCCESS)
         retire->failure = vk_device_set_lost(&dev->vk, "deferred BO pressure wait failed");
      else
         darwin_reap_locked(dev, retire);
   }
   if (retire->count < DARWIN_RETIRED_BOS) {
      pthread_mutex_lock(&dw.lock);
      uint32_t fence = dw.last_fence;
      pthread_mutex_unlock(&dw.lock);
      unsigned slot = (retire->head + retire->count) % DARWIN_RETIRED_BOS;
      retire->entries[slot] = {bo->darwin_handle, bo->iova, bo->darwin_alloc_size ? bo->darwin_alloc_size : bo->size,
                             bo->map, bo->darwin_token, fence,
                             bo->darwin_cacheable, bo->darwin_read_only};
      ++retire->count;
      ++retire->enqueued;
      /* data-a-live (tools/turnip/pandora_bo_finish_order.py): the BO structs live in a sparse array indexed by
       * the kernel slot: zero the entry before the reap below can free that slot, which the next BoAlloc of any
       * thread may get and fill this same struct with (msm_bo_gem_close zeroes before GEM_CLOSE likewise). */
      memset(bo, 0, sizeof(*bo));
      darwin_reap_locked(dev, retire);
   } else {
      /* No reusable range is reported on error. The kernel still owns the handle
       * and view; connection teardown must drain them, even if this record cannot fit. */
      retire->failure = vk_device_set_lost(&dev->vk, "deferred BO queue remains full; retaining native allocation");
      memset(bo, 0, sizeof(*bo));
   }
   pthread_mutex_unlock(&retire->lock);

   u_rwlock_rdunlock(&dev->dma_bo_lock);
}

/* ---- submissions ---- */

struct tu_darwin_queue_submit {
   struct util_dynarray commands; /* NativeAdrenoAbiSubmitBuffer */
};

static void *
darwin_submit_create(struct tu_device *device)
{
   return vk_zalloc(&device->vk.alloc, sizeof(struct tu_darwin_queue_submit), 8,
                    VK_SYSTEM_ALLOCATION_SCOPE_DEVICE);
}

static void
darwin_submit_finish(struct tu_device *device, void *_submit)
{
   struct tu_darwin_queue_submit *submit = (struct tu_darwin_queue_submit *)_submit;
   util_dynarray_fini(&submit->commands);
   vk_free(&device->vk.alloc, submit);
}

/* Meizu21 D251: with kern.meizu_gpu_prof=1 (serial "tune prof 1") count the PM4 packets of every submitted command stream by opcode and,
 * every 6 s, write the busiest ones to the kernel log (kern.meizu_ui_log): how many draws, state loads, event writes, waits for idle, markers
 * and register writes each frame really carries, which is what the GPU spends its per-pass and per-draw time on. */
static struct {
   pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
   uint64_t cnt[132], dw[132], ev[256], submits, ibs, words, check_ns, last_ns;
   uint64_t blit_n[7], blit_px[7], blit_op[4];
   uint32_t r84[16], r88[16], rb4[16], sample[3][48];
   unsigned samples;
   int on;
} dprof;

/* D256: which Vulkan command a CP_BLIT came from: tu_clear_blit.cc sets tu_darwin_blit_tag on entry to each transfer/clear command and r2d_run counts. */
__thread unsigned tu_darwin_blit_tag;
static std::atomic<uint64_t> darwin_blit_by_tag[16];
static std::atomic<uint64_t> darwin_op_calls[16], darwin_op_regions[16], darwin_op_units[16];
static std::atomic<int> darwin_prof_gate;
void tu_darwin_blit_count(void);
void
tu_darwin_blit_count(void)
{
   if (!darwin_prof_gate.load(std::memory_order_relaxed)) return;
   darwin_blit_by_tag[tu_darwin_blit_tag & 15].fetch_add(1, std::memory_order_relaxed);
}
void tu_darwin_op_note(unsigned tag, unsigned regions, uint64_t units);
void
tu_darwin_op_note(unsigned tag, unsigned regions, uint64_t units)
{
   if (!darwin_prof_gate.load(std::memory_order_relaxed)) return;
   darwin_op_calls[tag & 15].fetch_add(1, std::memory_order_relaxed);
   darwin_op_regions[tag & 15].fetch_add(regions, std::memory_order_relaxed);
   darwin_op_units[tag & 15].fetch_add(units, std::memory_order_relaxed);
}

static void
darwin_prof_log(const char *text)
{
   sysctlbyname("kern.meizu_ui_log", NULL, NULL, (void *)text, strlen(text));
}

static void
darwin_prof_flush(uint64_t window_ns)
{
   char line[250];
   snprintf(line, sizeof line, "PM4 %llums: submits=%llu ibs=%llu Kdw=%llu (per submit: ibs %llu, dw %llu)", (unsigned long long)(window_ns / 1000000),
            (unsigned long long)dprof.submits, (unsigned long long)dprof.ibs, (unsigned long long)(dprof.words / 1000),
            (unsigned long long)(dprof.submits ? dprof.ibs / dprof.submits : 0), (unsigned long long)(dprof.submits ? dprof.words / dprof.submits : 0));
   darwin_prof_log(line);
   for (int round = 0; round < 12; round++) {
      int best = -1;
      for (int i = 0; i < 132; i++)
         if (dprof.dw[i] && (best < 0 || dprof.dw[i] > dprof.dw[best])) best = i;
      if (best < 0) break;
      snprintf(line, sizeof line, "PM4 op %s%02x n=%llu (%llu/submit) dw=%llu (%llu/submit)", best == 128 ? "reg(type4) " : best == 129 ? "other " : "0x", best >= 128 ? 0 : best,
               (unsigned long long)dprof.cnt[best], (unsigned long long)(dprof.submits ? dprof.cnt[best] / dprof.submits : 0),
               (unsigned long long)dprof.dw[best], (unsigned long long)(dprof.submits ? dprof.dw[best] / dprof.submits : 0));
      darwin_prof_log(line);
      dprof.dw[best] = 0;
   }
   char ev[240];
   unsigned u = (unsigned)snprintf(ev, sizeof ev, "PM4 event-write types:");
   for (int i = 0; i < 256 && u + 18 < sizeof ev; i++)
      if (dprof.ev[i]) u += (unsigned)snprintf(ev + u, sizeof ev - u, " %02x:%llu", i, (unsigned long long)dprof.ev[i]);
   darwin_prof_log(ev);
   {
      static const char *const names[7] = {"<=16px", "<=256", "<=4K", "<=64K", "<=1M", ">1M", "huge"};
      unsigned k = (unsigned)snprintf(ev, sizeof ev, "PM4 blits by dest area:");
      for (int i = 0; i < 6 && k + 40 < sizeof ev; i++)
         k += (unsigned)snprintf(ev + k, sizeof ev - k, " %s n=%llu Mpx=%llu", names[i], (unsigned long long)dprof.blit_n[i], (unsigned long long)(dprof.blit_px[i] / 1000000));
      darwin_prof_log(ev);
      snprintf(ev, sizeof ev, "PM4 blit payload op: 0:%llu 1:%llu 2:%llu 3:%llu", (unsigned long long)dprof.blit_op[0], (unsigned long long)dprof.blit_op[1],
               (unsigned long long)dprof.blit_op[2], (unsigned long long)dprof.blit_op[3]);
      darwin_prof_log(ev);
      for (unsigned s = 0; s < dprof.samples && s < 3; s++) {
         const uint32_t *x = dprof.sample[s];
         snprintf(ev, sizeof ev, "PM4 blit%u 84xx:%x %x %x %x %x %x %x | 88c0:%x %x %x %x %x %x %x %x | b4c0:%x %x %x %x %x %x %x %x", s, x[0], x[1], x[2], x[3], x[4], x[5], x[6],
                  x[16], x[17], x[18], x[19], x[20], x[21], x[22], x[23], x[32], x[33], x[34], x[35], x[36], x[37], x[38], x[39]);
         darwin_prof_log(ev);
      }
   }
   {
      static const char *const tn[13] = {"other", "CopyBuf", "BufToImg", "ImgToBuf", "CopyImg", "BlitImg", "Resolve", "Fill", "Update", "ClearImg", "ClearDS", "ClearAtt", "LoadClear"};
      char tl[240];
      unsigned tk = (unsigned)snprintf(tl, sizeof tl, "PM4 blit origin:");
      for (int i = 0; i < 13 && tk + 30 < sizeof tl; i++) {
         const uint64_t v = darwin_blit_by_tag[i].exchange(0, std::memory_order_relaxed);
         if (v) tk += (unsigned)snprintf(tl + tk, sizeof tl - tk, " %s=%llu", tn[i], (unsigned long long)v);
      }
      darwin_prof_log(tl);
      for (int i = 1; i <= 5; i++) {
         const uint64_t calls = darwin_op_calls[i].exchange(0, std::memory_order_relaxed), regions = darwin_op_regions[i].exchange(0, std::memory_order_relaxed),
                        units = darwin_op_units[i].exchange(0, std::memory_order_relaxed);
         if (!calls) continue;
         snprintf(tl, sizeof tl, "PM4 vk-op %s: calls=%llu regions=%llu %s=%llu (per call: %llu regions)", tn[i], (unsigned long long)calls, (unsigned long long)regions,
                  i == 1 ? "KB" : "Kpx", (unsigned long long)(units / 1000), (unsigned long long)(regions / calls));
         darwin_prof_log(tl);
      }
   }
   memset(dprof.cnt, 0, sizeof dprof.cnt);
   memset(dprof.dw, 0, sizeof dprof.dw);
   memset(dprof.ev, 0, sizeof dprof.ev);
   memset(dprof.blit_n, 0, sizeof dprof.blit_n);
   memset(dprof.blit_px, 0, sizeof dprof.blit_px);
   memset(dprof.blit_op, 0, sizeof dprof.blit_op);
   dprof.samples = 0;
   dprof.submits = dprof.ibs = dprof.words = 0;
}

static void
darwin_prof_scan(struct tu_cs_entry *entries, unsigned num_entries)
{
   const uint64_t now = os_time_get_nano();
   pthread_mutex_lock(&dprof.lock);
   if (now - dprof.check_ns > 1000000000ull) {
      dprof.check_ns = now;
      int v = 0; size_t sz = sizeof v;
      if (sysctlbyname("kern.meizu_gpu_prof", &v, &sz, NULL, 0)) v = 0;
      darwin_prof_gate.store(v, std::memory_order_relaxed);
      if (v != dprof.on) { for (int q = 0; q < 16; q++) { darwin_blit_by_tag[q].store(0); darwin_op_calls[q].store(0); darwin_op_regions[q].store(0); darwin_op_units[q].store(0); } dprof.on = v; dprof.last_ns = 0; memset(dprof.cnt, 0, sizeof dprof.cnt); memset(dprof.dw, 0, sizeof dprof.dw); memset(dprof.ev, 0, sizeof dprof.ev); dprof.submits = dprof.ibs = dprof.words = 0; }
   }
   if (!dprof.on) { pthread_mutex_unlock(&dprof.lock); return; }
   if (!dprof.last_ns) dprof.last_ns = now;
   dprof.submits++;
   for (unsigned e = 0; e < num_entries; e++) {
      if (!entries[e].bo || !entries[e].bo->map) continue;
      const uint32_t *w = (const uint32_t *)((const uint8_t *)entries[e].bo->map + entries[e].offset);
      const unsigned n = entries[e].size / 4;
      dprof.ibs++;
      dprof.words += n;
      for (unsigned i = 0; i < n;) {
         const uint32_t h = w[i];
         unsigned op, len;
         if ((h >> 28) == 0x7) { op = (h >> 16) & 0x7f; len = 1 + (h & 0x3fff); }
         else if ((h >> 28) == 0x4) { op = 128; len = 1 + (h & 0x7f); }
         else { op = 129; len = 1; }
         if (i + len > n) len = n - i;
         if (op == 128) {
            const unsigned base = (h >> 8) & 0x7ffff;
            for (unsigned k = 0; k + 1 < len; k++) {
               const unsigned r = base + k;
               if (r >= 0x8400 && r < 0x8410) dprof.r84[r - 0x8400] = w[i + 1 + k];
               else if (r >= 0x88c0 && r < 0x88d0) dprof.r88[r - 0x88c0] = w[i + 1 + k];
               else if (r >= 0xb4c0 && r < 0xb4d0) dprof.rb4[r - 0xb4c0] = w[i + 1 + k];
            }
         } else if (op == 0x2c) {
            const uint32_t tl = dprof.r84[5], br = dprof.r84[6];
            const uint64_t bw = (uint64_t)(br & 0xffff) + 1 - (tl & 0xffff), bh = (uint64_t)(br >> 16) + 1 - (tl >> 16);
            const uint64_t area = (bw > 65536 || bh > 65536) ? ~0ull : bw * bh;
            const unsigned b = area <= 16 ? 0 : area <= 256 ? 1 : area <= 4096 ? 2 : area <= 65536 ? 3 : area <= 1048576 ? 4 : area == ~0ull ? 6 : 5;
            dprof.blit_n[b]++;
            dprof.blit_px[b] += area == ~0ull ? 0 : area;
            if (len > 1) dprof.blit_op[w[i + 1] & 3]++;
            if (dprof.samples < 3 && (dprof.blit_n[0] + dprof.blit_n[1] + dprof.blit_n[2] + dprof.blit_n[3] + dprof.blit_n[4] + dprof.blit_n[5] + dprof.blit_n[6]) % 997 == 1) {
               uint32_t *sm = dprof.sample[dprof.samples++];
               memcpy(sm, dprof.r84, 64); memcpy(sm + 16, dprof.r88, 64); memcpy(sm + 32, dprof.rb4, 64);
            }
         }
         dprof.cnt[op]++;
         dprof.dw[op] += len;
         if (op == 0x46 && len > 1) dprof.ev[w[i + 1] & 0xff]++;
         i += len;
      }
   }
   if (now - dprof.last_ns >= 6000000000ull) {
      darwin_prof_flush(now - dprof.last_ns);
      dprof.last_ns = now;
   }
   pthread_mutex_unlock(&dprof.lock);
}

static void
darwin_submit_add_entries(struct tu_device *device, void *_submit,
                          struct tu_cs_entry *entries, unsigned num_entries)
{
   struct tu_darwin_queue_submit *submit = (struct tu_darwin_queue_submit *)_submit;
   darwin_prof_scan(entries, num_entries);
   NativeAdrenoAbiSubmitBuffer *cmds = (NativeAdrenoAbiSubmitBuffer *)
      util_dynarray_grow(&submit->commands, NativeAdrenoAbiSubmitBuffer, num_entries);
   for (unsigned i = 0; i < num_entries; i++) {
      cmds[i] = (NativeAdrenoAbiSubmitBuffer) {
         .handle = entries[i].bo->darwin_handle,
         .iova = entries[i].bo->iova + entries[i].offset,
         .bytes = entries[i].size,
      };
   }
}

static void
darwin_submit_add_bind(struct tu_device *device, void *_submit,
                       struct tu_sparse_vma *vma, uint64_t vma_offset,
                       struct tu_bo *bo, uint64_t bo_offset, uint64_t size)
{
   UNREACHABLE("sparse binding is not supported by the NativeAdreno kernel client");
}

/* ---- synchronization: a sync is either signaled, unsignaled, or pending on one kernel fence ---- */

enum darwin_sync_state {
   DARWIN_SYNC_UNSIGNALED,
   DARWIN_SYNC_SIGNALED,
   DARWIN_SYNC_FENCE,
};

struct vk_darwin_sync {
   struct vk_sync vk;
   enum darwin_sync_state state;
   uint32_t fence;
};

static VkResult
vk_darwin_sync_init(struct vk_device *device, struct vk_sync *sync, uint64_t initial_value)
{
   struct vk_darwin_sync *s = container_of(sync, struct vk_darwin_sync, vk);
   s->state = initial_value ? DARWIN_SYNC_SIGNALED : DARWIN_SYNC_UNSIGNALED;
   s->fence = 0;
   return VK_SUCCESS;
}

static void
vk_darwin_sync_finish(struct vk_device *device, struct vk_sync *sync)
{
}

static VkResult
vk_darwin_sync_reset(struct vk_device *device, struct vk_sync *sync)
{
   struct vk_darwin_sync *s = container_of(sync, struct vk_darwin_sync, vk);
   s->state = DARWIN_SYNC_UNSIGNALED;
   s->fence = 0;
   return VK_SUCCESS;
}

static VkResult
vk_darwin_sync_move(struct vk_device *device, struct vk_sync *dst, struct vk_sync *src)
{
   struct vk_darwin_sync *d = container_of(dst, struct vk_darwin_sync, vk);
   struct vk_darwin_sync *s = container_of(src, struct vk_darwin_sync, vk);
   d->state = s->state;
   d->fence = s->fence;
   s->state = DARWIN_SYNC_UNSIGNALED;
   s->fence = 0;
   return VK_SUCCESS;
}

static VkResult
darwin_sync_wait(struct tu_device *device, struct vk_darwin_sync *s, uint64_t abs_timeout_ns)
{
   if (s->state == DARWIN_SYNC_UNSIGNALED) {
      /* Wait for the sync to resolve to a submission first (no wait-before-signal support in the kernel). */
      if (abs_timeout_ns == 0)
         return VK_TIMEOUT;

      pthread_mutex_lock(&device->submit_mutex);
      /* os_time_get_nano() is monotonic but Darwin condition variables wait on the realtime clock. */
      struct timespec abstime;
      {
         uint64_t now = os_time_get_nano();
         uint64_t relative = abs_timeout_ns > now ? abs_timeout_ns - now : 0;
         clock_gettime(CLOCK_REALTIME, &abstime);
         uint64_t nsec = (uint64_t)abstime.tv_nsec + relative % 1000000000ull;
         abstime.tv_sec += relative / 1000000000ull + nsec / 1000000000ull;
         abstime.tv_nsec = nsec % 1000000000ull;
      }
      while (s->state == DARWIN_SYNC_UNSIGNALED) {
         int ret;
         if (abs_timeout_ns == UINT64_MAX)
            ret = pthread_cond_wait(&device->timeline_cond, &device->submit_mutex);
         else
            ret = pthread_cond_timedwait(&device->timeline_cond, &device->submit_mutex, &abstime);
         if (ret != 0) {
            assert(ret == ETIMEDOUT);
            pthread_mutex_unlock(&device->submit_mutex);
            return VK_TIMEOUT;
         }
      }
      pthread_mutex_unlock(&device->submit_mutex);
   }

   switch (s->state) {
   case DARWIN_SYNC_SIGNALED:
      return VK_SUCCESS;
   case DARWIN_SYNC_FENCE:
      return dw_wait_fence_locked_free(device, s->fence, abs_timeout_ns);
   default:
      return VK_TIMEOUT;
   }
}

static VkResult
vk_darwin_sync_wait(struct vk_device *_device, struct vk_sync *sync, uint64_t wait_value,
                    enum vk_sync_wait_flags wait_flags, uint64_t abs_timeout_ns)
{
   struct tu_device *device = container_of(_device, struct tu_device, vk);
   struct vk_darwin_sync *s = container_of(sync, struct vk_darwin_sync, vk);

   if (wait_flags & VK_SYNC_WAIT_PENDING)
      return VK_SUCCESS;

   return darwin_sync_wait(device, s, abs_timeout_ns);
}

static inline int
darwin_cond_timedwait_mono(pthread_cond_t *cond, pthread_mutex_t *mutex, uint64_t abs_timeout_ns)
{
   uint64_t now = os_time_get_nano();
   if (abs_timeout_ns <= now)
      return ETIMEDOUT;
   uint64_t relative = abs_timeout_ns - now;
   const uint64_t max_rel_ns = 3600ull * 1000000000ull;
   if (relative > max_rel_ns)
      relative = max_rel_ns;
   struct timespec rel_ts;
   rel_ts.tv_sec = (time_t)(relative / 1000000000ull);
   rel_ts.tv_nsec = (long)(relative % 1000000000ull);
#ifdef __APPLE__
   return pthread_cond_timedwait_relative_np(cond, mutex, &rel_ts);
#else
   struct timespec abstime;
   clock_gettime(CLOCK_REALTIME, &abstime);
   uint64_t nsec = (uint64_t)abstime.tv_nsec + (uint64_t)rel_ts.tv_nsec;
   abstime.tv_sec += rel_ts.tv_sec + (time_t)(nsec / 1000000000ull);
   abstime.tv_nsec = (long)(nsec % 1000000000ull);
   return pthread_cond_timedwait(cond, mutex, &abstime);
#endif
}

static void *
darwin_fence_watcher_main(void *arg)
{
   struct darwin_retire_state *retire = (struct darwin_retire_state *)arg;
   struct tu_device *dev = retire->fence_watcher_dev;
   pthread_mutex_lock(&dev->submit_mutex);
   while (!retire->fence_watcher_stop) {
      uint32_t target = retire->fence_watcher_target;
      if (!target || (retire->fence_watcher_has_done &&
                      (int32_t)(retire->fence_watcher_done - target) >= 0)) {
         pthread_cond_wait(&retire->fence_watcher_cond, &dev->submit_mutex);
         continue;
      }
      pthread_mutex_unlock(&dev->submit_mutex);
      /* Sleep in kernel on GPU fence interrupt with a 50 ms slice so device teardown joins promptly. */
      uint64_t slice_deadline = os_time_get_nano() + 50000000ull;
      VkResult res = dw_wait_fence_locked_free(dev, target, slice_deadline);
      pthread_mutex_lock(&dev->submit_mutex);
      if (res == VK_SUCCESS) {
         if (!retire->fence_watcher_has_done ||
             (int32_t)(target - retire->fence_watcher_done) > 0) {
            retire->fence_watcher_done = target;
            retire->fence_watcher_has_done = true;
         }
         retire->fence_watcher_error = VK_SUCCESS;
         if (retire->fence_watcher_target == target)
            retire->fence_watcher_target = 0;
         retire->timeline_seq++;
         pthread_cond_broadcast(&dev->timeline_cond);
      } else if (res != VK_TIMEOUT) {
         /* Keep the watcher alive until device teardown so fence_watcher_started stays accurate
          * and future waits never strand; propagate the error immediately to waiting callers. */
         retire->fence_watcher_error = res;
         retire->fence_watcher_target = 0;
         retire->timeline_seq++;
         pthread_cond_broadcast(&dev->timeline_cond);
      }
   }
   pthread_mutex_unlock(&dev->submit_mutex);
   return NULL;
}

static VkResult (*darwin_timeline_signal_orig)(struct vk_device *, struct vk_sync *, uint64_t);
static VkResult (*darwin_timeline_wait_orig)(struct vk_device *, struct vk_sync *, uint64_t,
                                             enum vk_sync_wait_flags, uint64_t);

static void
vk_darwin_timeline_notify(struct vk_device *_device)
{
   struct tu_device *dev = container_of(_device, struct tu_device, vk);
   pthread_mutex_lock(&dev->submit_mutex);
   struct darwin_retire_state *retire = (struct darwin_retire_state *)dev->darwin_retire;
   if (retire)
      retire->timeline_seq++;
   pthread_cond_broadcast(&dev->timeline_cond);
   pthread_mutex_unlock(&dev->submit_mutex);
}

static VkResult
vk_darwin_timeline_signal(struct vk_device *_device, struct vk_sync *sync, uint64_t value)
{
   VkResult res = darwin_timeline_signal_orig(_device, sync, value);
   if (res == VK_SUCCESS)
      vk_darwin_timeline_notify(_device);
   return res;
}

static VkResult
vk_darwin_timeline_wait_many(struct vk_device *_device, uint32_t wait_count,
                             const struct vk_sync_wait *waits,
                             enum vk_sync_wait_flags wait_flags, uint64_t abs_timeout_ns)
{
   struct tu_device *device = container_of(_device, struct tu_device, vk);
   struct darwin_retire_state *retire = (struct darwin_retire_state *)device->darwin_retire;

   if (!(wait_flags & VK_SYNC_WAIT_ANY) || wait_count <= 1 || !retire) {
      for (uint32_t i = 0; i < wait_count; i++) {
         VkResult result = darwin_timeline_wait_orig(_device, waits[i].sync, waits[i].wait_value,
                                                     (enum vk_sync_wait_flags)(wait_flags & ~VK_SYNC_WAIT_ANY), abs_timeout_ns);
         if (result != VK_SUCCESS)
            return result;
      }
      return VK_SUCCESS;
   }

   for (;;) {
      if (vk_device_is_lost(_device))
         return VK_ERROR_DEVICE_LOST;

      pthread_mutex_lock(&device->submit_mutex);
      uint64_t seq = retire->timeline_seq;
      bool has_done = retire->fence_watcher_has_done;
      uint32_t done_fence = retire->fence_watcher_done;
      pthread_mutex_unlock(&device->submit_mutex);

      bool has_fence = false;
      bool has_unsubmitted = false;
      uint32_t min_fence = 0;
      uint32_t fence_wait_index = 0;

      for (uint32_t i = 0; i < wait_count; i++) {
         if (waits[i].wait_value == 0)
            return VK_SUCCESS;
         struct vk_sync_timeline *tl = vk_sync_as_timeline(waits[i].sync);
         if (!tl) {
            VkResult r = darwin_timeline_wait_orig(_device, waits[i].sync, waits[i].wait_value,
                                                   (enum vk_sync_wait_flags)(wait_flags & ~VK_SYNC_WAIT_ANY), 0);
            if (r != VK_TIMEOUT)
               return r;
            has_unsubmitted = true;
            continue;
         }
         struct vk_sync_timeline_state *state = tl->state;
         bool ready_now = false;
         bool check_fence_now = false;
         bool found_fence = false;
         uint32_t found_fence_val = 0;

         mtx_lock(&state->mutex);
         if (state->highest_past >= waits[i].wait_value) {
            ready_now = true;
         } else if ((wait_flags & VK_SYNC_WAIT_PENDING) &&
                    state->highest_pending >= waits[i].wait_value) {
            ready_now = true;
         } else {
            bool matched = false;
            bool blocked_unsubmitted = false;
            bool need_fence = false;
            uint32_t max_fence = 0;
            list_for_each_entry(struct vk_sync_timeline_point, pt, &state->pending_points, link) {
               struct vk_darwin_sync *s = container_of(&pt->sync, struct vk_darwin_sync, vk);
               enum darwin_sync_state st = (enum darwin_sync_state)p_atomic_read(&s->state);
               if (st == DARWIN_SYNC_UNSIGNALED) {
                  blocked_unsubmitted = true;
               } else if (st == DARWIN_SYNC_FENCE) {
                  if (!need_fence || (int32_t)(s->fence - max_fence) > 0) {
                     max_fence = s->fence;
                     need_fence = true;
                  }
               }
               if (pt->value >= waits[i].wait_value) {
                  matched = true;
                  break;
               }
            }
            if (!matched || blocked_unsubmitted) {
               has_unsubmitted = true;
            } else if (!need_fence) {
               check_fence_now = true;
            } else {
               found_fence = true;
               found_fence_val = max_fence;
               if (has_done && (int32_t)(done_fence - found_fence_val) >= 0)
                  check_fence_now = true;
            }
         }
         mtx_unlock(&state->mutex);

         if (ready_now)
            return VK_SUCCESS;
         if (check_fence_now) {
            VkResult r = darwin_timeline_wait_orig(_device, waits[i].sync, waits[i].wait_value,
                                                   (enum vk_sync_wait_flags)(wait_flags & ~VK_SYNC_WAIT_ANY), 0);
            if (r != VK_TIMEOUT)
               return r;
         }
         if (found_fence && (!has_fence || (int32_t)(found_fence_val - min_fence) < 0)) {
            has_fence = true;
            min_fence = found_fence_val;
            fence_wait_index = i;
         }
      }

      if (abs_timeout_ns == 0) {
         if (has_fence) {
            VkResult r = darwin_timeline_wait_orig(_device, waits[fence_wait_index].sync,
                                                   waits[fence_wait_index].wait_value,
                                                   (enum vk_sync_wait_flags)(wait_flags & ~VK_SYNC_WAIT_ANY), 0);
            if (r != VK_TIMEOUT)
               return r;
         }
         return VK_TIMEOUT;
      }

      if (abs_timeout_ns != UINT64_MAX && os_time_get_nano() >= abs_timeout_ns)
         return VK_TIMEOUT;

      if (has_fence && !has_unsubmitted) {
         VkResult r = dw_wait_fence_locked_free(device, min_fence, abs_timeout_ns);
         if (r == VK_SUCCESS) {
            pthread_mutex_lock(&device->submit_mutex);
            if (!retire->fence_watcher_has_done ||
                (int32_t)(min_fence - retire->fence_watcher_done) > 0) {
               retire->fence_watcher_done = min_fence;
               retire->fence_watcher_has_done = true;
            }
            pthread_mutex_unlock(&device->submit_mutex);
            continue;
         }
         return r;
      }

      pthread_mutex_lock(&device->submit_mutex);
      if (retire->timeline_seq != seq) {
         pthread_mutex_unlock(&device->submit_mutex);
         continue;
      }
      if (has_fence) {
         if (retire->fence_watcher_error != VK_SUCCESS) {
            VkResult watcher_err = retire->fence_watcher_error;
            retire->fence_watcher_error = VK_SUCCESS;
            pthread_mutex_unlock(&device->submit_mutex);
            VkResult r = darwin_timeline_wait_orig(_device, waits[fence_wait_index].sync,
                                                   waits[fence_wait_index].wait_value,
                                                   (enum vk_sync_wait_flags)(wait_flags & ~VK_SYNC_WAIT_ANY), 0);
            return r != VK_TIMEOUT ? r : watcher_err;
         }
         if (retire->fence_watcher_has_done &&
             (int32_t)(retire->fence_watcher_done - min_fence) >= 0) {
            pthread_mutex_unlock(&device->submit_mutex);
            continue;
         }
         if (!retire->fence_watcher_started && !retire->fence_watcher_stop) {
            if (pthread_create(&retire->fence_watcher_thread, NULL,
                               darwin_fence_watcher_main, retire) == 0)
               retire->fence_watcher_started = true;
         }
         if (retire->fence_watcher_started) {
            if (!retire->fence_watcher_target ||
                (int32_t)(min_fence - retire->fence_watcher_target) < 0) {
               retire->fence_watcher_target = min_fence;
               pthread_cond_signal(&retire->fence_watcher_cond);
            }
         } else {
            /* Fallback if thread creation failed: wait one short interrupt-backed slice. */
            pthread_mutex_unlock(&device->submit_mutex);
            uint64_t slice = os_time_get_nano() + 1000000ull;
            if (abs_timeout_ns < slice)
               slice = abs_timeout_ns;
            VkResult r = dw_wait_fence_locked_free(device, min_fence, slice);
            if (r != VK_SUCCESS && r != VK_TIMEOUT)
               return r;
            continue;
         }
      }
      if (abs_timeout_ns == UINT64_MAX) {
         pthread_cond_wait(&device->timeline_cond, &device->submit_mutex);
      } else {
         int ret = darwin_cond_timedwait_mono(&device->timeline_cond, &device->submit_mutex, abs_timeout_ns);
         if (ret == ETIMEDOUT && os_time_get_nano() >= abs_timeout_ns) {
            pthread_mutex_unlock(&device->submit_mutex);
            /* Re-check once after timeout in case the fence finished right at the deadline. */
            if (has_fence) {
               VkResult r = darwin_timeline_wait_orig(_device, waits[fence_wait_index].sync,
                                                      waits[fence_wait_index].wait_value,
                                                      (enum vk_sync_wait_flags)(wait_flags & ~VK_SYNC_WAIT_ANY), 0);
               if (r != VK_TIMEOUT)
                  return r;
            }
            return VK_TIMEOUT;
         }
      }
      pthread_mutex_unlock(&device->submit_mutex);
   }
}

static VkResult
vk_darwin_sync_wait_many(struct vk_device *_device, uint32_t wait_count,
                         const struct vk_sync_wait *waits,
                         enum vk_sync_wait_flags wait_flags, uint64_t abs_timeout_ns)
{
   struct tu_device *device = container_of(_device, struct tu_device, vk);

   if (wait_flags & VK_SYNC_WAIT_PENDING)
      return VK_SUCCESS;

   if ((wait_flags & VK_SYNC_WAIT_ANY) && wait_count > 1) {
      for (;;) {
         bool all_fences = true;
         uint32_t min_fence = 0;
         bool have_min = false;
         for (uint32_t i = 0; i < wait_count; i++) {
            struct vk_darwin_sync *s = container_of(waits[i].sync, struct vk_darwin_sync, vk);
            enum darwin_sync_state st = (enum darwin_sync_state)p_atomic_read(&s->state);
            if (st == DARWIN_SYNC_SIGNALED)
               return VK_SUCCESS;
            if (st == DARWIN_SYNC_FENCE) {
               if (!have_min || (int32_t)(s->fence - min_fence) < 0) {
                  min_fence = s->fence;
                  have_min = true;
               }
            } else {
               all_fences = false;
            }
         }
         if (all_fences && have_min)
            return dw_wait_fence_locked_free(device, min_fence, abs_timeout_ns);
         if (have_min && dw_wait_fence_locked_free(device, min_fence, 0) == VK_SUCCESS)
            return VK_SUCCESS;
         if (abs_timeout_ns == 0 ||
             (abs_timeout_ns != UINT64_MAX && os_time_get_nano() >= abs_timeout_ns))
            return VK_TIMEOUT;
         usleep(20); /* Meizu21 D124: was 200 us */
      }
   }

   for (uint32_t i = 0; i < wait_count; i++) {
      struct vk_darwin_sync *s = container_of(waits[i].sync, struct vk_darwin_sync, vk);
      VkResult result = darwin_sync_wait(device, s, abs_timeout_ns);
      if (result != VK_SUCCESS)
         return result;
   }
   return VK_SUCCESS;
}

const struct vk_sync_type vk_darwin_sync_type = {
   .size = sizeof(struct vk_darwin_sync),
   .features = (enum vk_sync_features)
               (VK_SYNC_FEATURE_BINARY |
                VK_SYNC_FEATURE_GPU_WAIT |
                VK_SYNC_FEATURE_GPU_MULTI_WAIT |
                VK_SYNC_FEATURE_CPU_WAIT |
                VK_SYNC_FEATURE_CPU_RESET |
                VK_SYNC_FEATURE_WAIT_ANY |
                VK_SYNC_FEATURE_WAIT_PENDING),
   .init = vk_darwin_sync_init,
   .finish = vk_darwin_sync_finish,
   .reset = vk_darwin_sync_reset,
   .move = vk_darwin_sync_move,
   .wait = vk_darwin_sync_wait,
   .wait_many = vk_darwin_sync_wait_many,
};

static void
darwin_note_fence(uint32_t fence)
{
   if (dw.inflight_count == 8) {
      memmove(dw.inflight, dw.inflight + 1, 7 * sizeof(dw.inflight[0]));
      dw.inflight_count = 7;
   }
   dw.inflight[dw.inflight_count++] = fence;
   dw.last_fence = fence;
}

/* Query-negotiated batching keeps the legacy wire record intact. Never probe
 * support by retrying a submitted batch: an error may follow a device kick. */
static unsigned
darwin_submit_limit(void)
{
   return (dw.params.flags & NativeAdrenoParamsSubmitBatch) ?
      NativeAdrenoAbiMaxBatchBuffers : NativeAdrenoAbiMaxBuffers;
}

/* One kernel submission; waits for the oldest job when all eight slots are taken. */
static VkResult
darwin_submit_chunk(struct tu_queue *queue, const NativeAdrenoAbiSubmitBuffer *entries,
                    unsigned count, uint32_t *fence)
{
   struct tu_device *dev = queue->device;
   if (!count || count > darwin_submit_limit())
      return vk_device_set_lost(&dev->vk, "invalid native submit batch size: %u", count);
   NativeAdrenoAbiSubmitBatch req = {};
   req.buffer_count = count;
   req.queue = 0;
   for (unsigned i = 0; i < count; i++)
      req.buffers[i] = entries[i];
   const bool batch = dw.params.flags & NativeAdrenoParamsSubmitBatch;
   const uint32_t method = batch ? NativeAdrenoMethodSubmitBatch : NativeAdrenoMethodSubmit;
   const size_t request_bytes = batch ? sizeof(req) : sizeof(NativeAdrenoAbiSubmit);

   for (unsigned attempt = 0; attempt < 64; attempt++) {
      NativeAdrenoAbiSubmitReply reply = {};
      kern_return_t kr = dw_call(method, &req, request_bytes, &reply, sizeof(reply));
      if (kr == KERN_SUCCESS) {
         *fence = (uint32_t)reply.fence;
         return VK_SUCCESS;
      }
      if (kr != kIOReturnBusy)
         return vk_device_set_lost(&dev->vk, "submit failed: 0x%x", kr);

      pthread_mutex_lock(&dw.lock);
      uint32_t oldest = dw.inflight_count ? dw.inflight[0] : 0;
      pthread_mutex_unlock(&dw.lock);
      if (!oldest)
         usleep(20); /* Meizu21 D124: was 100 us */
      else if (dw_wait_fence_locked_free(dev, oldest, os_time_get_nano() + 5000000000ull) != VK_SUCCESS)
         return vk_device_set_lost(&dev->vk, "submit: GPU did not retire a job");
   }
   return vk_device_set_lost(&dev->vk, "submit: no free job slot");
}

static VkResult
darwin_queue_submit(struct tu_queue *queue, void *_submit,
                    struct vk_sync_wait *waits, uint32_t wait_count,
                    struct vk_sync_signal *signals, uint32_t signal_count,
                    struct tu_u_trace_submission_data *u_trace_submission_data)
{
   struct tu_darwin_queue_submit *submit = (struct tu_darwin_queue_submit *)_submit;
   struct tu_device *dev = queue->device;

   /* Meizu21 D244: the kernel has one ring for every client, and the prologue of each framed submission flushes and
    * invalidates the caches and waits for the GPU to go idle (CACHE_FLUSH7, CACHE_INVALIDATE7, CP_WAIT_FOR_IDLE). A wait
    * on a sync that already resolved to a ring fence is therefore satisfied on the GPU by ring order; waiting for it on
    * the CPU only leaves the GPU idle between command buffers. Unresolved syncs (wait-before-signal) still wait here.
    * kern.meizu_gpu_order=0 restores the CPU wait (re-read every 64 submissions). */
   static int gpu_order = 1;
   static unsigned order_reads;
   if ((order_reads++ & 63) == 0) {
      int v = 1; size_t sz = sizeof(v);
      if (!sysctlbyname("kern.meizu_gpu_order", &v, &sz, NULL, 0)) gpu_order = v;
   }
   for (uint32_t i = 0; i < wait_count; i++) {
      struct vk_darwin_sync *s = container_of(waits[i].sync, struct vk_darwin_sync, vk);
      if (gpu_order && (s->state == DARWIN_SYNC_FENCE || s->state == DARWIN_SYNC_SIGNALED))
         continue;
      VkResult result = darwin_sync_wait(dev, s, UINT64_MAX);
      if (result != VK_SUCCESS)
         return vk_device_set_lost(&dev->vk, "wait before submit failed");
   }

   uint32_t fence = 0;
   const unsigned total = util_dynarray_num_elements(&submit->commands, NativeAdrenoAbiSubmitBuffer);
   if (total) {
      const NativeAdrenoAbiSubmitBuffer *all =
         util_dynarray_element(&submit->commands, NativeAdrenoAbiSubmitBuffer, 0);
      const unsigned limit = darwin_submit_limit();
      for (unsigned at = 0; at < total; at += limit) {
         unsigned count = MIN2(total - at, limit);
         uint32_t chunk_fence = 0;
         VkResult result = darwin_submit_chunk(queue, all + at, count, &chunk_fence);
         if (result != VK_SUCCESS)
            return result;
         pthread_mutex_lock(&dw.lock);
         darwin_note_fence(chunk_fence);
         pthread_mutex_unlock(&dw.lock);
         fence = chunk_fence;
      }
      p_atomic_set(&queue->fence, fence);
   } else {
      /* Nothing to run: the signals resolve with the last earlier submission. */
      fence = p_atomic_read(&queue->fence) > 0 ? (uint32_t)p_atomic_read(&queue->fence) : 0;
   }

   for (uint32_t i = 0; i < signal_count; i++) {
      struct vk_darwin_sync *s = container_of(signals[i].sync, struct vk_darwin_sync, vk);
      s->fence = fence;
      p_atomic_set(&s->state, fence ? DARWIN_SYNC_FENCE : DARWIN_SYNC_SIGNALED);
   }
   if (dev->darwin_retire)
      ((struct darwin_retire_state *)dev->darwin_retire)->timeline_seq++;
   pthread_cond_broadcast(&dev->timeline_cond);

   if (u_trace_submission_data)
      u_trace_submission_data->gpu_ts_offset = 0;
   return VK_SUCCESS;
}

/* ---- device ---- */

static VkResult
darwin_device_init(struct tu_device *dev)
{
   dev->fd = -1;
   /* The enumeration probe closed its connection; take the single slot for this device. */
   if (!dw.open) {
      VkResult result = dw_open_connection(dev->physical_device->instance);
      if (result != VK_SUCCESS)
         return result;
   }
   struct darwin_retire_state *retire = (struct darwin_retire_state *)
      vk_zalloc(&dev->vk.alloc, sizeof(*retire), 8, VK_SYSTEM_ALLOCATION_SCOPE_DEVICE);
   if (!retire) {
      dw_close_connection();
      return vk_error(dev, VK_ERROR_OUT_OF_HOST_MEMORY);
   }
   if (pthread_mutex_init(&retire->lock, NULL)) {
      vk_free(&dev->vk.alloc, retire);
      dw_close_connection();
      return vk_error(dev, VK_ERROR_INITIALIZATION_FAILED);
   }
   if (pthread_cond_init(&retire->fence_watcher_cond, NULL)) {
      pthread_mutex_destroy(&retire->lock);
      vk_free(&dev->vk.alloc, retire);
      dw_close_connection();
      return vk_error(dev, VK_ERROR_INITIALIZATION_FAILED);
   }
   retire->fence_watcher_dev = dev;
   dev->darwin_retire = retire;
   retire->pressure_seen = darwin_memory_pressure.load(std::memory_order_relaxed);
   darwin_watch_memory_pressure();
   return VK_SUCCESS;
}

static void
darwin_device_finish(struct tu_device *dev)
{
   struct darwin_retire_state *retire = (struct darwin_retire_state *)dev->darwin_retire;
   if (retire) {
      pthread_mutex_lock(&dev->submit_mutex);
      bool join_watcher = retire->fence_watcher_started;
      retire->fence_watcher_stop = true;
      pthread_cond_broadcast(&retire->fence_watcher_cond);
      pthread_mutex_unlock(&dev->submit_mutex);
      if (join_watcher)
         pthread_join(retire->fence_watcher_thread, NULL);
      pthread_cond_destroy(&retire->fence_watcher_cond);
   }
   /* Closing the connection makes the kernel drain the GPU and free every object this client created. */
   dw_close_connection();
   if (retire) {
      /* Some CreateDevice failure paths already destroyed the VMA heap/mutex.
       * Never return ranges here: they are either gone or about to be destroyed. */
      if (debug_get_bool_option("TU_DARWIN_RETIRE_TRACE", false))
         mesa_logi("darwin BO retirement: enqueued=%llu reaped=%llu pending-at-close=%u pressure=%llu",
                   (unsigned long long)retire->enqueued, (unsigned long long)retire->reaped,
                   retire->count, (unsigned long long)retire->pressure_waits);
      darwin_cache_stats[5].fetch_sub(retire->cache_bytes, std::memory_order_relaxed);
      darwin_cache_stats[7].fetch_sub(retire->cache_count, std::memory_order_relaxed);
      pthread_mutex_destroy(&retire->lock);
      vk_free(&dev->vk.alloc, retire);
      dev->darwin_retire = NULL;
   }
}

static int
darwin_device_get_gpu_timestamp(struct tu_device *dev, uint64_t *ts)
{
   NativeAdrenoAbiTimestamp reply = {};
   if (dw_call(NativeAdrenoMethodGetTimestamp, NULL, 0, &reply, sizeof(reply)) != KERN_SUCCESS)
      return -1;
   *ts = reply.ticks;
   return 0;
}

static int
darwin_device_get_suspend_count(struct tu_device *dev, uint64_t *suspend_count)
{
   NativeAdrenoAbiStatus reply = {};
   if (dw_call(NativeAdrenoMethodGetStatus, NULL, 0, &reply, sizeof(reply)) != KERN_SUCCESS)
      *suspend_count = 0;
   else
      *suspend_count = reply.suspends;
   return 0;
}

/* Submissions of this process's devices the kernel ended at a hang or a fault (darwin_device_check_status). */
static uint32_t darwin_restarts;
extern "C" __attribute__((visibility("default"))) uint32_t tu_darwin_restarts(void);
extern "C" __attribute__((visibility("default"))) uint32_t
tu_darwin_restarts(void)
{
   return p_atomic_read(&darwin_restarts);
}

static VkResult
darwin_device_check_status(struct tu_device *device)
{
   NativeAdrenoAbiStatus reply = {};
   kern_return_t kr = dw_call(NativeAdrenoMethodGetStatus, NULL, 0, &reply, sizeof(reply));
   if (kr == kIOReturnUnsupported)
      return VK_SUCCESS; /* counters not attached in this kernel */
   if (kr != KERN_SUCCESS)
      return vk_device_set_lost(&device->vk, "error getting GPU status: 0x%x", kr);
   if (reply.faults != device->fault_count) {
      /* The kernel ended a submission of this device (a hang or a fault): it retired that submission, restarted the GPU and
       * replayed every other one. The device's memory, pipelines and queues are as they were, so the device is not lost: a
       * Metal device keeps its resources across a GPU restart and only the command buffer in flight ends with an error, and a
       * render server cannot make its resources again. The count is kept for the frontend's telemetry (tu_darwin_restarts).
       */
      p_atomic_add(&darwin_restarts, (uint32_t)(reply.faults - device->fault_count));
      device->fault_count = reply.faults;
   }
   return VK_SUCCESS;
}

static VkResult
darwin_sparse_vma_init(struct tu_device *dev, struct vk_object_base *base,
                       struct tu_sparse_vma *out_vma, uint64_t *out_iova,
                       enum tu_sparse_vma_flags flags, uint64_t size, uint64_t client_iova)
{
   return vk_error(dev, VK_ERROR_FEATURE_NOT_PRESENT);
}

static void
darwin_sparse_vma_finish(struct tu_device *dev, struct tu_sparse_vma *vma)
{
}

static const struct tu_knl darwin_knl_funcs = {
   .name = "darwin",

   .device_init = darwin_device_init,
   .device_finish = darwin_device_finish,
   .device_get_gpu_timestamp = darwin_device_get_gpu_timestamp,
   .device_get_suspend_count = darwin_device_get_suspend_count,
   .device_check_status = darwin_device_check_status,
   .submitqueue_new = darwin_submitqueue_new,
   .submitqueue_close = darwin_submitqueue_close,
   .bo_init = darwin_bo_init,
   .bo_init_dmabuf = darwin_bo_init_dmabuf,
   .bo_init_host = darwin_bo_init_host,
   .bo_export_dmabuf = darwin_bo_export_dmabuf,
   .bo_map = darwin_bo_map,
   .bo_allow_dump = darwin_bo_allow_dump,
   .bo_finish = darwin_bo_finish,
   .bo_set_metadata = darwin_bo_set_metadata,
   .bo_get_metadata = darwin_bo_get_metadata,
   .submit_create = darwin_submit_create,
   .submit_finish = darwin_submit_finish,
   .submit_add_entries = darwin_submit_add_entries,
   .submit_add_bind = darwin_submit_add_bind,
   .queue_submit = darwin_queue_submit,
   .queue_wait_fence = darwin_queue_wait_fence,
   .sparse_vma_init = darwin_sparse_vma_init,
   .sparse_vma_finish = darwin_sparse_vma_finish,
};

VkResult
tu_knl_darwin_load(struct tu_instance *instance)
{
   if (instance->vk.enabled_extensions.KHR_display) {
      return vk_errorf(instance, VK_ERROR_INITIALIZATION_FAILED, "I can't KHR_display");
   }

   VkResult result = dw_open_connection(instance);
   if (result != VK_SUCCESS) {
      if (result != VK_ERROR_INCOMPATIBLE_DRIVER)
         mesa_loge("NativeAdreno: could not open the kernel client (%d)", result);
      return result;
   }

   struct tu_physical_device *device = (struct tu_physical_device *)
      vk_zalloc(&instance->vk.alloc, sizeof(*device), 8, VK_SYSTEM_ALLOCATION_SCOPE_INSTANCE);
   if (!device) {
      dw_close_connection();
      return vk_error(instance, VK_ERROR_OUT_OF_HOST_MEMORY);
   }

   const NativeAdrenoAbiDeviceInfo *info = &dw.info;

   device->instance = instance;
   device->local_fd = -1;
   device->master_fd = -1;
   device->kgsl_dma_fd = -1;
   snprintf(device->fd_path, sizeof(device->fd_path), "NativeAdrenoGpu");

   device->dev_id.chip_id = info->chip_id;
   device->dev_id.gpu_id = ((info->chip_id >> 24) & 0xff) * 100 +
                           ((info->chip_id >> 16) & 0xff) * 10 +
                           ((info->chip_id >> 8) & 0xff);
   /* The chip id decodes to the Adreno family only for kgsl-style ids; the freedreno device table matches this chip by
    * chip id (0x43050a01) alone. */
   if (info->chip_id == 0x43050a01)
      device->dev_id.gpu_id = 740;
   device->gmem_size = debug_get_num_option("TU_GMEM", info->gmem_bytes);
   device->gmem_base = info->gmem_base;
   device->uche_trap_base = info->uche_trap_base;

   device->has_set_iova = !!(info->flags & NativeAdrenoDeviceClientIova);
   device->va_start = info->va_start;
   device->va_size = info->va_size;
   device->has_lazy_bos = false;
   device->has_sparse = false;
   device->has_sparse_prr = false;
   device->has_raytracing = false;
   device->has_preemption = false;
   device->is_perf_cntr_selectable = false;
   device->has_cached_coherent_memory = !!(info->flags & NativeAdrenoDeviceCachedCoherent);
   device->has_host_import = !!(dw.params.flags & NativeAdrenoParamsHostImport);
   device->submitqueue_priority_count = 1;

   device->ubwc_config.highest_bank_bit = info->highest_bank_bit;
   device->ubwc_config.bank_swizzle_levels = info->ubwc_swizzle;
   device->ubwc_config.macrotile_mode =
      info->macrotile_mode ? FDL_MACROTILE_8_CHANNEL : FDL_MACROTILE_4_CHANNEL;

   device->timeline_type = vk_sync_timeline_get_type(&vk_darwin_sync_type);
   darwin_timeline_signal_orig = device->timeline_type.sync.signal;
   darwin_timeline_wait_orig = device->timeline_type.sync.wait;
   device->timeline_type.sync.signal = vk_darwin_timeline_signal;
   device->timeline_type.sync.wait_many = vk_darwin_timeline_wait_many;
   device->timeline_type.on_point_install = vk_darwin_timeline_notify;
   device->sync_types[0] = &vk_darwin_sync_type;
   device->sync_types[1] = &device->timeline_type.sync;
   device->sync_types[2] = NULL;

   /* Physical RAM is not the process's GPU address capacity. The native
    * driver scopes each client to one window of a shared GPU address space;
    * advertising all system RAM encourages caches that cannot be mapped. */
   device->heap.size = MIN2(tu_get_system_heap_size(device), device->va_size);
   device->heap.used = 0u;
   device->heap.flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;

   instance->knl = &darwin_knl_funcs;

   result = tu_physical_device_init(device, instance);
   /* The enumeration probe only needed the facts; the device takes the slot again in device_init. */
   dw_close_connection();
   if (result != VK_SUCCESS) {
      mesa_loge("NativeAdreno: tu_physical_device_init failed (%d)", result);
      vk_free(&instance->vk.alloc, device);
      return result;
   }

   list_addtail(&device->vk.link, &instance->vk.physical_devices.list);
   return VK_SUCCESS;
}
