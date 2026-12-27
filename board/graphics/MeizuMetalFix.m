/* MeizuMetalFix.m (v28) - Runtime Metal protocol, MPS, heap & aliasable fix for NativeAdrenoMetal.
 *
 * Loaded automatically by NativeAdrenoMetal via LC_LOAD_DYLIB (@loader_path/libMeizuMetalFix.dylib)
 * into every Metal client process.
 *
 * Fixes:
 * 1. Declares standard public <MTL*> protocol conformances on NBCommandBuffer, NBTexture,
 *    NBBuffer, NBHeap, NBQueue, encoders, pipelines, libraries, functions, samplers, events,
 *    fences, binary archives (fixes MPSAutoCache SIGSEGV far=0x18 in PhotosPosterProvider &
 *    PridePosterExtension).
 * 2. Wires up Turnip's exact exported runtime functions inside NativeAdrenoMetal:
 *    - nmb_device_heap_texture_size_and_align  -> -[NativeBridgeMetalDevice heapTextureSizeAndAlignWithDescriptor:]
 *    - nmb_device_heap_buffer_size_and_align   -> -[NativeBridgeMetalDevice heapBufferSizeAndAlignWithLength:options:]
 *    - nmb_device_current_allocated_size       -> -[NativeBridgeMetalDevice currentAllocatedSize]
 *    - nmb_texture_allocated_size              -> -[NBTexture allocatedSize]
 *    - nmb_texture_make_aliasable/is_aliasable -> -[NBTexture makeAliasable] / -[NBTexture isAliasable]
 *    - nmb_buffer_make_aliasable/is_aliasable  -> -[NBBuffer makeAliasable] / -[NBBuffer isAliasable]
 *    (Fixes "heap texture refused: heap has no room for the resource" in PhotosPosterProvider & mediaserverd.)
 * 3. Adds -[NBTexture hazardTrackingMode], -[NBComputePipeline staticThreadgroupMemoryLength],
 *    -[NativeBridgeMetalDevice newComputePipelineStateWithDescriptor:error:],
 *    -[NativeBridgeMetalDevice newCommandQueueWithDescriptor:], and serial fallback for
 *    -[NBCommandBuffer computeCommandEncoderWithDispatchType:MTLDispatchTypeConcurrent].
 * 4. Adds bounded diagnostic logging for PhotosPosterProvider / PosterBoard / SBRendererService
 *    on refused textures/heaps or command buffer errors.
 */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <IOSurface/IOSurfaceRef.h>
#import <CoreGraphics/CoreGraphics.h>
#import <ImageIO/ImageIO.h>
#import <CoreVideo/CoreVideo.h>
#import <objc/runtime.h>
#import <objc/message.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <stdarg.h>
#include <sys/sysctl.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <zlib.h>

/* Exact ABI matching NativeMetalObjects.h */
struct NmbTextureDescriptor {
    uint64_t type, format, width, height, depth, levels, samples, array_length, usage, options;
    uint64_t rotation, framebuffer_only, is_drawable;
    uint64_t swizzle;
    uint64_t allow_gpu_optimized_contents;
};

/* Offsets in pinned Volume2 NativeAdrenoMetal (verified at runtime via gDeviceObject == dev) */
#define NMB_OFF_GDEVICE_OBJECT 0x00ad9bf8ULL
#define NMB_OFF_GDEVICE        0x00ad9cc8ULL

typedef bool (*fn_heap_tex_sa)(const void *dev, const struct NmbTextureDescriptor *d, uint64_t out[2]);
typedef bool (*fn_heap_buf_sa)(const void *dev, uint64_t len, uint64_t opts, uint64_t out[2]);
typedef uint64_t (*fn_u64_const)(const void *obj);
typedef bool (*fn_bool_const)(const void *obj);

static void *gNmbDevice = NULL;
static fn_heap_tex_sa gFnHeapTexSA = NULL;
static fn_heap_buf_sa gFnHeapBufSA = NULL;
static fn_u64_const gFnDevCurAlloc = NULL;
static fn_u64_const gFnTexAllocSz = NULL;
static fn_bool_const gFnTexMakeAlias = NULL;
static fn_bool_const gFnTexIsAlias = NULL;
static fn_bool_const gFnBufMakeAlias = NULL;
static fn_bool_const gFnBufIsAlias = NULL;

static void mz_metal_log(const char *msg) {
    if (!msg) return;
    sysctlbyname("kern.meizu_ui_log", NULL, NULL, (void *)msg, strlen(msg) + 1);
}

#define MZ_WP_LOG_PATH "/private/var/tmp/meizu-wp-diag.log"
#define MZ_WP_LOG_MAX  (256 * 1024)

static void mz_wp_log(const char *fmt, ...) {
    if (!fmt) return;
    char body[768];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(body, sizeof(body), fmt, ap);
    va_end(ap);

    struct timeval tv;
    gettimeofday(&tv, NULL);
    const char *proc = getprogname() ?: "?";
    char line[896];
    int n = snprintf(line, sizeof(line), "[%ld.%03d %d %s] %s\n",
                     (long)(tv.tv_sec % 100000), (int)(tv.tv_usec / 1000),
                     (int)getpid(), proc, body);
    if (n <= 0) return;
    if ((size_t)n >= sizeof(line)) n = (int)(sizeof(line) - 1);

    int fd = open(MZ_WP_LOG_PATH, O_WRONLY | O_CREAT | O_APPEND, 0666);
    if (fd >= 0) {
        struct stat st;
        if (fstat(fd, &st) == 0) {
            if (st.st_size == 0) (void)fchmod(fd, 0666);
            if (st.st_size < MZ_WP_LOG_MAX) {
                (void)write(fd, line, (size_t)n);
            }
        }
        close(fd);
    } else {
        /* Sandboxed extension (e.g., PhotosPosterProvider): mirror to kernel ring */
        char kline[220];
        snprintf(kline, sizeof(kline), "MEIZU WP[%s]: %.180s", proc, body);
        mz_metal_log(kline);
    }
}

static BOOL mz_is_poster_proc(void) {
    const char *p = getprogname();
    if (!p) return NO;
    return (!strcmp(p, "PosterBoard") ||
            !strcmp(p, "PhotosPosterProvider") ||
            !strcmp(p, "PridePosterExtension") ||
            !strcmp(p, "SBRendererService"));
}

static BOOL mz_should_log_proc(void) {
    const char *p = getprogname();
    if (!p) return NO;
    return (!strcmp(p, "backboardd") ||
            !strcmp(p, "MobileSlideShow") ||
            mz_is_poster_proc());
}

static NSUInteger mz_bytes_per_pixel(MTLPixelFormat fmt) {
    switch ((NSUInteger)fmt) {
        case MTLPixelFormatA8Unorm:
        case MTLPixelFormatR8Unorm:
        case MTLPixelFormatR8Unorm_sRGB:
        case MTLPixelFormatR8Snorm:
        case MTLPixelFormatR8Uint:
        case MTLPixelFormatR8Sint:
        case MTLPixelFormatStencil8:
            return 1;
        case MTLPixelFormatR16Unorm:
        case MTLPixelFormatR16Snorm:
        case MTLPixelFormatR16Uint:
        case MTLPixelFormatR16Sint:
        case MTLPixelFormatR16Float:
        case MTLPixelFormatRG8Unorm:
        case MTLPixelFormatRG8Unorm_sRGB:
        case MTLPixelFormatRG8Snorm:
        case MTLPixelFormatRG8Uint:
        case MTLPixelFormatRG8Sint:
        case MTLPixelFormatB5G6R5Unorm:
        case MTLPixelFormatA1BGR5Unorm:
        case MTLPixelFormatABGR4Unorm:
        case MTLPixelFormatBGR5A1Unorm:
        case MTLPixelFormatDepth16Unorm:
            return 2;
        case MTLPixelFormatR32Uint:
        case MTLPixelFormatR32Sint:
        case MTLPixelFormatR32Float:
        case MTLPixelFormatRG16Unorm:
        case MTLPixelFormatRG16Snorm:
        case MTLPixelFormatRG16Uint:
        case MTLPixelFormatRG16Sint:
        case MTLPixelFormatRG16Float:
        case MTLPixelFormatRGBA8Unorm:
        case MTLPixelFormatRGBA8Unorm_sRGB:
        case MTLPixelFormatRGBA8Snorm:
        case MTLPixelFormatRGBA8Uint:
        case MTLPixelFormatRGBA8Sint:
        case MTLPixelFormatBGRA8Unorm:
        case MTLPixelFormatBGRA8Unorm_sRGB:
        case MTLPixelFormatRGB10A2Unorm:
        case MTLPixelFormatRGB10A2Uint:
        case MTLPixelFormatRG11B10Float:
        case MTLPixelFormatRGB9E5Float:
        case MTLPixelFormatBGR10A2Unorm:
        case MTLPixelFormatBGR10_XR:
        case MTLPixelFormatBGR10_XR_sRGB:
        case MTLPixelFormatDepth32Float:
        case 542:
            return 4;
        case MTLPixelFormatRG32Uint:
        case MTLPixelFormatRG32Sint:
        case MTLPixelFormatRG32Float:
        case MTLPixelFormatRGBA16Unorm:
        case MTLPixelFormatRGBA16Snorm:
        case MTLPixelFormatRGBA16Uint:
        case MTLPixelFormatRGBA16Sint:
        case MTLPixelFormatRGBA16Float:
        case MTLPixelFormatBGRA10_XR:
        case MTLPixelFormatBGRA10_XR_sRGB:
        case MTLPixelFormatDepth32Float_Stencil8:
        case 550: case 551:
            return 8;
        case MTLPixelFormatRGBA32Uint:
        case MTLPixelFormatRGBA32Sint:
        case MTLPixelFormatRGBA32Float:
            return 16;
        default:
            return 4;
    }
}

static NSUInteger mz_align_up(NSUInteger v, NSUInteger a) {
    return (v + a - 1) & ~(a - 1);
}

static NSUInteger mz_estimate_texture_bytes(NSUInteger w, NSUInteger h, NSUInteger d,
                                            NSUInteger arr, NSUInteger samples,
                                            NSUInteger levels, MTLPixelFormat fmt,
                                            BOOL forHeap) {
    if (w == 0) w = 1;
    if (h == 0) h = 1;
    if (d == 0) d = 1;
    if (arr == 0) arr = 1;
    if (samples == 0) samples = 1;
    NSUInteger bpp = mz_bytes_per_pixel(fmt);
    NSUInteger row = forHeap ? mz_align_up(w * bpp, 256) : (w * bpp);
    NSUInteger rows = forHeap ? mz_align_up(h, 64) : h;
    uint64_t bytes = (uint64_t)row * (uint64_t)rows * (uint64_t)d * (uint64_t)arr * (uint64_t)samples;
    if (levels > 1) bytes = (bytes * 4ULL + 2ULL) / 3ULL;
    if (forHeap) bytes = bytes * 2ULL + 65536ULL;
    if (bytes < 4096ULL) bytes = 4096ULL;
    return (NSUInteger)mz_align_up((NSUInteger)bytes, forHeap ? 65536 : 4096);
}

static uint64_t mz_tex_rotation(id d) {
    SEL s = sel_registerName("rotation");
    return [d respondsToSelector:s] ? ((NSUInteger (*)(id, SEL))objc_msgSend)(d, s) : 0;
}

static uint64_t mz_tex_flag(id d, const char *name) {
    SEL s = sel_registerName(name);
    return ([d respondsToSelector:s] && ((BOOL (*)(id, SEL))objc_msgSend)(d, s)) ? 1 : 0;
}

