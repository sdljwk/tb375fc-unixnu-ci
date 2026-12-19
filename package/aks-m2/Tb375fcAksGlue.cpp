// SPDX-License-Identifier: BSD-2-Clause-Patent
// TB375FC iPadOS 27.0.1 (24A446) AppleKeyStoreState late-init glue & telemetry.
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <libkern/c++/OSData.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>

extern kmod_info_t g_kernel_kmod_info;
extern "C" void tb375fc_aks_mod_init(void) __asm__("__GLOBAL__sub_I_NativeKeyStoreEvents.cpp");
extern "C" IOService *native_keyevents_allocate(void);

extern "C" {
volatile uint32_t tb375fc_aks_opens = 0;
volatile uint32_t tb375fc_aks_calls = 0;
volatile uint32_t tb375fc_aks_refused = 0;

bool native_aks_state_enabled(void) {
    unsigned v = 0;
    if (PE_parse_boot_argn("aks", &v, sizeof(v)) && v == 1) return true;
    if (PE_parse_boot_argn("sheng-aks", &v, sizeof(v)) && v == 1) return true;
    return false;
}

uint32_t native_aks_lock_state(void) {
    return 0u; // Unlocked (no passcode, no hardware SEP)
}

void native_keyevents_open_refused(void) {
    uint32_t n = __atomic_add_fetch(&tb375fc_aks_refused, 1u, __ATOMIC_RELAXED);
    if (n <= 8u) {
        IOLog("TB375FC AppleKeyStoreState: open refused #%u (pass aks=1)\n", n);
    }
}

void native_aks_opened(void) {
    uint32_t n = __atomic_add_fetch(&tb375fc_aks_opens, 1u, __ATOMIC_RELAXED);
    if (n <= 16u) {
        IOLog("TB375FC AppleKeyStoreState: client opened #%u\n", n);
    }
}

void native_aks_call(uint32_t selector, int32_t result) {
    uint32_t n = __atomic_add_fetch(&tb375fc_aks_calls, 1u, __ATOMIC_RELAXED);
    if (n <= 24u) {
        IOLog("TB375FC AppleKeyStoreState: call #%u sel=%u rc=0x%x\n", n, selector, (unsigned)result);
    }
}

size_t native_aks_device_id(uint8_t *out, size_t capacity) {
    if (!out || capacity < 8u) return 0;
    if (IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane)) {
        OSData *id = OSDynamicCast(OSData, chosen->getProperty("unique-chip-id"));
        if (id && id->getLength() > 0) {
            size_t n = id->getLength() < capacity ? id->getLength() : capacity;
            memcpy(out, id->getBytesNoCopy(), n);
            chosen->release();
            return n;
        }
        chosen->release();
    }
    static const uint8_t fallback[8] = {0x50, 0x3e, 0xc1, 0x0e, 0x3b, 0x89, 0x37, 0x5f};
    memcpy(out, fallback, sizeof(fallback));
    return sizeof(fallback);
}

void tb375fc_aks_probe(void) {
    static bool started = false;
    if (started) return;
    started = true;

    void *mc_handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!mc_handle) {
        IOLog("TB375FC AppleKeyStoreState: preModLoad failed\n");
        return;
    }
    tb375fc_aks_mod_init();
    OSReturn mc_rc = OSMetaClass::postModLoad(mc_handle);
    if (mc_rc != kOSReturnSuccess) {
        IOLog("TB375FC AppleKeyStoreState: postModLoad failed rc=0x%x\n", (unsigned)mc_rc);
        return;
    }

    IOService *platform = IOService::getPlatform();
    IOService *aks = native_keyevents_allocate();
    if (!platform || !aks || !aks->init() || !aks->attach(platform)) {
        IOLog("TB375FC AppleKeyStoreState: init/attach failed platform=%p aks=%p\n", platform, aks);
        OSSafeReleaseNULL(aks);
        return;
    }
    if (!aks->start(platform)) {
        IOLog("TB375FC AppleKeyStoreState: start failed\n");
        aks->detach(platform);
        aks->release();
        return;
    }
    IOLog("TB375FC AppleKeyStoreState: published AppleKeyStore service (aks=%u)\n",
          native_aks_state_enabled() ? 1u : 0u);
}
}
