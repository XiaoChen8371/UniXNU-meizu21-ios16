// SPDX-License-Identifier: MIT
// Adreno Metal plugin, reached through the original discovery (IOAcceleratorES -> MetalPluginName -> NSBundle -> principal class ->
// initWithAcceleratorPort:). Default (stage 1): it runs the shared userspace GPU test (NativeAdrenoUserTest.h) from inside a real system
// process, under that process's sandbox, and then returns nil. No device is registered, so the original software rendering keeps running unchanged.
// Published (the image carries the file NativeAdrenoMetal.publish beside the bundle): backboardd, the one process that owns the GPU, returns the native
// Metal frontend's device (the metal2vulkan runtime on Turnip, on the Adreno 740), which the original discovery registers; the CARenderServer then
// renders the system UI through it, and the display driver's frames are written to the scanout by the GPU (GpuScanoutClient.h). Another process
// gets its own native device (its own driver connection, GPU address window and shader cache) when its name is listed in the file
// NativeAdrenoMetal.clients beside the bundle ("*" lists every process); an unlisted one returns nil. A caller may fall back to OpenGL,
// which is not implemented here; returning nil does not guarantee a working software renderer (Preferences notification icons).
#import <Foundation/Foundation.h>
#include <pthread.h>
#include <dlfcn.h>
#include <unistd.h>
#include <pwd.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <fcntl.h>
#include <mach/mach.h>
#include <objc/message.h>
#include "NativeAdrenoUserTest.h"
#include "NativeMetalBridgePhase.h"
#include "CacheExport.h"
#include "PrimeShaders.h"
#include "ExceptionDiag.h"
#include "NativeTurnipPolicy.h"
#include "NativeMetalResourceLookup.h"

@interface _MTLDevice : NSObject
@end
@interface NativeAdrenoMetalDeviceBase : NSObject   // only a lock object for the published mode's one-time setup
@end
@implementation NativeAdrenoMetalDeviceBase
@end
@interface NativeAdrenoMetalDevice : _MTLDevice
- (id)initWithAcceleratorPort:(unsigned)port;
@end

