// SPDX-License-Identifier: MIT
// Runtime-allocated AGXAccelerator for TB375FC macOS 27.3 (26C5035r).
// Uses prelinked com.apple.iokit.IOGPUFamily's live IOAcceleratorES / IOAccelerator
// OSMetaClass without any hardcoded kext addresses or assembly bindings.
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSSymbol.h>

extern "C" {

void tb375fc_agx_accel_mod_init(void) __asm__("__GLOBAL__sub_I_Tb375fcAgxAccel.cpp");
void tb375fc_agx_accel_mod_init(void) {}

IOService *tb375fc_agx_accelerator_allocate(void) {
    static const char *const kCandidates[] = {
        "IOAcceleratorES",
        "IOAccelerator",
        "IOGraphicsAccelerator2",
    };
    for (unsigned i = 0; i < sizeof(kCandidates) / sizeof(kCandidates[0]); ++i) {
        const OSSymbol *sym = OSSymbol::withCString(kCandidates[i]);
        const OSMetaClass *meta = sym ? OSMetaClass::getMetaClassWithName(sym) : nullptr;
        if (sym) sym->release();
        if (!meta) continue;
        OSObject *obj = meta->alloc();
        if (obj) {
            IOLog("AGXAcceleratorMacos: allocated concrete %s (size=%u)\n",
                  kCandidates[i], meta->getClassSize());
            return static_cast<IOService *>(obj);
        }
        IOLog("AGXAcceleratorMacos: %s meta=%p alloc() returned NULL (abstract)\n",
              kCandidates[i], (void *)meta);
    }
    IOLog("AGXAcceleratorMacos: falling back to IOService\n");
    IOService *svc = new IOService;
    if (svc) {
        svc->setProperty("IOClass", "IOAcceleratorES");
    }
    return svc;
}

}  // extern "C"