static void mz_fill_nmb_tex_desc(MTLTextureDescriptor *d, struct NmbTextureDescriptor *out) {
    MTLTextureSwizzleChannels sw = d.swizzle;
    uint64_t packed = (1ULL << 32) | (uint64_t)sw.red | ((uint64_t)sw.green << 8) |
                      ((uint64_t)sw.blue << 16) | ((uint64_t)sw.alpha << 24);
    out->type = (uint64_t)d.textureType;
    out->format = (uint64_t)d.pixelFormat;
    out->width = d.width;
    out->height = d.height;
    out->depth = d.depth;
    out->levels = d.mipmapLevelCount;
    out->samples = d.sampleCount;
    out->array_length = d.arrayLength;
    out->usage = (uint64_t)d.usage;
    out->options = (uint64_t)d.resourceOptions;
    out->rotation = mz_tex_rotation(d);
    out->framebuffer_only = mz_tex_flag(d, "framebufferOnly");
    out->is_drawable = mz_tex_flag(d, "isDrawable");
    out->swizzle = packed;
    out->allow_gpu_optimized_contents = (uint64_t)d.allowGPUOptimizedContents;
    /* Match NativeBridgeMetalFrontend allowRender() used in NBHeap::textureWithDescriptor:offset: */
    if (out->usage && (out->format == 70 || out->format == 71 || out->format == 80 ||
                       out->format == 81 || out->format == 115)) {
        out->usage |= MTLTextureUsageRenderTarget;
    }
}

static void mz_resolve_nmb_exports(void *addrInPlugin, id devObj) {
    if (!addrInPlugin) return;
    Dl_info info;
    memset(&info, 0, sizeof(info));
    if (!dladdr(addrInPlugin, &info) || !info.dli_fbase || !info.dli_fname) return;

    void *handle = dlopen(info.dli_fname, RTLD_NOLOAD | RTLD_LOCAL);
    if (handle) {
        if (!gFnHeapTexSA)    gFnHeapTexSA    = (fn_heap_tex_sa)dlsym(handle, "nmb_device_heap_texture_size_and_align");
        if (!gFnHeapBufSA)    gFnHeapBufSA    = (fn_heap_buf_sa)dlsym(handle, "nmb_device_heap_buffer_size_and_align");
        if (!gFnDevCurAlloc)  gFnDevCurAlloc  = (fn_u64_const)dlsym(handle, "nmb_device_current_allocated_size");
        if (!gFnTexAllocSz)   gFnTexAllocSz   = (fn_u64_const)dlsym(handle, "nmb_texture_allocated_size");
        if (!gFnTexMakeAlias) gFnTexMakeAlias = (fn_bool_const)dlsym(handle, "nmb_texture_make_aliasable");
        if (!gFnTexIsAlias)   gFnTexIsAlias   = (fn_bool_const)dlsym(handle, "nmb_texture_is_aliasable");
        if (!gFnBufMakeAlias) gFnBufMakeAlias = (fn_bool_const)dlsym(handle, "nmb_buffer_make_aliasable");
        if (!gFnBufIsAlias)   gFnBufIsAlias   = (fn_bool_const)dlsym(handle, "nmb_buffer_is_aliasable");
    }

    if (devObj && !gNmbDevice) {
        uintptr_t base = (uintptr_t)info.dli_fbase;
        void *storedObj = *(void *volatile *)(base + NMB_OFF_GDEVICE_OBJECT);
        void *storedDev = *(void *volatile *)(base + NMB_OFF_GDEVICE);
        if (storedObj == (void *)devObj && storedDev != NULL) {
            gNmbDevice = storedDev;
        }
    }
}

/* ---- Donor methods ---- */

@interface MZMetalTextureAdditions : NSObject
@end
@implementation MZMetalTextureAdditions
- (NSUInteger)allocatedSize {
    if (gFnTexAllocSz) {
        void *h = ((void *(*)(id, SEL))objc_msgSend)(self, sel_registerName("handle"));
        if (h) {
            uint64_t sz = gFnTexAllocSz(h);
            if (sz > 0) return (NSUInteger)sz;
        }
    }
    IOSurfaceRef surf = ((IOSurfaceRef (*)(id, SEL))objc_msgSend)(self, @selector(iosurface));
    if (surf) {
        size_t allocSz = IOSurfaceGetAllocSize(surf);
        if (allocSz > 0) return (NSUInteger)allocSz;
    }
    id buf = ((id (*)(id, SEL))objc_msgSend)(self, @selector(buffer));
    if (buf) {
        NSUInteger len = ((NSUInteger (*)(id, SEL))objc_msgSend)(buf, @selector(length));
        if (len > 0) return len;
    }
    NSUInteger w = ((NSUInteger (*)(id, SEL))objc_msgSend)(self, @selector(width));
    NSUInteger h = ((NSUInteger (*)(id, SEL))objc_msgSend)(self, @selector(height));
    NSUInteger d = ((NSUInteger (*)(id, SEL))objc_msgSend)(self, @selector(depth));
    NSUInteger arr = ((NSUInteger (*)(id, SEL))objc_msgSend)(self, @selector(arrayLength));
    NSUInteger samples = ((NSUInteger (*)(id, SEL))objc_msgSend)(self, @selector(sampleCount));
    NSUInteger levels = ((NSUInteger (*)(id, SEL))objc_msgSend)(self, @selector(mipmapLevelCount));
    MTLPixelFormat fmt = ((MTLPixelFormat (*)(id, SEL))objc_msgSend)(self, @selector(pixelFormat));
    return mz_estimate_texture_bytes(w, h, d, arr, samples, levels, fmt, NO);
}
- (MTLHazardTrackingMode)hazardTrackingMode {
    MTLResourceOptions opts = ((MTLResourceOptions (*)(id, SEL))objc_msgSend)(self, @selector(resourceOptions));
    return (MTLHazardTrackingMode)((opts & MTLResourceHazardTrackingModeMask) >> MTLResourceHazardTrackingModeShift);
}
- (void)makeAliasable {
    if (gFnTexMakeAlias) {
        void *h = ((void *(*)(id, SEL))objc_msgSend)(self, sel_registerName("handle"));
        if (h) (void)gFnTexMakeAlias(h);
    }
}
- (BOOL)isAliasable {
    if (gFnTexIsAlias) {
        void *h = ((void *(*)(id, SEL))objc_msgSend)(self, sel_registerName("handle"));
        if (h) return gFnTexIsAlias(h) ? YES : NO;
    }
    return NO;
}
@end

@interface MZMetalBufferAdditions : NSObject
@end
@implementation MZMetalBufferAdditions
- (void)makeAliasable {
    if (gFnBufMakeAlias) {
        void *h = ((void *(*)(id, SEL))objc_msgSend)(self, sel_registerName("handle"));
        if (h) (void)gFnBufMakeAlias(h);
    }
}
- (BOOL)isAliasable {
    if (gFnBufIsAlias) {
        void *h = ((void *(*)(id, SEL))objc_msgSend)(self, sel_registerName("handle"));
        if (h) return gFnBufIsAlias(h) ? YES : NO;
    }
    return NO;
}
@end

@interface MZMetalComputePipelineAdditions : NSObject
@end
@implementation MZMetalComputePipelineAdditions
- (NSUInteger)staticThreadgroupMemoryLength {
    return 0;
}
@end

@interface MZMetalDeviceAdditions : NSObject
@end
@implementation MZMetalDeviceAdditions
- (MTLSizeAndAlign)heapBufferSizeAndAlignWithLength:(NSUInteger)length options:(MTLResourceOptions)options {
    uint64_t out[2] = { 0, 0 };
    if (gNmbDevice && gFnHeapBufSA && gFnHeapBufSA(gNmbDevice, (uint64_t)length, (uint64_t)options, out) && out[0] > 0 && out[1] > 0) {
        MTLSizeAndAlign sa = { (NSUInteger)out[0], (NSUInteger)out[1] };
        return sa;
    }
    NSUInteger sz = mz_align_up(length < 256 ? 256 : length, 4096);
    MTLSizeAndAlign sa = { sz, 4096 };
    return sa;
}
- (MTLSizeAndAlign)heapTextureSizeAndAlignWithDescriptor:(MTLTextureDescriptor *)desc {
    static int sLogged = 0;
    if (!desc) {
        MTLSizeAndAlign zero = { 4096, 4096 };
        return zero;
    }
    uint64_t out[2] = { 0, 0 };
    BOOL exact = NO;
    if (gNmbDevice && gFnHeapTexSA) {
        struct NmbTextureDescriptor nd;
        memset(&nd, 0, sizeof(nd));
        mz_fill_nmb_tex_desc(desc, &nd);
        if (gFnHeapTexSA(gNmbDevice, &nd, out) && out[0] > 0 && out[1] > 0) {
            exact = YES;
        }
    }
    MTLSizeAndAlign sa;
    if (exact) {
        sa.size = (NSUInteger)out[0];
        sa.align = (NSUInteger)out[1];
    } else {
        sa.size = mz_estimate_texture_bytes(desc.width, desc.height, desc.depth,
                                            desc.arrayLength, desc.sampleCount,
                                            desc.mipmapLevelCount, desc.pixelFormat, YES);
        sa.align = 65536;
    }
    if (mz_is_poster_proc() && __sync_fetch_and_add(&sLogged, 1) < 10) {
        char line[190];
        snprintf(line, sizeof(line),
                 "MEIZU METAL FIX: %s heapTexSA %s fmt=%lu %lux%lu -> sz=%lu al=%lu",
                 getprogname(), exact ? "turnip" : "est",
                 (unsigned long)desc.pixelFormat, (unsigned long)desc.width, (unsigned long)desc.height,
                 (unsigned long)sa.size, (unsigned long)sa.align);
        mz_metal_log(line);
    }
    return sa;
}
- (NSUInteger)currentAllocatedSize {
    if (gNmbDevice && gFnDevCurAlloc) {
        return (NSUInteger)gFnDevCurAlloc(gNmbDevice);
    }
    return 0;
}
- (id<MTLComputePipelineState>)newComputePipelineStateWithDescriptor:(MTLComputePipelineDescriptor *)descriptor
                                                               error:(NSError **)error {
    return [(id<MTLDevice>)self newComputePipelineStateWithDescriptor:descriptor
                                                              options:MTLPipelineOptionNone
                                                           reflection:nil
                                                                error:error];
}
- (id<MTLCommandQueue>)newCommandQueueWithDescriptor:(id)descriptor {
    (void)descriptor;
    return [(id<MTLDevice>)self newCommandQueue];
}
@end

static void mz_copy_method(Class dst, Class donor, SEL sel, BOOL replace) {
    Method m = class_getInstanceMethod(donor, sel);
    if (!m || !dst) return;
    IMP imp = method_getImplementation(m);
    const char *types = method_getTypeEncoding(m);
    if (replace) {
        class_replaceMethod(dst, sel, imp, types);
    } else {
        class_addMethod(dst, sel, imp, types);
    }
}

/* Allow MTLDispatchTypeConcurrent by running on the serial compute encoder. */
static id mz_compute_encoder_with_dispatch_type(id self, SEL _cmd, MTLDispatchType type) {
    (void)_cmd;
    (void)type;
    return ((id (*)(id, SEL))objc_msgSend)(self, @selector(computeCommandEncoder));
}

/* Diagnostic wrapper on NBCommandBuffer -refuse: for poster processes to catch any GPU failures. */
static IMP gOrigCbRefuse = NULL;
static void mz_hook_cb_refuse(id self, SEL _cmd, NSString *what) {
    if (mz_is_poster_proc()) {
        static int sRef = 0;
        if (__sync_fetch_and_add(&sRef, 1) < 12) {
            char line[200];
            snprintf(line, sizeof(line), "MEIZU METAL DIAG: %s CB refuse: %.140s",
                     getprogname(), what ? what.UTF8String : "?");
            mz_metal_log(line);
        }
    }
    if (gOrigCbRefuse) {
        ((void (*)(id, SEL, NSString *))gOrigCbRefuse)(self, _cmd, what);
    }
}

/* Diagnostic wrapper on NBHeap -textureWithDescriptor:offset: for poster processes. */
static IMP gOrigHeapTex = NULL;
static id mz_hook_heap_tex(id self, SEL _cmd, MTLTextureDescriptor *d, uint64_t offset) {
    id tex = gOrigHeapTex ? ((id (*)(id, SEL, MTLTextureDescriptor *, uint64_t))gOrigHeapTex)(self, _cmd, d, offset) : nil;
    if (!tex && mz_is_poster_proc()) {
        static int sFail = 0;
        if (__sync_fetch_and_add(&sFail, 1) < 10) {
            NSUInteger hsz = ((NSUInteger (*)(id, SEL))objc_msgSend)(self, @selector(size));
            NSUInteger hus = ((NSUInteger (*)(id, SEL))objc_msgSend)(self, @selector(usedSize));
            char line[210];
            snprintf(line, sizeof(line),
                     "MEIZU METAL DIAG: %s heapTex NIL fmt=%lu %lux%lu off=%llx heap=%lu/%lu",
                     getprogname(), (unsigned long)d.pixelFormat,
                     (unsigned long)d.width, (unsigned long)d.height,
                     (unsigned long long)offset, (unsigned long)hus, (unsigned long)hsz);
            mz_metal_log(line);
        }
    }
    return tex;
}

