// SPDX-License-Identifier: MIT
// TB375FC macOS 27.3 (26C5035r) platform tunings & kernel debug telemetry for NativeMaliMetalV2.
// Strictly ZERO metal2vulkan / PanVK / Vulkan code and ZERO iPadOS-24A446 hardcoded addresses.

#import <Foundation/Foundation.h>
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <dlfcn.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <objc/runtime.h>
#include <os/log.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>

#include <atomic>

#include "Tb375fcMaliABI.h"

namespace {

static bool bootArgToken(const char *key, char *out, size_t outSize) {
    char args[1100] = {};
    size_t sz = sizeof(args) - 1;
    if (sysctlbyname("kern.bootargs", args, &sz, nullptr, 0) != 0) return false;
    const size_t klen = strlen(key);
    for (const char *p = args; *p;) {
        while (*p == ' ' || *p == '\t') ++p;
        if (!*p) break;
        const char *end = p;
        while (*end && *end != ' ' && *end != '\t') ++end;
        if ((size_t)(end - p) >= klen && strncmp(p, key, klen) == 0) {
            if (out && outSize) {
                size_t vlen = (size_t)(end - (p + klen));
                if (vlen >= outSize) vlen = outSize - 1;
                memcpy(out, p + klen, vlen);
                out[vlen] = '\0';
            }
            return true;
        }
        p = end;
    }
    return false;
}

static bool bootArgIsZero(const char *prefixWithEq) {
    char val[32] = {};
    return bootArgToken(prefixWithEq, val, sizeof(val)) && strcmp(val, "0") == 0;
}

static io_connect_t maliLogConnect() {
    static io_connect_t sConn = MACH_PORT_NULL;
    static dispatch_once_t sOnce;
    dispatch_once(&sOnce, ^{
        CFMutableDictionaryRef match = IOServiceMatching(TB375FC_MALI_SERVICE_NAME);
        if (!match) return;
        io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, match);
        if (svc == IO_OBJECT_NULL) return;
        io_connect_t c = MACH_PORT_NULL;
        if (IOServiceOpen(svc, mach_task_self(), 0, &c) == KERN_SUCCESS && c != MACH_PORT_NULL) {
            sConn = c;
        }
        IOObjectRelease(svc);
    });
    return sConn;
}

static void maliKernelLog(const char *fmt, ...) {
    Tb375fcMaliDebugLogIn in = {};
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(in.msg, sizeof(in.msg), fmt, ap);
    va_end(ap);
    os_log(OS_LOG_DEFAULT, "%{public}s", in.msg);
    io_connect_t c = maliLogConnect();
    if (c != MACH_PORT_NULL) {
        (void)IOConnectCallStructMethod(c, MALI_SEL_DEBUG_LOG, &in, sizeof(in), nullptr, nullptr);
    }
}

static std::atomic<uint64_t> gWsUpdateBegan{0}, gWsLastAsk{0};

static double wsHostSeconds(uint64_t t) {
    static mach_timebase_info_data_t base;
    if (!base.denom) mach_timebase_info(&base);
    return (double)t * base.numer / base.denom / 1e9;
}

static uint64_t wsHostTicks(double seconds) {
    static mach_timebase_info_data_t base;
    if (!base.denom) mach_timebase_info(&base);
    return (uint64_t)(seconds * 1e9 * base.denom / base.numer);
}

} // namespace

extern "C" void nativeMaliLogLine(const char *msg);
extern "C" void nativeMaliLogLine(const char *msg) {
    if (msg && msg[0]) maliKernelLog("%s", msg);
}

