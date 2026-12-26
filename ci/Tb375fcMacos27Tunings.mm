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
#include <mach/thread_act.h>
#include <mach/thread_info.h>
#include <pthread.h>
#include <ptrauth.h>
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

// v12: in-process spin sampler for WindowServer. v11 kernel log showed
// "WindowServer[172] thread 1470 caught burning CPU" with the GPU idle and no further
// swaps after the login transition. Every few seconds this samples all WindowServer
// threads, and for any thread above 25% CPU suspends it briefly, copies pc/lr and a short
// frame-pointer chain with vm_read_overwrite (no locks taken while it is stopped),
// resumes it, then symbolizes with dladdr and logs through the Mali debug channel.
static void wsSymbolize(uintptr_t pc, char *out, size_t n) {
    pc = (uintptr_t)ptrauth_strip((void *)pc, ptrauth_key_function_pointer);
    Dl_info info{};
    if (pc && dladdr((void *)pc, &info) && info.dli_fname) {
        const char *img = strrchr(info.dli_fname, '/');
        img = img ? img + 1 : info.dli_fname;
        if (info.dli_sname) {
            snprintf(out, n, "%.20s+%lx(%.40s+%lx)", img, (unsigned long)(pc - (uintptr_t)info.dli_fbase),
                     info.dli_sname, (unsigned long)(pc - (uintptr_t)info.dli_saddr));
        } else {
            snprintf(out, n, "%.20s+%lx", img, (unsigned long)(pc - (uintptr_t)info.dli_fbase));
        }
    } else {
        snprintf(out, n, "0x%lx", (unsigned long)pc);
    }
}

static void *wsSpinSampler(void *) {
    pthread_setname_np("tb375fc.ws-spin-sampler");
    unsigned spinLines = 0;
    for (unsigned round = 0; round < 60u; ++round) {
        sleep(round == 0 ? 5u : 5u);
        thread_act_array_t threads = nullptr;
        mach_msg_type_number_t count = 0;
        if (task_threads(mach_task_self(), &threads, &count) != KERN_SUCCESS) continue;
        const thread_t self = mach_thread_self();
        unsigned busy = 0, total = 0;
        for (mach_msg_type_number_t i = 0; i < count; ++i) {
            thread_extended_info_data_t ei{};
            mach_msg_type_number_t c = THREAD_EXTENDED_INFO_COUNT;
            if (threads[i] != self &&
                thread_info(threads[i], THREAD_EXTENDED_INFO, (thread_info_t)&ei, &c) == KERN_SUCCESS) {
                total += (unsigned)ei.pth_cpu_usage;
                if (ei.pth_cpu_usage >= 250 && spinLines < 48u) {
                    ++busy;
                    thread_identifier_info_data_t ii{};
                    c = THREAD_IDENTIFIER_INFO_COUNT;
                    (void)thread_info(threads[i], THREAD_IDENTIFIER_INFO, (thread_info_t)&ii, &c);
                    for (unsigned s = 0; s < 2u && spinLines < 48u; ++s) {
                        uintptr_t frames[8] = {};
                        unsigned nf = 0;
                        if (thread_suspend(threads[i]) == KERN_SUCCESS) {
                            arm_thread_state64_t ts{};
                            mach_msg_type_number_t sc = ARM_THREAD_STATE64_COUNT;
                            if (thread_get_state(threads[i], ARM_THREAD_STATE64, (thread_state_t)&ts, &sc) == KERN_SUCCESS) {
                                frames[nf++] = (uintptr_t)arm_thread_state64_get_pc(ts);
                                frames[nf++] = (uintptr_t)arm_thread_state64_get_lr(ts);
                                uintptr_t fp = (uintptr_t)arm_thread_state64_get_fp(ts);
                                while (nf < 8u && fp && (fp & 0xf) == 0) {
                                    uintptr_t pair[2] = {};
                                    vm_size_t got = 0;
                                    if (vm_read_overwrite(mach_task_self(), (vm_address_t)fp, sizeof(pair),
                                                          (vm_address_t)pair, &got) != KERN_SUCCESS || got != sizeof(pair)) break;
                                    if (pair[1]) frames[nf++] = pair[1];
                                    if (pair[0] <= fp) break;
                                    fp = pair[0];
                                }
                            }
                            thread_resume(threads[i]);
                        }
                        char name[24] = {};
                        memcpy(name, ei.pth_name, sizeof(name) - 1);
                        maliKernelLog("[ws-spin] r=%u tid=%llu name=%.23s cpu=%u%% s=%u nf=%u", round,
                                      (unsigned long long)ii.thread_id, name[0] ? name : "-",
                                      (unsigned)ei.pth_cpu_usage / 10u, s, nf);
                        for (unsigned f = 0; f < nf; ++f) {
                            char sym[150];
                            wsSymbolize(frames[f], sym, sizeof(sym));
                            maliKernelLog("[ws-spin]  #%u %s", f, sym);
                        }
                        ++spinLines;
                        usleep(3000);
                    }
                }
            }
            mach_port_deallocate(mach_task_self(), threads[i]);
        }
        mach_port_deallocate(mach_task_self(), self);
        vm_deallocate(mach_task_self(), (vm_address_t)threads, count * sizeof(thread_t));
        if (round < 40u) maliKernelLog("[ws-hb] r=%u threads=%u busy=%u cpu=%u%%", round, (unsigned)count, busy, total / 10u);
    }
    return nullptr;
}

} // namespace

extern "C" void nativeMaliLogLine(const char *msg);
extern "C" void nativeMaliLogLine(const char *msg) {
    if (msg && msg[0]) maliKernelLog("%s", msg);
}

__attribute__((constructor)) static void tb375fcMacos27CaEnvInit(void) {
    // v12: boot-arg nm-afbc-swap=0 disables the per-swapchain AFBC shadow proxy (read lazily
    // through getenv on first IOSurface import, i.e. after this constructor).
    if (bootArgIsZero("nm-afbc-swap=")) setenv("NATIVE_METAL_DISABLE_AFBC_SWAP_SHADOW", "1", 1);
    setenv("CA_DISABLE_FRAMEBUFFER_COMPRESSION", "1", 1);
    setenv("CA_DISPLAY_EDR_HEADROOM", "1", 1);
    setenv("CA_FP16_MIN_HEADROOM", "1e30", 1);
    setenv("CA_ALLOW_EDR_MIRRORING", "0", 1);
    setenv("CA_FORCE_YCBCR_SHADER_FALLBACK", "1", 1);
    CFPreferencesSetAppValue(CFSTR("CAEnableFramebufferCompression"), kCFBooleanFalse, kCFPreferencesCurrentApplication);
    CFPreferencesSetAppValue(CFSTR("CAEnableIOSurfaceCompression"), kCFBooleanFalse, kCFPreferencesCurrentApplication);

    const char *prog = getprogname();
    if (!prog || strcmp(prog, "WindowServer") != 0) return;

    maliKernelLog("[nm-mali-v2] macos27 bundle ctor pid=%d proc=%s afbcSwap=%s", (int)getpid(), prog,
                  getenv("NATIVE_METAL_DISABLE_AFBC_SWAP_SHADOW") ? "off" : "on");

    if (!bootArgIsZero("ws-spin=")) {
        pthread_t th;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&th, &attr, wsSpinSampler, nullptr) != 0) maliKernelLog("[ws-spin] sampler start failed");
        pthread_attr_destroy(&attr);
    }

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