// ---- published mode ----
namespace publish {
// The image's marker: a file beside the bundle in the union view of /System/Library/Extensions (the bundle's own seal stays untouched).
// A file beside the bundle: its path in path, true when it is readable.
static bool requestedPath(const char *name, char *path, size_t size) {
    Dl_info info = {};
    if (!dladdr(reinterpret_cast<const void *>(&requestedPath), &info) || !info.dli_fname) return false;
    snprintf(path, size, "%s", info.dli_fname);
    char *slash = strrchr(path, '/');          // the bundle's executable: <dir>/NativeAdrenoMetal.bundle/NativeAdrenoMetal
    if (!slash) return false;
    *slash = 0;
    slash = strrchr(path, '/');
    if (!slash) return false;
    snprintf(slash + 1, size - size_t(slash + 1 - path), "%s", name);
    return access(path, R_OK) == 0;
}
static bool requested() {
    char path[1024];
    return requestedPath("NativeAdrenoMetal.publish", path, sizeof path);
}
static Gpu *makeGpu(unsigned port) {
    void *iokit = dlopen("/System/Library/Frameworks/IOKit.framework/IOKit", RTLD_NOW | RTLD_LOCAL);
    if (!iokit) return nullptr;
    Gpu *gpu = new Gpu;
    gpu->call = (CallFn)dlsym(iokit, "IOConnectCallStructMethod");
    gpu->map = (MapFn)dlsym(iokit, "IOConnectMapMemory64");
    gpu->unmap = (UnmapFn)dlsym(iokit, "IOConnectUnmapMemory64");
    gpu->openFn = (IOServiceOpenFn)dlsym(iokit, "IOServiceOpen");
    gpu->closeFn = (IOServiceCloseFn)dlsym(iokit, "IOServiceClose");
    gpu->port = port;
    return gpu;
}
static std::string gCacheDirectory;   // the runtime's cache directory (the one that opened the device), exported by CacheExport.h
// Progress markers 0x68xx (GPU6): 6800 entered, 6801 Turnip found, 6802 device made, 6803 returned to the discovery, 68f1 no Turnip, 68f2 no device.
static unsigned gDiagBits;
// iOS 16: upstream QuartzCore offsets belong to iPadOS 17 and must never be used here.
static void reportDisplayState(Gpu &gpu) { (void)gpu; }
// Whether NativeAdrenoMetal.clients names this process (names separated by blanks, commas or new lines; "*" names every process).
static bool listedClient() {
    char path[1024];
    if (!requestedPath("NativeAdrenoMetal.clients", path, sizeof path)) return false;
    FILE *file = fopen(path, "r");
    if (!file) return false;
    char text[1024] = {};
    const size_t length = fread(text, 1, sizeof text - 1, file);
    fclose(file);
    text[length] = 0;
    const char *self = getprogname();
    // D352: "!name" excludes a process even when "*" is listed. The driver has eight client slots and every Metal process keeps one for its life; background
    // processes that never draw anything useful (FitnessWidget's pipelines are refused anyway, CollectionsPoster holds two) took the last ones, and
    // MediaRemoteUI, started for media playback, got no device: MediaCoreUI's MetalContext.shared is then nil and its force unwrap traps (brk #1).
    bool listed = false;
    for (char *save = nullptr, *name = strtok_r(text, " ,\t\r\n", &save); name; name = strtok_r(nullptr, " ,\t\r\n", &save)) {
        if (name[0] == '!') {if (!strcmp(name + 1, self)) return false;continue;}
        if (!strcmp(name, "*") || !strcmp(name, self)) listed = true;
    }
    return listed;
}
// A listed process other than the render server: the same runtime on its own connection, with none of the render server's threads (no
// display hand-off, telemetry, benchmark or cache export). Its shader cache lives in its own cache or temp directory.
// The reason a client's device failed, as a text line the driver keeps per process (the render server's report row is rewritten every ten seconds):
// "<step> <detail>", through the marker stream (a connection is not needed). The Gpu object is made only on this path.
static unsigned gClientPort;
static char gClientLogDirectory[512];
static unsigned gClientLogRows;
static void retainException(const char *reason){
    // The kernel keeps the first two rows, including after this process exits.
    if(Gpu *gpu=makeGpu(gClientPort)){
        char text[181];snprintf(text,sizeof text,"%.19s: %.155s",getprogname(),reason);
        size_t length=strlen(text);
        pthread_mutex_lock(&gStreamLock);
        for(unsigned row=0;row<2;++row){
            gpu->mark(0xC000u|(46u+row));
            for(size_t i=row*90;i<length && i<(row+1)*90;i+=2){
                unsigned a=(unsigned char)text[i]&127;
                unsigned b=i+1<length && i+1<(row+1)*90?((unsigned char)text[i+1]&127):0;
                gpu->mark(0x8000u|(a<<7)|b);
            }
        }
        pthread_mutex_unlock(&gStreamLock);
    }
}
// Keep the compositor's complete initialization refusal, including the part
// after a long Vulkan error prefix. Rows 40..45 are outside live telemetry.
static void backboardFailure(Gpu &gpu,const char *text) {
    size_t length=text?strnlen(text,540):0;
    for(unsigned row=0;row<6;++row){
        gpu.mark(0xC000u| (40u+row));
        for(size_t i=row*90;i<length && i<(row+1)*90;i+=2){
            unsigned a=(unsigned char)text[i]&127;
            unsigned b=i+1<length && i+1<(row+1)*90?((unsigned char)text[i+1]&127):0;
            gpu.mark(0x8000u|(a<<7)|b);
        }
    }
}
static void clientFailure(unsigned port, const char *step, const char *detail) {
    if(!strcmp(step,"problem") || !strcmp(step,"first-problem")) {
        if(Gpu *gpu=makeGpu(port)) {
            pthread_mutex_lock(&gStreamLock);
            gpu->mark(0x7ffd);
            for(unsigned i=0;detail && i<255 && detail[i];++i)gpu->mark(0x7000|(uint8_t)detail[i]);
            gpu->mark(0x7ffc);
            pthread_mutex_unlock(&gStreamLock);
        }
    }

    // This is ordinary per-process userspace IO, bounded to 32 initialization
    // rows. Keep the full failure detail even when the kernel's short row is
    // overwritten or the final kernel checkpoint cannot be committed.
    if(gClientLogDirectory[0] && __sync_fetch_and_add(&gClientLogRows,1)<32){
        char path[640];snprintf(path,sizeof path,"%s/initialization.log",gClientLogDirectory);
        struct stat st={};
        const bool absent=lstat(path,&st)!=0;
        if(absent || (S_ISREG(st.st_mode) && st.st_uid==getuid() && !(st.st_mode&0077) && st.st_size<24576)){
            int fd=open(path,O_WRONLY|O_APPEND|O_CREAT|O_NOFOLLOW,0600);
            if(fd>=0){
                char row[768];int n=snprintf(row,sizeof row,"pid=%d process=%s step=%.40s detail=%.600s\n",getpid(),getprogname(),step,detail?detail:"");
                if(n>0)write(fd,row,(size_t)n<sizeof row?(size_t)n:sizeof row-1);
                close(fd);
            }
        }
    }
    if (Gpu *gpu = makeGpu(port)) {
        char text[64];
        snprintf(text, sizeof text, "%.14s %.46s", step, detail ? detail : "");
        streamText(*gpu, text);
    }
}
static id clientDevice(unsigned port) {
    if (!listedClient()) return nil;
    char turnip[1024];
    if (!turnip::libraryPath(turnip, sizeof turnip) || access(turnip, R_OK) != 0) {clientFailure(port, "no-turnip", ""); return nil;}
    uint64_t registryID = 0;
    if (void *iokit = dlopen("/System/Library/Frameworks/IOKit.framework/IOKit", RTLD_NOW | RTLD_LOCAL)) {
        if (auto retain = (int (*)(unsigned))dlsym(iokit, "IOObjectRetain")) retain(port);
        if (auto entryID = (int (*)(unsigned, uint64_t *))dlsym(iokit, "IORegistryEntryGetRegistryEntryID")) entryID(port, &registryID);
    }
    // IOSurfaces this GPU reads or writes must be plain rows, as in the render server.
    CFPreferencesSetAppValue(CFSTR("CAEnableIOSurfaceCompression"), kCFBooleanFalse, kCFPreferencesCurrentApplication);
    char candidates[3][512] = {};
    if (!confstr(_CS_DARWIN_USER_CACHE_DIR, candidates[0], sizeof candidates[0] - 16)) candidates[0][0] = 0;
    if (!confstr(_CS_DARWIN_USER_TEMP_DIR, candidates[1], sizeof candidates[1] - 16)) candidates[1][0] = 0;
    // The development root has no Darwin per-user directory service yet.
    // Keep the regular locations first, then use a separate owned directory
    // for each explicitly listed mobile process. Never share another client's
    // shader cache or select a root-owned, symlinked or world-writable path.
    const char *self=getprogname();
    bool safeName=self && self[0] && strlen(self)<64;
    for(const char *p=self;safeName && *p;++p)
        if(!((*p>='a' && *p<='z') || (*p>='A' && *p<='Z') || (*p>='0' && *p<='9') || *p=='_' || *p=='-'))safeName=false;
    struct stat parent={};
    const char *base="/private/var/mobile/Library/Caches";
    if(getuid()==501 && safeName && !lstat(base,&parent) && S_ISDIR(parent.st_mode) &&
       parent.st_uid==getuid() && !(parent.st_mode&0022))
        snprintf(candidates[2],sizeof candidates[2],"%s/m2v-meizu21-%s",base,self);
    id device = nil;
    const char *lastError = "";
    unsigned usable = 0;
    for (unsigned i = 0; i < 3 && !device; ++i) {
        if (!candidates[i][0]) continue;
        if(i<2)strlcat(candidates[i], "m2v", sizeof candidates[i]);
        mkdir(candidates[i], 0700);
        if(i==2){
            struct stat directory={};
            if(lstat(candidates[i],&directory) || !S_ISDIR(directory.st_mode) ||
               directory.st_uid!=getuid() || (directory.st_mode&0077))continue;
        }
        if (access(candidates[i], W_OK) != 0) continue;
        ++usable;
        strlcpy(gClientLogDirectory,candidates[i],sizeof gClientLogDirectory);
        clientFailure(port,"try-cache",candidates[i]);
        @try {
            device = native_bridge_metal_open(turnip, candidates[i], registryID, nullptr);
                if(!device)fprintf(stderr,"MEIZU METAL: backend open failed: %s\n",nmb_last_error());
        } @catch (NSException *exception) {
            device = nil;
            lastError = "exception";
            clientFailure(port,"exception",exception.description.UTF8String);
        }
        if (!device && !lastError[0]) lastError = nmb_last_error();
        if(device){
            gClientPort=port;
            native_bridge_metal_problem_hook=[](const char *problem){clientFailure(gClientPort,"problem",problem);};
            clientFailure(port,"device-ready",i==2?"mobile owned cache fallback":"Darwin user cache");
            char firstProblem[512]={};
            if(native_bridge_metal_first_problem(firstProblem,sizeof firstProblem)&&firstProblem[0])clientFailure(port,"first-problem",firstProblem);
        }
    }
    if (!device) clientFailure(port, usable ? "no-device" : "no-cachedir", lastError);
    return device;
}
static id deviceForPort(unsigned port) {
    static id device;
    static bool tried;
    @synchronized([NativeAdrenoMetalDeviceBase class]) {
        if (tried) return device;
        tried = true;
        exceptiondiag::start(); // the throw site of an uncaught exception, for the kernel's THROW row (ExceptionDiag.h)
        // The default retains the established system-memory path. A comparison
        // build may let Turnip select GMEM; both defaults disable concurrent
        // binning, including the binning emitted for system-memory passes.
        meizu21_turnip::configure();
#if MEIZU21_GPU_STAGE_TRACE
        if (!strcmp(getprogname(), "backboardd")) setenv("MEIZU21_GPU_TRACE", "1", 1);
        else unsetenv("MEIZU21_GPU_TRACE");
#else
        unsetenv("MEIZU21_GPU_TRACE");
#endif
        if (strcmp(getprogname(), "backboardd") != 0) return device = clientDevice(port);
        // The discovery releases the accelerator port when it is done; the monitor and the scanout client keep using it.
        if (void *iokit = dlopen("/System/Library/Frameworks/IOKit.framework/IOKit", RTLD_NOW | RTLD_LOCAL)) {
            if (auto retain = (int (*)(unsigned))dlsym(iokit, "IOObjectRetain")) retain(port);
        }
        Gpu *gpu = makeGpu(port);
        if (!gpu) return nil;
        gpu->mark(0x6800);
        char turnip[1024];
        if (!turnip::libraryPath(turnip, sizeof turnip) || access(turnip, R_OK) != 0) {gpu->mark(0x68f1); return nil;}
        gpu->mark(0x6801);
        // The runtime refuses to open without a writable shader-cache directory, and which directories backboardd's sandbox lets it write is not
        // known from here: try the user cache and temp directories, then /tmp and /var/tmp, and use the first that opens a device.
        uint64_t registryID = 0;
        if (void *iokit = dlopen("/System/Library/Frameworks/IOKit.framework/IOKit", RTLD_NOW | RTLD_LOCAL)) {
            if (auto entryID = (int (*)(unsigned, uint64_t *))dlsym(iokit, "IORegistryEntryGetRegistryEntryID")) entryID(port, &registryID);
        }
        // What the render server sees for its framebuffer choice (marker 0x6Axx): bit0 the deep-framebuffer preference is set, bit1 it is false,
        // bit2 MobileGestalt's answer behind the render server's deep flag is true, bit3 it exists, bit4 the compression capability dictionary exists,
        // bit5 the process is not root.
        {
            unsigned bits = 0;
            if (CFTypeRef value = CFPreferencesCopyAppValue(CFSTR("CAEnableDeepFramebuffer"), kCFPreferencesCurrentApplication)) {
                bits |= 1;
                if (CFGetTypeID(value) == CFBooleanGetTypeID() && !CFBooleanGetValue((CFBooleanRef) value)) bits |= 2;
                CFRelease(value);
            }
            if (auto copyAnswer = (CFTypeRef (*)(CFStringRef)) dlsym(RTLD_DEFAULT, "MGCopyAnswer")) {
                if (CFTypeRef deep = copyAnswer(CFSTR("Aixt/MEN2O2B7f+8m4TxUA"))) {
                    bits |= 8;
                    if (CFGetTypeID(deep) == CFBooleanGetTypeID() && CFBooleanGetValue((CFBooleanRef) deep)) bits |= 4;
                    CFRelease(deep);
                }
                if (CFTypeRef caps = copyAnswer(CFSTR("AoKnINTLPoKML3ctoP0AZg"))) {bits |= 16; CFRelease(caps);}
            }
            if (getuid() != 0) bits |= 32;
            gDiagBits = bits;
            gpu->mark(0x6A00 | bits);
        }
        // The render server compresses its framebuffer (an Apple/AGX layout this GPU does not write) unless told not to; the display driver takes plain rows.
        setenv("CA_DISABLE_FRAMEBUFFER_COMPRESSION", "1", 1);
        // The runtime's creation log reports each VkPipeline making's time to the device's sink, which the telemetry's V row sums.
        setenv("METAL2VULKAN_LOG_PIPELINES", "1", 0);
        // Turnip compiles inside vkCreate*Pipelines on the calling thread: the runtime makes the call there instead of on a thread it
        // starts for it and waits for (upstream AdrenoMetal c135133, measured on the render server main thread: 42 creations took 755 ms
        // wall, the longest 168 ms; 17 creations 34 ms, the longest 8 ms). Threads with less than 2 MiB of stack keep the handover.
        setenv("METAL2VULKAN_COMPILE_ON_ASKING_THREAD", "1", 1);
        {
            // Boot argument meizu_flow=<bits> (default 0): 1 the runtime lowers render encoder calls on its lowering thread, 4 the warm
            // pass over the pipeline records of earlier processes (read by the bridge). A trial for the compositor thread CPU time.
            char args[1100] = {};
            size_t size = sizeof args - 1;
            unsetenv("NATIVE_METAL_FLOW");
            unsetenv("NATIVE_METAL_ENCODE");
            unsetenv("NATIVE_METAL_INLINE");
            if (!sysctlbyname("kern.bootargs", args, &size, nullptr, 0)) {
                // meizu_encode=1: the frontend runs the runtime half of encoder calls and commits on an encoding thread of its own
                // (the render server, backboardd, only). Off without it, and a boot without the argument is the fallback.
                const struct {const char *argument, *variable;} numbers[] = {{"meizu_flow=", "NATIVE_METAL_FLOW"}, {"meizu_encode=", "NATIVE_METAL_ENCODE"}, {"meizu_inline=", "NATIVE_METAL_INLINE"}};
                for (const auto &number : numbers) {
                    if (const char *at = strstr(args, number.argument)) {
                        char value[8] = {};
                        strlcpy(value, at + strlen(number.argument), sizeof value);
                        for (char *c = value; *c; ++c) if (*c < 0x30 || *c > 0x39) {*c = 0; break;}
                        if (value[0]) setenv(number.variable, value, 1);
                    }
                }
            }
        }
        CFPreferencesSetAppValue(CFSTR("CAEnableFramebufferCompression"), kCFBooleanFalse, kCFPreferencesCurrentApplication);
        CFPreferencesSetAppValue(CFSTR("CAEnableIOSurfaceCompression"), kCFBooleanFalse, kCFPreferencesCurrentApplication);
        char candidates[5][512] = {};
        if (!confstr(_CS_DARWIN_USER_CACHE_DIR, candidates[0], sizeof candidates[0] - 16)) candidates[0][0] = 0;
        if (!confstr(_CS_DARWIN_USER_TEMP_DIR, candidates[1], sizeof candidates[1] - 16)) candidates[1][0] = 0;
        strlcpy(candidates[2], "/tmp/", sizeof candidates[2]);
        strlcpy(candidates[3], "/private/var/tmp/", sizeof candidates[3]);
        // The user temp directory of the mobile user is under /var/mobile/tmp, which launchd's boot task dirs_cleaner empties at every boot,
        // so with a persistent Data store the pipelines were still compiled again each boot (V row hit0). Try the user's Library/Caches first
        // (marker 0x6814); the earlier candidates keep their markers.
        if (const passwd *user = getpwuid(getuid()); user && user->pw_dir && user->pw_dir[0]) {
            snprintf(candidates[4], sizeof candidates[4] - 16, "%s/Library/Caches/com.apple.backboardd", user->pw_dir);
            mkdir(candidates[4], 0700);
            strlcat(candidates[4], "/", sizeof candidates[4]);
        }
        static const unsigned order[] = {4, 0, 1, 2, 3};
        for (unsigned i : order) {
            if (device) break;
            if (!candidates[i][0]) continue;
            strlcat(candidates[i], "m2v", sizeof candidates[i]);
            mkdir(candidates[i], 0700);
            if (access(candidates[i], W_OK) != 0) continue;
            // The image's pipeline pack (an earlier boot's export), into this directory before the runtime reads it. Marker 0x6Cnn: files written
            // (saturated at 0xfe), 0x6Cff the pack was refused.
            if (char pack[1024]; requestedPath("NativeAdrenoMetal.m2vpack", pack, sizeof pack)) {
                const int imported = cacheexport::importPack(pack, candidates[i]);
                if (imported) gpu->mark(0x6C00 | (imported < 0 ? 0xff : imported > 0xfe ? 0xfe : imported));
            }
            @try {
                device = native_bridge_metal_open(turnip, candidates[i], registryID, nullptr);
                if(!device)fprintf(stderr,"MEIZU METAL: backend open failed: %s\n",nmb_last_error());
            } @catch (NSException *exception) {
                device = nil;
                fprintf(stderr,"MEIZU METAL: exception: %s %s\n",exception.name.UTF8String,exception.reason.UTF8String);
            }
            if (device) {gpu->mark(0x6810 + i); gCacheDirectory = candidates[i];}   // which directory served
        }
        if (!device) {
            gpu->mark(0x68f2);
            char problem[512]={};
            native_bridge_metal_first_problem(problem,sizeof problem);
            backboardFailure(*gpu,problem[0]?problem:nmb_last_error());
            char text[64];
            snprintf(text, sizeof text, "PUB no device: %.40s", nmb_last_error());
            streamText(*gpu, text);
            return nil;
        }
        gClientPort=port;
        native_bridge_metal_problem_hook=[](const char *problem){clientFailure(gClientPort,"problem",problem);};
        char firstProblem[200]={};
        if(native_bridge_metal_first_problem(firstProblem,sizeof firstProblem)&&firstProblem[0])clientFailure(port,"problem",firstProblem);
        gpu->mark(0x6802);
        // The status line (GPU8) every ten seconds, and the display hand-off client on its own thread: both only read or serve, neither is the discovery's.
        pthread_t monitor;
        pthread_attr_t attributes;
        pthread_attr_init(&attributes);
        pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
        pthread_attr_setstacksize(&attributes, 1u << 20);
        pthread_create(&monitor, &attributes, [](void *arg) -> void * {
            Gpu *g = static_cast<Gpu *>(arg);
            for (;;) {
                sleep(10);
                char status[64], text[64];
                static unsigned phase;
                // status (counters, then the last two refusals' texts), formats; the stream carries 63 characters per line, so a long status goes
                // out in 57-character pieces on consecutive lines (the UFS log keeps every line).
                char full[420];
                native_bridge_metal_status(full, sizeof full);
                const size_t length = strlen(full);
                const unsigned pieces = (unsigned)((length + 56) / 57);
                const unsigned step = phase++ % (1 + (pieces ? (pieces > 7 ? 7 : pieces) : 1));
                if (step == 0) {
                    native_bridge_metal_formats(status, sizeof status);
                    snprintf(text, sizeof text, "PUB %.58s", status);
                } else {
                    snprintf(text, sizeof text, "ST%u %.57s", step - 1, full + (size_t)(step - 1) * 57);
                }
                streamText(*g, text);
                reportDisplayState(*g);
                g->mark(0x6A00 | gDiagBits);   // the diagnostics page lists the last few markers only
            }
            return nullptr;
        }, gpu);
        pthread_t telemetry;
        pthread_create(&telemetry, &attributes, [](void *arg) -> void * {
            Gpu *g = static_cast<Gpu *>(arg);
            sleep(5);
            // The bridge's telemetry table, resent whole every four seconds as markers (two characters each): 0xC000|row starts a row of the
            // kernel's table, 0x8000|(a<<7)|b appends two characters. Rows are at most 90 characters; 48 rows.
            for (;;) {
                static char table[6144];
                native_bridge_metal_telemetry(table, sizeof table);
                unsigned row = 0;
                for (char *line = table; *line && row < 44;) {
                    char *end = strchr(line, '\n');
                    if (end) *end = 0;
                    g->mark(0xC000u | row);
                    const size_t length = strlen(line) < 90 ? strlen(line) : 90;
                    for (size_t i = 0; i < length; i += 2) {
                        const unsigned a = (unsigned char)line[i] & 0x7f, b = i + 1 < length ? (unsigned char)line[i + 1] & 0x7f : 0;
                        g->mark(0x8000u | (a << 7) | b);
                    }
                    ++row;
                    if (!end) break;
                    line = end + 1;
                }
                sleep(6);
            }
            return nullptr;
        }, gpu);
        // fb-gpu=1 (kern.bootargs): the display driver offers its frames and this thread has the GPU copy them into the scanout (GpuScanoutClient.h).
        {
            char bootArgs[1100]={};size_t bootSize=sizeof bootArgs-1;
            if(!sysctlbyname("kern.bootargs",bootArgs,&bootSize,nullptr,0) && strstr(bootArgs,"fb-gpu=1")){
                struct ServeJob {Gpu *gpu;id device;};
                ServeJob *job=new ServeJob{gpu,device};
                pthread_t serve;
                pthread_create(&serve,&attributes,[](void *arg)->void *{
                    ServeJob *j=static_cast<ServeJob*>(arg);
                    sleep(6);   // after the compositor's first frames
                    bridgephase::serveScanout(*j->gpu,j->device);
                    return nullptr;
                },job);
            }
        }
        // the reference port retains its qualified CPU scanout. Its NativeGOP handoff is not implemented.
        char exportPath[1024];
        if(requestedPath("NativeAdrenoMetal.cacheexport",exportPath,sizeof exportPath)){
        pthread_t exporter;
        pthread_create(&exporter, &attributes, [](void *arg) -> void * {
            cacheexport::run(*static_cast<Gpu *>(arg), gCacheDirectory);
            return nullptr;
        }, gpu);
        }
        // Every Metal library of the OS through the runtime, 90 s after the render server opened the device (PrimeShaders.h); the boots that froze
        // or crashed before three minutes never primed anything. Progress is kept in the Data cache directory, so later boots resume.
        // The translator recurses deeply on large functions: give it the stack of a main thread.
        pthread_attr_setstacksize(&attributes, 8u << 20);
        pthread_t primer;
        char primePath[1024];
        if(requestedPath("NativeAdrenoMetal.primelist",primePath,sizeof primePath) || !prime::embeddedLines().empty()){
        pthread_create(&primer, &attributes, [](void *) -> void * {
            char list[1024];
            prime::run((id<MTLDevice>)device, gCacheDirectory, 90,
                       requestedPath("NativeAdrenoMetal.primelist", list, sizeof list) ? std::string(list) : std::string());
            return nullptr;
        }, nullptr);
        }
        pthread_attr_destroy(&attributes);
        gpu->mark(0x6803);
        return device;
    }
}
}  // namespace publish