static BOOL gDevicePatched = NO;
static pthread_mutex_t gPatchLock = PTHREAD_MUTEX_INITIALIZER;
static IMP gOrigInitWithAccelPort = NULL;

static void mz_patch_device_class(Class devCls, id devObj) {
    if (!devCls) return;
    pthread_mutex_lock(&gPatchLock);
    mz_resolve_nmb_exports((void *)gOrigInitWithAccelPort, devObj);
    if (!gDevicePatched) {
        gDevicePatched = YES;
        Class donor = [MZMetalDeviceAdditions class];
        mz_copy_method(devCls, donor, @selector(heapBufferSizeAndAlignWithLength:options:), YES);
        mz_copy_method(devCls, donor, @selector(heapTextureSizeAndAlignWithDescriptor:), YES);
        mz_copy_method(devCls, donor, @selector(currentAllocatedSize), YES);
        mz_copy_method(devCls, donor, @selector(newComputePipelineStateWithDescriptor:error:), NO);
        mz_copy_method(devCls, donor, @selector(newCommandQueueWithDescriptor:), NO);
        if (mz_should_log_proc()) {
            char line[200];
            snprintf(line, sizeof(line),
                     "MEIZU METAL FIX: %s device patched (gDev=%d texSA=%d alias=%d)",
                     getprogname(), gNmbDevice != NULL ? 1 : 0,
                     gFnHeapTexSA != NULL ? 1 : 0, gFnTexMakeAlias != NULL ? 1 : 0);
            mz_metal_log(line);
        }
    }
    pthread_mutex_unlock(&gPatchLock);
}

static void mz_patch_static_classes(void);
static id mz_hook_initWithAcceleratorPort(id self, SEL _cmd, unsigned int port) {
    mz_patch_static_classes();
    id dev = NULL;
    if (gOrigInitWithAccelPort) {
        dev = ((id (*)(id, SEL, unsigned int))gOrigInitWithAccelPort)(self, _cmd, port);
    }
    if (dev) {
        mz_patch_device_class(object_getClass(dev), dev);
    }
    return dev;
}

static BOOL gStaticPatched = NO;

static void mz_patch_static_classes(void) {
    pthread_mutex_lock(&gPatchLock);
    if (gStaticPatched) {
        pthread_mutex_unlock(&gPatchLock);
        return;
    }
    Class cbCls = objc_getClass("NBCommandBuffer");
    if (!cbCls) {
        pthread_mutex_unlock(&gPatchLock);
        return;
    }
    gStaticPatched = YES;

    Class pluginCls = objc_getClass("NativeAdrenoMetalDevice");
    if (pluginCls) {
        Method initM = class_getInstanceMethod(pluginCls, sel_registerName("initWithAcceleratorPort:"));
        if (initM && !gOrigInitWithAccelPort) {
            gOrigInitWithAccelPort = method_setImplementation(initM, (IMP)mz_hook_initWithAcceleratorPort);
        }
    }
    mz_resolve_nmb_exports((void *)gOrigInitWithAccelPort, nil);

    struct { const char *clsName; Protocol *proto; } table[] = {
        { "NBCommandBuffer",   @protocol(MTLCommandBuffer) },
        { "NBTexture",         @protocol(MTLTexture) },
        { "NBTexture",         @protocol(MTLResource) },
        { "NBBuffer",          @protocol(MTLBuffer) },
        { "NBBuffer",          @protocol(MTLResource) },
        { "NBQueue",           @protocol(MTLCommandQueue) },
        { "NBHeap",            @protocol(MTLHeap) },
        { "NBLibrary",         @protocol(MTLLibrary) },
        { "NBFunction",        @protocol(MTLFunction) },
        { "NBComputePipeline", @protocol(MTLComputePipelineState) },
        { "NBRenderPipeline",  @protocol(MTLRenderPipelineState) },
        { "NBSampler",         @protocol(MTLSamplerState) },
        { "NBDepthStencil",    @protocol(MTLDepthStencilState) },
        { "NBEvent",           @protocol(MTLEvent) },
        { "NBSharedEvent",     @protocol(MTLSharedEvent) },
        { "NBSharedEvent",     @protocol(MTLEvent) },
        { "NBFence",           @protocol(MTLFence) },
        { "NBComputeEncoder",  @protocol(MTLComputeCommandEncoder) },
        { "NBComputeEncoder",  @protocol(MTLCommandEncoder) },
        { "NBRenderEncoder",   @protocol(MTLRenderCommandEncoder) },
        { "NBRenderEncoder",   @protocol(MTLCommandEncoder) },
        { "NBBlitEncoder",     @protocol(MTLBlitCommandEncoder) },
        { "NBBlitEncoder",     @protocol(MTLCommandEncoder) },
        { "NBBinaryArchive",   @protocol(MTLBinaryArchive) },
    };

    unsigned addedProtos = 0;
    for (size_t i = 0; i < sizeof(table) / sizeof(table[0]); ++i) {
        Class c = objc_getClass(table[i].clsName);
        if (c && table[i].proto) {
            if (class_addProtocol(c, table[i].proto)) addedProtos++;
        }
    }

    Class texCls = objc_getClass("NBTexture");
    if (texCls) {
        mz_copy_method(texCls, [MZMetalTextureAdditions class], @selector(allocatedSize), YES);
        mz_copy_method(texCls, [MZMetalTextureAdditions class], @selector(hazardTrackingMode), NO);
        mz_copy_method(texCls, [MZMetalTextureAdditions class], @selector(makeAliasable), YES);
        mz_copy_method(texCls, [MZMetalTextureAdditions class], @selector(isAliasable), YES);
    }

    Class bufCls = objc_getClass("NBBuffer");
    if (bufCls) {
        mz_copy_method(bufCls, [MZMetalBufferAdditions class], @selector(makeAliasable), YES);
        mz_copy_method(bufCls, [MZMetalBufferAdditions class], @selector(isAliasable), YES);
    }

    Class cpCls = objc_getClass("NBComputePipeline");
    if (cpCls) {
        mz_copy_method(cpCls, [MZMetalComputePipelineAdditions class], @selector(staticThreadgroupMemoryLength), NO);
    }

    Method dispM = class_getInstanceMethod(cbCls, @selector(computeCommandEncoderWithDispatchType:));
    if (dispM) {
        method_setImplementation(dispM, (IMP)mz_compute_encoder_with_dispatch_type);
    }

    Method refM = class_getInstanceMethod(cbCls, sel_registerName("refuse:"));
    if (refM && !gOrigCbRefuse) {
        gOrigCbRefuse = method_setImplementation(refM, (IMP)mz_hook_cb_refuse);
    }

    Class heapCls = objc_getClass("NBHeap");
    if (heapCls) {
        Method htM = class_getInstanceMethod(heapCls, sel_registerName("textureWithDescriptor:offset:"));
        if (htM && !gOrigHeapTex) {
            gOrigHeapTex = method_setImplementation(htM, (IMP)mz_hook_heap_tex);
        }
    }

    Class existingDev = objc_getClass("NativeBridgeMetalDevice");
    pthread_mutex_unlock(&gPatchLock);
    if (existingDev) {
        mz_patch_device_class(existingDev, nil);
    }

    if (mz_should_log_proc()) {
        char line[200];
        snprintf(line, sizeof(line),
                 "MEIZU METAL FIX v32: %s static ready (protos=%u alias=%d texSA=%d)",
                 getprogname() ? getprogname() : "?",
                 addedProtos, gFnTexMakeAlias != NULL ? 1 : 0, gFnHeapTexSA != NULL ? 1 : 0);
        mz_metal_log(line);
    }
}

/* ============================================================================
 * Part 2: Software HEIC-Fallback for Photo Wallpaper Archiving (v30)
 *
 * Meizu 21 (SM8650 running iOS 16.5) has no Apple hardware HEVC encoder.
 * PhotosFormats & PhotoImaging hardcode UTTypeHEIC / CMPhoto HEVC encoding when
 * saving Photo wallpaper proxy images, segmentation mattes/backgrounds, and
 * parallax layer stacks, causing 0-byte proxy.heic and pure-black wallpapers.
 *
 * Hooks (installed dynamically when PhotosFormats / PhotoImaging load):
 * - +[PFParallaxAssetResource saveImage:toURL:error:] -> fallback PNG
 *   (newImageWithContentsOfURL: uses CGImageSource and reads PNG natively)
 * - +[PFParallaxLayerStackArchiver saveLayerStack:toURL:options:error:] &
 *   +[PFParallaxLayerStackArchiver loadLayerStackFromURL:options:error:] ->
 *   lossless zlib-compressed MZPB CVPixelBuffer + IOSurface backing
 * - +[PIParallaxSegmentationItem writeImageBuffer:toURL:error:] /
 *   readImageBufferFromURL:error: / dataForImageBuffer:error: /
 *   imageBufferFromData:error: -> lossless MZPB CVPixelBuffer fallback
 * ============================================================================ */

#define MZPB_MAGIC 0x42505A4DU /* "MZPB" little-endian */
#define MZPB_VERSION 1U
#define MZPB_MAX_PLANES 4U

struct MzpbHeader {
    uint32_t magic;
    uint32_t version;
    uint32_t width;
    uint32_t height;
    uint32_t pixelFormat;
    uint32_t planeCount;   /* 0 = non-planar, 1..4 = planar */
    uint32_t iccLen;       /* optional ICC profile bytes before compressed pixels */
    uint32_t rawBytes;     /* uncompressed pixel byte count */
    uint32_t compBytes;    /* zlib compressed byte count */
    uint32_t reserved;
};

struct MzpbPlaneDesc {
    uint32_t width;
    uint32_t height;
    uint32_t bytesPerRow;
    uint32_t reserved;
};

static BOOL mz_pb_is_magic(const void *bytes, size_t len) {
    if (!bytes || len < sizeof(struct MzpbHeader)) return NO;
    uint32_t m = 0;
    memcpy(&m, bytes, 4);
    return m == MZPB_MAGIC;
}

static BOOL mz_url_is_mzpb(NSURL *url) {
    if (!url || !url.isFileURL) return NO;
    FILE *fp = fopen(url.fileSystemRepresentation, "rb");
    if (!fp) return NO;
    uint32_t m = 0;
    size_t n = fread(&m, 1, 4, fp);
    fclose(fp);
    return (n == 4 && m == MZPB_MAGIC);
}

