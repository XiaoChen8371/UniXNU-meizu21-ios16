#import <Foundation/Foundation.h>
#import <objc/message.h>
#import <CommonCrypto/CommonDigest.h>
#import <CoreFoundation/CoreFoundation.h>
#include <arpa/inet.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <ifaddrs.h>
#include <libkern/OSByteOrder.h>
#include <mach-o/fat.h>
#include <mach-o/loader.h>
#include <net/if.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <unistd.h>
#include <zlib.h>

#define COMPAT_PREFS_PATH "/private/var/mobile/Library/Preferences/com.meizu.compat.plist"
#define APPS_PREFS_PATH   "/private/var/mobile/Library/Preferences/com.meizu.installed-apps.plist"
#define SOURCES_PREFS_PATH "/private/var/mobile/Library/Preferences/com.meizu.sources.plist"
#define BUNDLE_BASE_DIR   "/private/var/mobile/MeizuApps"
#define DATA_BASE_DIR     "/private/var/mobile/MeizuAppData"
#define WEBCLIP_DIR       "/private/var/mobile/Library/WebClips/MeizuInstaller.webclip"
#define UPLOAD_TMP_IPA    "/private/var/tmp/meizu-upload.ipa"
#define EXTRACT_TMP_DIR   "/private/var/tmp/meizu-extract"
#define HTTP_PORT         8088

@interface NSObject (MeizuLSWorkspace)
+ (id)defaultWorkspace;
+ (id)applicationProxyForIdentifier:(NSString *)identifier;
- (BOOL)registerApplicationDictionary:(NSDictionary *)dict;
- (BOOL)unregisterApplication:(NSURL *)url;
- (BOOL)openApplicationWithBundleID:(NSString *)bundleID;
@end

static id gWorkspace = nil;
#define REG_TYPE_PREFS_PATH "/private/var/mobile/Library/Preferences/com.meizu.registration.plist"
static NSString *gRegType = nil;
static NSString *installerRegType(void) {
    if (gRegType) return gRegType;
    NSDictionary *d = [NSDictionary dictionaryWithContentsOfFile:@REG_TYPE_PREFS_PATH];
    id t = [d isKindOfClass:[NSDictionary class]] ? d[@"RegistrationType"] : nil;
    if ([t isKindOfClass:[NSString class]] && ([t isEqualToString:@"User"] || [t isEqualToString:@"System"])) {
        gRegType = [t copy];
    } else {
        gRegType = @"System";
    }
    return gRegType;
}
static void installerSetRegType(NSString *t) {
    if (![t isEqualToString:@"User"] && ![t isEqualToString:@"System"]) return;
    gRegType = [t copy];
    NSDictionary *d = @{@"RegistrationType": gRegType};
    [d writeToFile:@REG_TYPE_PREFS_PATH atomically:YES];
    chmod(REG_TYPE_PREFS_PATH, 0644);
    chown(REG_TYPE_PREFS_PATH, 501, 501);
}

#define HW_PREFS_PATH "/private/var/mobile/Library/Preferences/com.meizu.hw.plist"
static void klog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

static NSString *hwSysctlRead(const char *name) {
    char buf[512];
    size_t len = sizeof(buf) - 1;
    memset(buf, 0, sizeof(buf));
    if (sysctlbyname(name, buf, &len, NULL, 0) != 0) return @"";
    buf[len < sizeof(buf) ? len : sizeof(buf) - 1] = 0;
    return [NSString stringWithUTF8String:buf] ?: @"";
}

static NSString *hwSysctlCmd(const char *name, NSString *cmd) {
    char out[512];
    size_t outLen = sizeof(out) - 1;
    memset(out, 0, sizeof(out));
    const char *cs = cmd.UTF8String ?: "";
    if (sysctlbyname(name, out, &outLen, (void *)cs, strlen(cs)) != 0) {
        return hwSysctlRead(name);
    }
    out[outLen < sizeof(out) ? outLen : sizeof(out) - 1] = 0;
    return [NSString stringWithUTF8String:out] ?: @"";
}

static NSDictionary *hwParseKV(NSString *raw) {
    NSMutableDictionary *d = [NSMutableDictionary dictionary];
    for (NSString *tok in [raw componentsSeparatedByString:@" "]) {
        NSRange eq = [tok rangeOfString:@"="];
        if (eq.location != NSNotFound && eq.location > 0) {
            NSString *k = [tok substringToIndex:eq.location];
            NSString *v = [tok substringFromIndex:eq.location + 1];
            d[k] = v;
        }
    }
    return d;
}

static NSMutableDictionary *loadHwPrefs(void) {
    NSDictionary *d = [NSDictionary dictionaryWithContentsOfFile:@HW_PREFS_PATH];
    return [d isKindOfClass:[NSDictionary class]] ? [d mutableCopy] : [NSMutableDictionary dictionary];
}

static void saveHwPrefs(NSDictionary *d) {
    [d writeToFile:@HW_PREFS_PATH atomically:YES];
    chmod(HW_PREFS_PATH, 0644);
    chown(HW_PREFS_PATH, 501, 501);
}

static volatile int gCoverSyncEnabled = 1;
static void applySavedHwPrefs(void) {
    NSDictionary *p = loadHwPrefs();
    NSDictionary *r = [p[@"ring"] isKindOfClass:[NSDictionary class]] ? p[@"ring"] : nil;
    if (r) {
        if ([r[@"color"] isKindOfClass:[NSString class]]) hwSysctlCmd("kern.meizu_ring", [NSString stringWithFormat:@"color %@", r[@"color"]]);
        if ([r[@"bright"] isKindOfClass:[NSNumber class]]) hwSysctlCmd("kern.meizu_ring", [NSString stringWithFormat:@"bright %d", [r[@"bright"] intValue]]);
        if ([r[@"speed"] isKindOfClass:[NSNumber class]]) hwSysctlCmd("kern.meizu_ring", [NSString stringWithFormat:@"speed %d", [r[@"speed"] intValue]]);
        if ([r[@"audio"] isKindOfClass:[NSNumber class]]) hwSysctlCmd("kern.meizu_ring", [NSString stringWithFormat:@"audio %d", [r[@"audio"] intValue]]);
        if ([r[@"coverSync"] isKindOfClass:[NSNumber class]]) gCoverSyncEnabled = [r[@"coverSync"] intValue] ? 1 : 0;
        if ([r[@"charge"] isKindOfClass:[NSNumber class]]) hwSysctlCmd("kern.meizu_ring", [NSString stringWithFormat:@"charge %d", [r[@"charge"] intValue]]);
        if ([r[@"chargealways"] isKindOfClass:[NSNumber class]]) hwSysctlCmd("kern.meizu_ring", [NSString stringWithFormat:@"chargealways %d", [r[@"chargealways"] intValue]]);
        if ([r[@"mbackflash"] isKindOfClass:[NSNumber class]]) hwSysctlCmd("kern.meizu_ring", [NSString stringWithFormat:@"mbackflash %d", [r[@"mbackflash"] intValue]]);
        if ([r[@"mode"] isKindOfClass:[NSString class]]) hwSysctlCmd("kern.meizu_ring", [NSString stringWithFormat:@"mode %@", r[@"mode"]]);
    }
    NSDictionary *m = [p[@"mback"] isKindOfClass:[NSDictionary class]] ? p[@"mback"] : nil;
    if (m) {
        if ([m[@"en"] isKindOfClass:[NSNumber class]]) hwSysctlCmd("kern.meizu_mback", [NSString stringWithFormat:@"en %d", [m[@"en"] intValue]]);
        if ([m[@"mode"] isKindOfClass:[NSString class]]) hwSysctlCmd("kern.meizu_mback", [NSString stringWithFormat:@"mode %@", m[@"mode"]]);
        if ([m[@"gate"] isKindOfClass:[NSNumber class]]) hwSysctlCmd("kern.meizu_mback", [NSString stringWithFormat:@"gate %d", [m[@"gate"] intValue]]);
        if ([m[@"hap"] isKindOfClass:[NSNumber class]]) hwSysctlCmd("kern.meizu_mback", [NSString stringWithFormat:@"hap %d", [m[@"hap"] intValue]]);
        if ([m[@"swDownTh"] isKindOfClass:[NSNumber class]] && [m[@"swUpTh"] isKindOfClass:[NSNumber class]]) {
            hwSysctlCmd("kern.meizu_mback", [NSString stringWithFormat:@"th %d %d", [m[@"swDownTh"] intValue], [m[@"swUpTh"] intValue]]);
        }
        if ([m[@"hwDownTh"] isKindOfClass:[NSNumber class]] && [m[@"hwUpTh"] isKindOfClass:[NSNumber class]]) {
            hwSysctlCmd("kern.meizu_mback", [NSString stringWithFormat:@"hwth %d %d", [m[@"hwDownTh"] intValue], [m[@"hwUpTh"] intValue]]);
        }
    }
    klog("MEIZU INSTALLER: hw prefs restored (ring=%s | mback=%s)",
         hwSysctlRead("kern.meizu_ring").UTF8String, hwSysctlRead("kern.meizu_mback").UTF8String);
}

/* ---------- Stage 12t: Wi-Fi Auto-Save & Boot Auto-Reconnect ---------- */
#define WIFI_PREFS_PATH "/private/var/root/Library/Preferences/com.meizu.wifi.plist"
#define PURPLEBUDDY_PATH "/private/var/mobile/Library/Preferences/com.apple.purplebuddy.plist"

static pthread_mutex_t gWifiLock = PTHREAD_MUTEX_INITIALIZER;
static volatile int gWifiUserPaused = 0;
static NSString *currentLanIP(void);

static NSString *wifiSysctlRead(void) {
    char buf[1024];
    size_t len = sizeof(buf) - 1;
    memset(buf, 0, sizeof(buf));
    if (sysctlbyname("kern.meizu_wifi", buf, &len, NULL, 0) != 0) return @"";
    buf[len < sizeof(buf) ? len : sizeof(buf) - 1] = 0;
    return [NSString stringWithUTF8String:buf] ?: @"";
}

static NSString *wifiSysctlCmd(NSString *cmd) {
    char out[1024];
    size_t outLen = sizeof(out) - 1;
    memset(out, 0, sizeof(out));
    const char *cs = cmd.UTF8String ?: "";
    if (sysctlbyname("kern.meizu_wifi", out, &outLen, (void *)cs, strlen(cs)) != 0) {
        return @"";
    }
    out[outLen < sizeof(out) ? outLen : sizeof(out) - 1] = 0;
    return [NSString stringWithUTF8String:out] ?: @"";
}

static NSString *wifiHexEncodeData(NSData *data) {
    if (!data || data.length == 0) return @"-";
    const uint8_t *b = (const uint8_t *)data.bytes;
    NSMutableString *s = [NSMutableString stringWithCapacity:data.length * 2];
    for (NSUInteger i = 0; i < data.length; i++) [s appendFormat:@"%02x", b[i]];
    return s;
}

static NSString *wifiHexEncodeString(NSString *str) {
    if (!str || str.length == 0) return @"-";
    return wifiHexEncodeData([str dataUsingEncoding:NSUTF8StringEncoding]);
}

static NSString *wifiHexDecodeString(NSString *hex) {
    if (!hex || hex.length == 0 || [hex isEqualToString:@"-"] || (hex.length & 1)) return @"";
    const char *cs = hex.UTF8String;
    if (!cs) return @"";
    NSUInteger n = strlen(cs) / 2;
    NSMutableData *d = [NSMutableData dataWithLength:n];
    uint8_t *out = (uint8_t *)d.mutableBytes;
    for (NSUInteger i = 0; i < n; i++) {
        unsigned int v = 0;
        if (sscanf(cs + i * 2, "%2x", &v) != 1) return @"";
        out[i] = (uint8_t)v;
    }
    NSString *s = [[NSString alloc] initWithData:d encoding:NSUTF8StringEncoding];
    return s ?: @"";
}

static void ensurePurpleBuddySetupDone(void) {
    NSDictionary *cur = [NSDictionary dictionaryWithContentsOfFile:@PURPLEBUDDY_PATH];
    NSMutableDictionary *m = [cur isKindOfClass:[NSDictionary class]] ? [cur mutableCopy] : [NSMutableDictionary dictionary];
    BOOL changed = NO;
    if (![m[@"SetupDone"] boolValue]) { m[@"SetupDone"] = @YES; changed = YES; }
    if (![m[@"SetupFinishedAllSteps"] boolValue]) { m[@"SetupFinishedAllSteps"] = @YES; changed = YES; }
    if (![m[@"ForceNoBuddy"] boolValue]) { m[@"ForceNoBuddy"] = @YES; changed = YES; }
    if (!m[@"SetupVersion"]) { m[@"SetupVersion"] = @(11); changed = YES; }
    if (changed) {
        NSData *data = [NSPropertyListSerialization dataWithPropertyList:m format:NSPropertyListBinaryFormat_v1_0 options:0 error:nil];
        if (data && [data writeToFile:@PURPLEBUDDY_PATH atomically:YES]) {
            chmod(PURPLEBUDDY_PATH, 0644);
            chown(PURPLEBUDDY_PATH, 501, 501);
            sync();
            klog("MEIZU WIFI: updated purplebuddy.plist (SetupFinishedAllSteps=YES)");
        }
    }
}

static NSMutableDictionary *loadWifiPrefsLocked(void) {
    NSDictionary *d = [NSDictionary dictionaryWithContentsOfFile:@WIFI_PREFS_PATH];
    NSMutableDictionary *m = [d isKindOfClass:[NSDictionary class]] ? [d mutableCopy] : [NSMutableDictionary dictionary];
    if (!m[@"autoJoin"]) m[@"autoJoin"] = @YES;
    if (![m[@"networks"] isKindOfClass:[NSArray class]]) m[@"networks"] = [NSMutableArray array];
    else m[@"networks"] = [m[@"networks"] mutableCopy];
    return m;
}

static BOOL saveWifiPrefsLocked(NSDictionary *d) {
    mkdir("/private/var/root", 0700);
    mkdir("/private/var/root/Library", 0700);
    mkdir("/private/var/root/Library/Preferences", 0700);
    NSData *data = [NSPropertyListSerialization dataWithPropertyList:d format:NSPropertyListBinaryFormat_v1_0 options:0 error:nil];
    if (!data) return NO;
    NSString *tmp = @WIFI_PREFS_PATH ".tmp";
    if (![data writeToFile:tmp atomically:NO]) return NO;
    chmod(tmp.fileSystemRepresentation, 0600);
    chown(tmp.fileSystemRepresentation, 0, 0);
    if (rename(tmp.fileSystemRepresentation, WIFI_PREFS_PATH) != 0) {
        unlink(tmp.fileSystemRepresentation);
        return NO;
    }
    sync();
    return YES;
}

static void upsertSavedWifiLocked(NSString *ssidHex, NSString *passHex) {
    if (!ssidHex || ssidHex.length == 0 || [ssidHex isEqualToString:@"-"]) return;
    if (!passHex || passHex.length == 0) passHex = @"-";
    NSString *ssid = wifiHexDecodeString(ssidHex);
    if (ssid.length == 0) return;
    NSMutableDictionary *prefs = loadWifiPrefsLocked();
    NSMutableArray *nets = prefs[@"networks"];
    BOOL autoJoin = YES;
    for (NSInteger i = (NSInteger)nets.count - 1; i >= 0; i--) {
        NSDictionary *e = nets[i];
        if ([e isKindOfClass:[NSDictionary class]] && [e[@"ssidHex"] isEqualToString:ssidHex]) {
            if (e[@"autoJoin"] != nil) autoJoin = [e[@"autoJoin"] boolValue];
            [nets removeObjectAtIndex:(NSUInteger)i];
        }
    }
    NSDictionary *entry = @{
        @"ssid": ssid,
        @"ssidHex": ssidHex,
        @"passHex": passHex,
        @"hasPass": @(![passHex isEqualToString:@"-"]),
        @"autoJoin": @(autoJoin),
        @"lastUsed": @((long long)time(NULL))
    };
    [nets insertObject:entry atIndex:0];
    while (nets.count > 20) [nets removeLastObject];
    prefs[@"networks"] = nets;
    if (saveWifiPrefsLocked(prefs)) {
        klog("MEIZU WIFI: saved network \"%s\" (secured=%d, total=%lu)",
             ssid.UTF8String, ![passHex isEqualToString:@"-"] ? 1 : 0, (unsigned long)nets.count);
    }
}

static NSArray *parseWifiScan(void) {
    NSString *raw = wifiSysctlCmd(@"scan");
    NSMutableArray *out = [NSMutableArray array];
    NSRange lr = [raw rangeOfString:@"list="];
    if (lr.location == NSNotFound) return out;
    NSString *list = [raw substringFromIndex:lr.location + lr.length];
    if (list.length == 0) return out;
    for (NSString *item in [list componentsSeparatedByString:@","]) {
        NSArray *parts = [item componentsSeparatedByString:@":"];
        if (parts.count < 3) continue;
        NSString *shex = parts[0];
        NSString *ssid = wifiHexDecodeString(shex);
        if (ssid.length == 0) continue;
        [out addObject:@{
            @"ssid": ssid,
            @"ssidHex": shex,
            @"rssi": @([parts[1] intValue]),
            @"freq": @([parts[2] intValue])
        }];
    }
    [out sortUsingComparator:^NSComparisonResult(NSDictionary *a, NSDictionary *b) {
        int ra = [a[@"rssi"] intValue], rb = [b[@"rssi"] intValue];
        if (ra > rb) return NSOrderedAscending;
        if (ra < rb) return NSOrderedDescending;
        return NSOrderedSame;
    }];
    return out;
}

static NSDictionary *wifiApiPayload(BOOL includeScan) {
    NSDictionary *st = hwParseKV(wifiSysctlRead());
    NSString *curSsid = wifiHexDecodeString(st[@"ssid_hex"] ?: @"-");
    pthread_mutex_lock(&gWifiLock);
    NSMutableDictionary *prefs = loadWifiPrefsLocked();
    BOOL globalAuto = [prefs[@"autoJoin"] boolValue];
    NSMutableArray *safeNets = [NSMutableArray array];
    for (NSDictionary *e in prefs[@"networks"]) {
        if (![e isKindOfClass:[NSDictionary class]]) continue;
        /* NEVER expose passHex to HTTP/browser clients */
        [safeNets addObject:@{
            @"ssid": e[@"ssid"] ?: @"",
            @"hasPass": e[@"hasPass"] ?: @NO,
            @"autoJoin": e[@"autoJoin"] ?: @YES,
            @"lastUsed": e[@"lastUsed"] ?: @(0)
        }];
    }
    pthread_mutex_unlock(&gWifiLock);
    NSMutableDictionary *res = [NSMutableDictionary dictionaryWithDictionary:@{
        @"ok": @YES,
        @"state": @([st[@"state"] intValue]),
        @"ctl": @([st[@"ctl"] intValue]),
        @"bss": @([st[@"bss"] intValue]),
        @"seq": @([st[@"seq"] intValue]),
        @"guard": @([st[@"guard"] intValue]),
        @"power": @([st[@"power"] intValue]),
        @"freq": @([st[@"freq"] intValue]),
        @"rssi": @([st[@"rssi"] intValue]),
        @"ssid": curSsid ?: @"",
        @"ip": currentLanIP() ?: @"127.0.0.1",
        @"autoJoin": @(globalAuto),
        @"paused": @(gWifiUserPaused ? YES : NO),
        @"saved": safeNets
    }];
    if (includeScan) res[@"nearby"] = parseWifiScan();
    return res;
}

static void *wifiAutoSaveThread(void *unused) {
    (void)unused;
    uint32_t lastSavedSeq = 0;
    time_t bssReadyAt = 0;
    time_t lastAttemptAt = 0;
    int bootAttempts = 0;
    int nextNetIdx = 0;
    klog("MEIZU WIFI: auto-save/auto-join supervisor started");
    for (;;) {
        sleep(3);
        @autoreleasepool {
            NSDictionary *st = hwParseKV(wifiSysctlRead());
            int state = [st[@"state"] intValue];
            int ctl = [st[@"ctl"] intValue];
            int bss = [st[@"bss"] intValue];
            int power = [st[@"power"] intValue];
            uint32_t seq = (uint32_t)[st[@"seq"] longLongValue];

            /* 1. Auto-save whenever a real join reaches NW_RES_OK */
            if (seq > lastSavedSeq) {
                NSDictionary *exp = hwParseKV(wifiSysctlCmd(@"export"));
                uint32_t eseq = (uint32_t)[exp[@"seq"] longLongValue];
                NSString *shex = exp[@"ssid_hex"];
                NSString *phex = exp[@"pass_hex"] ?: @"-";
                if (eseq > 0 && shex.length > 0 && ![shex isEqualToString:@"-"]) {
                    pthread_mutex_lock(&gWifiLock);
                    upsertSavedWifiLocked(shex, phex);
                    pthread_mutex_unlock(&gWifiLock);
                    lastSavedSeq = eseq;
                    gWifiUserPaused = 0;
                }
            }

            /* Reset attempt budget once fully connected (NW_STA_UP == 6) */
            if (state >= 6) {
                bootAttempts = 0;
                continue;
            }

            /* 2. Boot auto-reconnect: wait for wpa_supplicant + scan results + 3s grace for native wifid */
            if (!ctl || !power || gWifiUserPaused) continue;
            if (bss > 0 && bssReadyAt == 0) bssReadyAt = time(NULL);
            time_t now = time(NULL);
            if (bssReadyAt == 0 || (now - bssReadyAt) < 3) continue;
            if (state >= 2) continue; /* already authenticating/associating */
            if (bootAttempts >= 6) continue;
            if (lastAttemptAt != 0 && (now - lastAttemptAt) < 15) continue;

            NSDictionary *pick = nil;
            pthread_mutex_lock(&gWifiLock);
            NSMutableDictionary *prefs = loadWifiPrefsLocked();
            BOOL globalAuto = [prefs[@"autoJoin"] boolValue];
            NSArray *nets = [prefs[@"networks"] copy];
            pthread_mutex_unlock(&gWifiLock);
            if (!globalAuto || nets.count == 0) continue;

            /* Prefer a saved network that is currently visible in the live scan */
            NSArray *nearby = parseWifiScan();
            NSMutableSet *visibleHex = [NSMutableSet set];
            for (NSDictionary *nb in nearby) {
                if (nb[@"ssidHex"]) [visibleHex addObject:nb[@"ssidHex"]];
            }
            NSMutableArray *candidates = [NSMutableArray array];
            for (NSDictionary *e in nets) {
                if (![e isKindOfClass:[NSDictionary class]]) continue;
                if (e[@"autoJoin"] != nil && ![e[@"autoJoin"] boolValue]) continue;
                if (e[@"ssidHex"] && [visibleHex containsObject:e[@"ssidHex"]]) {
                    [candidates addObject:e];
                }
            }
            if (candidates.count > 0) {
                pick = candidates[(NSUInteger)(nextNetIdx % (int)candidates.count)];
                nextNetIdx++;
            } else if (bootAttempts == 0) {
                /* Fallback once for hidden SSIDs not listed in beacon scan */
                for (NSDictionary *e in nets) {
                    if ([e isKindOfClass:[NSDictionary class]] && (e[@"autoJoin"] == nil || [e[@"autoJoin"] boolValue])) {
                        pick = e;
                        break;
                    }
                }
            }
            if (!pick) continue;

            NSString *shex = pick[@"ssidHex"] ?: @"-";
            NSString *phex = pick[@"passHex"] ?: @"-";
            NSString *ssid = pick[@"ssid"] ?: @"?";
            NSString *cmd = [NSString stringWithFormat:@"join_hex %@ %@", shex, phex];
            NSString *resp = wifiSysctlCmd(cmd);
            lastAttemptAt = now;
            bootAttempts++;
            klog("MEIZU WIFI: auto-join #%d \"%s\" -> %s", bootAttempts, ssid.UTF8String, resp.UTF8String);
        }
    }
    return NULL;
}

/* ---------- Stage 12x (v24): Now Playing Album Artwork Dominant Color Sync ---------- */
typedef void (*MRGetNowPlayingInfoFn)(dispatch_queue_t queue, void (^completion)(CFDictionaryRef info));
typedef const void *CGImgSrcRef;
typedef const void *CGImgRef;
typedef const void *CGCSRef;
typedef const void *CGCtxRef;
typedef struct { double x, y; } CGPoint64;
typedef struct { double w, h; } CGSize64;
typedef struct { CGPoint64 origin; CGSize64 size; } CGRect64;

static pthread_mutex_t gCoverLock = PTHREAD_MUTEX_INITIALIZER;
static NSString *gCoverHex = @"";
static NSString *gCoverTitle = @"";

static void rgbToHsv255(uint8_t r, uint8_t g, uint8_t b, int *hOut, int *sOut, int *vOut) {
    int mx = r > g ? (r > b ? r : b) : (g > b ? g : b);
    int mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
    int d = mx - mn;
    *vOut = mx;
    *sOut = mx > 0 ? (d * 255) / mx : 0;
    if (d == 0) { *hOut = 0; return; }
    int h = 0;
    if (mx == r) h = (60 * ((int)g - (int)b)) / d;
    else if (mx == g) h = 120 + (60 * ((int)b - (int)r)) / d;
    else h = 240 + (60 * ((int)r - (int)g)) / d;
    if (h < 0) h += 360;
    *hOut = h % 360;
}

static uint32_t hsvToRgb255(int h, int s, int v) {
    h = ((h % 360) + 360) % 360;
    int region = h / 60;
    int rem = ((h - region * 60) * 255) / 60;
    int p = (v * (255 - s)) / 255;
    int q = (v * (255 - ((s * rem) / 255))) / 255;
    int t = (v * (255 - ((s * (255 - rem)) / 255))) / 255;
    int r = 0, g = 0, b = 0;
    switch (region) {
        case 0: r = v; g = t; b = p; break;
        case 1: r = q; g = v; b = p; break;
        case 2: r = p; g = v; b = t; break;
        case 3: r = p; g = q; b = v; break;
        case 4: r = t; g = p; b = v; break;
        default: r = v; g = p; b = q; break;
    }
    return ((uint32_t)(r & 0xff) << 16) | ((uint32_t)(g & 0xff) << 8) | (uint32_t)(b & 0xff);
}