@implementation NativeAdrenoMetalDevice
- (id)initWithAcceleratorPort:(unsigned)port {
    self = [super init];
    if (!self || !port) return nil;
    meizuMetalInstallResources();
    // A750/iOS 16 uses the official frontend only. The upstream default self-test
    // is an A740 raw-PM4 replay and is not a valid A750 discovery operation.
    // The existing clients file explicitly selects consumers, including backboardd.
    // A failed Turnip/backend open returns nil and leaves software rendering available.
    meizu21_turnip::configure();
    if(!publish::listedClient())return nil;
    publish::gClientPort=port;
    exceptiondiag::gReport=publish::retainException;
    exceptiondiag::start();
    if(!strcmp(getprogname(),"backboardd")){
        CFPreferencesSetAppValue(CFSTR("CAEnableDeepFramebuffer"),kCFBooleanFalse,kCFPreferencesCurrentApplication);
        CFPreferencesSetAppValue(CFSTR("CAEnableFramebufferCompression"),kCFBooleanFalse,kCFPreferencesCurrentApplication);
        return publish::deviceForPort(port);
    }
    return publish::clientDevice(port);
}
@end

// meizu_triple=1 (backboardd only, default off): QuartzCore renders a frame ahead (CA_FORCE_TRIPLE_BUFFERED_LATENCY, upstream f8fbee7 finds the
// option by its name because its index differs between QuartzCore builds). Whether iOS 16's QuartzCore honours it on this display path is
// not known: the log line says whether the option was found, and the FPS rows say whether anything changed.
__attribute__((constructor)) static void meizuTripleBuffer() {
    if (strcmp(getprogname(), "backboardd")) return;
    char args[1100] = {};
    size_t size = sizeof args - 1;
    if (sysctlbyname("kern.bootargs", args, &size, nullptr, 0) || !strstr(args, "meizu_triple=1")) return;
    auto setOption = reinterpret_cast<void (*)(unsigned, bool)>(dlsym(RTLD_DEFAULT, "CASetDebugOption"));
    auto optionName = reinterpret_cast<const char *(*)(unsigned)>(dlsym(RTLD_DEFAULT, "CAGetDebugOptionEnvVariableName"));
    unsigned index = ~0u;
    for (unsigned i = 0; optionName && i < 1024; ++i) {
        const char *name = optionName(i);
        if (!name) break;
        if (!strcmp(name, "CA_FORCE_TRIPLE_BUFFERED_LATENCY")) {index = i; break;}
    }
    const bool set = setOption && index != ~0u;
    if (set) setOption(index, true);
    NSLog(@"NativeAdrenoMetal: CA_FORCE_TRIPLE_BUFFERED_LATENCY %s (option %u)", set ? "set" : "not found", index);
}

