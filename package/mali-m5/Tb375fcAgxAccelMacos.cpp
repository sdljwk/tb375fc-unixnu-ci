// SPDX-License-Identifier: MIT
// Runtime-allocated AGXAccelerator for TB375FC macOS 27.3 (26C5035r).
// Uses prelinked com.apple.iokit.IOGPUFamily's live IOAcceleratorES / IOAccelerator
// OSMetaClass without any hardcoded kext addresses or assembly bindings.
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSSymbol.h>
#include "Tb375fcVdec.h"

extern "C" {

void tb375fc_vdec_init_async(void) {}
bool tb375fc_vdec_get_m1_status(struct Tb375fcVdecM1Status *out) { (void)out; return false; }
int32_t tb375fc_vdec_query(struct Tb375fcVdecQueryOut *out) { (void)out; return -1; }
int32_t tb375fc_vdec_open(void *owner, const struct Tb375fcVdecOpenIn *in, struct Tb375fcVdecOpenOut *out) { (void)owner; (void)in; (void)out; return -1; }
int32_t tb375fc_vdec_decode(void *owner, void *userTask, const struct Tb375fcVdecDecodeIn *in, struct Tb375fcVdecDecodeOut *out) { (void)owner; (void)userTask; (void)in; (void)out; return -1; }
int32_t tb375fc_vdec_poll(void *owner, void *userTask, const struct Tb375fcVdecPollIn *in, struct Tb375fcVdecDecodeOut *out) { (void)owner; (void)userTask; (void)in; (void)out; return -1; }
int32_t tb375fc_vdec_reset(void *owner, const struct Tb375fcVdecResetIn *in, struct Tb375fcVdecResetOut *out) { (void)owner; (void)in; (void)out; return -1; }
int32_t tb375fc_vdec_close(void *owner, const struct Tb375fcVdecCloseIn *in) { (void)owner; (void)in; return -1; }
void tb375fc_vdec_close_owner(void *owner) { (void)owner; }

void tb375fc_agx_accel_mod_init(void) __asm__("__GLOBAL__sub_I_Tb375fcAgxAccel.cpp");
void tb375fc_agx_accel_mod_init(void) {}

IOService *tb375fc_agx_accelerator_allocate(void) {
    static const char *const kCandidates[] = {
        "IOAccelerator",
        "IOAcceleratorES",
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
