// SPDX-License-Identifier: BSD-2-Clause-Patent
// TB375FC macOS 27.3 Desktop Bootstrap:
// Spawns a post-IOKit kernel thread to start:
//   1. NativeLegacyDisplay (2944x1840 GOP framebuffer + runtime vtable adoption)
//   2. Tb375fcEthernet (en0 IOEthernetController for clocksyncd / WindowServer)
//   3. Tb375fcTouch (NT36532 SPI2 + EINT9 -> macOS Absolute Pointer HID)
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <kern/startup.h>
#include <kern/thread.h>
#include <libkern/libkern.h>

extern "C" void native_tb710fu_gop_display_start(void) __attribute__((weak_import));
extern "C" void tb375fc_ethernet_probe(void) __attribute__((weak_import));
extern "C" void tb375fc_touch_probe(void) __attribute__((weak_import));
extern "C" void tb375fc_mali_probe(void) __attribute__((weak_import));

namespace {

static void __attribute__((noreturn)) tb375fc_macos_desktop_thread(void *param __unused, wait_result_t wr __unused)
{
    /* Wait until IOResources is published by IOKit. */
    for (unsigned tries = 0; tries < 200; ++tries) {
        if (IOService::getResourceService() != nullptr) break;
        IOSleep(50);
    }

    printf("TB375FC macOS Desktop: starting en0, display, touch, and Mali GPU drivers\n");

    if (tb375fc_ethernet_probe) {
        tb375fc_ethernet_probe();
    }
    if (native_tb710fu_gop_display_start) {
        native_tb710fu_gop_display_start();
    }
    if (tb375fc_touch_probe) {
        tb375fc_touch_probe();
    }
    if (tb375fc_mali_probe) {
        tb375fc_mali_probe();
    }

    printf("TB375FC macOS Desktop: driver bootstrap complete\n");
    thread_terminate(current_thread());
    __builtin_unreachable();
}

static void tb375fc_macos_desktop_init(void)
{
    thread_t th = nullptr;
    if (kernel_thread_start(tb375fc_macos_desktop_thread, nullptr, &th) == KERN_SUCCESS) {
        thread_deallocate(th);
    }
}

}  // namespace

STARTUP(EARLY_BOOT, STARTUP_RANK_LAST, tb375fc_macos_desktop_init);
