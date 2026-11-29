// SPDX-License-Identifier: MIT
// The throw site of an uncaught Objective-C exception (int-201). MobileSafari aborts with "-[_NSPlaceholderData initWithContentsOfURL:...]: nil URL
// argument" on a dispatch worker, and the crash record's backtrace has only the dispatch frames: the unwinder gave up inside the throw, so which
// caller passed the nil URL is lost. Foundation records the return addresses when it throws (callStackReturnAddresses); this handler copies them,
// with the exception's name and reason, into a malloc'd C string that the kernel's abort-reason scan finds in the dying process's heap
// (kits/sheng/BootFaultProbe.c, "SHENGTHROW ") and the log prints as the THROW row. The original handler (the app's own, or Foundation's) runs
// after it, unchanged; a process that never throws is untouched.
#pragma once
#import <Foundation/Foundation.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#include <sys/sysctl.h>

namespace exceptiondiag {

static NSUncaughtExceptionHandler *gPrevious;
static char *gText;   // kept referenced: the text must stay in the heap until the process is gone
static void (*gReport)(const char *);

// D424: the name, reason and throw site to the kernel log, one row per frame (the GPU trace rows of gReport do not reach it).
static void kernelRow(const char *row) {sysctlbyname("kern.meizu_ui_log", nullptr, nullptr, (void *)row, strnlen(row, 250));}
static void kernelReport(NSException *exception) {
    char row[251];
    snprintf(row, sizeof row, "D424 throw %s: %s", exception.name.UTF8String ?: "?", exception.reason.UTF8String ?: "");
    kernelRow(row);
    NSArray<NSNumber *> *frames = exception.callStackReturnAddresses;
    for (NSUInteger i = 0; i < frames.count && i < 14; ++i) {
        const uintptr_t pc = (uintptr_t)frames[i].unsignedLongLongValue;
        Dl_info at = {};
        const char *image = "?";
        if (dladdr((const void *)pc, &at) && at.dli_fname) {const char *slash = strrchr(at.dli_fname, '/'); image = slash ? slash + 1 : at.dli_fname;}
        snprintf(row, sizeof row, "D424 throw #%u %s+0x%llx %.150s+0x%llx", (unsigned)i, image,
                 (unsigned long long)(at.dli_fbase ? pc - (uintptr_t)at.dli_fbase : pc), at.dli_sname ?: "?",
                 (unsigned long long)(at.dli_saddr ? pc - (uintptr_t)at.dli_saddr : 0));
        kernelRow(row);
    }
}
static void handler(NSException *exception) {
    @autoreleasepool {
        kernelReport(exception);
        NSMutableString *text = [NSMutableString stringWithFormat:@"SHENGTHROW %@ | ", exception.name];
        NSString *reason = exception.reason ?: @"";
        [text appendString:reason.length > 96 ? [reason substringToIndex:96] : reason];
        [text appendString:@" |"];
        NSArray<NSNumber *> *frames = exception.callStackReturnAddresses;
        for (NSUInteger i = 0; i < frames.count && i < 20; ++i) [text appendFormat:@" %llx", (unsigned long long)frames[i].unsignedLongLongValue];
        for (NSUInteger i = 0; i < text.length; ++i) if ([text characterAtIndex:i] < 32 || [text characterAtIndex:i] > 126) [text replaceCharactersInRange:NSMakeRange(i, 1) withString:@"?"];
        if (const char *utf8 = text.UTF8String) gText = strdup(utf8);
    }
    if (gText && gReport) gReport(gText);
    if (gPrevious) gPrevious(exception);
}
// Every process that loads the plugin, once: the handler is installed in front of whatever the process already had.
static void start() {
    static bool started;
    if (started) return;
    started = true;
    gPrevious = NSGetUncaughtExceptionHandler();
    NSSetUncaughtExceptionHandler(handler);
}

}  // namespace exceptiondiag