static NSData *mz_pb_to_data(CVPixelBufferRef pb) {
    if (!pb) return nil;
    if (CVPixelBufferLockBaseAddress(pb, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess) {
        return nil;
    }

    size_t width = CVPixelBufferGetWidth(pb);
    size_t height = CVPixelBufferGetHeight(pb);
    OSType fmt = CVPixelBufferGetPixelFormatType(pb);
    size_t pcnt = CVPixelBufferIsPlanar(pb) ? CVPixelBufferGetPlaneCount(pb) : 0;
    if (width == 0 || height == 0 || width > 16384 || height > 16384 || pcnt > MZPB_MAX_PLANES) {
        CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
        return nil;
    }

    struct MzpbPlaneDesc pdescs[MZPB_MAX_PLANES];
    memset(pdescs, 0, sizeof(pdescs));
    uint64_t totalRaw = 0;
    if (pcnt == 0) {
        size_t bpr = CVPixelBufferGetBytesPerRow(pb);
        pdescs[0].width = (uint32_t)width;
        pdescs[0].height = (uint32_t)height;
        pdescs[0].bytesPerRow = (uint32_t)bpr;
        totalRaw = (uint64_t)bpr * (uint64_t)height;
    } else {
        for (size_t i = 0; i < pcnt; ++i) {
            size_t pw = CVPixelBufferGetWidthOfPlane(pb, i);
            size_t ph = CVPixelBufferGetHeightOfPlane(pb, i);
            size_t pbpr = CVPixelBufferGetBytesPerRowOfPlane(pb, i);
            pdescs[i].width = (uint32_t)pw;
            pdescs[i].height = (uint32_t)ph;
            pdescs[i].bytesPerRow = (uint32_t)pbpr;
            totalRaw += (uint64_t)pbpr * (uint64_t)ph;
        }
    }
    if (totalRaw == 0 || totalRaw > (128ULL << 20)) {
        CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
        return nil;
    }

    uint8_t *rawBuf = (uint8_t *)malloc((size_t)totalRaw);
    if (!rawBuf) {
        CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
        return nil;
    }

    size_t off = 0;
    if (pcnt == 0) {
        const void *src = CVPixelBufferGetBaseAddress(pb);
        if (!src) {
            free(rawBuf);
            CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
            return nil;
        }
        memcpy(rawBuf, src, (size_t)totalRaw);
    } else {
        for (size_t i = 0; i < pcnt; ++i) {
            const void *src = CVPixelBufferGetBaseAddressOfPlane(pb, i);
            size_t sz = (size_t)pdescs[i].bytesPerRow * (size_t)pdescs[i].height;
            if (!src) {
                free(rawBuf);
                CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
                return nil;
            }
            memcpy(rawBuf + off, src, sz);
            off += sz;
        }
    }
    CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);

    /* Preserve ICC profile + YCbCr/colorimetry attachments (v2) */
    NSData *iccData = nil;
    CFTypeRef iccRef = CVBufferGetAttachment(pb, kCVImageBufferICCProfileKey, NULL);
    if (iccRef && CFGetTypeID(iccRef) == CFDataGetTypeID()) {
        iccData = (__bridge NSData *)iccRef;
    }

    NSMutableDictionary *attDict = [NSMutableDictionary dictionary];
    CFStringRef attKeys[3] = {
        kCVImageBufferYCbCrMatrixKey,
        kCVImageBufferColorPrimariesKey,
        kCVImageBufferTransferFunctionKey,
    };
    for (int i = 0; i < 3; ++i) {
        CFTypeRef val = CVBufferGetAttachment(pb, attKeys[i], NULL);
        if (val && CFGetTypeID(val) == CFStringGetTypeID()) {
            attDict[(__bridge NSString *)attKeys[i]] = (__bridge NSString *)val;
        }
    }
    NSData *attData = nil;
    if (attDict.count > 0) {
        attData = [NSPropertyListSerialization dataWithPropertyList:attDict
                                                             format:NSPropertyListBinaryFormat_v1_0
                                                            options:0
                                                              error:nil];
    }

    uLongf compCap = compressBound((uLong)totalRaw);
    uint8_t *compBuf = (uint8_t *)malloc((size_t)compCap);
    if (!compBuf) {
        free(rawBuf);
        return nil;
    }
    uLongf compLen = compCap;
    int zrc = compress2(compBuf, &compLen, rawBuf, (uLong)totalRaw, Z_BEST_SPEED);
    free(rawBuf);
    if (zrc != Z_OK) {
        free(compBuf);
        return nil;
    }

    uint32_t descCount = (pcnt == 0) ? 1U : (uint32_t)pcnt;
    struct MzpbHeader hdr;
    memset(&hdr, 0, sizeof(hdr));
    hdr.magic = MZPB_MAGIC;
    hdr.version = (attData && attData.length > 0) ? 2U : MZPB_VERSION;
    hdr.width = (uint32_t)width;
    hdr.height = (uint32_t)height;
    hdr.pixelFormat = (uint32_t)fmt;
    hdr.planeCount = (uint32_t)pcnt;
    hdr.iccLen = iccData ? (uint32_t)iccData.length : 0U;
    hdr.rawBytes = (uint32_t)totalRaw;
    hdr.compBytes = (uint32_t)compLen;
    hdr.reserved = (attData && attData.length > 0) ? (uint32_t)attData.length : 0U;

    size_t totalOut = sizeof(hdr) + descCount * sizeof(struct MzpbPlaneDesc) + hdr.iccLen + hdr.reserved + (size_t)compLen;
    NSMutableData *out = [NSMutableData dataWithCapacity:totalOut];
    [out appendBytes:&hdr length:sizeof(hdr)];
    [out appendBytes:pdescs length:descCount * sizeof(struct MzpbPlaneDesc)];
    if (iccData && hdr.iccLen > 0) {
        [out appendData:iccData];
    }
    if (attData && hdr.reserved > 0) {
        [out appendData:attData];
    }
    [out appendBytes:compBuf length:(size_t)compLen];
    free(compBuf);
    return out;
}