// meizu_ca_tile=1 / meizu_ca_dirty=1 (backboardd only, default off): QuartzCore debug options CA_DISABLE_TILE_SHADERS (compositing without Metal tile
// shaders) and CA_DISABLE_DIRTY_REGIONS (every frame repainted whole). Found by name through the debug option table, as for meizu_triple. Used to find
// out whether the corrupt strips on the desktop come from tile shaders or from partial repaints; the log line says whether the option was found.
__attribute__((constructor)) static void meizuCaOptions() {
    if (strcmp(getprogname(), "backboardd")) return;
    char args[1100] = {};
    size_t size = sizeof args - 1;
    if (sysctlbyname("kern.bootargs", args, &size, nullptr, 0)) return;
    // D420: the display driver puts only one full-screen layer on the GPU or zero-copy path; a swap with a detached layer (Photos,
    // Maps) was copied by the CPU into the buffer on screen. No detaching unless the boot argument meizu_ca_detach=1 asks for it.
    const struct {const char *argument, *option;} wanted[] = {{"meizu_ca_tile=1", "CA_DISABLE_TILE_SHADERS"}, {"meizu_ca_dirty=1", "CA_DISABLE_DIRTY_REGIONS"},
        {nullptr, "CA_DISABLE_DETACHED"}};
    auto setOption = reinterpret_cast<void (*)(unsigned, bool)>(dlsym(RTLD_DEFAULT, "CASetDebugOption"));
    auto optionName = reinterpret_cast<const char *(*)(unsigned)>(dlsym(RTLD_DEFAULT, "CAGetDebugOptionEnvVariableName"));
    for (auto &w : wanted) {
        if (w.argument ? !strstr(args, w.argument) : strstr(args, "meizu_ca_detach=1") != nullptr) continue;
        setenv(w.option, "1", 1);
        unsigned index = ~0u;
        for (unsigned i = 0; optionName && i < 1024; ++i) {
            const char *name = optionName(i);
            if (!name) break;
            if (!strcmp(name, w.option)) {index = i; break;}
        }
        const bool set = setOption && index != ~0u;
        if (set) setOption(index, true);
        NSLog(@"NativeAdrenoMetal: %s %s (option %u)", w.option, set ? "set" : "not found", index);
        {char line[120];snprintf(line,sizeof line,"D420 CA option %s %s (option %u)",w.option,set?"set":"not found",index);
         sysctlbyname("kern.meizu_ui_log",nullptr,nullptr,line,strlen(line));}
    }
}
