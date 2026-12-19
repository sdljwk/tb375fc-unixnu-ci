// SPDX-License-Identifier: MIT
// Late-registered AGXAccelerator : public IOAcceleratorES for TB375FC iPadOS 27.0.1 (24A446).
// Subclasses 24A446 com.apple.iokit.IOGPUFamily IOAcceleratorES (136 B, 168 slots, 0 extra overrides).
// Publishes MetalPluginName="NativeAdrenoMetal" / MetalPluginClassName="NativeAdrenoMetalDevice" so
// iPadOS 27 Metal discovery loads /System/Library/Extensions/NativeAdrenoMetal.bundle in-process.
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOLib.h>
#include <string.h>

extern "C" {
void proc_selfname(char *buf, int size);
int proc_selfpid(void);
}

class IOAcceleratorES : public IOService {
    OSDeclareAbstractStructors(IOAcceleratorES)
};
static_assert(sizeof(IOService) == 136 && sizeof(IOAcceleratorES) == 136,
              "24A446 IOAcceleratorES extent must match IOService (136 bytes)");

class AGXAccelerator : public IOAcceleratorES {
    OSDeclareDefaultStructors(AGXAccelerator)
public:
    IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type,
                           OSDictionary *properties, IOUserClient **handler) APPLE_KEXT_OVERRIDE;
    OSObject *copyProperty(const OSSymbol *key) const APPLE_KEXT_OVERRIDE;
    OSObject *copyProperty(const OSString *key) const APPLE_KEXT_OVERRIDE;
    OSObject *copyProperty(const char *key) const APPLE_KEXT_OVERRIDE;
};

OSDefineMetaClassAndStructors(AGXAccelerator, IOAcceleratorES)

static volatile uint32_t gAgxPropReads = 0;

static void noteAgxPropRead(const char *key) {
    if (key && (!strcmp(key, "MetalPluginName") || !strcmp(key, "MetalPluginClassName") ||
                !strcmp(key, "IOGLBundleName") || !strcmp(key, "IOGLESBundleName") ||
                !strcmp(key, "IOGLESMetalBundleName") || !strcmp(key, "IOGLESDefaultUseMetal"))) {
        uint32_t n = __atomic_fetch_add(&gAgxPropReads, 1u, __ATOMIC_RELAXED);
        if (n < 48u) {
            char proc[20] = {};
            proc_selfname(proc, sizeof(proc));
            IOLog("AGXAccelerator: property '%s' read by %s[%d] (#%u)\n", key, proc, proc_selfpid(), n + 1u);
        }
    }
}

IOReturn AGXAccelerator::newUserClient(task_t owningTask, void *securityID, UInt32 type,
                                       OSDictionary *properties, IOUserClient **handler) {
    (void)owningTask; (void)securityID; (void)properties;
    if (handler) *handler = nullptr;
    static volatile uint32_t sForeign = 0;
    uint32_t n = __atomic_fetch_add(&sForeign, 1u, __ATOMIC_RELAXED);
    if (n < 16u) {
        char proc[20] = {};
        proc_selfname(proc, sizeof(proc));
        IOLog("AGXAccelerator: foreign newUserClient refused type=0x%x proc=%s[%d]\n",
              (unsigned)type, proc, proc_selfpid());
    }
    return kIOReturnUnsupported;
}

OSObject *AGXAccelerator::copyProperty(const OSSymbol *key) const {
    noteAgxPropRead(key ? key->getCStringNoCopy() : nullptr);
    return IORegistryEntry::copyProperty(key);
}

OSObject *AGXAccelerator::copyProperty(const OSString *key) const {
    noteAgxPropRead(key ? key->getCStringNoCopy() : nullptr);
    return IORegistryEntry::copyProperty(key);
}

OSObject *AGXAccelerator::copyProperty(const char *key) const {
    noteAgxPropRead(key);
    return IORegistryEntry::copyProperty(key);
}

extern "C" IOService *tb375fc_agx_accelerator_allocate(void) {
    return new AGXAccelerator;
}