static inline uint8_t mz_clamp_u8(int v) {
    return (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
}

static CVPixelBufferRef mz_pb_from_data(NSData *data, BOOL convertYuvToBgra) {
    if (!data || !mz_pb_is_magic(data.bytes, data.length)) return NULL;
    const uint8_t *p = (const uint8_t *)data.bytes;
    size_t len = data.length;

    struct MzpbHeader hdr;
    memcpy(&hdr, p, sizeof(hdr));
    if ((hdr.version != MZPB_VERSION && hdr.version != 2U) || hdr.width == 0 || hdr.height == 0 ||
        hdr.width > 16384 || hdr.height > 16384 || hdr.planeCount > MZPB_MAX_PLANES ||
        hdr.rawBytes == 0 || hdr.rawBytes > (128U << 20)) {
        return NULL;
    }
    uint32_t attLen = (hdr.version >= 2U) ? hdr.reserved : 0U;
    uint32_t descCount = (hdr.planeCount == 0) ? 1U : hdr.planeCount;
    size_t needHdr = sizeof(hdr) + (size_t)descCount * sizeof(struct MzpbPlaneDesc) + (size_t)hdr.iccLen + (size_t)attLen;
    if (needHdr > len || (size_t)hdr.compBytes > len - needHdr) {
        return NULL;
    }

    struct MzpbPlaneDesc pdescs[MZPB_MAX_PLANES];
    memcpy(pdescs, p + sizeof(hdr), descCount * sizeof(struct MzpbPlaneDesc));
    const uint8_t *iccPtr = p + sizeof(hdr) + descCount * sizeof(struct MzpbPlaneDesc);
    const uint8_t *attPtr = iccPtr + hdr.iccLen;
    const uint8_t *compPtr = attPtr + attLen;

    /* Parse optional v2 colorimetry attachments early so YUV->BGRA uses exact matrix/primaries */
    NSDictionary *parsedAtts = nil;
    if (attLen > 0) {
        NSData *attBlob = [NSData dataWithBytesNoCopy:(void *)attPtr length:attLen freeWhenDone:NO];
        id parsed = [NSPropertyListSerialization propertyListWithData:attBlob options:0 format:NULL error:nil];
        if ([parsed isKindOfClass:[NSDictionary class]]) {
            parsedAtts = (NSDictionary *)parsed;
        }
    }

    uint8_t *rawBuf = (uint8_t *)malloc(hdr.rawBytes);
    if (!rawBuf) return NULL;
    uLongf rawLen = hdr.rawBytes;
    int zrc = uncompress(rawBuf, &rawLen, compPtr, hdr.compBytes);
    if (zrc != Z_OK || rawLen != hdr.rawBytes) {
        free(rawBuf);
        return NULL;
    }

    NSDictionary *attrs = @{
        (NSString *)kCVPixelBufferIOSurfacePropertiesKey: @{},
        (NSString *)kCVPixelBufferMetalCompatibilityKey: @YES,
    };

    /* Convert 2-plane 420f / 420v to 1-plane 32BGRA for CALayer / backboardd / CoreImage compatibility */
    BOOL is420Full = (hdr.pixelFormat == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange);
    BOOL is420Video = (hdr.pixelFormat == kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange);
    if (convertYuvToBgra && (is420Full || is420Video) && hdr.planeCount == 2) {
        size_t yBpr = pdescs[0].bytesPerRow;
        size_t yH = pdescs[0].height;
        size_t cBpr = pdescs[1].bytesPerRow;
        size_t cW = pdescs[1].width;
        size_t cH = pdescs[1].height;
        size_t yBytes = yBpr * yH;
        size_t cBytes = cBpr * cH;
        if (yBytes + cBytes <= hdr.rawBytes && yH >= hdr.height && cW > 0 && cH > 0) {
            CVPixelBufferRef bgraPb = NULL;
            CVReturn cvr = CVPixelBufferCreate(kCFAllocatorDefault, hdr.width, hdr.height,
                                               kCVPixelFormatType_32BGRA, (__bridge CFDictionaryRef)attrs, &bgraPb);
            if (cvr == kCVReturnSuccess && bgraPb && CVPixelBufferLockBaseAddress(bgraPb, 0) == kCVReturnSuccess) {
                const uint8_t *yPlane = rawBuf;
                const uint8_t *cPlane = rawBuf + yBytes;
                uint8_t *dstBase = (uint8_t *)CVPixelBufferGetBaseAddress(bgraPb);
                size_t dstBpr = CVPixelBufferGetBytesPerRow(bgraPb);

                NSString *matStr = parsedAtts[(__bridge NSString *)kCVImageBufferYCbCrMatrixKey];
                BOOL isBt709 = (matStr && [matStr rangeOfString:@"709"].location != NSNotFound);
                int cRv, cGu, cGv, cBu;
                if (is420Full) {
                    if (isBt709) { cRv = 403; cGu = -48; cGv = -120; cBu = 475; }
                    else         { cRv = 359; cGu = -88; cGv = -183; cBu = 454; }
                } else {
                    if (isBt709) { cRv = 459; cGu = -55; cGv = -136; cBu = 541; }
                    else         { cRv = 409; cGu = -100; cGv = -208; cBu = 516; }
                }

                for (uint32_t y = 0; y < hdr.height; ++y) {
                    const uint8_t *yRow = yPlane + (size_t)y * yBpr;
                    size_t cy = (size_t)(y >> 1);
                    if (cy >= cH) cy = cH - 1;
                    const uint8_t *cRow = cPlane + cy * cBpr;
                    uint8_t *dRow = dstBase + (size_t)y * dstBpr;
                    for (uint32_t x = 0; x < hdr.width; ++x) {
                        size_t cx = (size_t)(x >> 1);
                        if (cx >= cW) cx = cW - 1;
                        int Y = (int)yRow[x];
                        int U = (int)cRow[cx * 2] - 128;
                        int V = (int)cRow[cx * 2 + 1] - 128;
                        int yScaled = is420Full ? (Y << 8) : ((Y > 16 ? (Y - 16) : 0) * 298);
                        int r = (yScaled + cRv * V + 128) >> 8;
                        int g = (yScaled + cGu * U + cGv * V + 128) >> 8;
                        int b = (yScaled + cBu * U + 128) >> 8;
                        dRow[x * 4 + 0] = mz_clamp_u8(b);
                        dRow[x * 4 + 1] = mz_clamp_u8(g);
                        dRow[x * 4 + 2] = mz_clamp_u8(r);
                        dRow[x * 4 + 3] = 255;
                    }
                }
                CVPixelBufferUnlockBaseAddress(bgraPb, 0);
                free(rawBuf);

                /* Attach color space to both CVPixelBuffer and backing IOSurface */
                NSString *prim = parsedAtts[(__bridge NSString *)kCVImageBufferColorPrimariesKey];
                BOOL isP3 = (prim && [prim rangeOfString:@"P3"].location != NSNotFound);
                CFStringRef csName = isP3 ? kCGColorSpaceDisplayP3 : kCGColorSpaceSRGB;
                if (hdr.iccLen > 0) {
                    CFDataRef icc = CFDataCreate(kCFAllocatorDefault, iccPtr, (CFIndex)hdr.iccLen);
                    if (icc) {
                        CVBufferSetAttachment(bgraPb, kCVImageBufferICCProfileKey, icc, kCVAttachmentMode_ShouldPropagate);
                        IOSurfaceRef surf = CVPixelBufferGetIOSurface(bgraPb);
                        if (surf) IOSurfaceSetValue(surf, CFSTR("IOSurfaceColorSpace"), icc);
                        CFRelease(icc);
                    }
                } else {
                    CGColorSpaceRef cs = CGColorSpaceCreateWithName(csName);
                    if (cs) {
                        CFDataRef icc = CGColorSpaceCopyICCData(cs);
                        if (icc) {
                            CVBufferSetAttachment(bgraPb, kCVImageBufferICCProfileKey, icc, kCVAttachmentMode_ShouldPropagate);
                            IOSurfaceRef surf = CVPixelBufferGetIOSurface(bgraPb);
                            if (surf) IOSurfaceSetValue(surf, CFSTR("IOSurfaceColorSpace"), icc);
                            CFRelease(icc);
                        }
                        CGColorSpaceRelease(cs);
                    }
                }
                return bgraPb;
            }
            if (bgraPb) CVPixelBufferRelease(bgraPb);
        }
    }

    CVPixelBufferRef pb = NULL;
    CVReturn cvr = CVPixelBufferCreate(kCFAllocatorDefault, hdr.width, hdr.height,
                                       (OSType)hdr.pixelFormat, (__bridge CFDictionaryRef)attrs, &pb);
    if (cvr != kCVReturnSuccess || !pb) {
        free(rawBuf);
        return NULL;
    }

    if (CVPixelBufferLockBaseAddress(pb, 0) != kCVReturnSuccess) {
        CVPixelBufferRelease(pb);
        free(rawBuf);
        return NULL;
    }

    BOOL copyOk = YES;
    size_t off = 0;
    if (hdr.planeCount == 0) {
        uint8_t *dst = (uint8_t *)CVPixelBufferGetBaseAddress(pb);
        size_t dstBpr = CVPixelBufferGetBytesPerRow(pb);
        size_t srcBpr = pdescs[0].bytesPerRow;
        size_t rowCopy = srcBpr < dstBpr ? srcBpr : dstBpr;
        if (!dst || (uint64_t)srcBpr * hdr.height > hdr.rawBytes) {
            copyOk = NO;
        } else {
            for (uint32_t y = 0; y < hdr.height; ++y) {
                memcpy(dst + (size_t)y * dstBpr, rawBuf + (size_t)y * srcBpr, rowCopy);
            }
        }
    } else {
        size_t dstPlanes = CVPixelBufferGetPlaneCount(pb);
        if (dstPlanes < hdr.planeCount) {
            copyOk = NO;
        } else {
            for (uint32_t i = 0; i < hdr.planeCount; ++i) {
                uint8_t *dst = (uint8_t *)CVPixelBufferGetBaseAddressOfPlane(pb, i);
                size_t dstBpr = CVPixelBufferGetBytesPerRowOfPlane(pb, i);
                size_t dstH = CVPixelBufferGetHeightOfPlane(pb, i);
                size_t srcBpr = pdescs[i].bytesPerRow;
                size_t srcH = pdescs[i].height;
                size_t rows = srcH < dstH ? srcH : dstH;
                size_t rowCopy = srcBpr < dstBpr ? srcBpr : dstBpr;
                size_t planeBytes = srcBpr * srcH;
                if (!dst || off + planeBytes > hdr.rawBytes) {
                    copyOk = NO;
                    break;
                }
                for (size_t y = 0; y < rows; ++y) {
                    memcpy(dst + y * dstBpr, rawBuf + off + y * srcBpr, rowCopy);
                }
                off += planeBytes;
            }
        }
    }
    CVPixelBufferUnlockBaseAddress(pb, 0);
    free(rawBuf);

    if (!copyOk) {
        CVPixelBufferRelease(pb);
        return NULL;
    }

    if (hdr.iccLen > 0) {
        CFDataRef icc = CFDataCreate(kCFAllocatorDefault, iccPtr, (CFIndex)hdr.iccLen);
        if (icc) {
            CVBufferSetAttachment(pb, kCVImageBufferICCProfileKey, icc, kCVAttachmentMode_ShouldPropagate);
            CFRelease(icc);
        }
    }
    BOOL hadYCbCr = NO;
    if (parsedAtts) {
        for (NSString *k in parsedAtts) {
            id v = parsedAtts[k];
            if ([k isKindOfClass:[NSString class]] && [v isKindOfClass:[NSString class]]) {
                CVBufferSetAttachment(pb, (__bridge CFStringRef)k, (__bridge CFStringRef)v, kCVAttachmentMode_ShouldPropagate);
                if ([k isEqualToString:(__bridge NSString *)kCVImageBufferYCbCrMatrixKey]) hadYCbCr = YES;
            }
        }
    }
    if (!hadYCbCr && (is420Full || is420Video || hdr.pixelFormat == 'x420' || hdr.pixelFormat == 'xf20')) {
        CVBufferSetAttachment(pb, kCVImageBufferYCbCrMatrixKey, kCVImageBufferYCbCrMatrix_ITU_R_709_2, kCVAttachmentMode_ShouldPropagate);
        CVBufferSetAttachment(pb, kCVImageBufferColorPrimariesKey, kCVImageBufferColorPrimaries_ITU_R_709_2, kCVAttachmentMode_ShouldPropagate);
        CVBufferSetAttachment(pb, kCVImageBufferTransferFunctionKey, kCVImageBufferTransferFunction_ITU_R_709_2, kCVAttachmentMode_ShouldPropagate);
    }
    return pb;
}

static BOOL mz_layer_matches_options(NSString *ident, NSUInteger options) {
    if (!ident) return NO;
    if ([ident isEqualToString:@"background"] || [ident isEqualToString:@"foreground"]) return YES;
    if ([ident hasSuffix:@"backfill"]) return ((options >> 1) & 1U) != 0;
    if ([ident hasPrefix:@"inactive"]) return ((options >> 2) & 1U) != 0;
    if ([ident hasPrefix:@"debug"])    return ((options >> 4) & 1U) != 0;
    return options != 0;
}

static void mz_schedule_wp_dump(const char *tag, int delaySec);

/* 1. +[PFParallaxAssetResource saveImage:toURL:error:] */
static IMP gOrigPFSaveImage = NULL;
static BOOL mz_hook_pf_save_image(id self, SEL _cmd, CGImageRef image, NSURL *url, NSError **error) {
    NSError *origErr = nil;
    BOOL ok = NO;
    if (gOrigPFSaveImage) {
        ok = ((BOOL (*)(id, SEL, CGImageRef, NSURL *, NSError **))gOrigPFSaveImage)(self, _cmd, image, url, &origErr);
    }
    if (ok && url && url.isFileURL) {
        struct stat st;
        if (stat(url.fileSystemRepresentation, &st) == 0 && st.st_size > 0) {
            return YES;
        }
    }
    if (!image || !url) {
        if (error) *error = origErr;
        return NO;
    }
    /* Fallback: encode as PNG (newImageWithContentsOfURL: uses CGImageSource and reads PNG natively) */
    CGImageDestinationRef dest = CGImageDestinationCreateWithURL((__bridge CFURLRef)url, CFSTR("public.png"), 1, NULL);
    if (dest) {
        CGImageDestinationAddImage(dest, image, NULL);
        BOOL pngOk = CGImageDestinationFinalize(dest);
        CFRelease(dest);
        if (pngOk) {
            if (error) *error = nil;
            static int sLog = 0;
            if (__sync_fetch_and_add(&sLog, 1) < 12) {
                char line[200];
                snprintf(line, sizeof(line), "MEIZU PARALLAX FIX: %s saveImage fallback PNG -> %s (%zux%zu)",
                         getprogname(), url.lastPathComponent.UTF8String ?: "?",
                         CGImageGetWidth(image), CGImageGetHeight(image));
                mz_metal_log(line);
            }
            return YES;
        }
    }
    if (error) *error = origErr;
    return NO;
}

/* 2. +[PFParallaxLayerStackArchiver saveLayerStack:toURL:options:error:] */
static IMP gOrigPFSaveLayerStack = NULL;
static BOOL mz_hook_pf_save_layer_stack(id self, SEL _cmd, id layerStack, NSURL *url, NSUInteger options, NSError **error) {
    NSError *origErr = nil;
    if (gOrigPFSaveLayerStack) {
        BOOL ok = ((BOOL (*)(id, SEL, id, NSURL *, NSUInteger, NSError **))gOrigPFSaveLayerStack)(self, _cmd, layerStack, url, options, &origErr);
        if (ok) return YES;
    }
    if (!layerStack || !url) {
        if (error) *error = origErr;
        return NO;
    }

    NSFileManager *fm = [NSFileManager defaultManager];
    [fm removeItemAtURL:url error:nil];
    NSError *dirErr = nil;
    if (![fm createDirectoryAtURL:url withIntermediateDirectories:YES attributes:nil error:&dirErr]) {
        if (error) *error = dirErr ?: origErr;
        return NO;
    }

    NSArray *allLayers = ((id (*)(id, SEL))objc_msgSend)(layerStack, sel_registerName("layers"));
    NSMutableArray *jsonLayers = [NSMutableArray array];
    NSMutableSet *usedNames = [NSMutableSet set];
    unsigned savedImgs = 0;

    for (id layer in allLayers) {
        NSString *ident = ((id (*)(id, SEL))objc_msgSend)(layer, sel_registerName("identifier"));
        if (!mz_layer_matches_options(ident, options)) continue;

        CVPixelBufferRef pb = ((CVPixelBufferRef (*)(id, SEL))objc_msgSend)(layer, sel_registerName("image"));
        NSString *fname = @"";
        if (pb) {
            fname = [NSString stringWithFormat:@"layer_%@.HEIC", ident];
            if ([usedNames containsObject:fname]) {
                fname = [NSString stringWithFormat:@"layer_%@_%lu.HEIC", ident, (unsigned long)usedNames.count];
            }
            NSData *blob = mz_pb_to_data(pb);
            NSURL *fileURL = [url URLByAppendingPathComponent:fname];
            NSError *wErr = nil;
            if (!blob || ![blob writeToURL:fileURL options:NSDataWritingAtomic error:&wErr]) {
                if (error) *error = wErr ?: origErr;
                return NO;
            }
            [usedNames addObject:fname];
            savedImgs++;
        }

        CGRect frame = ((CGRect (*)(id, SEL))objc_msgSend)(layer, sel_registerName("frame"));
        double zPos = ((double (*)(id, SEL))objc_msgSend)(layer, sel_registerName("zPosition"));
        CFDictionaryRef frameDict = CGRectCreateDictionaryRepresentation(frame);
        NSDictionary *entry = @{
            @"filename": fname,
            @"identifier": ident ?: @"",
            @"frame": (__bridge NSDictionary *)frameDict,
            @"zPosition": @(zPos),
        };
        if (frameDict) CFRelease(frameDict);
        [jsonLayers addObject:entry];
    }

    CGSize canvasSize = ((CGSize (*)(id, SEL))objc_msgSend)(layerStack, sel_registerName("size"));
    id layout = ((id (*)(id, SEL))objc_msgSend)(layerStack, sel_registerName("layout"));
    BOOL depthEnabled = ((BOOL (*)(id, SEL))objc_msgSend)(layerStack, sel_registerName("depthEnabled"));
    BOOL parallaxDisabled = ((BOOL (*)(id, SEL))objc_msgSend)(layerStack, sel_registerName("parallaxDisabled"));
    double clockLum = ((double (*)(id, SEL))objc_msgSend)(layerStack, sel_registerName("clockAreaLuminance"));

    Class layoutCls = objc_getClass("PFParallaxLayout");
    NSDictionary *layoutDict = (layoutCls && layout)
        ? ((id (*)(id, SEL, id))objc_msgSend)(layoutCls, sel_registerName("dictionaryWithLayout:"), layout)
        : @{};
    CFDictionaryRef sizeDict = CGSizeCreateDictionaryRepresentation(canvasSize);
    NSDictionary *props = @{
        @"canvasSize": (__bridge NSDictionary *)sizeDict,
        @"layout": layoutDict ?: @{},
        @"depthEnabled": @(depthEnabled),
        @"parallaxDisabled": @(parallaxDisabled),
        @"clockAreaLuminance": @(clockLum),
    };
    if (sizeDict) CFRelease(sizeDict);

    NSDictionary *root = @{
        @"version": @1,
        @"properties": props,
        @"layers": jsonLayers,
    };
    NSError *jErr = nil;
    NSData *jsonData = [NSJSONSerialization dataWithJSONObject:root options:NSJSONWritingPrettyPrinted error:&jErr];
    NSURL *contentsURL = [url URLByAppendingPathComponent:@"Contents.json"];
    if (!jsonData || ![jsonData writeToURL:contentsURL options:NSDataWritingAtomic error:&jErr]) {
        if (error) *error = jErr ?: origErr;
        return NO;
    }

    if (error) *error = nil;
    static int sLog = 0;
    if (__sync_fetch_and_add(&sLog, 1) < 12) {
        char line[200];
        snprintf(line, sizeof(line), "MEIZU PARALLAX FIX: %s saveLayerStack MZPB ok (%u imgs, %lu layers)",
                 getprogname(), savedImgs, (unsigned long)jsonLayers.count);
        mz_metal_log(line);
    }
    return YES;
}

/* 3. +[PFParallaxLayerStackArchiver loadLayerStackFromURL:options:error:] */
static IMP gOrigPFLoadLayerStack = NULL;
static id mz_hook_pf_load_layer_stack(id self, SEL _cmd, NSURL *url, NSUInteger options, NSError **error) {
    BOOL hasMzpb = NO;
    NSDictionary *root = nil;
    if (url && url.isFileURL) {
        NSURL *contentsURL = [url URLByAppendingPathComponent:@"Contents.json"];
        NSData *jd = [NSData dataWithContentsOfURL:contentsURL];
        if (jd) {
            id obj = [NSJSONSerialization JSONObjectWithData:jd options:0 error:nil];
            if ([obj isKindOfClass:[NSDictionary class]]) {
                root = (NSDictionary *)obj;
                NSArray *layers = root[@"layers"];
                if ([layers isKindOfClass:[NSArray class]]) {
                    for (NSDictionary *l in layers) {
                        NSString *fn = [l isKindOfClass:[NSDictionary class]] ? l[@"filename"] : nil;
                        if ([fn isKindOfClass:[NSString class]] && fn.length > 0) {
                            if (mz_url_is_mzpb([url URLByAppendingPathComponent:fn])) {
                                hasMzpb = YES;
                                break;
                            }
                        }
                    }
                }
            }
        }
    }

    if (!hasMzpb) {
        return gOrigPFLoadLayerStack
            ? ((id (*)(id, SEL, NSURL *, NSUInteger, NSError **))gOrigPFLoadLayerStack)(self, _cmd, url, options, error)
            : nil;
    }

    NSDictionary *props = root[@"properties"];
    NSArray *jsonLayers = root[@"layers"];
    if (![props isKindOfClass:[NSDictionary class]] || ![jsonLayers isKindOfClass:[NSArray class]]) {
        return nil;
    }

    CGSize canvasSize = CGSizeZero;
    NSDictionary *sizeDict = props[@"canvasSize"];
    if ([sizeDict isKindOfClass:[NSDictionary class]]) {
        CGSizeMakeWithDictionaryRepresentation((__bridge CFDictionaryRef)sizeDict, &canvasSize);
    }
    Class layoutCls = objc_getClass("PFParallaxLayout");
    id layout = (layoutCls && [props[@"layout"] isKindOfClass:[NSDictionary class]])
        ? ((id (*)(id, SEL, id))objc_msgSend)(layoutCls, sel_registerName("layoutWithDictionary:"), props[@"layout"])
        : nil;
    BOOL depthEnabled = [props[@"depthEnabled"] boolValue];
    BOOL parallaxDisabled = [props[@"parallaxDisabled"] boolValue];
    double clockLum = [props[@"clockAreaLuminance"] doubleValue];

    Class layerCls = objc_getClass("PFParallaxLayer");
    Class stackCls = objc_getClass("PFParallaxLayerStack");
    if (!layerCls || !stackCls) return nil;

    NSMutableArray *outLayers = [NSMutableArray arrayWithCapacity:jsonLayers.count];
    for (NSDictionary *entry in jsonLayers) {
        if (![entry isKindOfClass:[NSDictionary class]]) continue;
        NSString *ident = entry[@"identifier"];
        if (![ident isKindOfClass:[NSString class]] || !mz_layer_matches_options(ident, options)) continue;
        NSString *fn = entry[@"filename"];
        if (![fn isKindOfClass:[NSString class]] || fn.length == 0) continue;

        CGRect frame = CGRectZero;
        if ([entry[@"frame"] isKindOfClass:[NSDictionary class]]) {
            CGRectMakeWithDictionaryRepresentation((__bridge CFDictionaryRef)entry[@"frame"], &frame);
        }
        double zPos = [entry[@"zPosition"] doubleValue];
        NSData *blob = [NSData dataWithContentsOfURL:[url URLByAppendingPathComponent:fn]];
        CVPixelBufferRef pb = mz_pb_from_data(blob, YES);
        if (!pb) continue;

        id layerObj = ((id (*)(id, SEL, CVPixelBufferRef, CGRect, double, id))objc_msgSend)(
            layerCls, sel_registerName("imageLayer:frame:zPosition:identifier:"),
            pb, frame, zPos, ident);
        CVPixelBufferRelease(pb);
        if (layerObj) [outLayers addObject:layerObj];
    }

    id stackObj = [stackCls alloc];
    stackObj = ((id (*)(id, SEL, id, CGSize, id, BOOL, BOOL, double))objc_msgSend)(
        stackObj,
        sel_registerName("initWithLayers:size:layout:depthEnabled:parallaxDisabled:clockAreaLuminance:"),
        outLayers, canvasSize, layout, depthEnabled, parallaxDisabled, clockLum);

    static int sLog = 0;
    if (__sync_fetch_and_add(&sLog, 1) < 24) {
        mz_wp_log("loadLayerStack MZPB->BGRA url=%s opts=0x%lx layers=%lu -> %s",
                  url.path.UTF8String ?: "?", (unsigned long)options,
                  (unsigned long)outLayers.count, stackObj ? "ok" : "nil");
    }
    mz_schedule_wp_dump("after-load-stack", 3);
    return [stackObj autorelease];
}

/* 4. +[PIParallaxSegmentationItem writeImageBuffer/readImageBuffer/dataForImageBuffer/imageBufferFromData] */
static IMP gOrigPIWriteBuf = NULL;
static IMP gOrigPIReadBuf = NULL;
static IMP gOrigPIDataForBuf = NULL;
static IMP gOrigPIBufFromData = NULL;

static id mz_wrap_cvpixelbuffer_as_nu(CVPixelBufferRef pb) {
    if (!pb) return nil;
    Class nuCls = objc_getClass("NUCVPixelBuffer");
    if (!nuCls) return nil;
    id obj = ((id (*)(id, SEL, CVPixelBufferRef))objc_msgSend)([nuCls alloc], sel_registerName("initWithCVPixelBuffer:"), pb);
    return [obj autorelease];
}

static BOOL mz_hook_pi_write_buf(id self, SEL _cmd, id imgBuf, NSURL *url, NSError **error) {
    NSError *origErr = nil;
    if (gOrigPIWriteBuf) {
        if (((BOOL (*)(id, SEL, id, NSURL *, NSError **))gOrigPIWriteBuf)(self, _cmd, imgBuf, url, &origErr)) {
            return YES;
        }
    }
    if (!imgBuf || !url) {
        if (error) *error = origErr;
        return NO;
    }
    CVPixelBufferRef pb = ((CVPixelBufferRef (*)(id, SEL))objc_msgSend)(imgBuf, sel_registerName("CVPixelBuffer"));
    NSData *blob = mz_pb_to_data(pb);
    NSError *wErr = nil;
    if (blob && [blob writeToURL:url options:NSDataWritingAtomic error:&wErr]) {
        if (error) *error = nil;
        return YES;
    }
    if (error) *error = wErr ?: origErr;
    return NO;
}

static id mz_hook_pi_read_buf(id self, SEL _cmd, NSURL *url, NSError **error) {
    if (mz_url_is_mzpb(url)) {
        NSData *blob = [NSData dataWithContentsOfURL:url];
        CVPixelBufferRef pb = mz_pb_from_data(blob, NO);
        if (pb) {
            id wrapped = mz_wrap_cvpixelbuffer_as_nu(pb);
            CVPixelBufferRelease(pb);
            if (wrapped) {
                if (error) *error = nil;
                return wrapped;
            }
        }
    }
    return gOrigPIReadBuf
        ? ((id (*)(id, SEL, NSURL *, NSError **))gOrigPIReadBuf)(self, _cmd, url, error)
        : nil;
}

static NSData *mz_hook_pi_data_for_buf(id self, SEL _cmd, id imgBuf, NSError **error) {
    NSError *origErr = nil;
    if (gOrigPIDataForBuf) {
        NSData *d = ((NSData *(*)(id, SEL, id, NSError **))gOrigPIDataForBuf)(self, _cmd, imgBuf, &origErr);
        if (d && d.length > 0) return d;
    }
    if (!imgBuf) {
        if (error) *error = origErr;
        return nil;
    }
    CVPixelBufferRef pb = ((CVPixelBufferRef (*)(id, SEL))objc_msgSend)(imgBuf, sel_registerName("CVPixelBuffer"));
    NSData *blob = mz_pb_to_data(pb);
    if (blob) {
        if (error) *error = nil;
        return blob;
    }
    if (error) *error = origErr;
    return nil;
}

static id mz_hook_pi_buf_from_data(id self, SEL _cmd, NSData *data, NSError **error) {
    if (data && mz_pb_is_magic(data.bytes, data.length)) {
        CVPixelBufferRef pb = mz_pb_from_data(data, NO);
        if (pb) {
            id wrapped = mz_wrap_cvpixelbuffer_as_nu(pb);
            CVPixelBufferRelease(pb);
            if (wrapped) {
                if (error) *error = nil;
                return wrapped;
            }
        }
    }
    return gOrigPIBufFromData
        ? ((id (*)(id, SEL, NSData *, NSError **))gOrigPIBufFromData)(self, _cmd, data, error)
        : nil;
}

static BOOL gParallaxPFPatched = NO;
static BOOL gParallaxPIPatched = NO;

static void mz_patch_parallax_classes(void) {
    pthread_mutex_lock(&gPatchLock);
    if (!gParallaxPFPatched) {
        Class resCls = objc_getClass("PFParallaxAssetResource");
        Class archCls = objc_getClass("PFParallaxLayerStackArchiver");
        if (resCls && archCls) {
            gParallaxPFPatched = YES;
            Method m1 = class_getClassMethod(resCls, sel_registerName("saveImage:toURL:error:"));
            if (m1 && !gOrigPFSaveImage) {
                gOrigPFSaveImage = method_setImplementation(m1, (IMP)mz_hook_pf_save_image);
            }
            Method m2 = class_getClassMethod(archCls, sel_registerName("saveLayerStack:toURL:options:error:"));
            if (m2 && !gOrigPFSaveLayerStack) {
                gOrigPFSaveLayerStack = method_setImplementation(m2, (IMP)mz_hook_pf_save_layer_stack);
            }
            Method m3 = class_getClassMethod(archCls, sel_registerName("loadLayerStackFromURL:options:error:"));
            if (m3 && !gOrigPFLoadLayerStack) {
                gOrigPFLoadLayerStack = method_setImplementation(m3, (IMP)mz_hook_pf_load_layer_stack);
            }
            char line[180];
            snprintf(line, sizeof(line), "MEIZU PARALLAX FIX: %s PhotosFormats hooked (%d/%d/%d)",
                     getprogname(), gOrigPFSaveImage != NULL, gOrigPFSaveLayerStack != NULL, gOrigPFLoadLayerStack != NULL);
            mz_metal_log(line);
        }
    }
    if (!gParallaxPIPatched) {
        Class segCls = objc_getClass("PIParallaxSegmentationItem");
        if (segCls) {
            gParallaxPIPatched = YES;
            Method m1 = class_getClassMethod(segCls, sel_registerName("writeImageBuffer:toURL:error:"));
            if (m1 && !gOrigPIWriteBuf) gOrigPIWriteBuf = method_setImplementation(m1, (IMP)mz_hook_pi_write_buf);
            Method m2 = class_getClassMethod(segCls, sel_registerName("readImageBufferFromURL:error:"));
            if (m2 && !gOrigPIReadBuf) gOrigPIReadBuf = method_setImplementation(m2, (IMP)mz_hook_pi_read_buf);
            Method m3 = class_getClassMethod(segCls, sel_registerName("dataForImageBuffer:error:"));
            if (m3 && !gOrigPIDataForBuf) gOrigPIDataForBuf = method_setImplementation(m3, (IMP)mz_hook_pi_data_for_buf);
            Method m4 = class_getClassMethod(segCls, sel_registerName("imageBufferFromData:error:"));
            if (m4 && !gOrigPIBufFromData) gOrigPIBufFromData = method_setImplementation(m4, (IMP)mz_hook_pi_buf_from_data);
            char line[180];
            snprintf(line, sizeof(line), "MEIZU PARALLAX FIX: %s PhotoImaging hooked (%d/%d/%d/%d)",
                     getprogname(), gOrigPIWriteBuf != NULL, gOrigPIReadBuf != NULL, gOrigPIDataForBuf != NULL, gOrigPIBufFromData != NULL);
            mz_metal_log(line);
        }
    }
    pthread_mutex_unlock(&gPatchLock);
}

/* ============================================================================
 * Part 3: PaperBoardUI PNG Snapshot Format + Wallpaper Pipeline Diagnostics (v31)
 *
 * NativeAdrenoMetal runtime v2 does not qualify ASTC sampling and its
 * replaceRegion computes length = bytesPerRow * pixelHeight (4x overflow for
 * ASTC 4x4). PaperBoardUI already implements +[PBUIImageOnDiskFormat png]
 * natively and derives RuntimeSnapshot-<variant>.<filenameExtension> from the
 * active format, so redirecting defaultATX / atxWithBlockSize:twiddling: to
 * +png makes both PosterBoard and SpringBoard write & read standard PNG
 * snapshots cleanly.
 *
 * Also logs wallpaper configuration, scene connection, image encoder read/write,
 * and SpringBoard wallpaper window CALayer tree to /private/var/tmp/meizu-wp-diag.log
 * (bounded to 256 KB) for instant read-only verification via HTTP /api/read.
 * ============================================================================ */

static void mz_sample_cgimage_center(CGImageRef cg, char *out, size_t outCap) {
    if (!cg) { snprintf(out, outCap, "cg=nil"); return; }
    size_t w = CGImageGetWidth(cg);
    size_t h = CGImageGetHeight(cg);
    if (w == 0 || h == 0) { snprintf(out, outCap, "cg=%zux%zu", w, h); return; }
    uint8_t px[16];
    memset(px, 0, sizeof(px));
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGContextRef ctx = cs ? CGBitmapContextCreate(px, 2, 2, 8, 8, cs, kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big) : NULL;
    if (ctx) {
        CGContextDrawImage(ctx, CGRectMake(0, 0, 2, 2), cg);
        CGContextRelease(ctx);
        snprintf(out, outCap, "cg=%zux%zu px=(%u,%u,%u,%u)(%u,%u,%u,%u)",
                 w, h, px[0], px[1], px[2], px[3], px[12], px[13], px[14], px[15]);
    } else {
        snprintf(out, outCap, "cg=%zux%zu(noctx)", w, h);
    }
    if (cs) CGColorSpaceRelease(cs);
}

static void mz_dump_layer_tree(id layer, int depth, int *linesLeft) {
    if (!layer || depth > 12 || *linesLeft <= 0) return;
    (*linesLeft)--;
    @try {
        const char *cls = object_getClassName(layer) ?: "?";
        CGRect frame = ((CGRect (*)(id, SEL))objc_msgSend)(layer, sel_registerName("frame"));
        float opacity = ((float (*)(id, SEL))objc_msgSend)(layer, sel_registerName("opacity"));
        BOOL hidden = ((BOOL (*)(id, SEL))objc_msgSend)(layer, sel_registerName("isHidden"));
        id contents = ((id (*)(id, SEL))objc_msgSend)(layer, sel_registerName("contents"));
        CGColorRef bg = ((CGColorRef (*)(id, SEL))objc_msgSend)(layer, sel_registerName("backgroundColor"));

        char extra[240];
        size_t at = 0;
        extra[0] = '\0';
        if (hidden) at += (size_t)snprintf(extra + at, sizeof(extra) - at, " HIDDEN");
        if (bg) {
            size_t nc = CGColorGetNumberOfComponents(bg);
            const CGFloat *c = CGColorGetComponents(bg);
            if (nc >= 4 && c) {
                at += (size_t)snprintf(extra + at, sizeof(extra) - at, " bg=(%.2f,%.2f,%.2f,%.2f)", c[0], c[1], c[2], c[3]);
            } else if (nc == 2 && c) {
                at += (size_t)snprintf(extra + at, sizeof(extra) - at, " bgGray=(%.2f,%.2f)", c[0], c[1]);
            }
        }
        if (contents) {
            CFTypeID tid = CFGetTypeID((CFTypeRef)contents);
            if (tid == CGImageGetTypeID()) {
                char cgs[96];
                mz_sample_cgimage_center((CGImageRef)contents, cgs, sizeof(cgs));
                at += (size_t)snprintf(extra + at, sizeof(extra) - at, " %s", cgs);
            } else if (tid == IOSurfaceGetTypeID()) {
                IOSurfaceRef s = (IOSurfaceRef)contents;
                at += (size_t)snprintf(extra + at, sizeof(extra) - at, " surf=0x%x(%zux%zu fmt=0x%x)",
                                       IOSurfaceGetID(s), IOSurfaceGetWidth(s), IOSurfaceGetHeight(s),
                                       (unsigned)IOSurfaceGetPixelFormat(s));
            } else {
                at += (size_t)snprintf(extra + at, sizeof(extra) - at, " contents=%s", object_getClassName(contents) ?: "?");
            }
        }
        if (strcmp(cls, "CALayerHost") == 0 && [layer respondsToSelector:sel_registerName("contextId")]) {
            uint32_t cid = ((uint32_t (*)(id, SEL))objc_msgSend)(layer, sel_registerName("contextId"));
            at += (size_t)snprintf(extra + at, sizeof(extra) - at, " HOST_CTX=0x%x", cid);
        } else if (strcmp(cls, "CAPortalLayer") == 0 && [layer respondsToSelector:sel_registerName("sourceLayer")]) {
            id src = ((id (*)(id, SEL))objc_msgSend)(layer, sel_registerName("sourceLayer"));
            at += (size_t)snprintf(extra + at, sizeof(extra) - at, " PORTAL=%p", src);
        }
        mz_wp_log("%*s%s (%.0f,%.0f %.0fx%.0f) op=%.2f%s",
                  depth * 2, "", cls, frame.origin.x, frame.origin.y,
                  frame.size.width, frame.size.height, opacity, extra);

        NSArray *subs = ((id (*)(id, SEL))objc_msgSend)(layer, sel_registerName("sublayers"));
        if ([subs isKindOfClass:[NSArray class]]) {
            for (id sub in subs) {
                if (*linesLeft <= 0) break;
                mz_dump_layer_tree(sub, depth + 1, linesLeft);
            }
        }
    } @catch (NSException *ex) {
        mz_wp_log("layer dump ex: %s", ex.reason.UTF8String ?: "?");
    }
}

static int gWpDumpCount = 0;
static void mz_dump_wallpaper_windows(const char *tag) {
    const char *proc = getprogname();
    if (!proc || (strcmp(proc, "SpringBoard") != 0 &&
                  strcmp(proc, "PosterBoard") != 0 &&
                  strcmp(proc, "PhotosPosterProvider") != 0)) return;
    if (__sync_fetch_and_add(&gWpDumpCount, 1) >= 6) return;
    dispatch_async(dispatch_get_main_queue(), ^{
        @autoreleasepool {
            @try {
                Class appCls = objc_getClass("UIApplication");
                id app = appCls ? ((id (*)(id, SEL))objc_msgSend)((id)appCls, sel_registerName("sharedApplication")) : nil;
                if (!app) { mz_wp_log("WIN_DUMP(%s): no UIApplication", tag); return; }
                NSMutableArray *allWins = [NSMutableArray array];
                if ([app respondsToSelector:sel_registerName("windows")]) {
                    NSArray *ws = ((id (*)(id, SEL))objc_msgSend)(app, sel_registerName("windows"));
                    if ([ws isKindOfClass:[NSArray class]]) [allWins addObjectsFromArray:ws];
                }
                if ([app respondsToSelector:sel_registerName("connectedScenes")]) {
                    NSSet *scenes = ((id (*)(id, SEL))objc_msgSend)(app, sel_registerName("connectedScenes"));
                    if ([scenes isKindOfClass:[NSSet class]]) {
                        for (id sc in scenes) {
                            if ([sc respondsToSelector:sel_registerName("windows")]) {
                                NSArray *sws = ((id (*)(id, SEL))objc_msgSend)(sc, sel_registerName("windows"));
                                if ([sws isKindOfClass:[NSArray class]]) {
                                    for (id w in sws) {
                                        if (![allWins containsObject:w]) [allWins addObject:w];
                                    }
                                }
                            }
                        }
                    }
                }
                mz_wp_log("=== WIN_DUMP(%s) total=%lu ===", tag, (unsigned long)allWins.count);
                for (id w in allWins) {
                    const char *wc = object_getClassName(w) ?: "?";
                    BOOL hidden = ((BOOL (*)(id, SEL))objc_msgSend)(w, sel_registerName("isHidden"));
                    double lvl = [w respondsToSelector:sel_registerName("windowLevel")]
                        ? ((double (*)(id, SEL))objc_msgSend)(w, sel_registerName("windowLevel")) : 0.0;
                    mz_wp_log("  WIN %s lvl=%.1f hid=%d", wc, lvl, hidden);
                    if (strstr(wc, "Wallpaper") || strstr(wc, "Poster") ||
                        strcmp(proc, "PosterBoard") == 0 || strcmp(proc, "PhotosPosterProvider") == 0) {
                        id layer = ((id (*)(id, SEL))objc_msgSend)(w, sel_registerName("layer"));
                        int lines = 90;
                        mz_dump_layer_tree(layer, 2, &lines);
                    }
                }
            } @catch (NSException *ex) {
                mz_wp_log("WIN_DUMP(%s) ex: %s", tag, ex.reason.UTF8String ?: "?");
            }
        }
    });
}

static void mz_schedule_wp_dump(const char *tag, int delaySec) {
    const char *proc = getprogname();
    if (!proc || (strcmp(proc, "SpringBoard") != 0 &&
                  strcmp(proc, "PosterBoard") != 0 &&
                  strcmp(proc, "PhotosPosterProvider") != 0)) return;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)delaySec * NSEC_PER_SEC),
                   dispatch_get_main_queue(), ^{
        mz_dump_wallpaper_windows(tag);
    });
}