static uint32_t extractDominantColorFromArtwork(NSData *artData) {
    if (!artData || artData.length < 32) return 0;
    static void *hIO = NULL, *hCG = NULL;
    static CGImgSrcRef (*pSrcCreate)(CFDataRef, CFDictionaryRef) = NULL;
    static CGImgRef (*pImgCreate)(CGImgSrcRef, size_t, CFDictionaryRef) = NULL;
    static CGCSRef (*pCSRGB)(void) = NULL;
    static CGCtxRef (*pBmpCreate)(void *, size_t, size_t, size_t, size_t, CGCSRef, uint32_t) = NULL;
    static void (*pDrawImg)(CGCtxRef, CGRect64, CGImgRef) = NULL;
    static void (*pCtxRel)(CGCtxRef) = NULL;
    static void (*pCSRel)(CGCSRef) = NULL;
    static void (*pImgRel)(CGImgRef) = NULL;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        hIO = dlopen("/System/Library/Frameworks/ImageIO.framework/ImageIO", RTLD_LAZY);
        hCG = dlopen("/System/Library/Frameworks/CoreGraphics.framework/CoreGraphics", RTLD_LAZY);
        if (hIO) {
            pSrcCreate = dlsym(hIO, "CGImageSourceCreateWithData");
            pImgCreate = dlsym(hIO, "CGImageSourceCreateImageAtIndex");
        }
        if (hCG) {
            pCSRGB = dlsym(hCG, "CGColorSpaceCreateDeviceRGB");
            pBmpCreate = dlsym(hCG, "CGBitmapContextCreate");
            pDrawImg = dlsym(hCG, "CGContextDrawImage");
            pCtxRel = dlsym(hCG, "CGContextRelease");
            pCSRel = dlsym(hCG, "CGColorSpaceRelease");
            pImgRel = dlsym(hCG, "CGImageRelease");
        }
    });
    if (!pSrcCreate || !pImgCreate || !pCSRGB || !pBmpCreate || !pDrawImg || !pCtxRel || !pCSRel || !pImgRel) {
        return 0;
    }

    CGImgSrcRef src = pSrcCreate((__bridge CFDataRef)artData, NULL);
    if (!src) return 0;
    CGImgRef img = pImgCreate(src, 0, NULL);
    CFRelease(src);
    if (!img) return 0;

    enum { kDim = 24 };
    uint8_t rgba[kDim * kDim * 4];
    memset(rgba, 0, sizeof(rgba));
    CGCSRef cs = pCSRGB();
    CGCtxRef ctx = cs ? pBmpCreate(rgba, kDim, kDim, 8, kDim * 4, cs, 1u /* kCGImageAlphaPremultipliedLast */) : NULL;
    if (ctx) {
        CGRect64 rect = {{0.0, 0.0}, {(double)kDim, (double)kDim}};
        pDrawImg(ctx, rect, img);
        pCtxRel(ctx);
    }
    if (cs) pCSRel(cs);
    pImgRel(img);
    if (!ctx) return 0;

    /* 24-bucket Hue histogram weighted by s^2 * v (favors signature cover accent over gray/black/white) */
    uint64_t bW[24] = {0}, bR[24] = {0}, bG[24] = {0}, bB[24] = {0};
    uint64_t totalColW = 0;
    for (int i = 0; i < kDim * kDim; i++) {
        uint8_t r = rgba[i * 4 + 0], g = rgba[i * 4 + 1], b = rgba[i * 4 + 2], a = rgba[i * 4 + 3];
        if (a < 128) continue;
        /* Un-premultiply if semi-transparent */
        if (a < 250) {
            r = (uint8_t)(((unsigned)r * 255u) / a > 255u ? 255u : ((unsigned)r * 255u) / a);
            g = (uint8_t)(((unsigned)g * 255u) / a > 255u ? 255u : ((unsigned)g * 255u) / a);
            b = (uint8_t)(((unsigned)b * 255u) / a > 255u ? 255u : ((unsigned)b * 255u) / a);
        }
        int h = 0, s = 0, v = 0;
        rgbToHsv255(r, g, b, &h, &s, &v);
        if (v < 36 || s < 38) continue;
        uint64_t w = (uint64_t)s * (uint64_t)s * (uint64_t)v;
        int bkt = (h / 15) % 24;
        bW[bkt] += w;
        bR[bkt] += (uint64_t)r * w;
        bG[bkt] += (uint64_t)g * w;
        bB[bkt] += (uint64_t)b * w;
        totalColW += w;
    }

    if (totalColW == 0) {
        /* Monochrome / B&W album cover -> calibrated pure white */
        return 0xffffffu;
    }

    int best = 0;
    uint64_t bestScore = 0;
    for (int i = 0; i < 24; i++) {
        int prev = (i + 23) % 24, next = (i + 1) % 24;
        uint64_t sc = bW[i] + (bW[prev] / 2) + (bW[next] / 2);
        if (sc > bestScore) { bestScore = sc; best = i; }
    }
    int prev = (best + 23) % 24, next = (best + 1) % 24;
    uint64_t wSum = bW[best] + (bW[prev] / 2) + (bW[next] / 2);
    uint64_t rSum = bR[best] + (bR[prev] / 2) + (bR[next] / 2);
    uint64_t gSum = bG[best] + (bG[prev] / 2) + (bG[next] / 2);
    uint64_t bSum = bB[best] + (bB[prev] / 2) + (bB[next] / 2);
    if (wSum == 0) return 0xffffffu;

    uint8_t ar = (uint8_t)(rSum / wSum);
    uint8_t ag = (uint8_t)(gSum / wSum);
    uint8_t ab = (uint8_t)(bSum / wSum);
    int h = 0, s = 0, v = 0;
    rgbToHsv255(ar, ag, ab, &h, &s, &v);
    /* Boost vividness for RGB LED ring while keeping exact cover hue */
    if (s < 215) s = 215;
    v = 255;
    return hsvToRgb255(h, s, v);
}

static uint64_t quickArtFingerprint(NSData *d) {
    if (!d || d.length == 0) return 0;
    const uint8_t *b = (const uint8_t *)d.bytes;
    NSUInteger n = d.length;
    uint64_t h = 1469598103934665603ULL ^ (uint64_t)n;
    NSUInteger step = n > 128 ? n / 64 : 1;
    for (NSUInteger i = 0; i < n; i += step) {
        h ^= b[i];
        h *= 1099511628211ULL;
    }
    h ^= b[n - 1];
    return h ? h : 1ULL;
}

static void *coverColorSyncThread(void *unused) {
    (void)unused;
    sleep(6);
    void *mr = dlopen("/System/Library/PrivateFrameworks/MediaRemote.framework/MediaRemote", RTLD_LAZY);
    MRGetNowPlayingInfoFn pGetNP = mr ? (MRGetNowPlayingInfoFn)dlsym(mr, "MRMediaRemoteGetNowPlayingInfo") : NULL;
    if (!pGetNP) {
        klog("MEIZU RING: MediaRemote unavailable (mr=%p), cover sync disabled", mr);
        return NULL;
    }
    klog("MEIZU RING: MediaRemote cover color sync started");
    dispatch_queue_t q = dispatch_queue_create("meizu.ring.cover", DISPATCH_QUEUE_SERIAL);
    uint64_t lastArtFp = 0;
    int lastEnabled = -1;
    int noArtTicks = 0;

    for (;;) {
        usleep(1200000); /* 1.2s poll: fast track-change response, ~0% CPU */
        @autoreleasepool {
            int en = gCoverSyncEnabled;
            if (!en) {
                if (lastEnabled != 0) {
                    hwSysctlCmd("kern.meizu_ring", @"musiccolor off");
                    pthread_mutex_lock(&gCoverLock);
                    gCoverHex = @"";
                    pthread_mutex_unlock(&gCoverLock);
                    lastArtFp = 0;
                    lastEnabled = 0;
                }
                continue;
            }
            lastEnabled = 1;

            __block NSDictionary *npInfo = nil;
            dispatch_semaphore_t sem = dispatch_semaphore_create(0);
            pGetNP(q, ^(CFDictionaryRef info) {
                if (info) npInfo = [(__bridge NSDictionary *)info copy];
                dispatch_semaphore_signal(sem);
            });
            if (dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, (int64_t)(1500LL * NSEC_PER_MSEC))) != 0) {
                continue;
            }
            if (![npInfo isKindOfClass:[NSDictionary class]]) {
                if (++noArtTicks == 4 && lastArtFp != 0) {
                    hwSysctlCmd("kern.meizu_ring", @"musiccolor off");
                    lastArtFp = 0;
                }
                continue;
            }
            NSData *art = npInfo[@"kMRMediaRemoteNowPlayingInfoArtworkData"];
            NSString *title = [npInfo[@"kMRMediaRemoteNowPlayingInfoTitle"] isKindOfClass:[NSString class]]
                ? npInfo[@"kMRMediaRemoteNowPlayingInfoTitle"] : @"";
            if (![art isKindOfClass:[NSData class]] || art.length < 32) {
                if (++noArtTicks == 4 && lastArtFp != 0) {
                    hwSysctlCmd("kern.meizu_ring", @"musiccolor off");
                    pthread_mutex_lock(&gCoverLock);
                    gCoverHex = @"";
                    gCoverTitle = title ?: @"";
                    pthread_mutex_unlock(&gCoverLock);
                    lastArtFp = 0;
                }
                continue;
            }
            noArtTicks = 0;
            uint64_t fp = quickArtFingerprint(art);
            if (fp == lastArtFp) continue;

            uint32_t col = extractDominantColorFromArtwork(art);
            if (col == 0) continue;
            lastArtFp = fp;
            NSString *hex = [NSString stringWithFormat:@"%06x", col & 0xffffffu];
            hwSysctlCmd("kern.meizu_ring", [NSString stringWithFormat:@"musiccolor %@", hex]);
            pthread_mutex_lock(&gCoverLock);
            gCoverHex = hex;
            gCoverTitle = title ?: @"";
            pthread_mutex_unlock(&gCoverLock);
            klog("MEIZU RING: cover sync \"%s\" -> #%s (%lu bytes)",
                 (title.length ? title.UTF8String : "?"), hex.UTF8String, (unsigned long)art.length);
        }
    }
    return NULL;
}

/* ---------- Stage 12y (v25): PC <-> Phone File Transfer & Wallpaper Quick-Upload ---------- */
static NSString *gCachedTransferDir = nil;

static NSString *transferBaseDir(void) {
    if (gCachedTransferDir) {
        mkdir(gCachedTransferDir.fileSystemRepresentation, 0755);
        chown(gCachedTransferDir.fileSystemRepresentation, 501, 501);
        return gCachedTransferDir;
    }
    NSFileManager *fm = [NSFileManager defaultManager];
    NSString *agRoot = @"/private/var/mobile/Containers/Shared/AppGroup";
    NSString *fpStorage = nil;
    NSArray *groups = [fm contentsOfDirectoryAtPath:agRoot error:nil];
    for (NSString *g in groups) {
        NSString *cand = [[agRoot stringByAppendingPathComponent:g] stringByAppendingPathComponent:@"File Provider Storage"];
        BOOL isDir = NO;
        if ([fm fileExistsAtPath:cand isDirectory:&isDir] && isDir) {
            fpStorage = cand;
            break;
        }
    }
    NSString *dir = fpStorage
        ? [fpStorage stringByAppendingPathComponent:@"MeizuTransfer"]
        : @"/private/var/mobile/Media/Downloads/MeizuTransfer";
    [fm createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:nil error:nil];
    chmod(dir.fileSystemRepresentation, 0755);
    chown(dir.fileSystemRepresentation, 501, 501);
    gCachedTransferDir = [dir copy];
    return gCachedTransferDir;
}

static NSString *sanitizeTransferName(NSString *raw) {
    if (![raw isKindOfClass:[NSString class]] || raw.length == 0) return @"";
    NSString *s = [raw lastPathComponent];
    s = [s stringByReplacingOccurrencesOfString:@"/" withString:@"_"];
    s = [s stringByReplacingOccurrencesOfString:@"\\" withString:@"_"];
    s = [s stringByReplacingOccurrencesOfString:@"\0" withString:@""];
    s = [s stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
    if (s.length == 0 || [s isEqualToString:@"."] || [s isEqualToString:@".."] || [s hasPrefix:@"."]) return @"";
    if (s.length > 180) s = [s substringToIndex:180];
    return s;
}

static BOOL isImageExtension(NSString *name) {
    NSString *ext = [[name pathExtension] lowercaseString];
    return [@[@"jpg", @"jpeg", @"png", @"heic", @"heif", @"webp", @"gif", @"bmp"] containsObject:ext];
}

static const char *mimeTypeForName(NSString *name) {
    NSString *ext = [[name pathExtension] lowercaseString];
    if ([ext isEqualToString:@"jpg"] || [ext isEqualToString:@"jpeg"]) return "image/jpeg";
    if ([ext isEqualToString:@"png"]) return "image/png";
    if ([ext isEqualToString:@"gif"]) return "image/gif";
    if ([ext isEqualToString:@"webp"]) return "image/webp";
    if ([ext isEqualToString:@"heic"] || [ext isEqualToString:@"heif"]) return "image/heic";
    if ([ext isEqualToString:@"bmp"]) return "image/bmp";
    if ([ext isEqualToString:@"mp4"] || [ext isEqualToString:@"m4v"]) return "video/mp4";
    if ([ext isEqualToString:@"mov"]) return "video/quicktime";
    if ([ext isEqualToString:@"mp3"]) return "audio/mpeg";
    if ([ext isEqualToString:@"m4a"]) return "audio/mp4";
    if ([ext isEqualToString:@"pdf"]) return "application/pdf";
    if ([ext isEqualToString:@"txt"] || [ext isEqualToString:@"log"] || [ext isEqualToString:@"md"]) return "text/plain; charset=utf-8";
    if ([ext isEqualToString:@"json"]) return "application/json; charset=utf-8";
    return "application/octet-stream";
}

static NSString *formatBytesText(long long sz) {
    if (sz < 1024) return [NSString stringWithFormat:@"%lld B", sz];
    if (sz < 1024 * 1024) return [NSString stringWithFormat:@"%.1f KB", (double)sz / 1024.0];
    return [NSString stringWithFormat:@"%.2f MB", (double)sz / (1024.0 * 1024.0)];
}

static NSDictionary *listTransferFilesPayload(void) {
    NSString *dir = transferBaseDir();
    NSFileManager *fm = [NSFileManager defaultManager];
    NSArray *names = [fm contentsOfDirectoryAtPath:dir error:nil] ?: @[];
    NSMutableArray *items = [NSMutableArray array];
    for (NSString *name in names) {
        if ([name hasPrefix:@"."]) continue;
        NSString *full = [dir stringByAppendingPathComponent:name];
        struct stat st;
        if (lstat(full.fileSystemRepresentation, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        [items addObject:@{
            @"name": name,
            @"size": @((long long)st.st_size),
            @"sizeText": formatBytesText((long long)st.st_size),
            @"mtime": @((long long)st.st_mtimespec.tv_sec),
            @"isImage": @(isImageExtension(name))
        }];
    }
    [items sortUsingComparator:^NSComparisonResult(NSDictionary *a, NSDictionary *b) {
        long long ma = [a[@"mtime"] longLongValue], mb = [b[@"mtime"] longLongValue];
        if (ma > mb) return NSOrderedAscending;
        if (ma < mb) return NSOrderedDescending;
        return [a[@"name"] compare:b[@"name"]];
    }];
    BOOL inFilesApp = [dir containsString:@"File Provider Storage"];
    return @{
        @"ok": @YES,
        @"dir": dir,
        @"inFilesApp": @(inFilesApp),
        @"files": items
    };
}

static void streamFileResponse(int cfd, NSString *fullPath, NSString *name, BOOL asAttachment) {
    struct stat st;
    if (lstat(fullPath.fileSystemRepresentation, &st) != 0 || !S_ISREG(st.st_mode)) {
        const char *nf = "HTTP/1.1 404 Not Found\r\nContent-Type: text/plain\r\nContent-Length: 9\r\nConnection: close\r\n\r\nNot Found";
        send(cfd, nf, strlen(nf), 0);
        return;
    }
    FILE *fp = fopen(fullPath.fileSystemRepresentation, "rb");
    if (!fp) {
        const char *er = "HTTP/1.1 500 Internal Server Error\r\nContent-Type: text/plain\r\nContent-Length: 5\r\nConnection: close\r\n\r\nError";
        send(cfd, er, strlen(er), 0);
        return;
    }
    const char *mime = mimeTypeForName(name);
    NSString *hdr;
    if (asAttachment) {
        NSString *safeAscii = [name stringByReplacingOccurrencesOfString:@"\"" withString:@"_"];
        hdr = [NSString stringWithFormat:
            @"HTTP/1.1 200 OK\r\nContent-Type: %s\r\nContent-Length: %lld\r\nContent-Disposition: attachment; filename=\"%@\"\r\nCache-Control: no-cache\r\nConnection: close\r\n\r\n",
            mime, (long long)st.st_size, safeAscii];
    } else {
        hdr = [NSString stringWithFormat:
            @"HTTP/1.1 200 OK\r\nContent-Type: %s\r\nContent-Length: %lld\r\nCache-Control: max-age=300\r\nConnection: close\r\n\r\n",
            mime, (long long)st.st_size];
    }
    NSData *hd = [hdr dataUsingEncoding:NSUTF8StringEncoding];
    send(cfd, hd.bytes, hd.length, 0);
    uint8_t buf[32768];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), fp)) > 0) {
        size_t off = 0;
        while (off < n) {
            ssize_t w = send(cfd, buf + off, n - off, 0);
            if (w <= 0) { fclose(fp); return; }
            off += (size_t)w;
        }
    }
    fclose(fp);
}

static NSString *diagQueryOsLog(NSString *query, NSInteger maxLines) {
    if (maxLines <= 0 || maxLines > 1500) maxLines = 400;
    dlopen("/System/Library/Frameworks/OSLog.framework/OSLog", RTLD_LAZY);
    Class storeClass = NSClassFromString(@"OSLogStore");
    if (!storeClass) return @"# OSLogStore class unavailable\n";
    NSError *err = nil;
    id store = ((id (*)(id, SEL, NSInteger, NSError **))objc_msgSend)(
        storeClass, sel_registerName("storeWithScope:error:"), 0 /* OSLogStoreSystem */, &err);
    if (!store) {
        return [NSString stringWithFormat:@"# OSLogStore failed: %@\n", err ?: @"nil"];
    }
    id pos = ((id (*)(id, SEL, NSTimeInterval))objc_msgSend)(
        store, sel_registerName("positionWithTimeIntervalSinceLatestBoot:"), 0.0);
    id entries = ((id (*)(id, SEL, NSUInteger, id, id, NSError **))objc_msgSend)(
        store, sel_registerName("entriesEnumeratorWithOptions:position:predicate:error:"), 0, pos, nil, &err);
    if (!entries) {
        return [NSString stringWithFormat:@"# entries failed: %@\n", err ?: @"nil"];
    }
    NSMutableArray<NSString *> *terms = [NSMutableArray array];
    if (query.length > 0) {
        for (NSString *t in [query componentsSeparatedByString:@","]) {
            NSString *tr = [[t stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceCharacterSet]] lowercaseString];
            if (tr.length > 0) [terms addObject:tr];
        }
    }
    NSMutableArray<NSString *> *ring = [NSMutableArray arrayWithCapacity:(NSUInteger)maxLines + 8];
    NSDate *startDate = nil;
    NSUInteger scanned = 0, matched = 0;
    for (id entry in entries) {
        @autoreleasepool {
            if (++scanned > 400000) break;
            NSDate *d = [entry valueForKey:@"date"];
            if (!startDate) startDate = d;
            NSString *proc = [entry respondsToSelector:@selector(process)] ? ([entry valueForKey:@"process"] ?: @"?") : @"?";
            NSString *sub = [entry respondsToSelector:@selector(subsystem)] ? ([entry valueForKey:@"subsystem"] ?: @"") : @"";
            NSString *cat = [entry respondsToSelector:@selector(category)] ? ([entry valueForKey:@"category"] ?: @"") : @"";
            NSString *msg = [entry valueForKey:@"composedMessage"] ?: @"";
            NSString *lowMsg = [msg lowercaseString];
            /* Privacy guard: never return lines mentioning passwords/secrets */
            if ([lowMsg containsString:@"passw"] || [lowMsg containsString:@"psk"] ||
                [lowMsg containsString:@"pmk"] || [lowMsg containsString:@"secret"]) {
                continue;
            }
            if (terms.count > 0) {
                NSString *lowProc = [proc lowercaseString];
                NSString *lowSub = [sub lowercaseString];
                NSString *lowCat = [cat lowercaseString];
                BOOL hit = NO;
                for (NSString *t in terms) {
                    if ([lowProc containsString:t] || [lowSub containsString:t] ||
                        [lowCat containsString:t] || [lowMsg containsString:t]) {
                        hit = YES;
                        break;
                    }
                }
                if (!hit) continue;
            }
            matched++;
            int pid = [entry respondsToSelector:@selector(processIdentifier)] ? [[entry valueForKey:@"processIdentifier"] intValue] : 0;
            NSInteger lvl = [entry respondsToSelector:@selector(level)] ? [[entry valueForKey:@"level"] integerValue] : 0;
            double at = (d && startDate) ? [d timeIntervalSinceDate:startDate] : 0.0;
            NSString *line = [NSString stringWithFormat:@"%8.3f %5d %@ %@:%@ L%ld %@\n",
                              at, pid, proc, sub, cat, (long)lvl, msg];
            if ((NSInteger)ring.count >= maxLines) [ring removeObjectAtIndex:0];
            [ring addObject:line];
        }
    }
    NSMutableString *out = [NSMutableString stringWithFormat:@"# scanned=%lu matched=%lu returned=%lu\n",
                            (unsigned long)scanned, (unsigned long)matched, (unsigned long)ring.count];
    for (NSString *l in ring) [out appendString:l];
    return out;
}

static NSDictionary *saveImageFileToPhotos(NSString *fullPath) {
    struct stat st;
    if (!fullPath.length || lstat(fullPath.fileSystemRepresentation, &st) != 0 || !S_ISREG(st.st_mode)) {
        return @{@"ok": @NO, @"error": @"图片文件不存在"};
    }
    void *hPh = dlopen("/System/Library/Frameworks/Photos.framework/Photos", RTLD_LAZY);
    Class phLibCls = NSClassFromString(@"PHPhotoLibrary");
    Class phReqCls = NSClassFromString(@"PHAssetChangeRequest");
    if (!phLibCls || !phReqCls) {
        return @{
            @"ok": @NO,
            @"error": [NSString stringWithFormat:@"Photos.framework 加载失败 (dl=%p lib=%p req=%p)", hPh, phLibCls, phReqCls]
        };
    }

    SEL authSel = NSSelectorFromString(@"authorizationStatusForAccessLevel:");
    NSInteger authStatus = -1;
    if ([phLibCls respondsToSelector:authSel]) {
        authStatus = ((NSInteger (*)(id, SEL, NSInteger))objc_msgSend)(phLibCls, authSel, 2 /* ReadWrite */);
    }
    SEL authOldSel = NSSelectorFromString(@"authorizationStatus");
    NSInteger authOld = -1;
    if ([phLibCls respondsToSelector:authOldSel]) {
        authOld = ((NSInteger (*)(id, SEL))objc_msgSend)(phLibCls, authOldSel);
    }

    SEL sharedSel = NSSelectorFromString(@"sharedPhotoLibrary");
    id lib = [phLibCls respondsToSelector:sharedSel]
        ? ((id (*)(id, SEL))objc_msgSend)(phLibCls, sharedSel) : nil;
    if (!lib) {
        return @{@"ok": @NO, @"error": @"sharedPhotoLibrary 返回 nil", @"auth": @(authStatus), @"authOld": @(authOld)};
    }

    /* Check systemPhotoLibraryURL for sanity */
    NSString *libUrlStr = @"";
    SEL urlSel = NSSelectorFromString(@"photoLibraryURL");
    if ([lib respondsToSelector:urlSel]) {
        NSURL *lu = ((id (*)(id, SEL))objc_msgSend)(lib, urlSel);
        if ([lu isKindOfClass:[NSURL class]]) libUrlStr = lu.path ?: @"";
    }

    NSURL *fileURL = [NSURL fileURLWithPath:fullPath];
    __block NSString *localId = @"";
    SEL createSel = NSSelectorFromString(@"creationRequestForAssetFromImageAtFileURL:");
    SEL phHolderSel = NSSelectorFromString(@"placeholderForCreatedAsset");
    SEL idSel = NSSelectorFromString(@"localIdentifier");

    void (^changesBlock)(void) = ^{
        if (![phReqCls respondsToSelector:createSel]) return;
        id req = ((id (*)(id, SEL, id))objc_msgSend)(phReqCls, createSel, fileURL);
        if (req && [req respondsToSelector:phHolderSel]) {
            id ph = ((id (*)(id, SEL))objc_msgSend)(req, phHolderSel);
            if (ph && [ph respondsToSelector:idSel]) {
                NSString *lid = ((id (*)(id, SEL))objc_msgSend)(ph, idSel);
                if ([lid isKindOfClass:[NSString class]]) localId = lid;
            }
        }
    };

    NSError *err = nil;
    BOOL ok = NO;
    SEL syncSel = NSSelectorFromString(@"performChangesAndWait:error:");
    if ([lib respondsToSelector:syncSel]) {
        ok = ((BOOL (*)(id, SEL, void (^)(void), NSError * __autoreleasing *))objc_msgSend)(lib, syncSel, changesBlock, &err);
    } else {
        return @{@"ok": @NO, @"error": @"PHPhotoLibrary 缺少 performChangesAndWait:error:"};
    }

    if (ok) {
        sync();
        klog("MEIZU PHOTOS: saved \"%s\" -> id=%s (auth=%ld old=%ld lib=%s)",
             fullPath.lastPathComponent.UTF8String, localId.UTF8String,
             (long)authStatus, (long)authOld, libUrlStr.UTF8String);
        return @{
            @"ok": @YES,
            @"localIdentifier": localId,
            @"auth": @(authStatus),
            @"authOld": @(authOld),
            @"lib": libUrlStr
        };
    } else {
        NSString *dom = err.domain ?: @"unknown";
        NSInteger code = err.code;
        NSString *desc = err.localizedDescription ?: @"(no description)";
        NSString *ui = err.userInfo ? err.userInfo.description : @"";
        klog("MEIZU PHOTOS: FAIL \"%s\" domain=%s code=%ld desc=%s (auth=%ld old=%ld lib=%s)",
             fullPath.lastPathComponent.UTF8String, dom.UTF8String, (long)code,
             desc.UTF8String, (long)authStatus, (long)authOld, libUrlStr.UTF8String);
        return @{
            @"ok": @NO,
            @"error": [NSString stringWithFormat:@"%@ (%ld): %@", dom, (long)code, desc],
            @"domain": dom,
            @"code": @(code),
            @"userInfo": ui,
            @"auth": @(authStatus),
            @"authOld": @(authOld),
            @"lib": libUrlStr
        };
    }
}
static pthread_mutex_t gOpLock = PTHREAD_MUTEX_INITIALIZER;

static void klog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void klog(const char *fmt, ...) {
    char buf[240];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    fprintf(stderr, "%s\n", buf);
    sysctlbyname("kern.meizu_ui_log", NULL, NULL, buf, strlen(buf) + 1);
}

static void chownMobileRecursive(NSString *path, mode_t fileMode, mode_t dirMode) {
    NSFileManager *fm = [NSFileManager defaultManager];
    NSDirectoryEnumerator *en = [fm enumeratorAtPath:path];
    chmod(path.fileSystemRepresentation, dirMode);
    chown(path.fileSystemRepresentation, 501, 501);
    NSString *rel = nil;
    while ((rel = [en nextObject])) {
        NSString *full = [path stringByAppendingPathComponent:rel];
        struct stat st;
        if (lstat(full.fileSystemRepresentation, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            chmod(full.fileSystemRepresentation, dirMode);
            chown(full.fileSystemRepresentation, 501, 501);
        } else if (S_ISREG(st.st_mode)) {
            if (!(st.st_mode & 0111)) chmod(full.fileSystemRepresentation, fileMode);
            chown(full.fileSystemRepresentation, 501, 501);
        }
    }
}

static NSString *currentLanIP(void) {
    struct ifaddrs *ifap = NULL;
    NSString *best = @"127.0.0.1";
    if (getifaddrs(&ifap) == 0) {
        for (struct ifaddrs *ifa = ifap; ifa; ifa = ifa->ifa_next) {
            if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET) continue;
            if (!(ifa->ifa_flags & IFF_UP) || (ifa->ifa_flags & IFF_LOOPBACK)) continue;
            char addr[INET_ADDRSTRLEN] = {0};
            inet_ntop(AF_INET, &((struct sockaddr_in *)ifa->ifa_addr)->sin_addr, addr, sizeof(addr));
            NSString *ifn = [NSString stringWithUTF8String:ifa->ifa_name];
            if ([ifn isEqualToString:@"en0"]) {
                best = [NSString stringWithUTF8String:addr];
                break;
            }
            best = [NSString stringWithUTF8String:addr];
        }
        freeifaddrs(ifap);
    }
    return best;
}

/* ---------- Settings & Dynamic Island (MobileGestalt) ---------- */

static NSMutableDictionary *loadCompatPrefs(void) {
    NSDictionary *d = [NSDictionary dictionaryWithContentsOfFile:@COMPAT_PREFS_PATH];
    NSMutableDictionary *m = d ? [d mutableCopy] : [NSMutableDictionary dictionary];
    if (!m[@"VolumeHudYRatio"]) m[@"VolumeHudYRatio"] = @(0.39);
    if (!m[@"DynamicIslandSubtype"]) m[@"DynamicIslandSubtype"] = @(2556);
    if (!m[@"DynamicIslandYOffsetV2"]) m[@"DynamicIslandYOffsetV2"] = @(-5.0);
    return m;
}