__attribute__((constructor)) static void tb375fcMacos27CaEnvInit(void) {
    setenv("CA_DISABLE_FRAMEBUFFER_COMPRESSION", "1", 1);
    setenv("CA_DISPLAY_EDR_HEADROOM", "1", 1);
    setenv("CA_FP16_MIN_HEADROOM", "1e30", 1);
    setenv("CA_ALLOW_EDR_MIRRORING", "0", 1);
    setenv("CA_FORCE_YCBCR_SHADER_FALLBACK", "1", 1);
    CFPreferencesSetAppValue(CFSTR("CAEnableFramebufferCompression"), kCFBooleanFalse, kCFPreferencesCurrentApplication);
    CFPreferencesSetAppValue(CFSTR("CAEnableIOSurfaceCompression"), kCFBooleanFalse, kCFPreferencesCurrentApplication);

    const char *prog = getprogname();
    if (!prog || strcmp(prog, "WindowServer") != 0) return;

    maliKernelLog("[nm-mali-v2] macos27 bundle ctor pid=%d proc=%s", (int)getpid(), prog);

    if (!bootArgIsZero("ca-triple-buffer=")) {
        auto setOption = reinterpret_cast<void (*)(unsigned, bool)>(dlsym(RTLD_DEFAULT, "CASetDebugOption"));
        auto optionName = reinterpret_cast<const char *(*)(unsigned)>(dlsym(RTLD_DEFAULT, "CAGetDebugOptionEnvVariableName"));
        unsigned index = ~0u;
        for (unsigned i = 0; optionName && i < 1024u; ++i) {
            const char *name = optionName(i);
            if (!name) break;
            if (strcmp(name, "CA_FORCE_TRIPLE_BUFFERED_LATENCY") == 0) {
                index = i;
                break;
            }
        }
        const bool ok = (setOption && index != ~0u);
        if (ok) setOption(index, true);
        maliKernelLog("[mali-ws] CA_FORCE_TRIPLE_BUFFERED_LATENCY %s (idx=%u)", ok ? "ON" : "not-found", index);
    }

    if (!bootArgIsZero("ca-free-wakeup=")) {
        unsigned hz = 60;
        char hzBuf[16] = {};
        if (bootArgToken("vsync=", hzBuf, sizeof(hzBuf)) || bootArgToken("disp-hz=", hzBuf, sizeof(hzBuf))) {
            int v = atoi(hzBuf);
            if (v >= 30 && v <= 240) hz = (unsigned)v;
        }
        const double refresh = 1.0 / hz;
        Class display = objc_getClass("CAWindowServerDisplay");
        static SEL wakeSel = sel_registerName("nextWakeupTime");
        static SEL beginSel = sel_registerName("beginExternalUpdate:usingSoftwareRenderer:");
        Method wake = display ? class_getInstanceMethod(display, wakeSel) : nullptr;
        Method begin = display ? class_getInstanceMethod(display, beginSel) : nullptr;
        if (!wake || !begin || method_getTypeEncoding(wake)[0] != 'd' || method_getNumberOfArguments(begin) != 4) {
            maliKernelLog("[mali-ws] freeWakeup skipped (cls=%p wake=%p begin=%p)", display, wake, begin);
        } else {
            static auto wakeGrid = reinterpret_cast<double (*)(id, SEL)>(method_getImplementation(wake));
            static auto beginOriginal = reinterpret_cast<uint64_t (*)(id, SEL, void *, uint64_t)>(method_getImplementation(begin));
            method_setImplementation(begin, imp_implementationWithBlock(^uint64_t(__unsafe_unretained id self, void *update, uint64_t software) {
                const uint64_t now = mach_absolute_time(), asked = gWsLastAsk.load(std::memory_order_relaxed);
                gWsUpdateBegan.store(asked && now - asked < wsHostTicks(0.003) ? asked : now, std::memory_order_relaxed);
                return beginOriginal(self, beginSel, update, software);
            }));
            method_setImplementation(wake, imp_implementationWithBlock(^double(__unsafe_unretained id self) {
                const double grid = wakeGrid(self, wakeSel);
                gWsLastAsk.store(mach_absolute_time(), std::memory_order_relaxed);
                const uint64_t began = gWsUpdateBegan.load(std::memory_order_relaxed);
                if (grid <= 0 || !began) return grid;
                const double now = wsHostSeconds(mach_absolute_time()), start = wsHostSeconds(began);
                if (now - start > 1.0) return grid;
                const double due = start + refresh - 0.0005, ahead = start + 1.25 * refresh + 0.001;
                if (now < due) return due < grid ? due : grid;
                return now > ahead ? now : ahead;
            }));
            maliKernelLog("[mali-ws] freeWakeup ON (%u Hz, %.2f ms)", hz, refresh * 1e3);
        }
    }
}