/* PBUIImageOnDiskFormat: redirect ATX -> PNG */
static IMP gOrigPBUIDefaultATX = NULL;
static IMP gOrigPBUIATXWithBlock = NULL;
static int gAtxRedirectLog = 0;

static id mz_hook_pbui_default_atx(id self, SEL _cmd) {
    (void)_cmd;
    id png = ((id (*)(id, SEL))objc_msgSend)(self, sel_registerName("png"));
    if (png) {
        if (__sync_fetch_and_add(&gAtxRedirectLog, 1) < 20) {
            mz_wp_log("PBUIImageOnDiskFormat +defaultATX -> +png");
        }
        return png;
    }
    return gOrigPBUIDefaultATX ? ((id (*)(id, SEL))gOrigPBUIDefaultATX)(self, _cmd) : nil;
}

static id mz_hook_pbui_atx_block(id self, SEL _cmd, NSUInteger blockSize, BOOL twiddling) {
    id png = ((id (*)(id, SEL))objc_msgSend)(self, sel_registerName("png"));
    if (png) {
        if (__sync_fetch_and_add(&gAtxRedirectLog, 1) < 20) {
            mz_wp_log("PBUIImageOnDiskFormat +atxWithBlockSize:0x%lx twiddling:%d -> +png",
                      (unsigned long)blockSize, (int)twiddling);
        }
        return png;
    }
    return gOrigPBUIATXWithBlock
        ? ((id (*)(id, SEL, NSUInteger, BOOL))gOrigPBUIATXWithBlock)(self, _cmd, blockSize, twiddling)
        : nil;
}