static BOOL saveCompatPrefs(NSDictionary *prefs) {
    NSData *data = [NSPropertyListSerialization dataWithPropertyList:prefs format:NSPropertyListBinaryFormat_v1_0 options:0 error:nil];
    if (!data) return NO;
    NSString *tmp = @COMPAT_PREFS_PATH ".tmp";
    if (![data writeToFile:tmp atomically:NO]) return NO;
    chmod(tmp.fileSystemRepresentation, 0644);
    chown(tmp.fileSystemRepresentation, 501, 501);
    if (rename(tmp.fileSystemRepresentation, COMPAT_PREFS_PATH) != 0) {
        unlink(tmp.fileSystemRepresentation);
        return NO;
    }
    return YES;
}

static int patchMobileGestaltAt(NSString *path, long wantSubtype) {
    NSData *raw = [NSData dataWithContentsOfFile:path];
    if (!raw || raw.length == 0) return -1;
    NSPropertyListFormat fmt = NSPropertyListBinaryFormat_v1_0;
    id pl = [NSPropertyListSerialization propertyListWithData:raw options:NSPropertyListMutableContainersAndLeaves format:&fmt error:nil];
    if (![pl isKindOfClass:[NSMutableDictionary class]]) return -2;
    NSMutableDictionary *root = (NSMutableDictionary *)pl;
    NSMutableDictionary *cacheExtra = root[@"CacheExtra"];
    if (![cacheExtra isKindOfClass:[NSMutableDictionary class]]) {
        cacheExtra = cacheExtra ? [cacheExtra mutableCopy] : [NSMutableDictionary dictionary];
        root[@"CacheExtra"] = cacheExtra;
    }
    NSMutableDictionary *oPeik = cacheExtra[@"oPeik/9e8lQWMszEjbPzng"];
    if (![oPeik isKindOfClass:[NSMutableDictionary class]]) {
        oPeik = oPeik ? [oPeik mutableCopy] : [NSMutableDictionary dictionary];
        cacheExtra[@"oPeik/9e8lQWMszEjbPzng"] = oPeik;
    }
    long target = wantSubtype > 0 ? wantSubtype : 2436;
    long wantHome = 2;
    NSNumber *cur = oPeik[@"ArtworkDeviceSubType"];
    NSNumber *curHome = cacheExtra[@"JwLB44/jEB8aFDpXQ16Tuw"];
    if (cur && cur.longValue == target && curHome && curHome.longValue == wantHome) return 0;
    oPeik[@"ArtworkDeviceSubType"] = @(target);
    cacheExtra[@"JwLB44/jEB8aFDpXQ16Tuw"] = @(wantHome);
    NSData *outData = [NSPropertyListSerialization dataWithPropertyList:root format:fmt options:0 error:nil];
    if (!outData) return -3;
    NSString *tmp = [path stringByAppendingString:@".tmp"];
    if (![outData writeToFile:tmp atomically:NO]) return -4;
    chmod(tmp.fileSystemRepresentation, 0644);
    if (rename(tmp.fileSystemRepresentation, path.fileSystemRepresentation) != 0) {
        unlink(tmp.fileSystemRepresentation);
        return -5;
    }
    klog("MEIZU INSTALLER: MobileGestalt %s -> ArtworkDeviceSubType=%ld", path.UTF8String, target);
    return 1;
}

static void applyDynamicIslandSetting(long subtype) {
    NSString *fixed = @"/private/var/containers/Shared/SystemGroup/systemgroup.com.apple.mobilegestaltcache/Library/Caches/com.apple.MobileGestalt.plist";
    patchMobileGestaltAt(fixed, subtype);
    NSString *sg = @"/private/var/containers/Shared/SystemGroup";
    for (NSString *sub in [[NSFileManager defaultManager] contentsOfDirectoryAtPath:sg error:nil]) {
        NSString *p = [[sg stringByAppendingPathComponent:sub] stringByAppendingPathComponent:@"Library/Caches/com.apple.MobileGestalt.plist"];
        if (![p isEqualToString:fixed]) patchMobileGestaltAt(p, subtype);
    }
}

static BOOL respringSpringBoard(void) {
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_ALL, 0};
    size_t len = 0;
    if (sysctl(mib, 3, NULL, &len, NULL, 0) != 0 || len == 0) return NO;
    struct kinfo_proc *kp = (struct kinfo_proc *)malloc(len * 2);
    if (!kp) return NO;
    len *= 2;
    BOOL found = NO;
    if (sysctl(mib, 3, kp, &len, NULL, 0) == 0) {
        unsigned n = (unsigned)(len / sizeof(*kp));
        for (unsigned i = 0; i < n; i++) {
            if (strcmp(kp[i].kp_proc.p_comm, "SpringBoard") == 0) {
                kill(kp[i].kp_proc.p_pid, SIGTERM);
                found = YES;
            }
        }
    }
    free(kp);
    return found;
}

/* ---------- Pure-C ZIP Reader (Store + Deflate) ---------- */

static uint16_t rd16le(const uint8_t *p) { return (uint16_t)p[0] | ((uint16_t)p[1] << 8); }
static uint32_t rd32le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static BOOL isSafeZipPath(NSString *rel) {
    if (rel.length == 0 || [rel hasPrefix:@"/"]) return NO;
    for (NSString *comp in [rel pathComponents]) {
        if ([comp isEqualToString:@".."] || [comp isEqualToString:@"/"]) return NO;
    }
    return YES;
}

static BOOL extractZipArchive(NSString *zipPath, NSString *destDir, NSString **errOut) {
    FILE *fp = fopen(zipPath.fileSystemRepresentation, "rb");
    if (!fp) { if (errOut) *errOut = @"无法打开上传的 IPA 文件"; return NO; }
    fseeko(fp, 0, SEEK_END);
    off_t fsize = ftello(fp);
    if (fsize < 22) { fclose(fp); if (errOut) *errOut = @"IPA 文件过小或损坏"; return NO; }

    size_t tailMax = (size_t)(fsize < 65558 ? fsize : 65558);
    off_t tailOff = fsize - (off_t)tailMax;
    uint8_t *tail = (uint8_t *)malloc(tailMax);
    if (!tail) { fclose(fp); if (errOut) *errOut = @"内存不足"; return NO; }
    fseeko(fp, tailOff, SEEK_SET);
    if (fread(tail, 1, tailMax, fp) != tailMax) { free(tail); fclose(fp); if (errOut) *errOut = @"读取 ZIP 尾失败"; return NO; }

    off_t eocdPos = -1;
    for (ssize_t i = (ssize_t)tailMax - 22; i >= 0; i--) {
        if (rd32le(tail + i) == 0x06054b50u) {
            uint16_t clen = rd16le(tail + i + 20);
            if ((size_t)i + 22 + clen == tailMax) {
                eocdPos = tailOff + i;
                break;
            }
        }
    }
    if (eocdPos < 0) { free(tail); fclose(fp); if (errOut) *errOut = @"不是有效的 ZIP/IPA 格式"; return NO; }
    const uint8_t *eocd = tail + (eocdPos - tailOff);
    uint16_t totalEntries = rd16le(eocd + 10);
    uint32_t cdSize = rd32le(eocd + 12);
    uint32_t cdOffset = rd32le(eocd + 16);
    free(tail);

    if (cdSize == 0 || (off_t)cdOffset + (off_t)cdSize > fsize) {
        fclose(fp); if (errOut) *errOut = @"ZIP 中央目录异常"; return NO;
    }
    uint8_t *cd = (uint8_t *)malloc(cdSize);
    if (!cd) { fclose(fp); if (errOut) *errOut = @"内存不足"; return NO; }
    fseeko(fp, (off_t)cdOffset, SEEK_SET);
    if (fread(cd, 1, cdSize, fp) != cdSize) { free(cd); fclose(fp); if (errOut) *errOut = @"读取 ZIP 目录失败"; return NO; }

    NSFileManager *fm = [NSFileManager defaultManager];
    uint32_t pos = 0;
    BOOL ok = YES;
    uint8_t *inBuf = (uint8_t *)malloc(65536);
    uint8_t *outBuf = (uint8_t *)malloc(65536);
    if (!inBuf || !outBuf) { free(inBuf); free(outBuf); free(cd); fclose(fp); if (errOut) *errOut = @"缓冲分配失败"; return NO; }

    for (uint16_t idx = 0; idx < totalEntries && pos + 46 <= cdSize; idx++) {
        const uint8_t *hdr = cd + pos;
        if (rd32le(hdr) != 0x02014b50u) { ok = NO; if (errOut) *errOut = @"ZIP 目录签名无效"; break; }
        uint16_t method = rd16le(hdr + 10);
        uint32_t compSz = rd32le(hdr + 20);
        uint32_t uncompSz = rd32le(hdr + 24);
        uint16_t nlen = rd16le(hdr + 28);
        uint16_t elen = rd16le(hdr + 30);
        uint16_t cmlen = rd16le(hdr + 32);
        uint32_t extAttr = rd32le(hdr + 38);
        uint32_t localOff = rd32le(hdr + 42);
        if (pos + 46 + nlen + elen + cmlen > cdSize) { ok = NO; if (errOut) *errOut = @"ZIP 目录项越界"; break; }

        NSString *rel = [[NSString alloc] initWithBytes:hdr + 46 length:nlen encoding:NSUTF8StringEncoding];
        if (!rel) rel = [[NSString alloc] initWithBytes:hdr + 46 length:nlen encoding:NSISOLatin1StringEncoding];
        pos += 46 + nlen + elen + cmlen;
        if (!rel || !isSafeZipPath(rel)) continue;
        if (![rel hasPrefix:@"Payload/"]) continue;

        NSString *fullPath = [destDir stringByAppendingPathComponent:rel];
        mode_t uMode = (mode_t)((extAttr >> 16) & 0xffff);
        if ([rel hasSuffix:@"/"] || S_ISDIR(uMode)) {
            [fm createDirectoryAtPath:fullPath withIntermediateDirectories:YES attributes:nil error:nil];
            continue;
        }
        if (S_ISLNK(uMode)) continue;

        [fm createDirectoryAtPath:[fullPath stringByDeletingLastPathComponent] withIntermediateDirectories:YES attributes:nil error:nil];

        uint8_t lfh[30];
        fseeko(fp, (off_t)localOff, SEEK_SET);
        if (fread(lfh, 1, 30, fp) != 30 || rd32le(lfh) != 0x04034b50u) {
            ok = NO; if (errOut) *errOut = @"ZIP 本地头损坏"; break;
        }
        uint16_t lnlen = rd16le(lfh + 26);
        uint16_t lelen = rd16le(lfh + 28);
        fseeko(fp, (off_t)localOff + 30 + lnlen + lelen, SEEK_SET);

        FILE *outF = fopen(fullPath.fileSystemRepresentation, "wb");
        if (!outF) { ok = NO; if (errOut) *errOut = @"写入解压文件失败"; break; }

        if (method == 0) {
            uint32_t rem = compSz;
            while (rem > 0) {
                size_t chunk = rem > 65536 ? 65536 : rem;
                if (fread(inBuf, 1, chunk, fp) != chunk || fwrite(inBuf, 1, chunk, outF) != chunk) {
                    ok = NO; if (errOut) *errOut = @"读取未压缩数据失败"; break;
                }
                rem -= (uint32_t)chunk;
            }
        } else if (method == 8) {
            z_stream zs;
            memset(&zs, 0, sizeof(zs));
            if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) {
                ok = NO; if (errOut) *errOut = @"zlib 解压初始化失败";
            } else {
                uint32_t rem = compSz;
                int zrc = Z_OK;
                do {
                    if (zs.avail_in == 0 && rem > 0) {
                        size_t chunk = rem > 65536 ? 65536 : rem;
                        if (fread(inBuf, 1, chunk, fp) != chunk) { ok = NO; break; }
                        rem -= (uint32_t)chunk;
                        zs.next_in = inBuf;
                        zs.avail_in = (uInt)chunk;
                    }
                    zs.next_out = outBuf;
                    zs.avail_out = 65536;
                    zrc = inflate(&zs, Z_NO_FLUSH);
                    size_t have = 65536 - zs.avail_out;
                    if (have > 0 && fwrite(outBuf, 1, have, outF) != have) { ok = NO; break; }
                    if (zrc != Z_OK && zrc != Z_STREAM_END) { ok = NO; break; }
                } while (zrc != Z_STREAM_END && (rem > 0 || zs.avail_in > 0));
                inflateEnd(&zs);
                if (!ok && errOut && !*errOut) *errOut = @"ZIP Deflate 流损坏";
            }
        } else {
            ok = NO; if (errOut) *errOut = [NSString stringWithFormat:@"不支持的压缩算法 %u", method];
        }
        fclose(outF);
        if (!ok) break;
        (void)uncompSz;
        mode_t fmMode = (uMode & 0111) ? 0755 : 0644;
        chmod(fullPath.fileSystemRepresentation, fmMode);
    }

    free(inBuf);
    free(outBuf);
    free(cd);
    fclose(fp);
    return ok;
}

/* ---------- ARM64 Mach-O Fat Stripper & Ad-Hoc Code Signer (XML + DER) ---------- */

static NSData *derWrap(uint8_t tag, NSData *payload) {
    NSUInteger len = payload ? payload.length : 0;
    NSMutableData *out = [NSMutableData dataWithCapacity:len + 6];
    [out appendBytes:&tag length:1];
    if (len < 0x80) {
        uint8_t l = (uint8_t)len;
        [out appendBytes:&l length:1];
    } else {
        uint8_t lbuf[4];
        int nb = 0;
        NSUInteger tmp = len;
        while (tmp > 0 && nb < 4) {
            lbuf[3 - nb] = (uint8_t)(tmp & 0xff);
            tmp >>= 8;
            nb++;
        }
        uint8_t hdr = (uint8_t)(0x80 | nb);
        [out appendBytes:&hdr length:1];
        [out appendBytes:lbuf + (4 - nb) length:(NSUInteger)nb];
    }
    if (len > 0) [out appendData:payload];
    return out;
}

static NSData *derEncodeValue(id obj) {
    if (!obj || obj == [NSNull null]) return nil;
    if (CFGetTypeID((__bridge CFTypeRef)obj) == CFBooleanGetTypeID()) {
        uint8_t b = CFBooleanGetValue((__bridge CFBooleanRef)obj) ? 0xff : 0x00;
        return derWrap(0x01, [NSData dataWithBytes:&b length:1]);
    }
    if ([obj isKindOfClass:[NSNumber class]]) {
        int64_t val = [(NSNumber *)obj longLongValue];
        uint8_t ibuf[8];
        uint64_t uval = (uint64_t)val;
        for (int i = 7; i >= 0; i--) {
            ibuf[i] = (uint8_t)(uval & 0xff);
            uval >>= 8;
        }
        int start = 0;
        while (start < 7) {
            if (ibuf[start] == 0x00 && (ibuf[start + 1] & 0x80) == 0) {
                start++;
            } else if (ibuf[start] == 0xff && (ibuf[start + 1] & 0x80) != 0) {
                start++;
            } else {
                break;
            }
        }
        return derWrap(0x02, [NSData dataWithBytes:ibuf + start length:(NSUInteger)(8 - start)]);
    }
    if ([obj isKindOfClass:[NSString class]]) {
        NSData *utf8 = [(NSString *)obj dataUsingEncoding:NSUTF8StringEncoding];
        return derWrap(0x0c, utf8 ?: [NSData data]);
    }
    if ([obj isKindOfClass:[NSData class]]) {
        return derWrap(0x04, (NSData *)obj);
    }
    if ([obj isKindOfClass:[NSArray class]]) {
        NSMutableData *body = [NSMutableData data];
        for (id item in (NSArray *)obj) {
            NSData *enc = derEncodeValue(item);
            if (enc) [body appendData:enc];
        }
        return derWrap(0x30, body);
    }
    if ([obj isKindOfClass:[NSDictionary class]]) {
        NSDictionary *dict = (NSDictionary *)obj;
        NSArray *sortedKeys = [[dict allKeys] sortedArrayUsingComparator:^NSComparisonResult(id a, id b) {
            const char *sa = [a isKindOfClass:[NSString class]] ? ([(NSString *)a UTF8String] ?: "") : "";
            const char *sb = [b isKindOfClass:[NSString class]] ? ([(NSString *)b UTF8String] ?: "") : "";
            int r = strcmp(sa, sb);
            return r < 0 ? NSOrderedAscending : (r > 0 ? NSOrderedDescending : NSOrderedSame);
        }];
        NSMutableData *body = [NSMutableData data];
        for (id k in sortedKeys) {
            if (![k isKindOfClass:[NSString class]]) continue;
            NSData *ek = derEncodeValue(k);
            NSData *ev = derEncodeValue(dict[k]);
            if (ek && ev) {
                NSMutableData *pair = [NSMutableData dataWithCapacity:ek.length + ev.length];
                [pair appendData:ek];
                [pair appendData:ev];
                [body appendData:derWrap(0x30, pair)];
            }
        }
        return derWrap(0xb0, body);
    }
    return nil;
}

static NSData *derEncodeEntitlementsFromXmlData(NSData *xmlData) {
    if (!xmlData.length) return nil;
    id plist = [NSPropertyListSerialization propertyListWithData:xmlData options:NSPropertyListImmutable format:NULL error:nil];
    if (![plist isKindOfClass:[NSDictionary class]]) return nil;
    NSData *dictDer = derEncodeValue(plist);
    if (!dictDer.length) return nil;
    NSMutableData *inner = [NSMutableData dataWithCapacity:3 + dictDer.length];
    const uint8_t verOne[3] = {0x02, 0x01, 0x01};
    [inner appendBytes:verOne length:3];
    [inner appendData:dictDer];
    return derWrap(0x70, inner);
}

static BOOL verifyExistingCodeSig(const uint8_t *buf, size_t len, uint32_t sigOff, uint32_t sigSz, NSData **entXmlOut, NSData **entDerOut) {
    if (sigOff == 0 || sigSz < 12 || (size_t)sigOff + sigSz > len) return NO;
    const uint8_t *sb = buf + sigOff;
    if (OSReadBigInt32(sb, 0) != 0xfade0cc0u) return NO;
    uint32_t sbLen = OSReadBigInt32(sb, 4);
    uint32_t count = OSReadBigInt32(sb, 8);
    if (sbLen > sigSz || count == 0 || 12 + count * 8 > sbLen) return NO;

    uint32_t cdOff = 0, cdOffFallback = 0;
    uint32_t entOff = 0, entLen = 0;
    uint32_t derOff = 0, derLen = 0;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t tp = OSReadBigInt32(sb, 12 + i * 8);
        uint32_t of = OSReadBigInt32(sb, 16 + i * 8);
        if (of + 8 > sbLen) return NO;
        if (tp == 0 || tp == 0x1000u) {
            if (of + 44 <= sbLen && OSReadBigInt32(sb, of) == 0xfade0c02u) {
                uint8_t hSize = sb[of + 36], hType = sb[of + 37];
                if (hType == 2 && hSize == 32 && cdOff == 0) {
                    cdOff = of;
                } else if (cdOffFallback == 0) {
                    cdOffFallback = of;
                }
            }
        } else if (tp == 5) {
            uint32_t el = OSReadBigInt32(sb, of + 4);
            if (OSReadBigInt32(sb, of) == 0xfade7171u && el >= 8 && of + el <= sbLen) {
                entOff = of; entLen = el;
                if (entXmlOut) *entXmlOut = [NSData dataWithBytes:sb + of + 8 length:el - 8];
            }
        } else if (tp == 7) {
            uint32_t dl = OSReadBigInt32(sb, of + 4);
            if (OSReadBigInt32(sb, of) == 0xfade7172u && dl >= 8 && of + dl <= sbLen) {
                derOff = of; derLen = dl;
                if (entDerOut) *entDerOut = [NSData dataWithBytes:sb + of + 8 length:dl - 8];
            }
        }
    }
    if (!cdOff) cdOff = cdOffFallback;
    if (!cdOff || cdOff + 44 > sbLen) return NO;
    const uint8_t *cd = sb + cdOff;
    if (OSReadBigInt32(cd, 0) != 0xfade0c02u) return NO;
    uint32_t cdLen = OSReadBigInt32(cd, 4);
    if (cdOff + cdLen > sbLen) return NO;
    uint32_t cdVer = OSReadBigInt32(cd, 8);
    uint32_t hashOff = OSReadBigInt32(cd, 16);
    uint32_t nSpec = OSReadBigInt32(cd, 24);
    uint32_t nCode = OSReadBigInt32(cd, 28);
    uint32_t limit = OSReadBigInt32(cd, 32);
    if (cdVer < 0x20400u) return NO;
    uint8_t hSize = cd[36], hType = cd[37], pLog = cd[39];
    if (limit != sigOff || pLog > 16 || hType != 2 || hSize != 32) return NO;
    uint32_t pageSz = 1u << pLog;
    if (nCode != (limit + pageSz - 1) / pageSz) return NO;
    if (hashOff + nCode * 32 > cdLen) return NO;

    if (entOff) {
        if (!derOff || nSpec < 7 || hashOff < 7 * 32) return NO;
        uint8_t eh[32], dh[32];
        CC_SHA256(sb + entOff, entLen, eh);
        if (memcmp(eh, cd + hashOff - 5 * 32, 32) != 0) return NO;
        CC_SHA256(sb + derOff, derLen, dh);
        if (memcmp(dh, cd + hashOff - 7 * 32, 32) != 0) return NO;
    }
    for (uint32_t i = 0; i < nCode; i++) {
        uint32_t off = i * pageSz;
        uint32_t chunk = (limit - off) < pageSz ? (limit - off) : pageSz;
        uint8_t h[32];
        CC_SHA256(buf + off, chunk, h);
        if (memcmp(h, cd + hashOff + i * 32, 32) != 0) return NO;
    }
    return YES;
}

static BOOL ensureAdhocMachO(NSString *path, NSString *identStr, NSString **errOut) {
    int fd = open(path.fileSystemRepresentation, O_RDONLY);
    if (fd < 0) return YES;
    uint8_t head[16] = {0};
    ssize_t hr = read(fd, head, sizeof(head));
    close(fd);
    if (hr < 16) return YES;

    uint32_t magicLE = rd32le(head);
    uint32_t magicBE = OSReadBigInt32(head, 0);
    if (magicBE != 0xcafebabeu && magicLE != 0xfeedfacfu) return YES; /* not FAT or ARM64 Mach-O */

    NSMutableData *mdata = [[NSMutableData alloc] initWithContentsOfFile:path];
    if (!mdata || mdata.length < 32) return NO;

    if (magicBE == 0xcafebabeu) {
        const uint8_t *fb = (const uint8_t *)mdata.bytes;
        uint32_t nfat = OSReadBigInt32(fb, 4);
        if (nfat == 0 || nfat > 16 || 8 + nfat * 20 > mdata.length) return NO;
        uint32_t bestOff = 0, bestSz = 0;
        BOOL picked = NO;
        for (uint32_t i = 0; i < nfat; i++) {
            uint32_t cputype = OSReadBigInt32(fb, 8 + i * 20);
            uint32_t cpusub = OSReadBigInt32(fb, 8 + i * 20 + 4);
            uint32_t offset = OSReadBigInt32(fb, 8 + i * 20 + 8);
            uint32_t size = OSReadBigInt32(fb, 8 + i * 20 + 12);
            if (cputype == 0x0100000cu && (size_t)offset + size <= mdata.length) {
                if ((cpusub & 0xffu) == 0) {
                    bestOff = offset; bestSz = size;
                    picked = YES;
                    break;
                } else if (!picked) {
                    bestOff = offset; bestSz = size;
                    picked = YES;
                }
            }
        }
        if (!picked) return NO;
        NSData *slice = [NSData dataWithBytes:fb + bestOff length:bestSz];
        mdata = [slice mutableCopy];
    }

    uint8_t *buf = (uint8_t *)mdata.mutableBytes;
    size_t len = mdata.length;
    if (len < sizeof(struct mach_header_64) || rd32le(buf) != 0xfeedfacfu) return NO;
    struct mach_header_64 *mh = (struct mach_header_64 *)buf;
    if (mh->cputype != 0x0100000c) return NO;
    if ((mh->cpusubtype & 0xffu) == 2) {
        klog("MEIZU INSTALLER: unsupported arm64e-only binary %s", path.UTF8String);
        if (errOut) *errOut = [NSString stringWithFormat:@"不支持仅含 arm64e 的二进制: %@", path.lastPathComponent];
        return NO;
    }

    uint32_t ncmds = mh->ncmds, sizeofcmds = mh->sizeofcmds;
    if (32 + sizeofcmds > len) return NO;

    uint32_t linkeditCmdOff = 0, sigCmdOff = 0, sigOff = 0, sigSz = 0;
    uint64_t execBase = 0, execLim = 0;
    uint32_t minSectOff = 0xffffffffu;
    uint32_t pos = 32;
    for (uint32_t i = 0; i < ncmds && pos + 8 <= 32 + sizeofcmds; i++) {
        uint32_t cmd = rd32le(buf + pos);
        uint32_t csz = rd32le(buf + pos + 4);
        if (csz < 8 || pos + csz > 32 + sizeofcmds) break;
        if (cmd == LC_SEGMENT_64 && csz >= sizeof(struct segment_command_64)) {
            struct segment_command_64 *seg = (struct segment_command_64 *)(buf + pos);
            if (strncmp(seg->segname, "__TEXT", 16) == 0) {
                execBase = seg->fileoff; execLim = seg->filesize;
            } else if (strncmp(seg->segname, "__LINKEDIT", 16) == 0) {
                linkeditCmdOff = pos;
            }
            struct section_64 *sec = (struct section_64 *)(buf + pos + sizeof(struct segment_command_64));
            for (uint32_t s = 0; s < seg->nsects; s++) {
                if (sec[s].offset > 0 && sec[s].offset < minSectOff) minSectOff = sec[s].offset;
            }
        } else if (cmd == LC_CODE_SIGNATURE && csz >= 16) {
            sigCmdOff = pos;
            sigOff = rd32le(buf + pos + 8);
            sigSz = rd32le(buf + pos + 12);
        } else if ((cmd == 0x2cu || cmd == 0x21u) && csz >= 20) {
            uint32_t cryptid = rd32le(buf + pos + 16);
            if (cryptid != 0) {
                if (errOut) *errOut = @"该 IPA 未砸壳（含 FairPlay 加密），请下载已砸壳版本";
                return NO;
            }
        }
        pos += csz;
    }

    NSData *entXml = nil;
    NSData *entDer = nil;
    if (sigCmdOff && verifyExistingCodeSig(buf, len, sigOff, sigSz, &entXml, &entDer)) {
        if (magicBE == 0xcafebabeu) {
            [mdata writeToFile:path atomically:YES];
        }
        chmod(path.fileSystemRepresentation, 0755);
        return YES;
    }
    if (!linkeditCmdOff) return NO;

    if (entXml.length > 0 && !entDer.length) {
        entDer = derEncodeEntitlementsFromXmlData(entXml);
    }

    uint32_t codeLimit = (sigCmdOff && sigOff > 0 && sigOff <= len) ? sigOff : (uint32_t)len;
    codeLimit = (codeLimit + 15u) & ~15u;
    if (mdata.length < codeLimit) [mdata setLength:codeLimit];
    else if (mdata.length > codeLimit) [mdata setLength:codeLimit];

    if (!sigCmdOff) {
        if (32 + sizeofcmds + 16 > minSectOff) return NO;
        sigCmdOff = 32 + sizeofcmds;
        mh = (struct mach_header_64 *)mdata.mutableBytes;
        mh->ncmds += 1;
        mh->sizeofcmds += 16;
    }

    const char *idC = identStr.UTF8String;
    size_t idLen = strlen(idC) + 1;
    uint32_t pageSz = 4096;
    uint32_t nCodeSlots = (codeLimit + pageSz - 1) / pageSz;
    BOOL hasXml = (entXml.length > 0);
    BOOL hasDer = (entDer.length > 0);
    uint32_t nSpecSlots = hasDer ? 7 : (hasXml ? 5 : 0);
    uint32_t cdFixed = 96; /* CodeDirectory v0x20500 (runtime + preEncryptOffset) */
    uint32_t identOff = cdFixed;
    uint32_t hashOff = (uint32_t)(identOff + idLen + nSpecSlots * 32);
    uint32_t cdLen = hashOff + nCodeSlots * 32;

    uint32_t entBlobLen = hasXml ? (uint32_t)(8 + entXml.length) : 0;
    uint32_t derBlobLen = hasDer ? (uint32_t)(8 + entDer.length) : 0;
    uint32_t blobCount = 1 + (hasXml ? 1 : 0) + (hasDer ? 1 : 0);
    uint32_t sbHeader = 12 + blobCount * 8;
    uint32_t cdStart = sbHeader;
    uint32_t entStart = cdStart + cdLen;
    uint32_t derStart = entStart + entBlobLen;
    uint32_t sbLen = derStart + derBlobLen;

    NSMutableData *sig = [NSMutableData dataWithLength:sbLen];
    uint8_t *sb = (uint8_t *)sig.mutableBytes;
    OSWriteBigInt32(sb, 0, 0xfade0cc0u);
    OSWriteBigInt32(sb, 4, sbLen);
    OSWriteBigInt32(sb, 8, blobCount);
    uint32_t bIdx = 0;
    OSWriteBigInt32(sb, 12 + bIdx * 8, 0);
    OSWriteBigInt32(sb, 16 + bIdx * 8, cdStart);
    bIdx++;
    if (hasXml) {
        OSWriteBigInt32(sb, 12 + bIdx * 8, 5);
        OSWriteBigInt32(sb, 16 + bIdx * 8, entStart);
        bIdx++;
        uint8_t *eb = sb + entStart;
        OSWriteBigInt32(eb, 0, 0xfade7171u);
        OSWriteBigInt32(eb, 4, entBlobLen);
        memcpy(eb + 8, entXml.bytes, entXml.length);
    }
    if (hasDer) {
        OSWriteBigInt32(sb, 12 + bIdx * 8, 7);
        OSWriteBigInt32(sb, 16 + bIdx * 8, derStart);
        bIdx++;
        uint8_t *db = sb + derStart;
        OSWriteBigInt32(db, 0, 0xfade7172u);
        OSWriteBigInt32(db, 4, derBlobLen);
        memcpy(db + 8, entDer.bytes, entDer.length);
    }

    uint8_t *cd = sb + cdStart;
    OSWriteBigInt32(cd, 0, 0xfade0c02u);
    OSWriteBigInt32(cd, 4, cdLen);
    OSWriteBigInt32(cd, 8, 0x20500u);
    OSWriteBigInt32(cd, 12, 0x0002u); /* CS_ADHOC */
    OSWriteBigInt32(cd, 16, hashOff);
    OSWriteBigInt32(cd, 20, identOff);
    OSWriteBigInt32(cd, 24, nSpecSlots);
    OSWriteBigInt32(cd, 28, nCodeSlots);
    OSWriteBigInt32(cd, 32, codeLimit);
    cd[36] = 32; cd[37] = 2; cd[38] = 0; cd[39] = 12; /* sha256, 4K pages */
    OSWriteBigInt64(cd, 56, 0);
    OSWriteBigInt64(cd, 64, execBase);
    OSWriteBigInt64(cd, 72, execLim);
    OSWriteBigInt64(cd, 80, (((struct mach_header_64 *)mdata.bytes)->filetype == MH_EXECUTE) ? 1ULL : 0ULL);
    OSWriteBigInt32(cd, 88, 0); /* runtime */
    OSWriteBigInt32(cd, 92, 0); /* preEncryptOffset */
    memcpy(cd + identOff, idC, idLen);

    if (hasXml) {
        uint8_t eh[32];
        CC_SHA256(sb + entStart, entBlobLen, eh);
        memcpy(cd + hashOff - 5 * 32, eh, 32);
    }
    if (hasDer) {
        uint8_t dh[32];
        CC_SHA256(sb + derStart, derBlobLen, dh);
        memcpy(cd + hashOff - 7 * 32, dh, 32);
    }

    uint32_t alignedSigLen = (sbLen + 15u) & ~15u;
    uint8_t *mb = (uint8_t *)mdata.mutableBytes;
    struct segment_command_64 *le = (struct segment_command_64 *)(mb + linkeditCmdOff);
    le->filesize = (codeLimit + alignedSigLen) - le->fileoff;
    uint64_t vm = (le->filesize + 16383ULL) & ~16383ULL;
    if (vm > le->vmsize) le->vmsize = vm;
    uint32_t lcs[4] = {LC_CODE_SIGNATURE, 16, codeLimit, sbLen};
    memcpy(mb + sigCmdOff, lcs, 16);

    for (uint32_t i = 0; i < nCodeSlots; i++) {
        uint32_t off = i * pageSz;
        uint32_t chunk = (codeLimit - off) < pageSz ? (codeLimit - off) : pageSz;
        CC_SHA256(mb + off, chunk, cd + hashOff + i * 32);
    }

    [mdata appendData:sig];
    [mdata setLength:codeLimit + alignedSigLen];
    BOOL w = [mdata writeToFile:path atomically:YES];
    if (w) chmod(path.fileSystemRepresentation, 0755);
    return w;
}

