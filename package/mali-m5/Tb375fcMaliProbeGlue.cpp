// SPDX-License-Identifier: MIT
// Non-late bootstrap glue for TB375FC M5 Mali-G615 + AGXAccelerator (IOAcceleratorES).
// Loads com.apple.iokit.IOGPUFamily and runs OSMetaClass::preModLoad/postModLoad for both
// late-registered Mali and AGXAccelerator classes before starting the GPU bring-up worker.
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSMetaClass.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>

extern "C" {
extern kmod_info_t g_kernel_kmod_info;
void tb375fc_mali_driver_mod_init(void) __asm("__GLOBAL__sub_I_Tb375fcMaliDriver.cpp");
void tb375fc_agx_accel_mod_init(void) __asm("__GLOBAL__sub_I_Tb375fcAgxAccel.cpp");
IOService *tb375fc_agx_accelerator_allocate(void);
void tb375fc_mali_start_worker(void);
}

static bool gMaliMetaRegistered = false;
static bool gAgxMetaRegistered = false;

extern "C" bool tb375fc_mali_register_metaclasses(void) {
    if (gMaliMetaRegistered) return true;
    const OSSymbol *accSym = OSSymbol::withCString("IOAccelerator");
    const OSMetaClass *accMeta = accSym ? OSMetaClass::getMetaClassWithName(accSym) : nullptr;
    if (accSym) accSym->release();
    OSReturn krGpu = kOSReturnSuccess;
    if (!accMeta) {
        krGpu = OSKextLoadKextWithIdentifier("com.apple.iokit.IOGraphicsFamily");
        IOLog("Tb375fcMali: OSKextLoadKextWithIdentifier(IOGraphicsFamily) = 0x%x\n", krGpu);
        OSReturn krIogpu = OSKextLoadKextWithIdentifier("com.apple.iokit.IOGPUFamily");
        IOLog("Tb375fcMali: OSKextLoadKextWithIdentifier(IOGPUFamily) = 0x%x\n", krIogpu);
        const OSSymbol *reSym = OSSymbol::withCString("IOAccelerator");
        accMeta = reSym ? OSMetaClass::getMetaClassWithName(reSym) : nullptr;
        if (reSym) reSym->release();
    } else {
        IOLog("Tb375fcMali: using prelinked IOAccelerator (meta=%p)\n", (void *)accMeta);
    }
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) {
        IOLog("Tb375fcMali: preModLoad failed\n");
        return false;
    }
    tb375fc_mali_driver_mod_init();
    if (accMeta || krGpu == kOSReturnSuccess || krGpu == kOSKextReturnStartStopError) {
        tb375fc_agx_accel_mod_init();
        gAgxMetaRegistered = true;
    }
    OSReturn postKr = OSMetaClass::postModLoad(handle);
    IOLog("Tb375fcMali: postModLoad status=0x%x agx_meta=%d\n", postKr, gAgxMetaRegistered ? 1 : 0);
    gMaliMetaRegistered = (postKr == kOSReturnSuccess);
    return gMaliMetaRegistered;
}

extern "C" void tb375fc_mali_publish_agx_accelerator(void) {
    static bool published = false;
    if (published || !gAgxMetaRegistered) return;
    IOService *root = IOService::getPlatform();
    if (!root) return;
    IOService *accel = tb375fc_agx_accelerator_allocate();
    if (!accel) return;
    OSDictionary *props = OSDictionary::withCapacity(16);
    if (!props || !accel->init(props)) {
        OSSafeReleaseNULL(props);
        accel->release();
        return;
    }
    OSSafeReleaseNULL(props);
    accel->setName("AGXAccelerator");
    accel->setProperty("MetalPluginName", "NativeAdrenoMetal");
    accel->setProperty("MetalPluginClassName", "NativeAdrenoMetalDevice");
    accel->setProperty("MetalStatisticsName", "MetalStatistics");
    accel->setProperty("IOGLBundleName", "AppleMetalOpenGLRenderer");
    accel->setProperty("IOGLESBundleName", "AppleMetalGLRenderer");
    accel->setProperty("IOGLESMetalBundleName", "AppleMetalGLRenderer");
    accel->setProperty("IOGLESDefaultUseMetal", kOSBooleanTrue);
    accel->setProperty("model", "Mali-G615 MC5");
    accel->setProperty("gpu-core-count", 5ULL, 32);
    accel->setProperty("BuiltIn", kOSBooleanTrue);
    accel->setProperty("IOAccelIndex", 0ULL, 32);
    accel->setProperty("NativeSandboxGrantAll", kOSBooleanTrue);
    accel->setProperty("NativeSandboxGrantProcess", "*");

    bool attached = accel->attach(root);
    bool started = attached && accel->start(root);
    if (started) {
        accel->registerService();
        published = true;
        IOLog("AGXAccelerator: PUBLISHED (IOAccelerator -> MetalPluginName=NativeAdrenoMetal IOGLBundleName=AppleMetalOpenGLRenderer)\n");
    } else {
        IOLog("AGXAccelerator: attach=%d start=%d FAILED\n", attached ? 1 : 0, started ? 1 : 0);
        if (attached) accel->detach(root);
        accel->release();
    }
}

extern "C" void tb375fc_mali_probe(void) {
    static bool started = false;
    if (started) return;
    started = true;
    uint32_t stage = 0;
    if (!PE_parse_boot_argn("mali", &stage, sizeof(stage)) || stage < 4u) {
        IOLog("Tb375fcMali: skipped (mali=%u < 4)\n", stage);
        return;
    }
    if (!tb375fc_mali_register_metaclasses()) {
        IOLog("Tb375fcMali: metaclass registration failed, aborting probe\n");
        return;
    }
    tb375fc_mali_start_worker();
}