/* PBUIImageEncoder diagnostics */
static IMP gOrigPBUIEncodeCreate = NULL;
static IMP gOrigPBUIEncodeSave = NULL;
static int gEncReadLog = 0;
static int gEncSaveLog = 0;

static id mz_hook_pbui_create_uiimage(id self, SEL _cmd, NSError **error) {
    NSError *localErr = nil;
    id img = gOrigPBUIEncodeCreate
        ? ((id (*)(id, SEL, NSError **))gOrigPBUIEncodeCreate)(self, _cmd, error ? error : &localErr)
        : nil;
    if (__sync_fetch_and_add(&gEncReadLog, 1) < 40) {
        NSURL *u = ((id (*)(id, SEL))objc_msgSend)(self, sel_registerName("url"));
        NSError *e = error ? *error : localErr;
        char cgs[96] = "img=nil";
        if (img && [img respondsToSelector:sel_registerName("CGImage")]) {
            CGImageRef cg = ((CGImageRef (*)(id, SEL))objc_msgSend)(img, sel_registerName("CGImage"));
            mz_sample_cgimage_center(cg, cgs, sizeof(cgs));
        }
        mz_wp_log("PBUIImageEncoder read %s -> %s err=%s",
                  u.lastPathComponent.UTF8String ?: "?", cgs,
                  e ? (e.localizedDescription.UTF8String ?: "err") : "ok");
    }
    return img;
}