static void cleanAppBundleArtifacts(NSString *appPath) {
    NSFileManager *fm = [NSFileManager defaultManager];
    for (NSString *sub in @[@"Watch", @"com.apple.WatchPlaceholder", @"SC_Info", @"_CodeSignature"]) {
        NSString *p = [appPath stringByAppendingPathComponent:sub];
        if ([fm fileExistsAtPath:p]) [fm removeItemAtPath:p error:nil];
    }
    for (NSString *subRoot in @[@"PlugIns", @"Frameworks"]) {
        NSString *dir = [appPath stringByAppendingPathComponent:subRoot];
        for (NSString *item in [fm contentsOfDirectoryAtPath:dir error:nil]) {
            NSString *bDir = [dir stringByAppendingPathComponent:item];
            for (NSString *stale in @[@"_CodeSignature", @"SC_Info"]) {
                NSString *sp = [bDir stringByAppendingPathComponent:stale];
                if ([fm fileExistsAtPath:sp]) [fm removeItemAtPath:sp error:nil];
            }
        }
    }
}

static NSString *resolveBundleIdentForFile(NSString *appPath, NSString *relPath, NSDictionary *mainInfo, NSMutableDictionary *subCache) {
    NSArray *parts = [relPath pathComponents];
    if (parts.count >= 3 && ([parts[0] isEqualToString:@"PlugIns"] || [parts[0] isEqualToString:@"Frameworks"])) {
        NSString *bundleRel = [parts[0] stringByAppendingPathComponent:parts[1]];
        NSDictionary *subInfo = subCache[bundleRel];
        if (!subInfo) {
            NSString *bPath = [appPath stringByAppendingPathComponent:bundleRel];
            subInfo = [NSDictionary dictionaryWithContentsOfFile:[bPath stringByAppendingPathComponent:@"Info.plist"]]
                   ?: [NSDictionary dictionaryWithContentsOfFile:[bPath stringByAppendingPathComponent:@"Versions/A/Resources/Info.plist"]]
                   ?: @{};
            subCache[bundleRel] = subInfo;
        }
        NSString *subExe = subInfo[@"CFBundleExecutable"];
        NSString *subBid = subInfo[@"CFBundleIdentifier"];
        if (subExe.length && subBid.length && [relPath.lastPathComponent isEqualToString:subExe]) {
            return subBid;
        }
    } else if (parts.count == 1) {
        NSString *mainExe = mainInfo[@"CFBundleExecutable"];
        NSString *mainBid = mainInfo[@"CFBundleIdentifier"];
        if (mainExe.length && mainBid.length && [relPath isEqualToString:mainExe]) {
            return mainBid;
        }
    }
    return [relPath lastPathComponent];
}

static BOOL signAppBundle(NSString *appPath, NSString **errOut) {
    cleanAppBundleArtifacts(appPath);
    NSFileManager *fm = [NSFileManager defaultManager];
    NSDictionary *mainInfo = [NSDictionary dictionaryWithContentsOfFile:[appPath stringByAppendingPathComponent:@"Info.plist"]] ?: @{};
    NSMutableDictionary *subCache = [NSMutableDictionary dictionary];
    NSDirectoryEnumerator *en = [fm enumeratorAtPath:appPath];
    NSString *rel = nil;
    while ((rel = [en nextObject])) {
        BOOL ok = YES;
        NSString *localErr = nil;
        @autoreleasepool {
            NSString *full = [appPath stringByAppendingPathComponent:rel];
            BOOL isDir = NO;
            if ([fm fileExistsAtPath:full isDirectory:&isDir] && !isDir) {
                NSString *ident = resolveBundleIdentForFile(appPath, rel, mainInfo, subCache);
                ok = ensureAdhocMachO(full, ident, &localErr);
            }
        }
        if (!ok) {
            if (errOut) *errOut = localErr.length ? localErr : [NSString stringWithFormat:@"重签失败: %@", rel];
            return NO;
        }
    }
    NSString *exeName = mainInfo[@"CFBundleExecutable"];
    if (exeName.length > 0) {
        NSString *exePath = [appPath stringByAppendingPathComponent:exeName];
        chmod(exePath.fileSystemRepresentation, 0755);
    }
    return YES;
}

/* ---------- LaunchServices Registration & Persistence ---------- */

static void createDataContainerSkeleton(NSString *dataPath) {
    NSFileManager *fm = [NSFileManager defaultManager];
    [fm createDirectoryAtPath:@DATA_BASE_DIR withIntermediateDirectories:YES attributes:nil error:nil];
    chmod(DATA_BASE_DIR, 0755);
    chown(DATA_BASE_DIR, 501, 501);
    for (NSString *sub in @[@"", @"Documents", @"Library", @"Library/Caches", @"Library/Preferences", @"tmp"]) {
        NSString *d = sub.length ? [dataPath stringByAppendingPathComponent:sub] : dataPath;
        [fm createDirectoryAtPath:d withIntermediateDirectories:YES attributes:nil error:nil];
        chmod(d.fileSystemRepresentation, 0755);
        chown(d.fileSystemRepresentation, 501, 501);
    }
}

static NSMutableDictionary *loadInstalledAppsMap(void) {
    NSDictionary *d = [NSDictionary dictionaryWithContentsOfFile:@APPS_PREFS_PATH];
    return d ? [d mutableCopy] : [NSMutableDictionary dictionary];
}

static NSMutableArray *loadSavedSources(void) {
    NSArray *a = [NSArray arrayWithContentsOfFile:@SOURCES_PREFS_PATH];
    return a ? [a mutableCopy] : [NSMutableArray array];
}

static void saveSavedSources(NSArray *arr) {
    NSData *data = [NSPropertyListSerialization dataWithPropertyList:arr format:NSPropertyListBinaryFormat_v1_0 options:0 error:nil];
    if (!data) return;
    [data writeToFile:@SOURCES_PREFS_PATH atomically:YES];
    chmod(SOURCES_PREFS_PATH, 0644);
    chown(SOURCES_PREFS_PATH, 501, 501);
}

static NSDictionary *fetchRepoSourceJSON(NSString *urlStr) {
    NSURL *u = ([urlStr isKindOfClass:[NSString class]] &&
                ([urlStr hasPrefix:@"http://"] || [urlStr hasPrefix:@"https://"])) ?
               [NSURL URLWithString:urlStr] : nil;
    if (!u || !u.host.length) {
        return @{@"ok": @NO, @"error": @"软件源 URL 格式无效（仅支持 http:// 或 https://）"};
    }
    dispatch_semaphore_t sem = dispatch_semaphore_create(0);
    __block NSData *respData = nil;
    __block NSString *errStr = nil;
    NSMutableURLRequest *req = [NSMutableURLRequest requestWithURL:u cachePolicy:NSURLRequestReloadIgnoringLocalCacheData timeoutInterval:30.0];
    [req setValue:@"Meizu21-Installer/1.0" forHTTPHeaderField:@"User-Agent"];
    NSURLSessionDataTask *task = [[NSURLSession sharedSession] dataTaskWithRequest:req completionHandler:^(NSData *data, NSURLResponse *response, NSError *error) {
        if (error) {
            errStr = [NSString stringWithFormat:@"拉取软件源失败: %@", error.localizedDescription];
        } else if ([response isKindOfClass:[NSHTTPURLResponse class]] &&
                   (((NSHTTPURLResponse *)response).statusCode < 200 || ((NSHTTPURLResponse *)response).statusCode >= 300)) {
            errStr = [NSString stringWithFormat:@"HTTP 错误: %ld", (long)((NSHTTPURLResponse *)response).statusCode];
        } else if (!data || data.length == 0) {
            errStr = @"软件源返回空内容";
        } else if (data.length > 8 * 1024 * 1024) {
            errStr = @"软件源 JSON 超过 8 MB 限制";
        } else {
            respData = data;
        }
        dispatch_semaphore_signal(sem);
    }];
    [task resume];
    if (dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 32LL * NSEC_PER_SEC)) != 0) {
        [task cancel];
        return @{@"ok": @NO, @"error": @"拉取软件源超时（30 秒）"};
    }
    if (!respData) {
        return @{@"ok": @NO, @"error": errStr ?: @"拉取失败"};
    }
    NSError *jErr = nil;
    id root = [NSJSONSerialization JSONObjectWithData:respData options:0 error:&jErr];
    if (![root isKindOfClass:[NSDictionary class]]) {
        return @{@"ok": @NO, @"error": [NSString stringWithFormat:@"JSON 解析失败: %@", jErr.localizedDescription ?: @"格式不是对象"]};
    }
    NSString *srcName = [root[@"name"] isKindOfClass:[NSString class]] ? root[@"name"] : (u.host ?: @"未命名软件源");
    NSArray *rawApps = [root[@"apps"] isKindOfClass:[NSArray class]] ? root[@"apps"] : nil;
    if (!rawApps) {
        return @{@"ok": @NO, @"error": @"该 JSON 中未找到 apps 列表（非 AltStore/TrollApps 源格式）"};
    }
    NSMutableArray *appsOut = [NSMutableArray array];
    for (id item in rawApps) {
        if (appsOut.count >= 150) break;
        if (![item isKindOfClass:[NSDictionary class]]) continue;
        NSString *name = [item[@"name"] isKindOfClass:[NSString class]] ? item[@"name"] : @"未命名";
        NSString *bid = [item[@"bundleIdentifier"] isKindOfClass:[NSString class]] ? item[@"bundleIdentifier"] : @"";
        NSString *ver = [item[@"version"] isKindOfClass:[NSString class]] ? item[@"version"] : @"";
        NSString *dl = [item[@"downloadURL"] isKindOfClass:[NSString class]] ? item[@"downloadURL"] : @"";
        NSString *sub = [item[@"subtitle"] isKindOfClass:[NSString class]] ? item[@"subtitle"] :
                        ([item[@"localizedDescription"] isKindOfClass:[NSString class]] ? item[@"localizedDescription"] : @"");
        if ((!dl.length || !ver.length) && [item[@"versions"] isKindOfClass:[NSArray class]]) {
            NSArray *vers = item[@"versions"];
            if (vers.count > 0 && [vers[0] isKindOfClass:[NSDictionary class]]) {
                NSDictionary *v0 = vers[0];
                if (!dl.length && [v0[@"downloadURL"] isKindOfClass:[NSString class]]) dl = v0[@"downloadURL"];
                if (!ver.length && [v0[@"version"] isKindOfClass:[NSString class]]) ver = v0[@"version"];
            }
        }
        if (!dl.length) continue;
        if (sub.length > 80) sub = [[sub substringToIndex:80] stringByAppendingString:@"..."];
        [appsOut addObject:@{
            @"name": name,
            @"bundleId": bid,
            @"version": ver.length ? ver : @"1.0",
            @"subtitle": sub,
            @"downloadURL": dl
        }];
    }
    return @{@"ok": @YES, @"sourceName": srcName, @"apps": appsOut};
}

static void saveInstalledAppsMap(NSDictionary *map) {
    NSData *data = [NSPropertyListSerialization dataWithPropertyList:map format:NSPropertyListBinaryFormat_v1_0 options:0 error:nil];
    if (!data) return;
    [data writeToFile:@APPS_PREFS_PATH atomically:YES];
    chmod(APPS_PREFS_PATH, 0644);
    chown(APPS_PREFS_PATH, 501, 501);
}

static NSDictionary *extractEntitlementsDict(NSString *machoPath) {
    if (!machoPath.length) return nil;
    NSData *data = [NSData dataWithContentsOfFile:machoPath options:NSDataReadingMappedIfSafe error:nil];
    if (!data || data.length < sizeof(struct mach_header_64)) return nil;
    const uint8_t *buf = (const uint8_t *)data.bytes;
    size_t len = data.length;
    if (rd32le(buf) != 0xfeedfacfu) return nil;
    const struct mach_header_64 *mh = (const struct mach_header_64 *)buf;
    if (32 + (size_t)mh->sizeofcmds > len) return nil;
    uint32_t pos = 32;
    for (uint32_t i = 0; i < mh->ncmds && pos + 8 <= 32 + mh->sizeofcmds; i++) {
        uint32_t cmd = rd32le(buf + pos);
        uint32_t csz = rd32le(buf + pos + 4);
        if (csz < 8 || pos + csz > 32 + mh->sizeofcmds) break;
        if (cmd == LC_CODE_SIGNATURE && csz >= 16) {
            uint32_t sigOff = rd32le(buf + pos + 8);
            uint32_t sigSz = rd32le(buf + pos + 12);
            NSData *entXml = nil;
            verifyExistingCodeSig(buf, len, sigOff, sigSz, &entXml, NULL);
            if (!entXml && sigOff > 0 && sigSz >= 12 && (size_t)sigOff + sigSz <= len) {
                const uint8_t *sb = buf + sigOff;
                if (OSReadBigInt32(sb, 0) == 0xfade0cc0u) {
                    uint32_t sbLen = OSReadBigInt32(sb, 4);
                    uint32_t cnt = OSReadBigInt32(sb, 8);
                    if (sbLen <= sigSz && 12 + cnt * 8 <= sbLen) {
                        for (uint32_t b = 0; b < cnt; b++) {
                            if (OSReadBigInt32(sb, 12 + b * 8) == 5) {
                                uint32_t of = OSReadBigInt32(sb, 16 + b * 8);
                                if (of + 8 <= sbLen && OSReadBigInt32(sb, of) == 0xfade7171u) {
                                    uint32_t el = OSReadBigInt32(sb, of + 4);
                                    if (el >= 8 && of + el <= sbLen) {
                                        entXml = [NSData dataWithBytes:sb + of + 8 length:el - 8];
                                    }
                                }
                            }
                        }
                    }
                }
            }
            if (entXml.length) {
                id obj = [NSPropertyListSerialization propertyListWithData:entXml options:NSPropertyListImmutable format:NULL error:nil];
                if ([obj isKindOfClass:[NSDictionary class]]) return (NSDictionary *)obj;
            }
            break;
        }
        pos += csz;
    }
    return nil;
}

static NSString *machoArchTag(NSString *exePath) {
    if (!exePath.length) return @"missing";
    int fd = open(exePath.fileSystemRepresentation, O_RDONLY);
    if (fd < 0) return @"unreadable";
    uint8_t h[16] = {0};
    ssize_t n = read(fd, h, sizeof(h));
    close(fd);
    if (n < 12) return @"short";
    uint32_t mLE = rd32le(h);
    uint32_t mBE = OSReadBigInt32(h, 0);
    if (mBE == 0xcafebabeu) return @"fat";
    if (mLE == 0xfeedfacfu) {
        uint32_t cpu = rd32le(h + 4);
        uint32_t sub = rd32le(h + 8) & 0xffu;
        if (cpu == 0x0100000cu) return (sub == 2) ? @"arm64e" : @"arm64";
        return [NSString stringWithFormat:@"macho(0x%x/%u)", cpu, sub];
    }
    return [NSString stringWithFormat:@"non-macho(0x%08x)", mLE];
}

static BOOL registerBundleAt(NSString *appPath, NSString *dataPath, NSString **bidOut, NSString **nameOut, NSString **errOut) {
    NSDictionary *info = [NSDictionary dictionaryWithContentsOfFile:[appPath stringByAppendingPathComponent:@"Info.plist"]];
    NSString *bid = info[@"CFBundleIdentifier"];
    if (!bid.length) {
        if (errOut) *errOut = @"Info.plist 缺少 CFBundleIdentifier";
        return NO;
    }
    if (!gWorkspace) {
        Class wc = NSClassFromString(@"LSApplicationWorkspace");
        if (wc) gWorkspace = [wc defaultWorkspace];
    }
    if (!gWorkspace) {
        if (errOut) *errOut = @"LSApplicationWorkspace 未就绪";
        return NO;
    }

    /* Purge any stale User / IsAdHocSigned LaunchServices record first */
    [gWorkspace unregisterApplication:[NSURL fileURLWithPath:appPath]];

    createDataContainerSkeleton(dataPath);
    NSMutableDictionary *app = [info mutableCopy];
    NSDictionary *env = @{
        @"HOME": dataPath,
        @"CFFIXED_USER_HOME": dataPath,
        @"TMPDIR": [dataPath stringByAppendingPathComponent:@"tmp"]
    };
    app[@"Path"] = appPath;
    app[@"ApplicationType"] = installerRegType();
    app[@"CFBundleIdentifier"] = bid;
    app[@"CodeInfoIdentifier"] = bid;
    app[@"CompatibilityState"] = @0;
    app[@"IsContainerized"] = @YES;
    app[@"Container"] = dataPath;
    app[@"EnvironmentVariables"] = env;
    app[@"SignerOrganization"] = @"Apple Inc.";
    app[@"SignatureVersion"] = @132352;
    app[@"SignerIdentity"] = @"Apple iPhone OS Application Signing";
    NSString *exeName = info[@"CFBundleExecutable"];
    NSString *exePath = exeName.length ? [appPath stringByAppendingPathComponent:exeName] : nil;
    if (exePath.length) {
        NSDictionary *ents = extractEntitlementsDict(exePath);
        if (ents) app[@"Entitlements"] = ents;
    }

    NSMutableDictionary *pluginsDict = [NSMutableDictionary dictionary];
    NSString *plugDir = [appPath stringByAppendingPathComponent:@"PlugIns"];
    for (NSString *entry in [[NSFileManager defaultManager] contentsOfDirectoryAtPath:plugDir error:nil]) {
        if (![[entry pathExtension] isEqualToString:@"appex"]) continue;
        NSString *pPath = [plugDir stringByAppendingPathComponent:entry];
        NSMutableDictionary *pInfo = [[NSDictionary dictionaryWithContentsOfFile:[pPath stringByAppendingPathComponent:@"Info.plist"]] mutableCopy];
        NSString *pid = pInfo[@"CFBundleIdentifier"];
        if (!pid.length) continue;
        pInfo[@"Path"] = pPath;
        pInfo[@"ApplicationType"] = @"PluginKitPlugin";
        pInfo[@"CFBundleIdentifier"] = pid;
        pInfo[@"CodeInfoIdentifier"] = pid;
        pInfo[@"CompatibilityState"] = @0;
        pInfo[@"PluginOwnerBundleID"] = bid;
        pInfo[@"IsContainerized"] = @YES;
        pInfo[@"Container"] = dataPath;
        pInfo[@"EnvironmentVariables"] = env;
        pInfo[@"SignerOrganization"] = @"Apple Inc.";
        pInfo[@"SignatureVersion"] = @132352;
        pInfo[@"SignerIdentity"] = @"Apple iPhone OS Application Signing";
        NSString *pExe = pInfo[@"CFBundleExecutable"];
        if (pExe.length) {
            NSDictionary *pEnts = extractEntitlementsDict([pPath stringByAppendingPathComponent:pExe]);
            if (pEnts) pInfo[@"Entitlements"] = pEnts;
        }
        pluginsDict[pid] = pInfo;
    }
    if (pluginsDict.count > 0) app[@"_LSBundlePlugins"] = pluginsDict;

    BOOL ok = [gWorkspace registerApplicationDictionary:app];
    NSString *arch = machoArchTag(exePath);
    NSString *minOS = info[@"MinimumOSVersion"] ?: @"none";
    id proxy = NSClassFromString(@"LSApplicationProxy") ? [NSClassFromString(@"LSApplicationProxy") applicationProxyForIdentifier:bid] : nil;
    NSString *pType = proxy ? ([proxy valueForKey:@"applicationType"] ?: @"nil") : @"no-proxy";
    klog("MEIZU INSTALLER: reg %s ok=%d arch=%s minOS=%s type=%s",
         bid.UTF8String, ok ? 1 : 0, arch.UTF8String, minOS.UTF8String, pType.description.UTF8String);
    if (!ok) {
        if (errOut) *errOut = @"registerApplicationDictionary 返回失败";
        return NO;
    }
    if (bidOut) *bidOut = bid;
    if (nameOut) *nameOut = info[@"CFBundleDisplayName"] ?: info[@"CFBundleName"] ?: bid;
    return YES;
}

static void reregisterSavedApps(void) {
    NSFileManager *fm = [NSFileManager defaultManager];
    NSMutableDictionary *saved = loadInstalledAppsMap();
    NSMutableDictionary *updated = [NSMutableDictionary dictionary];
    NSUInteger count = 0;

    for (NSString *bid in saved) {
        NSDictionary *rec = saved[bid];
        NSString *appPath = rec[@"appPath"];
        NSString *dataPath = rec[@"dataPath"];
        if (appPath.length && dataPath.length && [fm fileExistsAtPath:appPath]) {
            if (registerBundleAt(appPath, dataPath, nil, nil, nil)) {
                updated[bid] = rec;
                count++;
            }
        }
    }
    /* Also scan BUNDLE_BASE_DIR and legacy Bundle/Application for any surviving bundles not in prefs */
    for (NSString *baseRoot in @[@BUNDLE_BASE_DIR, @"/private/var/containers/Bundle/Application"])
    for (NSString *uuid in [fm contentsOfDirectoryAtPath:baseRoot error:nil]) {
        NSString *uDir = [baseRoot stringByAppendingPathComponent:uuid];
        for (NSString *item in [fm contentsOfDirectoryAtPath:uDir error:nil]) {
            if (![[item pathExtension] isEqualToString:@"app"]) continue;
            NSString *appPath = [uDir stringByAppendingPathComponent:item];
            NSDictionary *info = [NSDictionary dictionaryWithContentsOfFile:[appPath stringByAppendingPathComponent:@"Info.plist"]];
            NSString *bid = info[@"CFBundleIdentifier"];
            if (bid.length && !updated[bid]) {
                NSString *dataPath = [@DATA_BASE_DIR stringByAppendingPathComponent:uuid];
                if (registerBundleAt(appPath, dataPath, nil, nil, nil)) {
                    updated[bid] = @{
                        @"appPath": appPath,
                        @"dataPath": dataPath,
                        @"name": info[@"CFBundleDisplayName"] ?: info[@"CFBundleName"] ?: bid,
                        @"version": info[@"CFBundleShortVersionString"] ?: @"1.0"
                    };
                    count++;
                }
            }
        }
    }
    saveInstalledAppsMap(updated);
    klog("MEIZU INSTALLER: startup re-registered %lu user apps", (unsigned long)count);
}