static id mz_hook_pbui_save_uiimage(id self, SEL _cmd, id uiImg, NSError **error) {
    NSError *localErr = nil;
    id ret = gOrigPBUIEncodeSave
        ? ((id (*)(id, SEL, id, NSError **))gOrigPBUIEncodeSave)(self, _cmd, uiImg, error ? error : &localErr)
        : nil;
    if (__sync_fetch_and_add(&gEncSaveLog, 1) < 40) {
        NSURL *u = ((id (*)(id, SEL))objc_msgSend)(self, sel_registerName("url"));
        NSError *e = error ? *error : localErr;
        char cgs[96] = "uiImg=nil";
        if (uiImg && [uiImg respondsToSelector:sel_registerName("CGImage")]) {
            CGImageRef cg = ((CGImageRef (*)(id, SEL))objc_msgSend)(uiImg, sel_registerName("CGImage"));
            mz_sample_cgimage_center(cg, cgs, sizeof(cgs));
        }
        mz_wp_log("PBUIImageEncoder save %s (%s) -> %s err=%s",
                  u.lastPathComponent.UTF8String ?: "?", cgs, ret ? "ok" : "nil",
                  e ? (e.localizedDescription.UTF8String ?: "err") : "ok");
    }
    return ret;
}

/* PBUIPosterViewController / PBUIPosterWallpaperViewController / PBUIPosterVariantViewController diagnostics */
static IMP gOrigPosterVCUpdateCfg = NULL;
static IMP gOrigPosterVCConnect = NULL;
static IMP gOrigPosterVCDeact = NULL;
static IMP gOrigPosterWpVCUpdateCfg = NULL;
static IMP gOrigPosterWpVCObscured = NULL;
static IMP gOrigPosterVarFailedRead = NULL;
static int gPosterFlowLog = 0;

static void mz_hook_poster_vc_update_cfg(id self, SEL _cmd, id cfg) {
    if (__sync_fetch_and_add(&gPosterFlowLog, 1) < 60) {
        NSString *desc = [cfg description];
        mz_wp_log("PBUIPosterVC updateConfiguration: %.140s", desc ? desc.UTF8String : "nil");
    }
    if (gOrigPosterVCUpdateCfg) ((void (*)(id, SEL, id))gOrigPosterVCUpdateCfg)(self, _cmd, cfg);
    mz_schedule_wp_dump("after-poster-cfg", 4);
}

static void mz_hook_poster_vc_connect(id self, SEL _cmd, id scene, id client) {
    if (__sync_fetch_and_add(&gPosterFlowLog, 1) < 60) {
        NSString *sid = [scene respondsToSelector:sel_registerName("identifier")]
            ? ((id (*)(id, SEL))objc_msgSend)(scene, sel_registerName("identifier")) : [scene description];
        mz_wp_log("PBUIPosterVC scene:clientDidConnect: %.120s", sid ? sid.UTF8String : "nil");
    }
    if (gOrigPosterVCConnect) ((void (*)(id, SEL, id, id))gOrigPosterVCConnect)(self, _cmd, scene, client);
}

static void mz_hook_poster_vc_deact(id self, SEL _cmd, id scene, NSError *err) {
    if (__sync_fetch_and_add(&gPosterFlowLog, 1) < 60) {
        NSString *sid = [scene respondsToSelector:sel_registerName("identifier")]
            ? ((id (*)(id, SEL))objc_msgSend)(scene, sel_registerName("identifier")) : [scene description];
        mz_wp_log("PBUIPosterVC sceneDidDeactivate: %.100s err=%s",
                  sid ? sid.UTF8String : "nil", err ? (err.localizedDescription.UTF8String ?: "err") : "nil");
    }
    if (gOrigPosterVCDeact) ((void (*)(id, SEL, id, NSError *))gOrigPosterVCDeact)(self, _cmd, scene, err);
}

static void mz_hook_poster_wp_update_cfg(id self, SEL _cmd, id cfg, id anim) {
    if (__sync_fetch_and_add(&gPosterFlowLog, 1) < 60) {
        NSString *desc = [cfg description];
        mz_wp_log("PBUIPosterWallpaperVC updateConfiguration: %.140s", desc ? desc.UTF8String : "nil");
    }
    if (gOrigPosterWpVCUpdateCfg) ((void (*)(id, SEL, id, id))gOrigPosterWpVCUpdateCfg)(self, _cmd, cfg, anim);
    mz_schedule_wp_dump("after-wp-cfg", 4);
}

static void mz_hook_poster_wp_obscured(id self, SEL _cmd, BOOL obs) {
    if (__sync_fetch_and_add(&gPosterFlowLog, 1) < 60) {
        mz_wp_log("PBUIPosterWallpaperVC setWallpaperObscured:%d", (int)obs);
    }
    if (gOrigPosterWpVCObscured) ((void (*)(id, SEL, BOOL))gOrigPosterWpVCObscured)(self, _cmd, obs);
}

static void mz_hook_poster_var_failed_read(id self, SEL _cmd, id src, NSURL *url, NSError *err) {
    if (__sync_fetch_and_add(&gPosterFlowLog, 1) < 60) {
        mz_wp_log("PBUIPosterVariantVC failedToReadSnapshot %s err=%s",
                  url.path.UTF8String ?: "?", err ? (err.localizedDescription.UTF8String ?: "err") : "nil");
    }
    if (gOrigPosterVarFailedRead) ((void (*)(id, SEL, id, NSURL *, NSError *))gOrigPosterVarFailedRead)(self, _cmd, src, url, err);
}

static BOOL gPaperBoardPatched = NO;

static void mz_patch_paperboard_classes(void) {
    pthread_mutex_lock(&gPatchLock);
    if (gPaperBoardPatched) {
        pthread_mutex_unlock(&gPatchLock);
        return;
    }
    Class fmtCls = objc_getClass("PBUIImageOnDiskFormat");
    if (!fmtCls) {
        pthread_mutex_unlock(&gPatchLock);
        return;
    }
    gPaperBoardPatched = YES;

    Method mDef = class_getClassMethod(fmtCls, sel_registerName("defaultATX"));
    if (mDef && !gOrigPBUIDefaultATX) {
        gOrigPBUIDefaultATX = method_setImplementation(mDef, (IMP)mz_hook_pbui_default_atx);
    }
    Method mBlk = class_getClassMethod(fmtCls, sel_registerName("atxWithBlockSize:twiddling:"));
    if (mBlk && !gOrigPBUIATXWithBlock) {
        gOrigPBUIATXWithBlock = method_setImplementation(mBlk, (IMP)mz_hook_pbui_atx_block);
    }

    Class encCls = objc_getClass("PBUIImageEncoder");
    if (encCls) {
        Method mc = class_getInstanceMethod(encCls, sel_registerName("createUIImageWithError:"));
        if (mc && !gOrigPBUIEncodeCreate) gOrigPBUIEncodeCreate = method_setImplementation(mc, (IMP)mz_hook_pbui_create_uiimage);
        Method ms = class_getInstanceMethod(encCls, sel_registerName("saveUIImage:error:"));
        if (ms && !gOrigPBUIEncodeSave) gOrigPBUIEncodeSave = method_setImplementation(ms, (IMP)mz_hook_pbui_save_uiimage);
    }

    Class pvcCls = objc_getClass("PBUIPosterViewController");
    if (pvcCls) {
        Method m1 = class_getInstanceMethod(pvcCls, sel_registerName("updateConfiguration:"));
        if (m1 && !gOrigPosterVCUpdateCfg) gOrigPosterVCUpdateCfg = method_setImplementation(m1, (IMP)mz_hook_poster_vc_update_cfg);
        Method m2 = class_getInstanceMethod(pvcCls, sel_registerName("scene:clientDidConnect:"));
        if (m2 && !gOrigPosterVCConnect) gOrigPosterVCConnect = method_setImplementation(m2, (IMP)mz_hook_poster_vc_connect);
        Method m3 = class_getInstanceMethod(pvcCls, sel_registerName("sceneDidDeactivate:withError:"));
        if (m3 && !gOrigPosterVCDeact) gOrigPosterVCDeact = method_setImplementation(m3, (IMP)mz_hook_poster_vc_deact);
    }

    Class wpCls = objc_getClass("PBUIPosterWallpaperViewController");
    if (wpCls) {
        Method m1 = class_getInstanceMethod(wpCls, sel_registerName("updateConfiguration:withAnimationSettings:"));
        if (m1 && !gOrigPosterWpVCUpdateCfg) gOrigPosterWpVCUpdateCfg = method_setImplementation(m1, (IMP)mz_hook_poster_wp_update_cfg);
        Method m2 = class_getInstanceMethod(wpCls, sel_registerName("setWallpaperObscured:"));
        if (m2 && !gOrigPosterWpVCObscured) gOrigPosterWpVCObscured = method_setImplementation(m2, (IMP)mz_hook_poster_wp_obscured);
    }

    Class varCls = objc_getClass("PBUIPosterVariantViewController");
    if (varCls) {
        Method m1 = class_getInstanceMethod(varCls, sel_registerName("snapshotSource:failedToReadSnapshotAtURL:error:"));
        if (m1 && !gOrigPosterVarFailedRead) gOrigPosterVarFailedRead = method_setImplementation(m1, (IMP)mz_hook_poster_var_failed_read);
    }

    pthread_mutex_unlock(&gPatchLock);
    mz_wp_log("PaperBoardUI hooked (atx=%d/%d enc=%d/%d pvc=%d wp=%d)",
              gOrigPBUIDefaultATX != NULL, gOrigPBUIATXWithBlock != NULL,
              gOrigPBUIEncodeCreate != NULL, gOrigPBUIEncodeSave != NULL,
              gOrigPosterVCUpdateCfg != NULL, gOrigPosterWpVCUpdateCfg != NULL);
    mz_schedule_wp_dump("boot-18s", 18);
}

static void mz_image_added(const struct mach_header *mh, intptr_t vmaddr_slide) {
    (void)mh;
    (void)vmaddr_slide;
    if (!gStaticPatched) {
        mz_patch_static_classes();
    }
    if (!gParallaxPFPatched || !gParallaxPIPatched) {
        mz_patch_parallax_classes();
    }
    if (!gPaperBoardPatched) {
        mz_patch_paperboard_classes();
    }
}

__attribute__((objc_root_class))
@interface MeizuMetalFixLoader
+ (void)load;
@end
@implementation MeizuMetalFixLoader
+ (void)load {
    mz_patch_static_classes();
    mz_patch_parallax_classes();
    mz_patch_paperboard_classes();
    _dyld_register_func_for_add_image(mz_image_added);
}
@end