static NSDictionary *installIpaFromFile(NSString *ipaPath) {
    NSFileManager *fm = [NSFileManager defaultManager];
    [fm removeItemAtPath:@EXTRACT_TMP_DIR error:nil];
    [fm createDirectoryAtPath:@EXTRACT_TMP_DIR withIntermediateDirectories:YES attributes:nil error:nil];

    NSString *err = nil;
    if (!extractZipArchive(ipaPath, @EXTRACT_TMP_DIR, &err)) {
        [fm removeItemAtPath:@EXTRACT_TMP_DIR error:nil];
        return @{@"ok": @NO, @"error": err ?: @"解压失败"};
    }

    NSString *payloadDir = [@EXTRACT_TMP_DIR stringByAppendingPathComponent:@"Payload"];
    NSString *appName = nil;
    for (NSString *entry in [fm contentsOfDirectoryAtPath:payloadDir error:nil]) {
        if ([[entry pathExtension] isEqualToString:@"app"]) { appName = entry; break; }
    }
    if (!appName) {
        [fm removeItemAtPath:@EXTRACT_TMP_DIR error:nil];
        return @{@"ok": @NO, @"error": @"IPA 的 Payload/ 中未找到 .app 目录"};
    }

    NSString *srcApp = [payloadDir stringByAppendingPathComponent:appName];
    NSDictionary *info = [NSDictionary dictionaryWithContentsOfFile:[srcApp stringByAppendingPathComponent:@"Info.plist"]];
    NSString *bid = info[@"CFBundleIdentifier"];
    if (!bid.length) {
        [fm removeItemAtPath:@EXTRACT_TMP_DIR error:nil];
        return @{@"ok": @NO, @"error": @"Info.plist 无效"};
    }

    if (!signAppBundle(srcApp, &err)) {
        [fm removeItemAtPath:@EXTRACT_TMP_DIR error:nil];
        return @{@"ok": @NO, @"error": err ?: @"签名失败"};
    }

    NSMutableDictionary *saved = loadInstalledAppsMap();
    NSDictionary *oldRec = saved[bid];
    NSString *uuid = oldRec[@"uuid"] ?: [[NSUUID UUID] UUIDString];
    NSString *bundleWrap = [@BUNDLE_BASE_DIR stringByAppendingPathComponent:uuid];
    NSString *dstApp = [bundleWrap stringByAppendingPathComponent:appName];
    NSString *dataPath = oldRec[@"dataPath"] ?: [@DATA_BASE_DIR stringByAppendingPathComponent:uuid];

    if (oldRec[@"appPath"] && [fm fileExistsAtPath:oldRec[@"appPath"]]) {
        [fm removeItemAtPath:oldRec[@"appPath"] error:nil];
    }
    [fm createDirectoryAtPath:bundleWrap withIntermediateDirectories:YES attributes:nil error:nil];
    chmod(BUNDLE_BASE_DIR, 0755);
    chown(BUNDLE_BASE_DIR, 501, 501);
    chmod(bundleWrap.fileSystemRepresentation, 0755);
    chown(bundleWrap.fileSystemRepresentation, 501, 501);

    NSError *mvErr = nil;
    if (![fm moveItemAtPath:srcApp toPath:dstApp error:&mvErr]) {
        [fm removeItemAtPath:@EXTRACT_TMP_DIR error:nil];
        return @{@"ok": @NO, @"error": [NSString stringWithFormat:@"移动应用包失败: %@", mvErr.localizedDescription]};
    }
    chownMobileRecursive(dstApp, 0644, 0755);
    [fm removeItemAtPath:@EXTRACT_TMP_DIR error:nil];

    NSString *regBid = nil, *regName = nil;
    if (!registerBundleAt(dstApp, dataPath, &regBid, &regName, &err)) {
        return @{@"ok": @NO, @"error": err ?: @"系统注册失败"};
    }

    saved[bid] = @{
        @"uuid": uuid,
        @"appPath": dstApp,
        @"dataPath": dataPath,
        @"name": regName ?: bid,
        @"version": info[@"CFBundleShortVersionString"] ?: @"1.0"
    };
    saveInstalledAppsMap(saved);
    klog("MEIZU INSTALLER: installed %s (%s)", bid.UTF8String, (regName ?: bid).UTF8String);
    return @{@"ok": @YES, @"bundleId": bid, @"name": regName ?: bid};
}

static void ensureWebClip(void) {
    NSFileManager *fm = [NSFileManager defaultManager];
    NSString *infoPath = @WEBCLIP_DIR "/Info.plist";
    NSDictionary *existing = [NSDictionary dictionaryWithContentsOfFile:infoPath];
    if (existing &&
        [existing[@"FullScreen"] respondsToSelector:@selector(boolValue)] &&
        ![existing[@"FullScreen"] boolValue] &&
        [existing[@"URL"] isEqualToString:@"http://127.0.0.1:8088/"]) {
        return;
    }
    [fm createDirectoryAtPath:@WEBCLIP_DIR withIntermediateDirectories:YES attributes:nil error:nil];
    NSDictionary *clip = @{
        @"Title": @"应用安装器",
        @"URL": @"http://127.0.0.1:8088/",
        @"FullScreen": @NO,
        @"IsRemovable": @NO,
        @"ClassicMode": @NO
    };
    NSData *d = [NSPropertyListSerialization dataWithPropertyList:clip format:NSPropertyListXMLFormat_v1_0 options:0 error:nil];
    if (d) {
        [d writeToFile:infoPath atomically:YES];
        chownMobileRecursive(@"/private/var/mobile/Library/WebClips", 0644, 0755);
        klog("MEIZU INSTALLER: updated WebClip to Safari mode (FullScreen=NO)");
    }
}

static NSString *normalizeAllowedPath(NSString *raw) {
    if (![raw isKindOfClass:[NSString class]] || !raw.length) return nil;
    NSString *p = raw;
    if ([p isEqualToString:@"/var"]) {
        p = @"/private/var";
    } else if ([p hasPrefix:@"/var/"]) {
        p = [@"/private" stringByAppendingString:p];
    }
    while (p.length > 1 && [p hasSuffix:@"/"]) {
        p = [p substringToIndex:p.length - 1];
    }
    if ([p containsString:@".."]) return nil;
    if ([p isEqualToString:@"/private/var/mobile"] ||
        [p hasPrefix:@"/private/var/mobile/"] ||
        [p isEqualToString:@"/private/var/tmp"] ||
        [p hasPrefix:@"/private/var/tmp/"]) {
        return p;
    }
    return nil;
}

static NSString *shortDirHint(NSString *fullPath) {
    NSString *dir = [fullPath stringByDeletingLastPathComponent];
    if ([dir hasPrefix:@"/private/var/mobile/"]) {
        return [@"~/" stringByAppendingString:[dir substringFromIndex:20]];
    }
    return dir;
}

static NSDictionary *listDirEntries(NSString *reqDir) {
    NSString *dir = reqDir.length ? normalizeAllowedPath(reqDir) : @"/private/var/mobile";
    if (!dir) {
        return @{@"ok": @NO, @"error": @"目录路径无效或超出允许范围（仅允许 /private/var/mobile 与 /private/var/tmp）"};
    }
    struct stat dst;
    if (lstat(dir.fileSystemRepresentation, &dst) != 0 || !S_ISDIR(dst.st_mode)) {
        return @{@"ok": @NO, @"error": [NSString stringWithFormat:@"目录不存在: %@", dir]};
    }
    NSFileManager *fm = [NSFileManager defaultManager];
    NSArray *items = [fm contentsOfDirectoryAtPath:dir error:nil];
    NSMutableArray *entries = [NSMutableArray array];
    for (NSString *entry in items) {
        if ([entry hasPrefix:@"."]) continue;
        NSString *full = [dir stringByAppendingPathComponent:entry];
        struct stat st;
        if (lstat(full.fileSystemRepresentation, &st) != 0) continue;
        BOOL isDir = S_ISDIR(st.st_mode);
        BOOL isReg = S_ISREG(st.st_mode);
        if (!isDir && !isReg) continue;
        BOOL isIpa = (!isDir && [[[entry pathExtension] lowercaseString] isEqualToString:@"ipa"] && st.st_size > 1024);
        NSString *sizeStr = isDir ? @"" : (st.st_size >= 1048576 ?
            [NSString stringWithFormat:@"%.1f MB", (double)st.st_size / 1048576.0] :
            [NSString stringWithFormat:@"%.0f KB", (double)st.st_size / 1024.0]);
        [entries addObject:@{
            @"name": entry,
            @"path": full,
            @"isDir": @(isDir),
            @"isIpa": @(isIpa),
            @"sizeMB": sizeStr
        }];
    }
    [entries sortUsingComparator:^NSComparisonResult(NSDictionary *a, NSDictionary *b) {
        int ad = [a[@"isDir"] boolValue] ? 0 : ([a[@"isIpa"] boolValue] ? 1 : 2);
        int bd = [b[@"isDir"] boolValue] ? 0 : ([b[@"isIpa"] boolValue] ? 1 : 2);
        if (ad != bd) return ad < bd ? NSOrderedAscending : NSOrderedDescending;
        return [a[@"name"] localizedCaseInsensitiveCompare:b[@"name"]];
    }];
    if (entries.count > 200) {
        [entries removeObjectsInRange:NSMakeRange(200, entries.count - 200)];
    }
    NSString *parent = @"";
    if (![dir isEqualToString:@"/private/var/mobile"] && ![dir isEqualToString:@"/private/var/tmp"]) {
        NSString *p = [dir stringByDeletingLastPathComponent];
        if (normalizeAllowedPath(p)) parent = p;
    }
    return @{@"ok": @YES, @"dir": dir, @"parent": parent, @"entries": entries};
}

static void collectIpasInDir(NSFileManager *fm, NSString *dir, int depth, NSMutableArray *out, NSMutableSet *seen) {
    if (depth < 0 || out.count >= 60 || !dir.length) return;
    NSArray *items = [fm contentsOfDirectoryAtPath:dir error:nil];
    for (NSString *entry in items) {
        if (out.count >= 60) break;
        if ([entry hasPrefix:@"."]) continue;
        NSString *full = [dir stringByAppendingPathComponent:entry];
        struct stat st;
        if (lstat(full.fileSystemRepresentation, &st) != 0) continue;
        if (S_ISREG(st.st_mode)) {
            if ([[[entry pathExtension] lowercaseString] isEqualToString:@"ipa"] && st.st_size > 1024 && ![seen containsObject:full]) {
                [seen addObject:full];
                double mb = (double)st.st_size / (1024.0 * 1024.0);
                [out addObject:@{
                    @"name": entry,
                    @"path": full,
                    @"dirHint": shortDirHint(full),
                    @"sizeMB": [NSString stringWithFormat:@"%.1f MB", mb]
                }];
            }
        } else if (S_ISDIR(st.st_mode) && depth > 0) {
            collectIpasInDir(fm, full, depth - 1, out, seen);
        }
    }
}

static NSArray *scanLocalIpas(void) {
    NSFileManager *fm = [NSFileManager defaultManager];
    NSMutableArray *out = [NSMutableArray array];
    NSMutableSet *seen = [NSMutableSet set];
    NSArray *rootSpecs = @[
        @[@"/private/var/mobile/Downloads", @(2)],
        @[@"/private/var/mobile/Documents", @(2)],
        @[@"/private/var/mobile/Library/Downloads", @(2)],
        @[@"/private/var/mobile/Media/Downloads", @(2)],
        @[@"/private/var/mobile/Media", @(1)],
        @[@"/private/var/tmp", @(1)]
    ];
    for (NSArray *spec in rootSpecs) {
        collectIpasInDir(fm, spec[0], [spec[1] intValue], out, seen);
    }
    NSString *agRoot = @"/private/var/mobile/Containers/Shared/AppGroup";
    for (NSString *uuid in [fm contentsOfDirectoryAtPath:agRoot error:nil]) {
        if (out.count >= 60) break;
        NSString *base = [agRoot stringByAppendingPathComponent:uuid];
        NSArray *subSpecs = @[
            @[@"File Provider Storage", @(3)],
            @[@"Documents", @(2)],
            @[@"Downloads", @(2)]
        ];
        for (NSArray *sp in subSpecs) {
            if (out.count >= 60) break;
            NSString *p = [base stringByAppendingPathComponent:sp[0]];
            struct stat st;
            if (lstat(p.fileSystemRepresentation, &st) == 0 && S_ISDIR(st.st_mode)) {
                collectIpasInDir(fm, p, [sp[1] intValue], out, seen);
            }
        }
    }
    NSString *appDataRoot = @"/private/var/mobile/Containers/Data/Application";
    for (NSString *uuid in [fm contentsOfDirectoryAtPath:appDataRoot error:nil]) {
        if (out.count >= 60) break;
        NSString *base = [appDataRoot stringByAppendingPathComponent:uuid];
        NSArray *subSpecs = @[
            @[@"Documents", @(2)],
            @[@"tmp", @(1)]
        ];
        for (NSArray *sp in subSpecs) {
            if (out.count >= 60) break;
            NSString *p = [base stringByAppendingPathComponent:sp[0]];
            struct stat st;
            if (lstat(p.fileSystemRepresentation, &st) == 0 && S_ISDIR(st.st_mode)) {
                collectIpasInDir(fm, p, [sp[1] intValue], out, seen);
            }
        }
    }
    [out sortUsingComparator:^NSComparisonResult(NSDictionary *a, NSDictionary *b) {
        return [a[@"name"] localizedCaseInsensitiveCompare:b[@"name"]];
    }];
    return out;
}

static id safeProxyVal(id obj, NSString *selName) {
    if (!obj) return [NSNull null];
    SEL sel = NSSelectorFromString(selName);
    id val = nil;
    @try {
        if ([obj respondsToSelector:sel]) {
            val = [obj valueForKey:selName];
        }
    } @catch (NSException *ex) {
        val = nil;
    }
    if (!val) return [NSNull null];
    if ([val isKindOfClass:[NSString class]] || [val isKindOfClass:[NSNumber class]]) return val;
    if ([val isKindOfClass:[NSURL class]]) return [(NSURL *)val path] ?: [(NSURL *)val absoluteString];
    return [val description] ?: [NSNull null];
}

/* ---------- D448: read-only inspection (files, LaunchServices, launch metadata) ---------- */

static NSDictionary *d448ReadFile(NSString *path, long long maxLen) {
    if (!path.length) return @{@"ok": @NO, @"error": @"缺少 path 参数"};
    if (maxLen <= 0 || maxLen > 2 * 1024 * 1024) maxLen = 2 * 1024 * 1024;
    NSFileManager *fm = [NSFileManager defaultManager];
    BOOL isDir = NO;
    if (![fm fileExistsAtPath:path isDirectory:&isDir]) return @{@"ok": @NO, @"error": @"文件不存在", @"path": path};
    if (isDir) return @{@"ok": @NO, @"error": @"是目录", @"path": path};
    NSDictionary *attrs = [fm attributesOfItemAtPath:path error:nil];
    unsigned long long size = [attrs fileSize];
    NSFileHandle *fh = [NSFileHandle fileHandleForReadingAtPath:path];
    if (!fh) return @{@"ok": @NO, @"error": @"无法打开（权限或路径）", @"path": path};
    NSData *data = [fh readDataOfLength:(NSUInteger)MIN((unsigned long long)maxLen, size ?: (unsigned long long)maxLen)];
    [fh closeFile];
    if (!data) data = [NSData data];
    BOOL printable = YES;
    const unsigned char *bytes = data.bytes;
    for (NSUInteger i = 0; i < data.length; i++) {
        unsigned char c = bytes[i];
        if (c == 0 || c < 0x09) { printable = NO; break; }
    }
    NSMutableDictionary *out = [NSMutableDictionary dictionary];
    out[@"ok"] = @YES;
    out[@"path"] = path;
    out[@"size"] = @(size);
    out[@"truncated"] = @((unsigned long long)data.length < size);
    if (printable) {
        NSString *s = [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding];
        if (!s) s = [[NSString alloc] initWithData:data encoding:NSISOLatin1StringEncoding];
        out[@"encoding"] = @"utf8";
        out[@"text"] = s ?: @"";
    } else {
        out[@"encoding"] = @"base64";
        out[@"base64"] = [data base64EncodedStringWithOptions:0];
    }
    return out;
}

static NSDictionary *d448LSProxy(NSString *bid) {
    Class proxyCls = NSClassFromString(@"LSApplicationProxy");
    SEL sel = NSSelectorFromString(@"applicationProxyForIdentifier:");
    id proxy = (proxyCls && bid.length && [proxyCls respondsToSelector:sel])
        ? ((id (*)(id, SEL, id))objc_msgSend)(proxyCls, sel, bid) : nil;
    if (!proxy) return @{@"ok": @NO, @"error": @"LaunchServices 无此记录", @"bundleId": bid};
    NSArray *keys = @[@"bundleIdentifier", @"applicationType", @"compatibilityState", @"signatureVersion",
                      @"bundleVersion", @"shortVersionString", @"installType", @"isDeletable", @"isPlaceholder",
                      @"profileValidated", @"teamIdentifier", @"localizedName", @"isSystemApplication",
                      @"isLaunchProhibited", @"isHidden", @"sdkVersion", @"bundleURL", @"dataContainerURL",
                      @"appStoreToolsBuildVersion", @"isAdHocSigned"];
    NSMutableDictionary *m = [NSMutableDictionary dictionary];
    for (NSString *k in keys) {
        SEL s = NSSelectorFromString(k);
        @try {
            if ([proxy respondsToSelector:s]) {
                id v = ((id (*)(id, SEL))objc_msgSend)(proxy, s);
                if ([v isKindOfClass:[NSURL class]]) v = [(NSURL *)v path];
                if (v) m[k] = [v isKindOfClass:[NSString class]] ? v : [v description];
            }
        } @catch (NSException *ex) {
            m[k] = [NSString stringWithFormat:@"<%@>", ex.name];
        }
    }
    return @{@"ok": @YES, @"bundleId": bid, @"proxy": m};
}

static void d448AddApp(NSMutableArray *out, NSString *appPath) {
    NSDictionary *info = [NSDictionary dictionaryWithContentsOfFile:[appPath stringByAppendingPathComponent:@"Info.plist"]];
    if (!info) return;
    NSDictionary *scene = info[@"UIApplicationSceneManifest"];
    NSDictionary *launchScreen = info[@"UILaunchScreen"];
    NSArray *launchImages = info[@"UILaunchImages"];
    NSArray *fam = info[@"UIDeviceFamily"];
    NSMutableArray *famParts = [NSMutableArray array];
    for (id v in fam) [famParts addObject:[v description]];
    [out addObject:@{
        @"bundleId": info[@"CFBundleIdentifier"] ?: @"?",
        @"name": info[@"CFBundleDisplayName"] ?: info[@"CFBundleName"] ?: @"?",
        @"path": appPath,
        @"launchStoryboard": info[@"UILaunchStoryboardName"] ?: @"",
        @"launchScreenKeys": @(launchScreen.count),
        @"launchImages": @(launchImages.count),
        @"deviceFamily": [famParts componentsJoinedByString:@","],
        @"sdkName": info[@"DTSDKName"] ?: @"",
        @"platformVersion": info[@"DTPlatformVersion"] ?: @"",
        @"minOS": info[@"MinimumOSVersion"] ?: @"",
        @"sceneManifest": scene ? @YES : @NO,
        @"multipleScenes": scene[@"UIApplicationSupportsMultipleScenes"] ?: @NO,
        @"supportedOrientations": info[@"UISupportedInterfaceOrientations"] ?: @[],
        @"statusBarHidden": info[@"UIStatusBarHidden"] ?: @NO
    }];
}

static NSDictionary *d448ScanApps(void) {
    NSMutableArray *out = [NSMutableArray array];
    NSFileManager *fm = [NSFileManager defaultManager];
    NSArray *nestedRoots = @[@"/private/var/mobile/MeizuApps", @"/private/var/containers/Bundle/Application"];
    for (NSString *root in nestedRoots) {
        for (NSString *d in ([fm contentsOfDirectoryAtPath:root error:nil] ?: @[])) {
            NSString *base = [root stringByAppendingPathComponent:d];
            for (NSString *e in ([fm contentsOfDirectoryAtPath:base error:nil] ?: @[])) {
                if ([e.pathExtension isEqualToString:@"app"]) d448AddApp(out, [base stringByAppendingPathComponent:e]);
            }
        }
    }
    for (NSString *e in ([fm contentsOfDirectoryAtPath:@"/Applications" error:nil] ?: @[])) {
        if ([e.pathExtension isEqualToString:@"app"]) d448AddApp(out, [@"/Applications" stringByAppendingPathComponent:e]);
    }
    return @{@"ok": @YES, @"count": @(out.count), @"apps": out};
}

static NSString *d448QueryValue(NSString *query, NSString *key) {
    NSString *prefix = [key stringByAppendingString:@"="];
    for (NSString *kv in [query componentsSeparatedByString:@"&"]) {
        if ([kv hasPrefix:prefix]) {
            NSString *val = [[kv substringFromIndex:prefix.length] stringByReplacingOccurrencesOfString:@"+" withString:@" "];
            return [val stringByRemovingPercentEncoding] ?: val;
        }
    }
    return @"";
}

static NSDictionary *inspectAppReport(NSString *bid) {
    if (!bid.length) return @{@"ok": @NO, @"error": @"缺少 bundleId 参数"};
    NSDictionary *saved = loadInstalledAppsMap();
    NSDictionary *rec = saved[bid];
    if (!rec) return @{@"ok": @NO, @"error": [NSString stringWithFormat:@"未在已安装列表中找到 %@", bid]};

    NSString *appPath = rec[@"appPath"] ?: @"";
    NSString *dataPath = rec[@"dataPath"] ?: @"";
    NSFileManager *fm = [NSFileManager defaultManager];
    NSDictionary *info = appPath.length ? [NSDictionary dictionaryWithContentsOfFile:[appPath stringByAppendingPathComponent:@"Info.plist"]] : nil;
    NSString *exeName = info[@"CFBundleExecutable"];
    NSString *exePath = (appPath.length && exeName.length) ? [appPath stringByAppendingPathComponent:exeName] : @"";

    BOOL hasWatch = [fm fileExistsAtPath:[appPath stringByAppendingPathComponent:@"Watch"]];
    BOOL hasSCInfo = [fm fileExistsAtPath:[appPath stringByAppendingPathComponent:@"SC_Info"]];
    BOOL hasCodeSigDir = [fm fileExistsAtPath:[appPath stringByAppendingPathComponent:@"_CodeSignature"]];
    BOOL hasMobProv = [fm fileExistsAtPath:[appPath stringByAppendingPathComponent:@"embedded.mobileprovision"]];
    NSArray *plugins = [fm contentsOfDirectoryAtPath:[appPath stringByAppendingPathComponent:@"PlugIns"] error:nil] ?: @[];
    NSArray *frameworks = [fm contentsOfDirectoryAtPath:[appPath stringByAppendingPathComponent:@"Frameworks"] error:nil] ?: @[];

    NSMutableDictionary *machoInfo = [NSMutableDictionary dictionary];
    struct stat fst;
    if (exePath.length && stat(exePath.fileSystemRepresentation, &fst) == 0) {
        machoInfo[@"fileSize"] = @((long long)fst.st_size);
        machoInfo[@"arch"] = machoArchTag(exePath);
        NSData *mdata = [NSData dataWithContentsOfFile:exePath options:NSDataReadingMappedIfSafe error:nil];
        if (mdata && mdata.length >= sizeof(struct mach_header_64)) {
            const uint8_t *buf = (const uint8_t *)mdata.bytes;
            size_t len = mdata.length;
            if (rd32le(buf) == 0xfeedfacfu) {
                const struct mach_header_64 *mh = (const struct mach_header_64 *)buf;
                uint32_t sigOff = 0, sigSz = 0, cryptid = 0;
                BOOL hasCrypt = NO;
                NSString *lcMinOS = @"", *lcSDK = @"";
                uint32_t pos = 32;
                for (uint32_t i = 0; i < mh->ncmds && pos + 8 <= 32 + mh->sizeofcmds && 32 + mh->sizeofcmds <= len; i++) {
                    uint32_t cmd = rd32le(buf + pos);
                    uint32_t csz = rd32le(buf + pos + 4);
                    if (csz < 8 || pos + csz > 32 + mh->sizeofcmds) break;
                    if ((cmd == 0x2cu || cmd == 0x21u) && csz >= 20) {
                        hasCrypt = YES;
                        cryptid = rd32le(buf + pos + 16);
                    } else if (cmd == 0x32u && csz >= 24) {
                        uint32_t mo = rd32le(buf + pos + 12);
                        uint32_t sd = rd32le(buf + pos + 16);
                        lcMinOS = [NSString stringWithFormat:@"%u.%u.%u", mo >> 16, (mo >> 8) & 0xff, mo & 0xff];
                        lcSDK = [NSString stringWithFormat:@"%u.%u.%u", sd >> 16, (sd >> 8) & 0xff, sd & 0xff];
                    } else if (cmd == LC_CODE_SIGNATURE && csz >= 16) {
                        sigOff = rd32le(buf + pos + 8);
                        sigSz = rd32le(buf + pos + 12);
                    }
                    pos += csz;
                }
                machoInfo[@"cryptid"] = hasCrypt ? @(cryptid) : @0;
                machoInfo[@"lcMinOS"] = lcMinOS;
                machoInfo[@"lcSDK"] = lcSDK;
                machoInfo[@"sigOff"] = @(sigOff);
                machoInfo[@"sigSz"] = @(sigSz);

                if (sigOff && sigSz >= 12 && (size_t)sigOff + sigSz <= len) {
                    const uint8_t *sb = buf + sigOff;
                    if (OSReadBigInt32(sb, 0) == 0xfade0cc0u) {
                        uint32_t sbLen = OSReadBigInt32(sb, 4);
                        uint32_t cnt = OSReadBigInt32(sb, 8);
                        uint32_t cdOff = 0, entLen = 0, derLen = 0;
                        BOOL hasXML = NO, hasDER = NO;
                        if (sbLen <= sigSz && 12 + cnt * 8 <= sbLen) {
                            for (uint32_t i = 0; i < cnt; i++) {
                                uint32_t tp = OSReadBigInt32(sb, 12 + i * 8);
                                uint32_t of = OSReadBigInt32(sb, 16 + i * 8);
                                if (of + 8 > sbLen) continue;
                                if ((tp == 0 || tp == 0x1000u) && cdOff == 0 && OSReadBigInt32(sb, of) == 0xfade0c02u) {
                                    cdOff = of;
                                } else if (tp == 5 && OSReadBigInt32(sb, of) == 0xfade7171u) {
                                    hasXML = YES;
                                    entLen = OSReadBigInt32(sb, of + 4);
                                    if (entLen >= 8 && of + entLen <= sbLen) {
                                        NSData *xd = [NSData dataWithBytes:sb + of + 8 length:entLen - 8];
                                        id ep = [NSPropertyListSerialization propertyListWithData:xd options:NSPropertyListImmutable format:NULL error:nil];
                                        if ([ep isKindOfClass:[NSDictionary class]]) {
                                            machoInfo[@"entCount"] = @([(NSDictionary *)ep count]);
                                        }
                                    }
                                } else if (tp == 7 && OSReadBigInt32(sb, of) == 0xfade7172u) {
                                    hasDER = YES;
                                    derLen = OSReadBigInt32(sb, of + 4);
                                }
                            }
                        }
                        if (cdOff && cdOff + 44 <= sbLen) {
                            const uint8_t *cd = sb + cdOff;
                            uint32_t cdVer = OSReadBigInt32(cd, 8);
                            uint32_t cdFlags = OSReadBigInt32(cd, 12);
                            uint32_t ioff = OSReadBigInt32(cd, 20);
                            uint32_t nSpec = OSReadBigInt32(cd, 24);
                            uint32_t nCode = OSReadBigInt32(cd, 28);
                            NSString *cdIdent = @"";
                            if (ioff < OSReadBigInt32(cd, 4)) {
                                const char *s = (const char *)(cd + ioff);
                                size_t maxL = OSReadBigInt32(cd, 4) - ioff;
                                size_t sl = strnlen(s, maxL);
                                cdIdent = [[NSString alloc] initWithBytes:s length:sl encoding:NSUTF8StringEncoding] ?: @"";
                            }
                            machoInfo[@"cdVer"] = [NSString stringWithFormat:@"0x%x", cdVer];
                            machoInfo[@"cdFlags"] = [NSString stringWithFormat:@"0x%x", cdFlags];
                            machoInfo[@"nSpecSlots"] = @(nSpec);
                            machoInfo[@"nCodeSlots"] = @(nCode);
                            machoInfo[@"cdIdent"] = cdIdent;
                        }
                        machoInfo[@"hasXML"] = @(hasXML);
                        machoInfo[@"hasDER"] = @(hasDER);
                        machoInfo[@"derLen"] = @(derLen);
                    }
                }
            }
        }
    }

    id proxy = NSClassFromString(@"LSApplicationProxy") ? [NSClassFromString(@"LSApplicationProxy") applicationProxyForIdentifier:bid] : nil;
    NSDictionary *lsProxyInfo = proxy ? @{
        @"applicationType": safeProxyVal(proxy, @"applicationType"),
        @"compatibilityState": safeProxyVal(proxy, @"compatibilityState"),
        @"signatureVersion": safeProxyVal(proxy, @"signatureVersion"),
        @"isPlaceholder": safeProxyVal(proxy, @"isPlaceholder"),
        @"isRestricted": safeProxyVal(proxy, @"isRestricted"),
        @"profileValidated": safeProxyVal(proxy, @"profileValidated"),
        @"signerIdentity": safeProxyVal(proxy, @"signerIdentity"),
        @"codeInfoIdentifier": safeProxyVal(proxy, @"codeInfoIdentifier"),
        @"bundleURL": safeProxyVal(proxy, @"bundleURL"),
        @"dataContainerURL": safeProxyVal(proxy, @"dataContainerURL")
    } : @{};

    return @{
        @"ok": @YES,
        @"bundleId": bid,
        @"name": rec[@"name"] ?: bid,
        @"version": rec[@"version"] ?: @"1.0",
        @"minOS": info[@"MinimumOSVersion"] ?: @"",
        @"appPath": appPath,
        @"dataPath": dataPath,
        @"bundle": @{
            @"hasWatch": @(hasWatch),
            @"hasSCInfo": @(hasSCInfo),
            @"hasCodeSigDir": @(hasCodeSigDir),
            @"hasMobileProvision": @(hasMobProv),
            @"pluginsCount": @(plugins.count),
            @"frameworksCount": @(frameworks.count)
        },
        @"macho": machoInfo,
        @"lsProxy": lsProxyInfo
    };
}

/* ---------- Built-in Chinese Web Control Panel & HTTP Server ---------- */

static NSString *webPageHTML(void) {
    return @
"<!DOCTYPE html><html lang='zh-CN'><head><meta charset='utf-8'>"
"<meta name='viewport' content='width=device-width,initial-scale=1,maximum-scale=1'>"
"<title>Meizu21 iOS 控制台</title>"
"<style>"
"*{box-sizing:border-box;font-family:-apple-system,BlinkMacSystemFont,sans-serif}"
"body{margin:0;padding:14px;background:#0f172a;color:#e2e8f0}"
".wrap{max-width:560px;margin:0 auto}"
"h1{font-size:20px;margin:4px 0 12px;color:#fff}"
".card{background:#1e293b;border-radius:14px;padding:14px;margin-bottom:12px;border:1px solid #334155}"
"h2{font-size:15px;margin:0 0 10px;color:#93c5fd}"
".muted{font-size:12px;color:#94a3b8;margin-top:4px}"
"button,label.btn{display:inline-block;background:#2563eb;color:#fff;border:none;border-radius:10px;padding:9px 14px;font-size:14px;font-weight:600;cursor:pointer}"
"button.sec{background:#334155}button.danger{background:#dc2626;padding:6px 10px;font-size:12px}"
"button.open{background:#16a34a;padding:6px 10px;font-size:12px;margin-right:6px}"
"input[type=range]{width:100%;margin:8px 0}"
".row{display:flex;justify-content:space-between;align-items:center;padding:8px 0;border-bottom:1px solid #334155}"
".row:last-child{border-bottom:none}"
".bar{height:8px;background:#0f172a;border-radius:99px;overflow:hidden;margin-top:8px;display:none}"
".bar>div{height:100%;width:0%;background:#38bdf8;transition:width .15s}"
"select{background:#0f172a;color:#fff;border:1px solid #475569;border-radius:8px;padding:7px 10px;font-size:14px}"
"</style></head><body><div class='wrap'>"
"<h1>Meizu21 iOS 应用安装与 UI 控制台</h1>"
"<div class='card'><h2>1. 安装 IPA 软件</h2>"
"<div id='pcUploadBox'>"
"<input id='ipa' type='file' accept='.ipa,application/octet-stream' style='width:100%;margin-bottom:10px'>"
"<button onclick='uploadIpa()'>上传并签名安装 (.ipa)</button>"
"</div>"
"<div style='display:flex;gap:8px;flex-wrap:wrap;align-items:center;margin-top:6px'>"
"<button id='browseBtn' onclick='toggleFsBrowser()'>浏览本机文件选择 .ipa</button>"
"<a id='togglePcLink' href='javascript:void(0)' onclick='showPcUpload()' style='display:none;color:#93c5fd;font-size:12px'>显示传统上传框（仅电脑适用）</a>"
"</div>"
"<div id='fbBox' style='display:none;margin-top:10px;padding:10px;background:#0f172a;border:1px solid #334155;border-radius:10px'>"
"<div style='display:flex;gap:6px;flex-wrap:wrap;margin-bottom:8px'>"
"<button class='sec' style='padding:4px 8px;font-size:12px' onclick=\"openDir('/private/var/mobile/Downloads')\">下载</button>"
"<button class='sec' style='padding:4px 8px;font-size:12px' onclick=\"openDir('/private/var/mobile/Documents')\">文稿</button>"
"<button class='sec' style='padding:4px 8px;font-size:12px' onclick=\"openDir('/private/var/mobile/Media')\">媒体</button>"
"<button class='sec' style='padding:4px 8px;font-size:12px' onclick=\"openDir('/private/var/mobile/Containers/Data/Application')\">App容器</button>"
"<button class='sec' style='padding:4px 8px;font-size:12px' onclick=\"openDir('/private/var/mobile/Containers/Shared/AppGroup')\">共享组</button>"
"<button class='sec' style='padding:4px 8px;font-size:12px' onclick=\"openDir('/private/var/tmp')\">临时</button>"
"</div>"
"<div style='display:flex;justify-content:space-between;align-items:center;gap:8px;margin-bottom:6px'>"
"<div id='fbPath' class='muted' style='margin:0;word-break:break-all;flex:1'>/private/var/mobile</div>"
"<button id='fbUpBtn' class='sec' style='padding:4px 8px;font-size:12px' onclick='openParentDir()'>返回上一级</button>"
"</div>"
"<div id='fbList' class='muted' style='max-height:260px;overflow-y:auto'>加载中...</div>"
"</div>"
"<div class='bar' id='bar'><div></div></div>"
"<div class='muted' id='instMsg'>正在检查安装环境...</div>"
"<div style='margin-top:12px;padding-top:10px;border-top:1px solid #334155'>"
"<div style='display:flex;justify-content:space-between;align-items:center;margin-bottom:6px'><b>本机已下载 IPA（自动扫描）</b><button class='sec' style='padding:5px 10px;font-size:12px' onclick='refresh()'>刷新列表</button></div>"
"<div id='localIpas' class='muted'>扫描中...</div>"
"</div>"
"<div style='margin-top:12px;padding-top:10px;border-top:1px solid #334155'>"
"<div style='margin-bottom:6px'><b>通过直链 URL 下载安装</b></div>"
"<input id='ipaUrl' type='url' placeholder='http:// 或 https://.../app.ipa' style='width:100%;padding:8px;border-radius:8px;border:1px solid #475569;background:#0f172a;color:#fff;margin-bottom:8px'>"
"<button class='sec' onclick='installUrl()'>下载并签名安装 URL</button>"
"</div>"
"</div>"
"<div class='card'><h2>2. 软件源商店（支持 AltStore / TrollApps JSON 源）</h2>"
"<div style='display:flex;gap:6px;margin-bottom:8px'>"
"<input id='srcUrl' type='url' placeholder='粘贴软件源 JSON 链接 (https://.../repo.json)' style='flex:1;padding:8px;border-radius:8px;border:1px solid #475569;background:#0f172a;color:#fff'>"
"<button onclick='addAndLoadSource()'>导入并加载</button>"
"</div>"
"<div id='srcChips' style='display:flex;gap:6px;flex-wrap:wrap;margin-bottom:8px'></div>"
"<input id='srcFilter' type='text' placeholder='搜索源内应用名或包名...' oninput='renderSourceApps()' style='display:none;width:100%;padding:7px;border-radius:8px;border:1px solid #475569;background:#0f172a;color:#fff;margin-bottom:8px'>"
"<div class='muted' id='srcMsg'>提示：可直接导入 TrollApps / AltStore JSON 软件源，由本安装器直接下载并签名安装（无需 TrollStore）。</div>"
"<div id='srcApps' style='max-height:300px;overflow-y:auto;margin-top:6px'></div>"
"</div>"
"<div class='card'><div style='display:flex;justify-content:space-between;align-items:center;gap:6px;flex-wrap:wrap;margin-bottom:8px'><h2 style='margin:0'>3. 已安装第三方应用</h2><div style='display:flex;gap:6px'><button class='sec' style='padding:5px 10px;font-size:12px' onclick='reSignAll()'>升级签名(DER)</button><button class='sec' style='padding:5px 10px;font-size:12px' onclick='reRegisterAll()'>修复桌面注册</button><button class='sec' style='padding:5px 10px;font-size:12px' onclick='doRespring()'>刷新桌面</button></div></div><div id='apps' class='muted'>加载中...</div><div class='muted' id='regMsg'></div></div>"
"<div class='card'><h2>4. 灵动岛与音量条位置</h2>"
"<div>灵动岛模式：<select id='di'><option value='2556'>开启 (2556 标准灵动岛)</option><option value='2796'>开启 (2796 大号灵动岛)</option><option value='0'>关闭 (恢复普通状态栏)</option></select></div>"
"<div style='margin-top:12px'>右侧音量条垂直位置：<b id='yrv'>0.39</b><input id='yr' type='range' min='0.20' max='0.72' step='0.01' value='0.39' oninput='yrv.textContent=this.value'></div>"
"<div style='margin-top:12px'>灵动岛上下偏移 (pt，负值上移，需 Respring)：<b id='diyv'>-5.0</b><input id='diy' type='range' min='-10.0' max='4.0' step='0.5' value='-5.0' oninput='diyv.textContent=Number(this.value).toFixed(1)'></div>"
"<div style='margin-top:8px;display:flex;gap:8px;flex-wrap:wrap'>"
"<button onclick='saveCfg(false)'>保存音量位置 (即时生效)</button>"
"<button class='sec' onclick='saveCfg(true)'>保存并注销重启桌面 (Respring)</button>"
"</div>"
"<div class='muted' id='cfgMsg'></div>"
"</div>"
"<div class='card'><h2>5. 🌈 灵动光环 (Aicy 环) & 🔘 硬件 mBack</h2>"
"<div style='padding:10px;border-radius:10px;background:#0f172a;margin-bottom:12px'>"
"<div style='display:flex;justify-content:space-between;align-items:center;gap:6px;flex-wrap:wrap'><b>🌈 灵动光环 (AW20072 · 16灯珠RGB)</b><button class='sec' style='padding:4px 8px;font-size:12px' onclick='refreshHw()'>刷新状态</button></div>"
"<div class='muted' id='ringStat' style='margin:6px 0;font-family:monospace;font-size:12px'>读取中...</div>"
"<div class='muted' id='coverStat' style='margin:4px 0;font-size:12px'></div>"
"<div style='display:flex;gap:6px;flex-wrap:wrap;margin:8px 0'>"
"<button class='sec' style='padding:6px 10px;font-size:12px' onclick=\"setRing({mode:'auto'})\">智能联动</button>"
"<button class='sec' style='padding:6px 10px;font-size:12px' onclick=\"setRing({mode:'rainbow'})\">彩虹流光</button>"
"<button class='sec' style='padding:6px 10px;font-size:12px' onclick=\"setRing({mode:'breath'})\">呼吸</button>"
"<button class='sec' style='padding:6px 10px;font-size:12px' onclick=\"setRing({mode:'solid'})\">常亮</button>"
"<button class='sec' style='padding:6px 10px;font-size:12px' onclick=\"setRing({mode:'music'})\">音乐律动</button>"
"<button class='sec' style='padding:6px 10px;font-size:12px' onclick=\"setRing({mode:'charge'})\">电量环</button>"
"<button class='danger' style='padding:6px 10px;font-size:12px' onclick=\"setRing({mode:'off'})\">关闭</button>"
"</div>"
"<div style='display:flex;align-items:center;gap:8px;flex-wrap:wrap;margin:8px 0'>颜色：<input id='rColor' type='color' value='#00d4ff' onchange=\"setRing({color:this.value.slice(1)})\" style='width:42px;height:28px;border:none;background:none;cursor:pointer'>"
"<button class='sec' style='padding:4px 8px;font-size:12px;border-color:#00d4ff' onclick=\"pickColor('00d4ff')\">魅族青</button>"
"<button class='sec' style='padding:4px 8px;font-size:12px;border-color:#a855f7' onclick=\"pickColor('a855f7')\">极光紫</button>"
"<button class='sec' style='padding:4px 8px;font-size:12px;border-color:#fb7185' onclick=\"pickColor('fb7185')\">珊瑚粉</button>"
"<button class='sec' style='padding:4px 8px;font-size:12px;border-color:#22c55e' onclick=\"pickColor('22c55e')\">翡翠绿</button>"
"<button class='sec' style='padding:4px 8px;font-size:12px;border-color:#f59e0b' onclick=\"pickColor('f59e0b')\">暖阳橙</button>"
"<button class='sec' style='padding:4px 8px;font-size:12px;border-color:#ffffff' onclick=\"pickColor('ffffff')\">纯白</button>"
"</div>"
"<div style='margin:6px 0'>亮度：<b id='rBrV'>42</b>/63 <input id='rBr' type='range' min='1' max='63' value='42' oninput='rBrV.textContent=this.value' onchange='setRing({bright:parseInt(this.value,10)})'></div>"
"<div style='margin:6px 0'>动画速度：<b id='rSpV'>5</b>/10 <input id='rSp' type='range' min='1' max='10' value='5' oninput='rSpV.textContent=this.value' onchange='setRing({speed:parseInt(this.value,10)})'></div>"
"<div style='display:flex;gap:12px;flex-wrap:wrap;margin:8px 0;font-size:13px'>"
"<label><input id='rAudio' type='checkbox' checked onchange='setRing({audio:this.checked?1:0})'> 音频/音乐律动</label>"
"<label><input id='rCoverSync' type='checkbox' checked onchange='setRing({coverSync:this.checked?1:0})'> 🎨 同步封面色调</label>"
"<label><input id='rCharge' type='checkbox' checked onchange='setRing({charge:this.checked?1:0})'> 充电/电量联动</label>"
"<label><input id='rChgAlways' type='checkbox' onchange='setRing({chargealways:this.checked?1:0})'> 充电常亮(关=原版播完渐隐)</label>"
"<label><input id='rMbFlash' type='checkbox' checked onchange='setRing({mbackflash:this.checked?1:0})'> mBack按压闪光</label>"
"</div>"
"<div style='display:flex;gap:6px;flex-wrap:wrap'><button class='sec' style='padding:5px 10px;font-size:12px' onclick='setRing({democharge:1})'>演示原版充电动画</button><button class='sec' style='padding:5px 10px;font-size:12px' onclick='setRing({pulse:1})'>试闪光环</button><button class='sec' style='padding:5px 10px;font-size:12px' onclick='setRing({reinit:1})'>重置光环芯片</button></div>"
"</div>"
"<div style='padding:10px;border-radius:10px;background:#0f172a'>"
"<b>🔘 硬件 mBack（实体 Home 键 · CS_PRESS M68）</b>"
"<div class='muted' style='margin:4px 0'>重按一下 = 回主页 · 重按两下 = 后台多任务 · 重按长按 = Siri · 息屏重按 = 亮屏</div>"
"<div class='muted' id='mbStat' style='margin:6px 0;font-family:monospace;font-size:12px'>读取中...</div>"
"<div style='display:flex;gap:12px;flex-wrap:wrap;margin:8px 0;font-size:13px'>"
"<label><input id='mbEn' type='checkbox' checked onchange='setMBack({en:this.checked?1:0})'> 启用硬件 mBack</label>"
"<label><input id='mbGate' type='checkbox' onchange='setMBack({gate:this.checked?1:0})'> 底部触控区防误触</label>"
"</div>"
"<div style='display:flex;gap:8px;flex-wrap:wrap;align-items:center;margin:8px 0;font-size:13px'>"
"检测模式：<select id='mbMode' onchange='setMBack({mode:this.value})'><option value='auto'>自动 (硬件中断+压感)</option><option value='irq'>仅硬件中断 (GPIO66)</option><option value='force'>仅压感读数 (I2C)</option></select>"
"马达反馈：<select id='mbHap' onchange='setMBack({hap:parseInt(this.value,10)})'><option value='2'>按下+松开双段 (Taptic Home)</option><option value='1'>仅按下震动</option><option value='0'>关闭震动</option></select>"
"</div>"
"<div style='display:flex;gap:6px;flex-wrap:wrap;align-items:center;margin:8px 0;font-size:13px'>按压力度："
"<button class='sec' style='padding:4px 8px;font-size:12px' onclick='setMBack({hwDownTh:80,hwUpTh:50,swDownTh:80,swUpTh:50})'>轻按 (80/50)</button>"
"<button class='sec' style='padding:4px 8px;font-size:12px' onclick='setMBack({hwDownTh:120,hwUpTh:70,swDownTh:120,swUpTh:70})'>标准 (120/70)</button>"
"<button class='sec' style='padding:4px 8px;font-size:12px' onclick='setMBack({hwDownTh:180,hwUpTh:110,swDownTh:180,swUpTh:110})'>重按 (180/110)</button>"
"</div>"
"<div style='display:flex;gap:6px;flex-wrap:wrap'><button class='open' style='padding:5px 10px;font-size:12px' onclick='setMBack({sim:1})'>模拟按一次 Home</button><button class='sec' style='padding:5px 10px;font-size:12px' onclick='setMBack({reinit:1})'>重连压感芯片</button><button class='sec' style='padding:5px 10px;font-size:12px' onclick='setMBack({scan:1})'>扫描I2C总线</button></div>"
"</div></div>"
"<div class='card'><h2>6. 📶 Wi-Fi 自动保存与开机重连</h2>"
"<div style='padding:10px;border-radius:10px;background:#0f172a'>"
"<div style='display:flex;justify-content:space-between;align-items:center;gap:6px;flex-wrap:wrap'><b>当前连接状态</b><button class='sec' style='padding:4px 8px;font-size:12px' onclick='refreshWifi()'>刷新扫描</button></div>"
"<div class='muted' id='wifiStat' style='margin:6px 0;font-family:monospace;font-size:12px'>读取中...</div>"
"<div style='display:flex;gap:12px;flex-wrap:wrap;align-items:center;margin:8px 0;font-size:13px'>"
"<label><input id='wifiAuto' type='checkbox' checked onchange='wifiPost({autoJoin:this.checked?1:0})'> 开机自动连接已保存 Wi-Fi</label>"
"<button class='sec' style='padding:4px 8px;font-size:12px' onclick='wifiPost({leave:1})'>断开当前 Wi-Fi</button>"
"</div>"
"<div class='muted' style='margin:6px 0'>在 iOS 设置中成功连接过的 Wi-Fi 会自动安全保存到本机（root 0600），下次开机自动重连，无需再输密码。</div>"
"<div id='wifiSaved' style='margin:8px 0'></div>"
"<details style='margin-top:8px'><summary style='cursor:pointer;font-size:13px;color:#38bdf8'>手动连接/保存 Wi-Fi</summary>"
"<div style='display:flex;gap:6px;flex-wrap:wrap;margin-top:8px'>"
"<input id='wSsid' placeholder='Wi-Fi 名称 (SSID)' style='flex:1;min-width:130px;padding:6px;border-radius:8px;border:1px solid #334155;background:#1e293b;color:#f8fafc'>"
"<input id='wPass' type='password' placeholder='密码 (开放网络留空)' style='flex:1;min-width:130px;padding:6px;border-radius:8px;border:1px solid #334155;background:#1e293b;color:#f8fafc'>"
"<button class='open' style='padding:6px 12px;font-size:12px' onclick='wifiConnectNew()'>连接并保存</button>"
"</div></details>"
"</div></div>"
"<div class='card'><h2>7. 📁 电脑传文件 / 壁纸快传</h2>"
"<div id='dropZone' style='border:2px dashed #38bdf8;border-radius:12px;padding:16px;text-align:center;background:#0f172a;cursor:pointer;margin-bottom:10px' onclick=\"document.getElementById('xferInput').click()\" ondragover=\"event.preventDefault();this.style.borderColor='#22c55e'\" ondragleave=\"this.style.borderColor='#38bdf8'\" ondrop=\"event.preventDefault();this.style.borderColor='#38bdf8';uploadTransferFiles(event.dataTransfer.files)\">"
"<div style='font-size:14px;font-weight:600;color:#e0f2fe'>📤 拖拽壁纸/任意文件到这里，或点击选择（支持多选）</div>"
"<div class='muted'>自动保存到 iOS「文件」App → 我的 iPhone → MeizuTransfer</div>"
"<input id='xferInput' type='file' multiple style='display:none' onchange='uploadTransferFiles(this.files)'>"
"</div>"
"<div id='xferMsg' class='muted' style='margin-bottom:8px'></div>"
"<div style='display:flex;justify-content:space-between;align-items:center;margin-bottom:6px'><span class='muted' id='xferDir'>目录读取中...</span><button class='sec' style='padding:4px 8px;font-size:12px' onclick='refreshFiles()'>刷新列表</button></div>"
"<div class='muted' style='margin-bottom:8px'>💡 设壁纸：传完后在手机打开<b>「文件」App → 我的 iPhone → MeizuTransfer</b>，点开图片→左下角分享→<b>「存储图像」</b>或<b>「用作墙纸」</b>（也可手机浏览器打开本页长按缩略图存相册）。</div>"
"<div id='xferList'></div>"
"</div>"
"<div class='card'><div class='muted' id='netInfo'>地址检查中...</div></div>"
"</div><script>"
"const isIOS=/iPhone|iPad|iPod/i.test(navigator.userAgent);let pcForced=false;let curFsDir='/private/var/mobile/Downloads';let curFsParent='';"
"function esc(s){return String(s).replace(/&/g,'&amp;').replace(/</g,'&lt;').replace(/>/g,'&gt;').replace(/\"/g,'&quot;');}"
"function showPcUpload(){pcForced=true;document.getElementById('pcUploadBox').style.display='block';document.getElementById('togglePcLink').style.display='none';}"
"function toggleFsBrowser(){const box=document.getElementById('fbBox');if(box.style.display==='none'){box.style.display='block';openDir(curFsDir);}else{box.style.display='none';}}"
"function openParentDir(){if(curFsParent)openDir(curFsParent);}"
"function openDir(d){const list=document.getElementById('fbList');list.textContent='加载目录中...';fetch('/api/fs?dir='+encodeURIComponent(d)).then(r=>r.json()).then(res=>{"
"if(!res.ok){if(d==='/private/var/mobile/Downloads'){openDir('/private/var/mobile');return;}list.textContent=res.error||'读取目录失败';return;}"
"curFsDir=res.dir;curFsParent=res.parent||'';document.getElementById('fbPath').textContent=res.dir;"
"document.getElementById('fbUpBtn').disabled=!curFsParent;"
"if(!res.entries||!res.entries.length){list.textContent='（空目录）';return;}"
"list.innerHTML=res.entries.map(e=>{const ep=encodeURIComponent(e.path);"
"if(e.isDir){return `<div class='row' style='cursor:pointer' onclick=\"openDir(decodeURIComponent('${ep}'))\"><div>📁 <b>${esc(e.name)}</b></div><span class='muted'>打开 &gt;</span></div>`;}"
"if(e.isIpa){return `<div class='row'><div>📦 <b style='color:#7dd3fc'>${esc(e.name)}</b><div class='muted'>${esc(e.sizeMB)}</div></div><button class='open' onclick=\"installLocal(decodeURIComponent('${ep}'))\">一键安装</button></div>`;}"
"return `<div class='row'><div><span class='muted'>${esc(e.name)} (${esc(e.sizeMB)})</span></div></div>`;"
"}).join('');}).catch(()=>{list.textContent='读取目录请求失败';});}"
"if(isIOS){document.getElementById('pcUploadBox').style.display='none';document.getElementById('togglePcLink').style.display='inline';}else{document.getElementById('browseBtn').className='sec';document.getElementById('instMsg').textContent='提示：可直接从电脑选择 .ipa 上传，也可点击「浏览本机文件选择 .ipa」查看手机目录。';}"
"function jpost(u,o){return fetch(u,{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(o)}).then(r=>r.json());}"
"function refresh(){fetch('/api/status').then(r=>r.json()).then(d=>{"
"document.getElementById('yr').value=d.volumeHudYRatio;document.getElementById('yrv').textContent=Number(d.volumeHudYRatio).toFixed(2);"
"document.getElementById('di').value=String(d.dynamicIslandSubtype);"
"document.getElementById('diy').value=d.dynamicIslandYOffsetV2;document.getElementById('diyv').textContent=Number(d.dynamicIslandYOffsetV2).toFixed(1);"
"const lbox=document.getElementById('localIpas');if(!d.localIpas||!d.localIpas.length){lbox.textContent='未扫描到本机 .ipa（可点击上方「浏览本机文件选择 .ipa」浏览目录）';}"
"else{lbox.innerHTML=d.localIpas.map(x=>`<div class='row'><div><b>${esc(x.name)}</b><div class='muted'>${esc(x.sizeMB)} · ${esc(x.dirHint||'')}</div></div><button class='open' onclick=\"installLocal(decodeURIComponent('${encodeURIComponent(x.path)}'))\">一键安装</button></div>`).join('');}"
"if(isIOS&&!pcForced){document.getElementById('instMsg').textContent='已启用内置文件浏览器（绕开系统文件扩展限制）。也可在电脑浏览器访问 http://'+d.lan_ip+':8088 上传安装。';}"
"document.getElementById('netInfo').textContent='本机管理地址：http://'+d.lan_ip+':8088 （手机内可访问 http://127.0.0.1:8088） | LaunchServices: '+(d.ls_ready?'就绪':'未就绪');"
"const box=document.getElementById('apps');if(!d.apps||!d.apps.length){box.textContent='暂无用户安装的 IPA 应用';return;}"
"box.innerHTML=d.apps.map(a=>`<div class='row'><div><b>${esc(a.name)}</b> <span class='muted'>[${esc(a.arch||'?')}]</span><div class='muted'>${esc(a.bundleId)} (${esc(a.version)})</div></div>`+"
"`<div><button class='open' onclick=\"openApp('${a.bundleId}')\">打开</button><button class='sec' style='padding:6px 10px;font-size:12px;margin-right:6px' onclick=\"reSignAll('${a.bundleId}')\">重签</button><button class='danger' onclick=\"delApp('${a.bundleId}')\">卸载</button></div></div>`).join('');"
"});}"
"function uploadIpa(){const f=document.getElementById('ipa').files[0];const msg=document.getElementById('instMsg');if(!f){alert('请先选择 .ipa 文件');return;}"
"if(!f.size){msg.textContent='Safari 文件选择器返回空文件（iOS 16 无 FileProvider 时的已知限制）。请改用本机下载列表、直链 URL 或电脑浏览器访问局域网地址上传。';return;}"
"const bar=document.getElementById('bar'),fill=bar.firstChild;bar.style.display='block';fill.style.width='0%';msg.textContent='正在上传 '+f.name+' ...';"
"const x=new XMLHttpRequest();x.open('POST','/api/install',true);x.setRequestHeader('Content-Type','application/octet-stream');"
"x.upload.onprogress=e=>{if(e.lengthComputable){const p=Math.round(e.loaded*100/e.total);fill.style.width=p+'%';msg.textContent='上传中 '+p+'% ...';if(p===100)msg.textContent='正在解压、签名并注册到桌面...';}};"
"x.onload=()=>{if(x.status!==200){msg.textContent='HTTP 错误 '+x.status;return;}try{const r=JSON.parse(x.responseText);msg.textContent=r.ok?('安装成功：'+r.name+' ('+r.bundleId+')'):('安装失败：'+r.error);if(r.ok)refresh();}catch(e){msg.textContent='响应解析失败';}};"
"x.onerror=()=>{msg.textContent='上传中断或网络错误';};x.send(f);}"
"function installLocal(p){const msg=document.getElementById('instMsg');msg.textContent='正在从本机路径解压、签名并安装...';jpost('/api/install-local',{path:p}).then(r=>{msg.textContent=r.ok?('安装成功：'+r.name+' ('+r.bundleId+')'):('安装失败：'+r.error);if(r.ok)refresh();}).catch(()=>{msg.textContent='安装请求失败';});}"
"function installUrl(){const u=document.getElementById('ipaUrl').value.trim();if(!u){alert('请输入 .ipa 下载链接');return;}const msg=document.getElementById('instMsg');msg.textContent='正在下载并安装，请稍候...';jpost('/api/install-url',{url:u}).then(r=>{msg.textContent=r.ok?('安装成功：'+r.name+' ('+r.bundleId+')'):('安装失败：'+r.error);if(r.ok)refresh();}).catch(()=>{msg.textContent='下载或安装请求失败';});}"
"let curSourceApps=[];"
"function loadSourcesList(){fetch('/api/sources').then(r=>r.json()).then(d=>{"
"const box=document.getElementById('srcChips');if(!d.sources||!d.sources.length){box.innerHTML='';return;}"
"box.innerHTML=d.sources.map(s=>{const su=encodeURIComponent(s.url);return `<span style='display:inline-flex;align-items:center;gap:4px;background:#0f172a;border:1px solid #475569;border-radius:8px;padding:4px 8px;font-size:12px'><a href='javascript:void(0)' style='color:#93c5fd;text-decoration:none' onclick=\"loadSourceUrl(decodeURIComponent('${su}'))\">${esc(s.name||s.url)}</a><a href='javascript:void(0)' style='color:#f87171;text-decoration:none;margin-left:4px' onclick=\"delSource(decodeURIComponent('${su}'))\">×</a></span>`;}).join('');"
"});}"
"function addAndLoadSource(){const u=document.getElementById('srcUrl').value.trim();if(!u){alert('请输入软件源 JSON 链接');return;}loadSourceUrl(u,true);}"
"function delSource(u){jpost('/api/sources',{action:'remove',url:u}).then(()=>{loadSourcesList();});}"
"function loadSourceUrl(u,saveOnOk){const msg=document.getElementById('srcMsg');msg.textContent='正在拉取并解析软件源，请稍候...';"
"jpost('/api/fetch-source',{url:u}).then(r=>{"
"if(!r.ok){msg.textContent=r.error||'加载失败';return;}"
"curSourceApps=r.apps||[];msg.textContent='已加载：'+(r.sourceName||u)+'（共 '+curSourceApps.length+' 个应用）';"
"document.getElementById('srcFilter').style.display=curSourceApps.length?'block':'none';"
"renderSourceApps();"
"if(saveOnOk){jpost('/api/sources',{action:'add',url:u,name:r.sourceName||''}).then(()=>{loadSourcesList();});}"
"}).catch(()=>{msg.textContent='拉取软件源网络失败';});}"
"function renderSourceApps(){const box=document.getElementById('srcApps');const q=(document.getElementById('srcFilter').value||'').toLowerCase();"
"const list=curSourceApps.filter(a=>!q||(a.name||'').toLowerCase().includes(q)||(a.bundleId||'').toLowerCase().includes(q));"
"if(!list.length){box.innerHTML=curSourceApps.length?'<div class=muted>无匹配应用</div>':'';return;}"
"box.innerHTML=list.slice(0,80).map(a=>{const dl=encodeURIComponent(a.downloadURL);const nm=encodeURIComponent(a.name||'App');"
"return `<div class='row'><div><b>${esc(a.name)}</b> <span class='muted'>v${esc(a.version)}</span><div class='muted'>${esc(a.bundleId)} ${a.subtitle?('· '+esc(a.subtitle)):''}</div></div><button class='open' onclick=\"installFromSource(decodeURIComponent('${dl}'),decodeURIComponent('${nm}'))\">安装</button></div>`;"
"}).join('');}"
"function installFromSource(u,nm){const msg=document.getElementById('srcMsg');msg.textContent='正在后台下载、重签并安装 '+nm+'（大包请耐心等待 10~60 秒）...';"
"jpost('/api/install-url',{url:u}).then(r=>{msg.textContent=r.ok?('安装成功：'+r.name+' ('+r.bundleId+')，如桌面未显示请点下方「刷新桌面」'):('安装失败：'+r.error);if(r.ok)refresh();}).catch(()=>{msg.textContent='下载或安装请求失败';});}"
"function reSignAll(bid){const m=document.getElementById('regMsg');m.textContent='正在升级签名(补全 DER 权限并清理残余)...';jpost('/api/resign',{bundleId:bid||''}).then(r=>{m.textContent=r.ok?('重签完成：'+(r.results||[]).map(x=>x.bundleId+':'+(x.ok?'OK':x.error)).join('；')):('重签失败：'+(r.error||''));if(r.ok)refresh();}).catch(()=>{m.textContent='重签请求失败';});}"
"function reRegisterAll(){const m=document.getElementById('regMsg');m.textContent='正在重新注册全部已安装应用...';jpost('/api/reregister',{}).then(r=>{m.textContent=r.ok?('已完成重新注册（模式: '+(r.type||'User')+'），请返回桌面查看。'):'重新注册失败';if(r.ok)refresh();}).catch(()=>{m.textContent='请求失败';});}"
"function doRespring(){const m=document.getElementById('regMsg');m.textContent='正在刷新桌面（Respring，约 3~5 秒）...';jpost('/api/respring',{}).catch(()=>{});}"
"function openApp(id){jpost('/api/open',{bundleId:id}).then(r=>{if(!r.ok)alert(r.error||'打开失败');});}"
"function delApp(id){if(!confirm('确认卸载 '+id+' ?'))return;jpost('/api/uninstall',{bundleId:id}).then(r=>{refresh();});}"
"function saveCfg(respring){const yr=parseFloat(document.getElementById('yr').value),di=parseInt(document.getElementById('di').value,10),diy=parseFloat(document.getElementById('diy').value);"
"jpost('/api/settings',{volumeHudYRatio:yr,dynamicIslandSubtype:di,dynamicIslandYOffsetV2:diy}).then(r=>{"
"document.getElementById('cfgMsg').textContent=r.ok?'已保存设置':'保存失败';"
"if(respring&&r.ok){document.getElementById('cfgMsg').textContent='正在重载 SpringBoard（约 3~5 秒）...';jpost('/api/respring',{});}"
"});}"
"function renderHw(d){"
"if(d.ring){const r=d.ring;document.getElementById('ringStat').textContent=`状态:stage=${r.stage||'?'} id=${r.id||'?'} 模式=${r.mode||'?'} 当前=${r.active||'?'} 电量=${r.bat||'?'}% 充电=${r.chg||'0'} 音频=${r.peak||'0'} 帧=${r.frames||'0'}`;"
"if(r.color&&r.color.length===6)document.getElementById('rColor').value='#'+r.color;"
"if(r.bright){document.getElementById('rBr').value=r.bright;document.getElementById('rBrV').textContent=r.bright;}"
"if(r.speed){document.getElementById('rSp').value=r.speed;document.getElementById('rSpV').textContent=r.speed;}"
"document.getElementById('rAudio').checked=r.audio!=='0';document.getElementById('rCharge').checked=r.charge!=='0';"
"if(d.coverSync!==undefined)document.getElementById('rCoverSync').checked=!!d.coverSync;"
"const cs=document.getElementById('coverStat');if(cs){if(d.coverHex){cs.innerHTML=`🎨 当前封面色调：<span style=\"display:inline-block;width:12px;height:12px;border-radius:50%;vertical-align:middle;background:#${esc(d.coverHex)};border:1px solid #fff\"></span> <b>#${esc(d.coverHex)}</b> ${d.coverTitle?('('+esc(d.coverTitle)+')'):''}`;}else{cs.textContent=d.coverSync?'🎨 封面取色待命中（播放带封面歌曲自动同步）':'';}}"
"document.getElementById('rChgAlways').checked=r.chargealways==='1';document.getElementById('rMbFlash').checked=r.mbackflash!=='0';}"
"if(d.mback){const m=d.mback;document.getElementById('mbStat').textContent=`状态:stage=${m.stage||'?'} fw=${m.fw||'?'} irq=${m.irq||'?'}(idle=${m.idle||'?'}) force=${m.force||'0'} 已按=${m.presses||'0'}次 hw阈值=${m.hwth||'?'} err=${m.err||'0'}`;"
"document.getElementById('mbEn').checked=m.en!=='0';document.getElementById('mbGate').checked=m.gate==='1';"
"if(m.mode)document.getElementById('mbMode').value=m.mode;if(m.hap!==undefined)document.getElementById('mbHap').value=m.hap;}}"
"function refreshHw(){fetch('/api/hw').then(r=>r.json()).then(renderHw).catch(()=>{});}"
"function pickColor(hex){document.getElementById('rColor').value='#'+hex;setRing({color:hex});}"
"function setRing(o){jpost('/api/ring',o).then(renderHw).catch(()=>{});}"
"function setMBack(o){jpost('/api/mback',o).then(renderHw).catch(()=>{});}"
"function renderWifi(d){if(!d||!d.ok)return;"
"const stMap=['关闭','空闲','扫描中','认证中','关联中','密钥握手','已连接'];"
"document.getElementById('wifiStat').textContent=`状态:${stMap[d.state]||d.state} SSID:${d.ssid||'(未连接)'} IP:${d.ip||'-'} 信号:${d.rssi||0}dBm 频段:${d.freq||0}MHz 守护:${d.guard?'开':'关'}`;"
"document.getElementById('wifiAuto').checked=!!d.autoJoin;"
"const box=document.getElementById('wifiSaved');const list=d.saved||[];"
"if(!list.length){box.innerHTML='<div class=\"muted\">暂无已保存的 Wi-Fi（在系统设置连一次即自动记住）</div>';return;}"
"box.innerHTML=list.map(n=>`<div style='display:flex;justify-content:space-between;align-items:center;padding:6px 8px;margin:4px 0;background:#1e293b;border-radius:8px;gap:6px;flex-wrap:wrap'><span><b>${esc(n.ssid)}</b> <span class='muted'>${n.hasPass?'🔒':'开放'}</span></span><span style='display:flex;gap:6px'><button class='sec' style='padding:3px 8px;font-size:12px' onclick=\"wifiPost({connect:${esc(JSON.stringify(n.ssid))}})\">连接</button><button class='danger' style='padding:3px 8px;font-size:12px' onclick=\"wifiPost({forget:${esc(JSON.stringify(n.ssid))}})\">忘记</button></span></div>`).join('');}"
"function refreshWifi(){fetch('/api/wifi').then(r=>r.json()).then(renderWifi).catch(()=>{});}"
"function wifiPost(o){jpost('/api/wifi',o).then(renderWifi).catch(()=>{});}"
"function wifiConnectNew(){const s=document.getElementById('wSsid').value.trim(),p=document.getElementById('wPass').value;if(!s)return;wifiPost({ssid:s,pass:p});document.getElementById('wPass').value='';}"
"function refreshFiles(){fetch('/api/files').then(r=>r.json()).then(renderFiles).catch(()=>{});}"
"function renderFiles(d){if(!d||!d.ok)return;"
"document.getElementById('xferDir').textContent=(d.inFilesApp?'✅ 已直连「文件」App/MeizuTransfer':'📂 '+d.dir)+'（共 '+(d.files||[]).length+' 个）';"
"const box=document.getElementById('xferList');const fs=d.files||[];"
"if(!fs.length){box.innerHTML='<div class=\"muted\">暂无已传文件，从电脑拖拽壁纸或文件到上方虚线框即可发送。</div>';return;}"
"box.innerHTML=fs.map(f=>{const u='/api/file-get?name='+encodeURIComponent(f.name);"
"const thumb=f.isImage?`<a href='${u}' target='_blank'><img src='${u}' style='width:54px;height:54px;object-fit:cover;border-radius:8px;border:1px solid #334155;flex-shrink:0'></a>`:`<div style='width:54px;height:54px;border-radius:8px;background:#0f172a;display:flex;align-items:center;justify-content:center;font-size:22px;flex-shrink:0'>📄</div>`;"
"return `<div style='display:flex;align-items:center;justify-content:space-between;gap:10px;padding:8px;margin:6px 0;background:#0f172a;border-radius:10px'>`+thumb+`<div style='flex:1;min-width:0;overflow:hidden'><div style='font-size:13px;font-weight:600;white-space:nowrap;overflow:hidden;text-overflow:ellipsis'>${esc(f.name)}</div><div class='muted'>${esc(f.sizeText)}</div></div><div style='display:flex;gap:6px;flex-shrink:0'>${f.isImage?`<button class='open' style='padding:5px 9px;font-size:12px' onclick=\"saveToPhotos(${esc(JSON.stringify(f.name))})\">存相册</button>`:''}<a class='btn' style='padding:5px 9px;font-size:12px;text-decoration:none;background:#334155' href='${u}&dl=1' download='${esc(f.name)}'>下载</a><button class='danger' style='padding:5px 9px;font-size:12px' onclick=\"delTransferFile(${esc(JSON.stringify(f.name))})\">删</button></div></div>`;}).join('');}"
"async function uploadTransferFiles(fileList){const arr=Array.from(fileList||[]);if(!arr.length)return;const msg=document.getElementById('xferMsg');"
"for(let i=0;i<arr.length;i++){const f=arr[i];msg.textContent=`正在上传 (${i+1}/${arr.length})：${f.name} ...`;"
"try{await new Promise((res,rej)=>{const x=new XMLHttpRequest();x.open('POST','/api/file-upload?name='+encodeURIComponent(f.name));"
"x.upload.onprogress=e=>{if(e.lengthComputable)msg.textContent=`正在上传 (${i+1}/${arr.length})：${f.name} ${Math.round(e.loaded*100/e.total)}%`;};"
"x.onload=()=>{try{const r=JSON.parse(x.responseText);if(r.ok)res(r);else rej(r.error||'失败');}catch(e){rej('解析失败');}};"
"x.onerror=()=>rej('网络错误');x.send(f);});}catch(err){msg.textContent='上传失败：'+err;return;}}"
"msg.textContent=`✅ 已成功发送 ${arr.length} 个文件到手机！`;document.getElementById('xferInput').value='';refreshFiles();}"
"function saveToPhotos(name){const msg=document.getElementById('xferMsg');msg.textContent='正在写入系统相册：'+name+' ...';jpost('/api/file-to-photos',{name}).then(r=>{msg.textContent=r.ok?('✅ 已存入「照片」App：'+name):('❌ 存相册失败：'+(r.error||'未知错误'));}).catch(()=>{msg.textContent='请求失败';});}"
"function delTransferFile(name){if(!confirm('删除 '+name+' ?'))return;jpost('/api/file-delete',{name}).then(renderFiles).catch(()=>{});}"
"loadSourcesList();refresh();refreshHw();refreshWifi();refreshFiles();</script></body></html>";
}

static ssize_t writeAll(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    size_t sent = 0;
    while (sent < len) {
        ssize_t w = send(fd, p + sent, len - sent, 0);
        if (w <= 0) return -1;
        sent += (size_t)w;
    }
    return (ssize_t)sent;
}

static void sendResponse(int fd, int code, const char *ct, NSData *body) {
    NSString *hdr = [NSString stringWithFormat:
        @"HTTP/1.1 %d OK\r\nContent-Type: %s\r\nContent-Length: %lu\r\nConnection: close\r\nCache-Control: no-store\r\n\r\n",
        code, ct, (unsigned long)body.length];
    NSData *hd = [hdr dataUsingEncoding:NSUTF8StringEncoding];
    writeAll(fd, hd.bytes, hd.length);
    if (body.length) writeAll(fd, body.bytes, body.length);
}

static void sendJSON(int fd, NSDictionary *obj) {
    NSData *d = [NSJSONSerialization dataWithJSONObject:obj options:0 error:nil];
    if (!d) d = [@"{\"ok\":false}" dataUsingEncoding:NSUTF8StringEncoding];
    sendResponse(fd, 200, "application/json; charset=utf-8", d);
}

static void *handleClient(void *arg) {
    int cfd = (int)(intptr_t)arg;
    @autoreleasepool {
        NSMutableData *hdrBuf = [NSMutableData data];
        uint8_t tmp[4096];
        ssize_t hdrEnd = -1;
        while (hdrBuf.length < 32768) {
            ssize_t r = recv(cfd, tmp, sizeof(tmp), 0);
            if (r <= 0) break;
            [hdrBuf appendBytes:tmp length:(NSUInteger)r];
            NSData *sep = [@"\r\n\r\n" dataUsingEncoding:NSASCIIStringEncoding];
            NSRange rng = [hdrBuf rangeOfData:sep options:0 range:NSMakeRange(0, hdrBuf.length)];
            if (rng.location != NSNotFound) { hdrEnd = (ssize_t)(rng.location + 4); break; }
        }
        if (hdrEnd < 0) { close(cfd); return NULL; }

        NSString *hdrStr = [[NSString alloc] initWithBytes:hdrBuf.bytes length:(NSUInteger)hdrEnd encoding:NSUTF8StringEncoding];
        NSArray *lines = [hdrStr componentsSeparatedByString:@"\r\n"];
        NSArray *reqParts = lines.count ? [lines[0] componentsSeparatedByString:@" "] : nil;
        NSString *method = reqParts.count >= 2 ? reqParts[0] : @"GET";
        NSString *rawTarget = reqParts.count >= 2 ? reqParts[1] : @"/";
        NSRange qRng = [rawTarget rangeOfString:@"?"];
        NSString *path = (qRng.location != NSNotFound) ? [rawTarget substringToIndex:qRng.location] : rawTarget;
        NSString *queryStr = (qRng.location != NSNotFound) ? [rawTarget substringFromIndex:qRng.location + 1] : @"";

        long long contentLen = 0;
        for (NSString *l in lines) {
            NSString *low = [l lowercaseString];
            if ([low hasPrefix:@"content-length:"]) {
                contentLen = [[l substringFromIndex:15] stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceCharacterSet]].longLongValue;
            } else if ([low hasPrefix:@"expect:"] && [low containsString:@"100-continue"]) {
                const char *cont = "HTTP/1.1 100 Continue\r\n\r\n";
                writeAll(cfd, cont, strlen(cont));
            }
        }

        const uint8_t *extraPtr = (const uint8_t *)hdrBuf.bytes + hdrEnd;
        size_t extraLen = hdrBuf.length - (size_t)hdrEnd;

        if ([method isEqualToString:@"GET"] && [path isEqualToString:@"/"]) {
            sendResponse(cfd, 200, "text/html; charset=utf-8", [webPageHTML() dataUsingEncoding:NSUTF8StringEncoding]);
        } else if ([method isEqualToString:@"GET"] && [path isEqualToString:@"/api/fs"]) {
            NSString *dirParam = @"";
            for (NSString *kv in [queryStr componentsSeparatedByString:@"&"]) {
                if ([kv hasPrefix:@"dir="]) {
                    NSString *val = [[kv substringFromIndex:4] stringByReplacingOccurrencesOfString:@"+" withString:@" "];
                    dirParam = [val stringByRemovingPercentEncoding] ?: @"";
                    break;
                }
            }
            sendJSON(cfd, listDirEntries(dirParam));
        } else if ([method isEqualToString:@"GET"] && [path isEqualToString:@"/api/sources"]) {
            pthread_mutex_lock(&gOpLock);
            NSArray *srcs = loadSavedSources();
            pthread_mutex_unlock(&gOpLock);
            sendJSON(cfd, @{@"ok": @YES, @"sources": srcs});
        } else if ([method isEqualToString:@"GET"] && [path isEqualToString:@"/api/inspect-app"]) {
            NSString *bidParam = @"";
            for (NSString *kv in [queryStr componentsSeparatedByString:@"&"]) {
                if ([kv hasPrefix:@"bundleId="]) {
                    NSString *val = [[kv substringFromIndex:9] stringByReplacingOccurrencesOfString:@"+" withString:@" "];
                    bidParam = [val stringByRemovingPercentEncoding] ?: @"";
                    break;
                }
            }
            sendJSON(cfd, inspectAppReport(bidParam));
        } else if ([method isEqualToString:@"GET"] && [path isEqualToString:@"/health"]) {
            sendJSON(cfd, @{@"ok": @YES, @"lan_ip": currentLanIP(), @"ls_ready": @(gWorkspace != nil)});
        } else if ([method isEqualToString:@"GET"] && [path isEqualToString:@"/api/diag/oslog"]) {
            NSString *q = d448QueryValue(queryStr, @"q");
            NSInteger mx = [d448QueryValue(queryStr, @"max") integerValue];
            NSString *txt = diagQueryOsLog(q, mx);
            sendResponse(cfd, 200, "text/plain; charset=utf-8", [txt dataUsingEncoding:NSUTF8StringEncoding]);
        } else if ([method isEqualToString:@"GET"] && [path isEqualToString:@"/api/read"]) {
            NSString *readPath = d448QueryValue(queryStr, @"path");
            long long readMax = [d448QueryValue(queryStr, @"max") longLongValue];
            sendJSON(cfd, d448ReadFile(readPath, readMax));
        } else if ([method isEqualToString:@"GET"] && [path isEqualToString:@"/api/ls"]) {
            sendJSON(cfd, d448LSProxy(d448QueryValue(queryStr, @"bundleId")));
        } else if ([method isEqualToString:@"GET"] && [path isEqualToString:@"/api/scan-apps"]) {
            sendJSON(cfd, d448ScanApps());
        } else if ([method isEqualToString:@"GET"] && [path isEqualToString:@"/api/files"]) {
            sendJSON(cfd, listTransferFilesPayload());
        } else if ([method isEqualToString:@"GET"] && [path isEqualToString:@"/api/file-get"]) {
            NSString *fn = sanitizeTransferName(d448QueryValue(queryStr, @"name"));
            BOOL dl = [d448QueryValue(queryStr, @"dl") isEqualToString:@"1"];
            if (fn.length == 0) {
                sendResponse(cfd, 400, "text/plain", [@"Bad filename" dataUsingEncoding:NSUTF8StringEncoding]);
            } else {
                NSString *full = [transferBaseDir() stringByAppendingPathComponent:fn];
                streamFileResponse(cfd, full, fn, dl);
            }
        } else if ([method isEqualToString:@"GET"] && [path isEqualToString:@"/api/wifi"]) {
            sendJSON(cfd, wifiApiPayload(YES));
        } else if ([method isEqualToString:@"GET"] && [path isEqualToString:@"/api/hw"]) {
            NSString *rr = hwSysctlRead("kern.meizu_ring");
            NSString *mr = hwSysctlRead("kern.meizu_mback");
            pthread_mutex_lock(&gCoverLock);
            NSString *ch = gCoverHex ?: @"";
            NSString *ct = gCoverTitle ?: @"";
            pthread_mutex_unlock(&gCoverLock);
            sendJSON(cfd, @{
                @"ok": @YES,
                @"ringRaw": rr,
                @"mbackRaw": mr,
                @"ring": hwParseKV(rr),
                @"mback": hwParseKV(mr),
                @"coverSync": @(gCoverSyncEnabled ? YES : NO),
                @"coverHex": ch,
                @"coverTitle": ct
            });
        } else if ([method isEqualToString:@"GET"] && [path isEqualToString:@"/api/status"]) {
            NSDictionary *prefs = loadCompatPrefs();
            NSDictionary *saved = loadInstalledAppsMap();
            NSMutableArray *list = [NSMutableArray array];
            for (NSString *bid in saved) {
                NSDictionary *r = saved[bid];
                NSString *ap = r[@"appPath"];
                NSDictionary *ai = ap.length ? [NSDictionary dictionaryWithContentsOfFile:[ap stringByAppendingPathComponent:@"Info.plist"]] : nil;
                NSString *ex = ai[@"CFBundleExecutable"];
                NSString *arch = (ap.length && ex.length) ? machoArchTag([ap stringByAppendingPathComponent:ex]) : @"unknown";
                NSString *minOS = ai[@"MinimumOSVersion"] ?: @"";
                [list addObject:@{
                    @"bundleId": bid,
                    @"name": r[@"name"] ?: bid,
                    @"version": r[@"version"] ?: @"1.0",
                    @"arch": arch,
                    @"minOS": minOS
                }];
            }
            sendJSON(cfd, @{
                @"ok": @YES,
                @"lan_ip": currentLanIP(),
                @"ls_ready": @(gWorkspace != nil),
                @"volumeHudYRatio": prefs[@"VolumeHudYRatio"] ?: @(0.39),
                @"dynamicIslandSubtype": prefs[@"DynamicIslandSubtype"] ?: @(2556),
                @"dynamicIslandYOffsetV2": prefs[@"DynamicIslandYOffsetV2"] ?: @(-5.0),
                @"localIpas": scanLocalIpas(),
                @"apps": list
            });
        } else if ([method isEqualToString:@"POST"] && [path isEqualToString:@"/api/file-upload"]) {
            NSString *fn = sanitizeTransferName(d448QueryValue(queryStr, @"name"));
            if (fn.length == 0) {
                sendJSON(cfd, @{@"ok": @NO, @"error": @"文件名无效"});
                close(cfd); return NULL;
            }
            if (contentLen < 0 || contentLen > 512LL * 1024LL * 1024LL) {
                sendJSON(cfd, @{@"ok": @NO, @"error": @"文件大小超出限制（最大 512 MB）"});
                close(cfd); return NULL;
            }
            NSString *dir = transferBaseDir();
            NSString *dst = [dir stringByAppendingPathComponent:fn];
            NSString *tmpPath = [dst stringByAppendingString:@".part"];
            FILE *wf = fopen(tmpPath.fileSystemRepresentation, "wb");
            if (!wf) {
                sendJSON(cfd, @{@"ok": @NO, @"error": @"无法写入手机目录"});
                close(cfd); return NULL;
            }
            long long written = 0;
            if (extraLen > 0 && contentLen > 0) {
                size_t take = (long long)extraLen > contentLen ? (size_t)contentLen : extraLen;
                fwrite(extraPtr, 1, take, wf);
                written += (long long)take;
            }
            uint8_t sbuf[32768];
            while (written < contentLen) {
                size_t want = (contentLen - written) > (long long)sizeof(sbuf) ? sizeof(sbuf) : (size_t)(contentLen - written);
                ssize_t r = recv(cfd, sbuf, want, 0);
                if (r <= 0) break;
                fwrite(sbuf, 1, (size_t)r, wf);
                written += r;
            }
            fclose(wf);
            if (written != contentLen) {
                unlink(tmpPath.fileSystemRepresentation);
                sendJSON(cfd, @{@"ok": @NO, @"error": @"文件传输中断或不完整"});
            } else {
                chmod(tmpPath.fileSystemRepresentation, 0644);
                chown(tmpPath.fileSystemRepresentation, 501, 501);
                rename(tmpPath.fileSystemRepresentation, dst.fileSystemRepresentation);
                sync();
                klog("MEIZU FILES: uploaded \"%s\" (%lld bytes) -> %s", fn.UTF8String, written, dir.UTF8String);
                NSMutableDictionary *resp = [listTransferFilesPayload() mutableCopy];
                resp[@"uploaded"] = fn;
                resp[@"path"] = dst;
                sendJSON(cfd, resp);
            }
        } else if ([method isEqualToString:@"POST"] && [path isEqualToString:@"/api/install"]) {
            if (contentLen <= 0 || contentLen > 512LL * 1024LL * 1024LL) {
                sendJSON(cfd, @{@"ok": @NO, @"error": @"上传文件大小无效"});
                close(cfd); return NULL;
            }
            FILE *wf = fopen(UPLOAD_TMP_IPA, "wb");
            if (!wf) {
                sendJSON(cfd, @{@"ok": @NO, @"error": @"无法创建临时文件"});
                close(cfd); return NULL;
            }
            long long written = 0;
            if (extraLen > 0) {
                size_t take = (long long)extraLen > contentLen ? (size_t)contentLen : extraLen;
                fwrite(extraPtr, 1, take, wf);
                written += (long long)take;
            }
            uint8_t sbuf[32768];
            while (written < contentLen) {
                size_t want = (contentLen - written) > (long long)sizeof(sbuf) ? sizeof(sbuf) : (size_t)(contentLen - written);
                ssize_t r = recv(cfd, sbuf, want, 0);
                if (r <= 0) break;
                fwrite(sbuf, 1, (size_t)r, wf);
                written += r;
            }
            fclose(wf);
            if (written != contentLen) {
                unlink(UPLOAD_TMP_IPA);
                sendJSON(cfd, @{@"ok": @NO, @"error": @"文件接收不完整"});
            } else {
                pthread_mutex_lock(&gOpLock);
                NSDictionary *res = installIpaFromFile(@UPLOAD_TMP_IPA);
                unlink(UPLOAD_TMP_IPA);
                pthread_mutex_unlock(&gOpLock);
                sendJSON(cfd, res);
            }
        } else {
            NSMutableData *body = [NSMutableData data];
            if (extraLen > 0) [body appendBytes:extraPtr length:(contentLen > 0 && (long long)extraLen > contentLen) ? (NSUInteger)contentLen : extraLen];
            while ((long long)body.length < contentLen && contentLen < 1048576) {
                ssize_t r = recv(cfd, tmp, sizeof(tmp), 0);
                if (r <= 0) break;
                [body appendBytes:tmp length:(NSUInteger)r];
            }
            NSDictionary *j = body.length ? [NSJSONSerialization JSONObjectWithData:body options:0 error:nil] : @{};
            if (![j isKindOfClass:[NSDictionary class]]) j = @{};

            if ([method isEqualToString:@"POST"] && [path isEqualToString:@"/api/install-local"]) {
                NSString *lp = normalizeAllowedPath(j[@"path"]);
                struct stat st;
                if (!lp ||
                    ![[[lp pathExtension] lowercaseString] isEqualToString:@"ipa"] ||
                    lstat(lp.fileSystemRepresentation, &st) != 0 ||
                    !S_ISREG(st.st_mode) || st.st_size <= 1024) {
                    sendJSON(cfd, @{@"ok": @NO, @"error": @"本机 IPA 路径无效或文件不存在"});
                } else {
                    pthread_mutex_lock(&gOpLock);
                    NSDictionary *res = installIpaFromFile(lp);
                    pthread_mutex_unlock(&gOpLock);
                    sendJSON(cfd, res);
                }
            } else if ([method isEqualToString:@"POST"] && [path isEqualToString:@"/api/install-url"]) {
                NSString *urlStr = j[@"url"];
                NSURL *u = ([urlStr isKindOfClass:[NSString class]] &&
                            ([urlStr hasPrefix:@"http://"] || [urlStr hasPrefix:@"https://"])) ?
                           [NSURL URLWithString:urlStr] : nil;
                if (!u || !u.host.length) {
                    sendJSON(cfd, @{@"ok": @NO, @"error": @"URL 格式无效（仅支持 http:// 或 https://）"});
                } else {
                    NSString *dlTmp = @UPLOAD_TMP_IPA ".dl";
                    unlink(dlTmp.fileSystemRepresentation);
                    dispatch_semaphore_t sem = dispatch_semaphore_create(0);
                    __block BOOL dlOk = NO;
                    __block NSString *dlErr = nil;
                    NSURLSessionDownloadTask *task = [[NSURLSession sharedSession] downloadTaskWithURL:u completionHandler:^(NSURL *location, NSURLResponse *response, NSError *error) {
                        if (error) {
                            dlErr = [NSString stringWithFormat:@"下载失败: %@", error.localizedDescription];
                        } else if ([response isKindOfClass:[NSHTTPURLResponse class]] &&
                                   (((NSHTTPURLResponse *)response).statusCode < 200 || ((NSHTTPURLResponse *)response).statusCode >= 300)) {
                            dlErr = [NSString stringWithFormat:@"HTTP 下载失败: %ld", (long)((NSHTTPURLResponse *)response).statusCode];
                        } else if (!location) {
                            dlErr = @"下载未返回临时文件";
                        } else {
                            NSFileManager *fm = [NSFileManager defaultManager];
                            [fm removeItemAtPath:dlTmp error:nil];
                            NSError *cpErr = nil;
                            if (![fm copyItemAtURL:location toURL:[NSURL fileURLWithPath:dlTmp] error:&cpErr]) {
                                dlErr = [NSString stringWithFormat:@"保存下载文件失败: %@", cpErr.localizedDescription];
                            } else {
                                struct stat st;
                                if (lstat(dlTmp.fileSystemRepresentation, &st) != 0 || st.st_size <= 1024) {
                                    dlErr = @"下载文件过小或无效";
                                    unlink(dlTmp.fileSystemRepresentation);
                                } else {
                                    dlOk = YES;
                                }
                            }
                        }
                        dispatch_semaphore_signal(sem);
                    }];
                    [task resume];
                    if (dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 300LL * NSEC_PER_SEC)) != 0) {
                        [task cancel];
                        unlink(dlTmp.fileSystemRepresentation);
                        sendJSON(cfd, @{@"ok": @NO, @"error": @"下载超时（300 秒）"});
                    } else if (!dlOk) {
                        unlink(dlTmp.fileSystemRepresentation);
                        sendJSON(cfd, @{@"ok": @NO, @"error": dlErr ?: @"下载失败"});
                    } else {
                        pthread_mutex_lock(&gOpLock);
                        NSDictionary *res = installIpaFromFile(dlTmp);
                        unlink(dlTmp.fileSystemRepresentation);
                        pthread_mutex_unlock(&gOpLock);
                        sendJSON(cfd, res);
                    }
                }
            } else if ([method isEqualToString:@"POST"] && [path isEqualToString:@"/api/fetch-source"]) {
                sendJSON(cfd, fetchRepoSourceJSON(j[@"url"]));
            } else if ([method isEqualToString:@"POST"] && [path isEqualToString:@"/api/sources"]) {
                NSString *act = [j[@"action"] isKindOfClass:[NSString class]] ? j[@"action"] : @"add";
                NSString *urlStr = [j[@"url"] isKindOfClass:[NSString class]] ? j[@"url"] : @"";
                NSString *sName = [j[@"name"] isKindOfClass:[NSString class]] ? j[@"name"] : @"";
                pthread_mutex_lock(&gOpLock);
                NSMutableArray *srcs = loadSavedSources();
                if ([act isEqualToString:@"remove"]) {
                    NSMutableArray *kept = [NSMutableArray array];
                    for (NSDictionary *item in srcs) {
                        if (![item[@"url"] isEqualToString:urlStr]) [kept addObject:item];
                    }
                    saveSavedSources(kept);
                    srcs = kept;
                } else if (urlStr.length && ([urlStr hasPrefix:@"http://"] || [urlStr hasPrefix:@"https://"])) {
                    BOOL exists = NO;
                    for (NSUInteger i = 0; i < srcs.count; i++) {
                        if ([srcs[i][@"url"] isEqualToString:urlStr]) {
                            if (sName.length) srcs[i] = @{@"url": urlStr, @"name": sName};
                            exists = YES;
                            break;
                        }
                    }
                    if (!exists) [srcs addObject:@{@"url": urlStr, @"name": sName.length ? sName : urlStr}];
                    saveSavedSources(srcs);
                }
                pthread_mutex_unlock(&gOpLock);
                sendJSON(cfd, @{@"ok": @YES, @"sources": srcs});
            } else if ([method isEqualToString:@"POST"] && [path isEqualToString:@"/api/resign"]) {
                NSString *targetBid = [j[@"bundleId"] isKindOfClass:[NSString class]] ? j[@"bundleId"] : @"";
                pthread_mutex_lock(&gOpLock);
                NSMutableDictionary *saved = loadInstalledAppsMap();
                NSArray *targets = targetBid.length ? @[targetBid] : [saved allKeys];
                NSMutableArray *results = [NSMutableArray array];
                for (NSString *bid in targets) {
                    NSDictionary *rec = saved[bid];
                    NSString *ap = rec[@"appPath"];
                    NSString *dp = rec[@"dataPath"];
                    if (!ap.length || !dp.length || ![[NSFileManager defaultManager] fileExistsAtPath:ap]) {
                        [results addObject:@{@"bundleId": bid, @"ok": @NO, @"error": @"应用目录不存在"}];
                        continue;
                    }
                    NSString *err = nil;
                    BOOL ok = signAppBundle(ap, &err);
                    if (ok) {
                        chownMobileRecursive(ap, 0644, 0755);
                        ok = registerBundleAt(ap, dp, nil, nil, &err);
                    }
                    [results addObject:@{@"bundleId": bid, @"name": rec[@"name"] ?: bid, @"ok": @(ok), @"error": err ?: @""}];
                }
                pthread_mutex_unlock(&gOpLock);
                sendJSON(cfd, @{@"ok": @YES, @"results": results});
            } else if ([method isEqualToString:@"POST"] && [path isEqualToString:@"/api/reregister"]) {
                NSString *reqType = j[@"type"];
                pthread_mutex_lock(&gOpLock);
                if ([reqType isEqualToString:@"User"] || [reqType isEqualToString:@"System"]) {
                    installerSetRegType(reqType);
                }
                reregisterSavedApps();
                NSString *curType = installerRegType();
                pthread_mutex_unlock(&gOpLock);
                sendJSON(cfd, @{@"ok": @YES, @"type": curType});
            } else if ([method isEqualToString:@"POST"] && [path isEqualToString:@"/api/open"]) {
                NSString *bid = j[@"bundleId"];
                BOOL ok = NO;
                int sbsRc = -1;
                if (bid.length) {
                    if (gWorkspace) ok = [gWorkspace openApplicationWithBundleID:bid];
                    if (!ok) {
                        void *sbs = dlopen("/System/Library/PrivateFrameworks/SpringBoardServices.framework/SpringBoardServices", RTLD_LAZY);
                        typedef int (*sbs_launch_fn)(CFStringRef, Boolean);
                        sbs_launch_fn fn = sbs ? (sbs_launch_fn)dlsym(sbs, "SBSLaunchApplicationWithIdentifier") : NULL;
                        if (fn) {
                            sbsRc = fn((__bridge CFStringRef)bid, false);
                            if (sbsRc == 0) ok = YES;
                        }
                    }
                    klog("MEIZU INSTALLER: open %s -> ok=%d sbs=%d", bid.UTF8String, ok ? 1 : 0, sbsRc);
                }
                NSString *errMsg = ok ? @"" : [NSString stringWithFormat:@"启动应用失败 (sbs=%d)", sbsRc];
                sendJSON(cfd, @{@"ok": @(ok), @"error": errMsg});
            } else if ([method isEqualToString:@"POST"] && [path isEqualToString:@"/api/uninstall"]) {
                NSString *bid = j[@"bundleId"];
                pthread_mutex_lock(&gOpLock);
                NSMutableDictionary *saved = loadInstalledAppsMap();
                NSDictionary *rec = bid.length ? saved[bid] : nil;
                if (rec) {
                    NSString *ap = rec[@"appPath"], *dp = rec[@"dataPath"];
                    if (gWorkspace && ap.length) [gWorkspace unregisterApplication:[NSURL fileURLWithPath:ap]];
                    NSFileManager *fm = [NSFileManager defaultManager];
                    if (ap.length) [fm removeItemAtPath:[ap stringByDeletingLastPathComponent] error:nil];
                    if (dp.length) [fm removeItemAtPath:dp error:nil];
                    [saved removeObjectForKey:bid];
                    saveInstalledAppsMap(saved);
                    klog("MEIZU INSTALLER: uninstalled %s", bid.UTF8String);
                }
                pthread_mutex_unlock(&gOpLock);
                sendJSON(cfd, @{@"ok": @(rec != nil)});
            } else if ([method isEqualToString:@"POST"] && [path isEqualToString:@"/api/settings"]) {
                pthread_mutex_lock(&gOpLock);
                NSMutableDictionary *prefs = loadCompatPrefs();
                if ([j[@"volumeHudYRatio"] isKindOfClass:[NSNumber class]]) {
                    double r = [j[@"volumeHudYRatio"] doubleValue];
                    if (r < 0.20) r = 0.20;
                    if (r > 0.72) r = 0.72;
                    prefs[@"VolumeHudYRatio"] = @(r);
                }
                if ([j[@"dynamicIslandSubtype"] isKindOfClass:[NSNumber class]]) {
                    long st = [j[@"dynamicIslandSubtype"] longValue];
                    prefs[@"DynamicIslandSubtype"] = @(st);
                    applyDynamicIslandSetting(st);
                }
                if ([j[@"dynamicIslandYOffsetV2"] isKindOfClass:[NSNumber class]]) {
                    double dy = [j[@"dynamicIslandYOffsetV2"] doubleValue];
                    if (dy < -10.0) dy = -10.0;
                    if (dy > 4.0) dy = 4.0;
                    prefs[@"DynamicIslandYOffsetV2"] = @(dy);
                }
                BOOL ok = saveCompatPrefs(prefs);
                pthread_mutex_unlock(&gOpLock);
                sendJSON(cfd, @{@"ok": @(ok)});
            } else if ([method isEqualToString:@"POST"] && [path isEqualToString:@"/api/respring"]) {
                BOOL ok = respringSpringBoard();
                sendJSON(cfd, @{@"ok": @(ok)});
            } else if ([method isEqualToString:@"POST"] && [path isEqualToString:@"/api/file-to-photos"]) {
                NSString *fn = sanitizeTransferName(j[@"name"]);
                if (fn.length == 0) {
                    sendJSON(cfd, @{@"ok": @NO, @"error": @"文件名无效"});
                } else {
                    NSString *full = [transferBaseDir() stringByAppendingPathComponent:fn];
                    pthread_mutex_lock(&gOpLock);
                    NSDictionary *res = saveImageFileToPhotos(full);
                    pthread_mutex_unlock(&gOpLock);
                    sendJSON(cfd, res);
                }
            } else if ([method isEqualToString:@"POST"] && [path isEqualToString:@"/api/file-delete"]) {
                NSString *fn = sanitizeTransferName(j[@"name"]);
                if (fn.length > 0) {
                    NSString *dst = [transferBaseDir() stringByAppendingPathComponent:fn];
                    unlink(dst.fileSystemRepresentation);
                    sync();
                    klog("MEIZU FILES: deleted \"%s\"", fn.UTF8String);
                }
                sendJSON(cfd, listTransferFilesPayload());
            } else if ([method isEqualToString:@"POST"] && [path isEqualToString:@"/api/wifi"]) {
                if ([j[@"autoJoin"] isKindOfClass:[NSNumber class]]) {
                    pthread_mutex_lock(&gWifiLock);
                    NSMutableDictionary *prefs = loadWifiPrefsLocked();
                    prefs[@"autoJoin"] = @([j[@"autoJoin"] intValue] ? YES : NO);
                    saveWifiPrefsLocked(prefs);
                    pthread_mutex_unlock(&gWifiLock);
                    if ([j[@"autoJoin"] intValue]) gWifiUserPaused = 0;
                }
                if ([j[@"leave"] boolValue]) {
                    gWifiUserPaused = 1;
                    wifiSysctlCmd(@"leave");
                }
                if ([j[@"forget"] isKindOfClass:[NSString class]]) {
                    NSString *target = j[@"forget"];
                    pthread_mutex_lock(&gWifiLock);
                    NSMutableDictionary *prefs = loadWifiPrefsLocked();
                    NSMutableArray *nets = prefs[@"networks"];
                    for (NSInteger i = (NSInteger)nets.count - 1; i >= 0; i--) {
                        NSDictionary *e = nets[i];
                        if ([e isKindOfClass:[NSDictionary class]] && [e[@"ssid"] isEqualToString:target]) {
                            [nets removeObjectAtIndex:(NSUInteger)i];
                        }
                    }
                    prefs[@"networks"] = nets;
                    saveWifiPrefsLocked(prefs);
                    pthread_mutex_unlock(&gWifiLock);
                    klog("MEIZU WIFI: forgot network \"%s\"", target.UTF8String);
                }
                if ([j[@"connect"] isKindOfClass:[NSString class]]) {
                    NSString *target = j[@"connect"];
                    NSString *shex = nil, *phex = @"-";
                    pthread_mutex_lock(&gWifiLock);
                    NSMutableDictionary *prefs = loadWifiPrefsLocked();
                    for (NSDictionary *e in prefs[@"networks"]) {
                        if ([e isKindOfClass:[NSDictionary class]] && [e[@"ssid"] isEqualToString:target]) {
                            shex = e[@"ssidHex"];
                            phex = e[@"passHex"] ?: @"-";
                            break;
                        }
                    }
                    pthread_mutex_unlock(&gWifiLock);
                    if (shex.length > 0) {
                        gWifiUserPaused = 0;
                        wifiSysctlCmd([NSString stringWithFormat:@"join_hex %@ %@", shex, phex]);
                        klog("MEIZU WIFI: UI connect saved \"%s\"", target.UTF8String);
                    }
                }
                if ([j[@"ssid"] isKindOfClass:[NSString class]] && [j[@"ssid"] length] > 0) {
                    NSString *shex = wifiHexEncodeString(j[@"ssid"]);
                    NSString *phex = ([j[@"pass"] isKindOfClass:[NSString class]] && [j[@"pass"] length] > 0)
                        ? wifiHexEncodeString(j[@"pass"]) : @"-";
                    gWifiUserPaused = 0;
                    wifiSysctlCmd([NSString stringWithFormat:@"join_hex %@ %@", shex, phex]);
                    klog("MEIZU WIFI: UI connect new \"%s\"", [j[@"ssid"] UTF8String]);
                }
                sendJSON(cfd, wifiApiPayload(NO));
            } else if ([method isEqualToString:@"POST"] && [path isEqualToString:@"/api/ring"]) {
                pthread_mutex_lock(&gOpLock);
                NSMutableDictionary *hp = loadHwPrefs();
                NSMutableDictionary *rp = [hp[@"ring"] isKindOfClass:[NSDictionary class]] ? [hp[@"ring"] mutableCopy] : [NSMutableDictionary dictionary];
                BOOL save = NO;
                if ([j[@"cmd"] isKindOfClass:[NSString class]]) {
                    hwSysctlCmd("kern.meizu_ring", j[@"cmd"]);
                }
                if ([j[@"color"] isKindOfClass:[NSString class]]) {
                    NSString *c = [j[@"color"] stringByReplacingOccurrencesOfString:@"#" withString:@""];
                    hwSysctlCmd("kern.meizu_ring", [NSString stringWithFormat:@"color %@", c]);
                    rp[@"color"] = c; save = YES;
                }
                if ([j[@"bright"] isKindOfClass:[NSNumber class]]) {
                    int b = [j[@"bright"] intValue];
                    hwSysctlCmd("kern.meizu_ring", [NSString stringWithFormat:@"bright %d", b]);
                    rp[@"bright"] = @(b); save = YES;
                }
                if ([j[@"speed"] isKindOfClass:[NSNumber class]]) {
                    int s = [j[@"speed"] intValue];
                    hwSysctlCmd("kern.meizu_ring", [NSString stringWithFormat:@"speed %d", s]);
                    rp[@"speed"] = @(s); save = YES;
                }
                if ([j[@"audio"] isKindOfClass:[NSNumber class]]) {
                    int v = [j[@"audio"] intValue] ? 1 : 0;
                    hwSysctlCmd("kern.meizu_ring", [NSString stringWithFormat:@"audio %d", v]);
                    rp[@"audio"] = @(v); save = YES;
                }
                if ([j[@"coverSync"] isKindOfClass:[NSNumber class]]) {
                    int v = [j[@"coverSync"] intValue] ? 1 : 0;
                    gCoverSyncEnabled = v;
                    if (!v) hwSysctlCmd("kern.meizu_ring", @"musiccolor off");
                    rp[@"coverSync"] = @(v); save = YES;
                }
                if ([j[@"charge"] isKindOfClass:[NSNumber class]]) {
                    int v = [j[@"charge"] intValue] ? 1 : 0;
                    hwSysctlCmd("kern.meizu_ring", [NSString stringWithFormat:@"charge %d", v]);
                    rp[@"charge"] = @(v); save = YES;
                }
                if ([j[@"chargealways"] isKindOfClass:[NSNumber class]]) {
                    int v = [j[@"chargealways"] intValue] ? 1 : 0;
                    hwSysctlCmd("kern.meizu_ring", [NSString stringWithFormat:@"chargealways %d", v]);
                    rp[@"chargealways"] = @(v); save = YES;
                }
                if ([j[@"democharge"] boolValue]) hwSysctlCmd("kern.meizu_ring", @"democharge");
                if ([j[@"mbackflash"] isKindOfClass:[NSNumber class]]) {
                    int v = [j[@"mbackflash"] intValue] ? 1 : 0;
                    hwSysctlCmd("kern.meizu_ring", [NSString stringWithFormat:@"mbackflash %d", v]);
                    rp[@"mbackflash"] = @(v); save = YES;
                }
                if ([j[@"mode"] isKindOfClass:[NSString class]]) {
                    NSString *m = j[@"mode"];
                    hwSysctlCmd("kern.meizu_ring", [NSString stringWithFormat:@"mode %@", m]);
                    rp[@"mode"] = m; save = YES;
                }
                if ([j[@"pulse"] boolValue]) hwSysctlCmd("kern.meizu_ring", @"pulse");
                if ([j[@"reinit"] boolValue]) hwSysctlCmd("kern.meizu_ring", @"reinit");
                if (save) { hp[@"ring"] = rp; saveHwPrefs(hp); }
                NSString *rr = hwSysctlRead("kern.meizu_ring");
                NSString *mr = hwSysctlRead("kern.meizu_mback");
                pthread_mutex_unlock(&gOpLock);
                pthread_mutex_lock(&gCoverLock);
                NSString *ch2 = gCoverHex ?: @"";
                NSString *ct2 = gCoverTitle ?: @"";
                pthread_mutex_unlock(&gCoverLock);
                sendJSON(cfd, @{@"ok": @YES, @"ringRaw": rr, @"mbackRaw": mr, @"ring": hwParseKV(rr), @"mback": hwParseKV(mr), @"coverSync": @(gCoverSyncEnabled ? YES : NO), @"coverHex": ch2, @"coverTitle": ct2});
            } else if ([method isEqualToString:@"POST"] && [path isEqualToString:@"/api/mback"]) {
                pthread_mutex_lock(&gOpLock);
                NSMutableDictionary *hp = loadHwPrefs();
                NSMutableDictionary *mp = [hp[@"mback"] isKindOfClass:[NSDictionary class]] ? [hp[@"mback"] mutableCopy] : [NSMutableDictionary dictionary];
                BOOL save = NO;
                if ([j[@"cmd"] isKindOfClass:[NSString class]]) {
                    hwSysctlCmd("kern.meizu_mback", j[@"cmd"]);
                }
                if ([j[@"en"] isKindOfClass:[NSNumber class]]) {
                    int v = [j[@"en"] intValue] ? 1 : 0;
                    hwSysctlCmd("kern.meizu_mback", [NSString stringWithFormat:@"en %d", v]);
                    mp[@"en"] = @(v); save = YES;
                }
                if ([j[@"mode"] isKindOfClass:[NSString class]]) {
                    NSString *m = j[@"mode"];
                    hwSysctlCmd("kern.meizu_mback", [NSString stringWithFormat:@"mode %@", m]);
                    mp[@"mode"] = m; save = YES;
                }
                if ([j[@"gate"] isKindOfClass:[NSNumber class]]) {
                    int v = [j[@"gate"] intValue] ? 1 : 0;
                    hwSysctlCmd("kern.meizu_mback", [NSString stringWithFormat:@"gate %d", v]);
                    mp[@"gate"] = @(v); save = YES;
                }
                if ([j[@"hap"] isKindOfClass:[NSNumber class]]) {
                    int v = [j[@"hap"] intValue];
                    hwSysctlCmd("kern.meizu_mback", [NSString stringWithFormat:@"hap %d", v]);
                    mp[@"hap"] = @(v); save = YES;
                }
                if ([j[@"swDownTh"] isKindOfClass:[NSNumber class]] && [j[@"swUpTh"] isKindOfClass:[NSNumber class]]) {
                    int d = [j[@"swDownTh"] intValue], u = [j[@"swUpTh"] intValue];
                    hwSysctlCmd("kern.meizu_mback", [NSString stringWithFormat:@"th %d %d", d, u]);
                    mp[@"swDownTh"] = @(d); mp[@"swUpTh"] = @(u); save = YES;
                }
                if ([j[@"hwDownTh"] isKindOfClass:[NSNumber class]] && [j[@"hwUpTh"] isKindOfClass:[NSNumber class]]) {
                    int d = [j[@"hwDownTh"] intValue], u = [j[@"hwUpTh"] intValue];
                    hwSysctlCmd("kern.meizu_mback", [NSString stringWithFormat:@"hwth %d %d", d, u]);
                    mp[@"hwDownTh"] = @(d); mp[@"hwUpTh"] = @(u); save = YES;
                }
                if ([j[@"sim"] boolValue]) hwSysctlCmd("kern.meizu_mback", @"sim");
                if ([j[@"scan"] boolValue]) hwSysctlCmd("kern.meizu_mback", @"scan");
                if ([j[@"reinit"] boolValue]) hwSysctlCmd("kern.meizu_mback", @"reinit");
                if (save) { hp[@"mback"] = mp; saveHwPrefs(hp); }
                NSString *rr = hwSysctlRead("kern.meizu_ring");
                NSString *mr = hwSysctlRead("kern.meizu_mback");
                pthread_mutex_unlock(&gOpLock);
                sendJSON(cfd, @{@"ok": @YES, @"ringRaw": rr, @"mbackRaw": mr, @"ring": hwParseKV(rr), @"mback": hwParseKV(mr)});
            } else {
                sendResponse(cfd, 404, "text/plain", [@"Not Found" dataUsingEncoding:NSUTF8StringEncoding]);
            }
        }
    }
    close(cfd);
    return NULL;
}

static void *bootStartupThread(void *unused) {
    (void)unused;
    sleep(2);
    /* Self-check local HTTP port 8088 */
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s >= 0) {
        struct sockaddr_in sa;
        memset(&sa, 0, sizeof(sa));
        sa.sin_family = AF_INET;
        sa.sin_port = htons(HTTP_PORT);
        sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (connect(s, (struct sockaddr *)&sa, sizeof(sa)) == 0) {
            const char *req = "GET /health HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
            send(s, req, strlen(req), 0);
            char resp[512] = {0};
            ssize_t n = recv(s, resp, sizeof(resp) - 1, 0);
            klog("MEIZU INSTALLER: self-check %s (port %d, ls_ready=%d, lan=%s)",
                 (n > 0 && strstr(resp, "200 OK")) ? "OK" : "FAIL",
                 HTTP_PORT, gWorkspace != nil ? 1 : 0, currentLanIP().UTF8String);
        } else {
            klog("MEIZU INSTALLER: self-check connect failed errno=%d", errno);
        }
        close(s);
    }

    /* Early MobileGestalt + WebClip setup */
    NSDictionary *prefs = loadCompatPrefs();
    applyDynamicIslandSetting([prefs[@"DynamicIslandSubtype"] longValue]);
    ensureWebClip();
    applySavedHwPrefs();
    ensurePurpleBuddySetupDone();
    { pthread_t wt; if (pthread_create(&wt, NULL, wifiAutoSaveThread, NULL) == 0) pthread_detach(wt); }
    { pthread_t ct; if (pthread_create(&ct, NULL, coverColorSyncThread, NULL) == 0) pthread_detach(ct); }

    /* Wait until LaunchServices / SpringBoard data settles, then re-register persisted IPA apps */
    sleep(23);
    @autoreleasepool {
        pthread_mutex_lock(&gOpLock);
        reregisterSavedApps();
        pthread_mutex_unlock(&gOpLock);
    }
    return NULL;
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    @autoreleasepool {
        dlopen("/System/Library/Frameworks/MobileCoreServices.framework/MobileCoreServices", RTLD_NOW);
        Class wc = NSClassFromString(@"LSApplicationWorkspace");
        if (wc) gWorkspace = [wc defaultWorkspace];

        int lfd = socket(AF_INET, SOCK_STREAM, 0);
        if (lfd < 0) {
            klog("MEIZU INSTALLER: socket failed errno=%d", errno);
            return 1;
        }
        int one = 1;
        setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        struct sockaddr_in addr;
        memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        addr.sin_port = htons(HTTP_PORT);
        if (bind(lfd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(lfd, 16) != 0) {
            klog("MEIZU INSTALLER: bind/listen port %d failed errno=%d", HTTP_PORT, errno);
            close(lfd);
            return 1;
        }
        klog("MEIZU INSTALLER: listening on 0.0.0.0:%d (ls_ready=%d)", HTTP_PORT, gWorkspace != nil ? 1 : 0);

        pthread_t st;
        if (pthread_create(&st, NULL, bootStartupThread, NULL) == 0) pthread_detach(st);

        for (;;) {
            struct sockaddr_in ca;
            socklen_t cl = sizeof(ca);
            int cfd = accept(lfd, (struct sockaddr *)&ca, &cl);
            if (cfd < 0) {
                if (errno == EINTR) continue;
                usleep(50000);
                continue;
            }
            pthread_t ct;
            if (pthread_create(&ct, NULL, handleClient, (void *)(intptr_t)cfd) == 0) {
                pthread_detach(ct);
            } else {
                close(cfd);
            }
        }
    }
    return 0;
}
