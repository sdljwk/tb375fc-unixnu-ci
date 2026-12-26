// SPDX-License-Identifier: BSD-2-Clause-Patent
// TB375FC macOS 27.3 (26C5035r) IOHIDDevice + IOHIDEventDriver Mouse/Absolute Pointer bridge.
//
// Why this architecture is required on macOS 27.3 (26C5035r):
//   1. Publishing a Digitizer (0x0D/0x01) with Built-In/DisplayIntegrated causes macOS hidd /
//      BackBoard to hijack the device into BKDirectTouchState, which does not move the desktop
//      mouse cursor.
//   2. Prelinked IOHIDEventDriver::parseRelativeElement() rejects non-relative X/Y descriptors
//      (DriverKit AppleUserHIDEventDriver is unavailable because kernelmanagerd crashes).
//   3. Therefore, Tb375fcTouchHid publishes a standard external 3-button Mouse + Wheel descriptor
//      (0x01/0x02 -> 0x01/0x01) with NO Built-In / DisplayIntegrated properties so hidd loads
//      IOHIDNXEventTranslatorServiceFilter + IOHIDPointerScrollFilter on our attached
//      IOHIDEventDriver. Live NT36532 multi-touch frames run through Nvt36532Protocol's verified
//      pointer gesture engine (1-finger hover->click/drag, 2-finger scroll & right-click) and
//      dispatch IOHIDEvent::absolutePointerEvent + IOHIDEventService::dispatchScrollWheelEvent
//      directly into the live IOHIDEventDriver (same kernel event path as DriverKit
//      IOUserHIDEventService::_DispatchAbsolutePointerEvent_Impl).
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <kern/clock.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSSymbol.h>
#include <libkern/libkern.h>
#include <pexpert/pexpert.h>
#include <ptrauth.h>
#include <stdint.h>
#include <string.h>

#include "Nvt36532Protocol.h"
#include "Tb375fcHidSlots26C5035r.h"

namespace {

constexpr uint16_t kMetaClassBaseDiversity = 0xcda1; /* "_ZTV15OSMetaClassBase" */
/* Verified 26C5035r com.apple.iokit.IOHIDFamily unslid kernel VAs (prelink-kernel.macho). */
constexpr uintptr_t kHidMetaClassVa         = 0xfffffff00cc24958ULL; /* __ZN11IOHIDDevice10gMetaClassE */
constexpr uintptr_t kHidVtableVa            = 0xfffffff0085ef6e0ULL; /* __ZTV11IOHIDDevice + 0x10 (slot 0) */
constexpr uintptr_t kHidC2Va                = 0xfffffff00ab353f0ULL; /* __ZN11IOHIDDeviceC2EPK11OSMetaClass */
constexpr uintptr_t kHidAbsPtrEventVa       = 0xfffffff00ab65508ULL; /* __ZN10IOHIDEvent20absolutePointerEventEyiiijjj */
constexpr uintptr_t kHidDrvDispatchEventVa  = 0xfffffff00ab61530ULL; /* __ZN16IOHIDEventDriver13dispatchEventEP10IOHIDEventj */
constexpr uintptr_t kHidSvcDispatchScrollVa = 0xfffffff00ab580f4ULL; /* __ZN17IOHIDEventService24dispatchScrollWheelEventEyiiij */
constexpr uintptr_t kHidSvcDispatchRelPtrVa = 0xfffffff00ab57f98ULL; /* __ZN17IOHIDEventService28dispatchRelativePointerEventEyiijj */

typedef OSObject *(*AbsPtrEventFn)(uint64_t ts, int32_t xFixed, int32_t yFixed, int32_t zFixed,
                                   uint32_t buttonState, uint32_t prevButtonState, uint32_t options);
typedef void (*DrvDispatchEventFn)(void *drv, OSObject *event, uint32_t options);
typedef void (*SvcDispatchScrollFn)(void *svc, uint64_t ts, int32_t dy, int32_t dx, int32_t dz, uint32_t options);
typedef void (*SvcDispatchRelPtrFn)(void *svc, uint64_t ts, int32_t dx, int32_t dy, uint32_t buttonState, uint32_t options);

/* Standard 50-byte USB 3-Button Mouse + Wheel HID Report Descriptor (0x01/0x02 -> 0x01/0x01).
 * Parsed natively by prelinked IOHIDEventDriver::parseRelativeElement + parseScrollElement
 * so hidd classifies the service as a macOS Mouse (primaryUsagePage=0x1, primaryUsage=0x2)
 * and loads IOHIDNXEventTranslatorServiceFilter + IOHIDPointerScrollFilter. */
static const uint8_t kTouchMouseReportDescriptor[] = {
    0x05, 0x01,        /* Usage Page (Generic Desktop)           */
    0x09, 0x02,        /* Usage (Mouse)                          */
    0xA1, 0x01,        /* Collection (Application)               */
    0x09, 0x01,        /*   Usage (Pointer)                      */
    0xA1, 0x00,        /*   Collection (Physical)                */
    0x05, 0x09,        /*     Usage Page (Buttons)               */
    0x19, 0x01,        /*     Usage Minimum (Button 1)           */
    0x29, 0x03,        /*     Usage Maximum (Button 3)           */
    0x15, 0x00,        /*     Logical Minimum (0)                */
    0x25, 0x01,        /*     Logical Maximum (1)                */
    0x95, 0x03,        /*     Report Count (3)                   */
    0x75, 0x01,        /*     Report Size (1)                    */
    0x81, 0x02,        /*     Input (Data, Var, Abs)             */
    0x95, 0x01,        /*     Report Count (1)                   */
    0x75, 0x05,        /*     Report Size (5)                    */
    0x81, 0x01,        /*     Input (Const)                      */
    0x05, 0x01,        /*     Usage Page (Generic Desktop)       */
    0x09, 0x30,        /*     Usage (X)                          */
    0x09, 0x31,        /*     Usage (Y)                          */
    0x09, 0x38,        /*     Usage (Wheel)                      */
    0x15, 0x81,        /*     Logical Minimum (-127)             */
    0x25, 0x7F,        /*     Logical Maximum (127)              */
    0x75, 0x08,        /*     Report Size (8)                    */
    0x95, 0x03,        /*     Report Count (3)                   */
    0x81, 0x06,        /*     Input (Data, Var, Rel)             */
    0xC0,              /*   End Collection                       */
    0xC0               /* End Collection                         */
};

class Tb375fcTouchMetaClass final : public OSMetaClass {
public:
    static void *operator new(size_t, void *p) noexcept { return p; }
    Tb375fcTouchMetaClass(const char *name, const OSMetaClass *superClass, unsigned int size)
        : OSMetaClass(name, superClass, size) {}
    OSObject *alloc() const override { return nullptr; }
};

alignas(Tb375fcTouchMetaClass) static unsigned char gTouchMetaStorage[sizeof(Tb375fcTouchMetaClass)];
static const OSMetaClass *gTouchMeta = nullptr;
static uint64_t gAdoptedHidVtable[TB710FU_HID_VTABLE_SLOTS];
static IOService *gTouchHidDevice = nullptr;
static IOService *gTouchEventDriver = nullptr;

static AbsPtrEventFn       gAbsPtrEventFn       = nullptr;
static DrvDispatchEventFn  gDrvDispatchEventFn  = nullptr;
static SvcDispatchScrollFn gSvcDispatchScrollFn = nullptr;
static SvcDispatchRelPtrFn gSvcDispatchRelPtrFn = nullptr;

static nvt_pointer_state_t gPtrState = {};
static bool                gPtrStateInited = false;
static uint64_t            gDownSentMs = 0ULL;
static uint32_t            gPrevDispatchedButtons = 0u;
static uint32_t            gUseRelativeFallback = 0u;
static bool                gHasRelLastPos = false;
static int32_t             gRelLastX = 1472;
static int32_t             gRelLastY = 920;

static bool is_kernel_pointer(const void *p)
{
    uintptr_t addr = (uintptr_t)p;
    return (addr >> 48) == 0xffffull && (addr & 3u) == 0;
}

static void *resolve_bti_fn(uintptr_t unslidVa, uintptr_t slide, const char *label)
{
    const uintptr_t addr = unslidVa + slide;
    if (!is_kernel_pointer((const void *)addr)) {
        IOLog("Tb375fcTouchHidMacos: bad VA for %s (%p)\n", label, (void *)addr);
        return nullptr;
    }
    uint32_t insn = 0;
    memcpy(&insn, (const void *)addr, sizeof(insn));
    if (insn != 0xd503245fu) {
        IOLog("Tb375fcTouchHidMacos: %s prologue 0x%08x != bti c at %p\n",
              label, insn, (void *)addr);
        return nullptr;
    }
    return ptrauth_sign_unauthenticated((void *)addr, ptrauth_key_function_pointer, 0);
}

static uint64_t now_uptime_ms(void)
{
    uint64_t abs_t = 0, ns = 0;
    clock_get_uptime(&abs_t);
    absolutetime_to_nanoseconds(abs_t, &ns);
    return ns / 1000000ULL;
}

static const OSMetaClass *hid_get_meta_class(const void *self)
{
    (void)self;
    return gTouchMeta;
}

static IOReturn hid_new_report_descriptor(const void *self, IOMemoryDescriptor **descriptor)
{
    (void)self;
    if (!descriptor) return kIOReturnBadArgument;
    IOBufferMemoryDescriptor *buf = IOBufferMemoryDescriptor::withBytes(
        kTouchMouseReportDescriptor, sizeof(kTouchMouseReportDescriptor), kIODirectionNone);
    if (!buf) return kIOReturnNoMemory;
    *descriptor = buf;
    return kIOReturnSuccess;
}

static void install_hid_override(uint64_t *table, unsigned slot, void *fn)
{
    void *raw = ptrauth_strip(fn, ptrauth_key_function_pointer);
    table[slot] = (uint64_t)(uintptr_t)ptrauth_sign_unauthenticated(
        raw, ptrauth_key_function_pointer,
        ptrauth_blend_discriminator(&table[slot], tb710fu_hid_slot_diversity[slot]));
}

static IOReturn dispatch_pointer_report(const nvt_hid_pointer_report_t *rep)
{
    if (!rep) return kIOReturnBadArgument;
    IOService *drv = gTouchEventDriver;
    if (!drv) return kIOReturnNotReady;

    uint64_t ts = 0;
    clock_get_uptime(&ts);

    if (rep->wheel != 0) {
        if (!gSvcDispatchScrollFn) return kIOReturnUnsupported;
        gSvcDispatchScrollFn(drv, ts, (int32_t)rep->wheel, 0, 0, 0u);
        return kIOReturnSuccess;
    }

    uint32_t x = rep->x;
    uint32_t y = rep->y;
    if (x > 2943u) x = 2943u;
    if (y > 1839u) y = 1839u;
    const uint32_t buttons = rep->buttons;

    if (gUseRelativeFallback != 0u && gSvcDispatchRelPtrFn) {
        int32_t dx = 0, dy = 0;
        if (gHasRelLastPos) {
            dx = (int32_t)x - gRelLastX;
            dy = (int32_t)y - gRelLastY;
        }
        gRelLastX = (int32_t)x;
        gRelLastY = (int32_t)y;
        gHasRelLastPos = true;
        gSvcDispatchRelPtrFn(drv, ts, dx, dy, buttons, 0x100u /* kIOHIDEventOptionNotAccelerated */);
        gPrevDispatchedButtons = buttons;
        return kIOReturnSuccess;
    }

    if (!gAbsPtrEventFn || !gDrvDispatchEventFn) return kIOReturnUnsupported;

    /* Normalized 16.16 fixed-point [0.0, 1.0] matching IOHIDEvent::absolutePointerEvent().
     * Pass kIOHIDEventOptionNotAccelerated (0x100) — identical to DriverKit
     * IOHIDEventService::_DispatchAbsolutePointerEvent_Impl(..., accelerate=false) —
     * while supplying previousButtonState in x5 so both press and release button children
     * are emitted cleanly (avoiding the missing-z arg bug in legacy dispatchAbsolutePointerEvent). */
    const int32_t fx = (int32_t)(((uint64_t)x << 16) / 2943u);
    const int32_t fy = (int32_t)(((uint64_t)y << 16) / 1839u);
    const uint32_t prevBtns = gPrevDispatchedButtons;
    OSObject *ev = gAbsPtrEventFn(ts, fx, fy, 0, buttons, prevBtns, 0x100u);
    if (!ev) return kIOReturnNoMemory;
    gPrevDispatchedButtons = buttons;
    gDrvDispatchEventFn(drv, ev, 0u);
    ev->release();
    return kIOReturnSuccess;
}

}  // namespace

extern "C" {

void _GLOBAL__sub_I_Tb375fcTouchHid_cpp(void) __asm__("__GLOBAL__sub_I_Tb375fcTouchHid.cpp");
void _GLOBAL__sub_I_Tb375fcTouchHid_cpp(void)
{
    if (!gTouchMeta) {
        const OSSymbol *sym = OSSymbol::withCString("IOHIDDevice");
        const OSMetaClass *hidMeta = sym ? OSMetaClass::getMetaClassWithName(sym) : nullptr;
        if (sym) sym->release();
        if (hidMeta) {
            gTouchMeta = new (gTouchMetaStorage)
                Tb375fcTouchMetaClass("Tb375fcTouchHid", hidMeta, hidMeta->getClassSize());
        }
    }
}

void _GLOBAL__sub_I_Tb375fcStylusHid_cpp(void) __asm__("__GLOBAL__sub_I_Tb375fcStylusHid.cpp");
void _GLOBAL__sub_I_Tb375fcStylusHid_cpp(void) {}

IOService *tb375fc_touch_hid_allocate(void)
{
    const OSSymbol *sym = OSSymbol::withCString("IOHIDDevice");
    const OSMetaClass *hidMeta = sym ? OSMetaClass::getMetaClassWithName(sym) : nullptr;
    if (sym) sym->release();
    if (!hidMeta) {
        IOLog("Tb375fcTouchHidMacos: IOHIDDevice metaclass not found\n");
        return nullptr;
    }

    if (hidMeta->getClassSize() != TB710FU_HID_INSTANCE_BYTES) {
        IOLog("Tb375fcTouchHidMacos: IOHIDDevice size=0x%x != 0x%x\n",
              hidMeta->getClassSize(), TB710FU_HID_INSTANCE_BYTES);
        return nullptr;
    }

    if (!gTouchMeta) {
        IOLog("Tb375fcTouchHidMacos: gTouchMeta not registered via preModLoad/postModLoad\n");
        return nullptr;
    }

    const uintptr_t metaAddr = (uintptr_t)hidMeta;
    const uintptr_t slide = metaAddr - kHidMetaClassVa;
    if ((slide & 0x3fffULL) != 0ULL) {
        IOLog("Tb375fcTouchHidMacos: unaligned slide=0x%llx (meta=%p)\n",
              (unsigned long long)slide, (const void *)hidMeta);
        return nullptr;
    }

    const uintptr_t liveVtableAddr = kHidVtableVa + slide;
    const uintptr_t c2Addr = kHidC2Va + slide;
    if (!is_kernel_pointer((const void *)liveVtableAddr) || (liveVtableAddr & 7u) != 0u ||
        !is_kernel_pointer((const void *)c2Addr) || (c2Addr & 3u) != 0u) {
        IOLog("Tb375fcTouchHidMacos: invalid vtable=%p or c2=%p\n",
              (void *)liveVtableAddr, (void *)c2Addr);
        return nullptr;
    }

    uint32_t c2Prologue = 0;
    memcpy(&c2Prologue, (const void *)c2Addr, sizeof(c2Prologue));
    if (c2Prologue != 0xd503245fu) {
        IOLog("Tb375fcTouchHidMacos: C2 prologue 0x%08x != bti c at %p\n",
              c2Prologue, (void *)c2Addr);
        return nullptr;
    }

    gAbsPtrEventFn       = reinterpret_cast<AbsPtrEventFn>(resolve_bti_fn(kHidAbsPtrEventVa, slide, "absolutePointerEvent"));
    gDrvDispatchEventFn  = reinterpret_cast<DrvDispatchEventFn>(resolve_bti_fn(kHidDrvDispatchEventVa, slide, "IOHIDEventDriver::dispatchEvent"));
    gSvcDispatchScrollFn = reinterpret_cast<SvcDispatchScrollFn>(resolve_bti_fn(kHidSvcDispatchScrollVa, slide, "dispatchScrollWheelEvent"));
    gSvcDispatchRelPtrFn = reinterpret_cast<SvcDispatchRelPtrFn>(resolve_bti_fn(kHidSvcDispatchRelPtrVa, slide, "dispatchRelativePointerEvent"));
    (void)PE_parse_boot_argn("touch-rel", &gUseRelativeFallback, sizeof(gUseRelativeFallback));

    const volatile uint64_t *liveVtable = (const volatile uint64_t *)liveVtableAddr;
    for (unsigned i = 0; i < TB710FU_HID_VTABLE_SLOTS; ++i) {
        const uint64_t entry = liveVtable[i];
        const void *raw = ptrauth_strip((const void *)(uintptr_t)entry, ptrauth_key_function_pointer);
        if (!entry || !is_kernel_pointer(raw)) {
            IOLog("Tb375fcTouchHidMacos: bad live vtable slot %u (%p)\n", i, raw);
            return nullptr;
        }
    }

    for (unsigned i = 0; i < TB710FU_HID_VTABLE_SLOTS; ++i) {
        const uint16_t div = tb710fu_hid_slot_diversity[i];
        void *resigned = ptrauth_auth_and_resign(
            (void *)(uintptr_t)liveVtable[i],
            ptrauth_key_function_pointer,
            ptrauth_blend_discriminator((void *)(uintptr_t)&liveVtable[i], div),
            ptrauth_key_function_pointer,
            ptrauth_blend_discriminator((void *)&gAdoptedHidVtable[i], div));
        gAdoptedHidVtable[i] = (uint64_t)(uintptr_t)resigned;
    }
    install_hid_override(gAdoptedHidVtable, TB710FU_HID_SLOT_GET_META_CLASS, (void *)&hid_get_meta_class);
    install_hid_override(gAdoptedHidVtable, TB710FU_HID_SLOT_NEW_REPORT_DESC, (void *)&hid_new_report_descriptor);

    void *rawObj = OSObject::operator new(TB710FU_HID_INSTANCE_BYTES);
    if (!rawObj) {
        IOLog("Tb375fcTouchHidMacos: OSObject::operator new(0x%x) failed\n", TB710FU_HID_INSTANCE_BYTES);
        return nullptr;
    }
    memset(rawObj, 0, TB710FU_HID_INSTANCE_BYTES);

    typedef void (*C2Fn)(void *, const OSMetaClass *);
    C2Fn c2 = reinterpret_cast<C2Fn>(
        ptrauth_sign_unauthenticated((void *)c2Addr, ptrauth_key_function_pointer, 0));
    c2(rawObj, gTouchMeta);

    void *signedVptr = ptrauth_sign_unauthenticated(
        (void *)gAdoptedHidVtable, ptrauth_key_cxx_vtable_pointer,
        ptrauth_blend_discriminator(rawObj, kMetaClassBaseDiversity));
    memcpy(rawObj, &signedVptr, sizeof(signedVptr));

    IOService *dev = reinterpret_cast<IOService *>(rawObj);
    gTouchHidDevice = dev;
    nvt_pointer_init(&gPtrState);
    gPtrStateInited = true;
    gDownSentMs = 0ULL;
    gPrevDispatchedButtons = 0u;
    IOLog("Tb375fcTouchHidMacos: allocated & adopted %u IOHIDDevice slots (size=0x%x slide=0x%llx abs=%d disp=%d scr=%d rel=%u)\n",
          TB710FU_HID_VTABLE_SLOTS, hidMeta->getClassSize(), (unsigned long long)slide,
          gAbsPtrEventFn ? 1 : 0, gDrvDispatchEventFn ? 1 : 0,
          gSvcDispatchScrollFn ? 1 : 0, gUseRelativeFallback);
    return dev;
}

void tb375fc_touch_hid_post_init(IOService *dev)
{
    /* Deliberately do NOT attach Built-In, DisplayIntegrated, or ContainerID on macOS:
     * those properties cause hidd/BackBoard to route the device into BKDirectTouchState
     * instead of macOS desktop mouse pointer translation. */
    if (!dev) return;
    IOLog("Tb375fcTouchHidMacos: external USB Mouse mode (0x01/0x02, no DisplayIntegrated)\n");
}

void tb375fc_touch_hid_inspect_tree(bool *event_svc_found_out);

uint32_t tb375fc_touch_hid_is_ready(void)
{
    IOService *drv = gTouchEventDriver;
    if (!drv) return 0u;
    /* IOHIDEventService::_readyForInputReports is at offset +0xb8 bit 0 (verified 26C5035r). */
    const uint8_t flags = *reinterpret_cast<const volatile uint8_t *>(
        reinterpret_cast<const uint8_t *>(drv) + 0xb8u);
    return (flags & 1u) ? 1u : 0u;
}

IOReturn tb375fc_touch_hid_send_frame(const nvt_frame_t *frame, uint16_t *active_mask_out)
{
    if (!gPtrStateInited) {
        nvt_pointer_init(&gPtrState);
        gPtrStateInited = true;
    }
    uint16_t mask = 0;
    if (frame) {
        for (unsigned i = 0; i < frame->contact_count && i < NVT_MAX_SLOTS; ++i) {
            if (frame->contacts[i].active && frame->contacts[i].slot_id < NVT_MAX_SLOTS) {
                mask |= (uint16_t)(1u << frame->contacts[i].slot_id);
            }
        }
    }
    if (active_mask_out) *active_mask_out = mask;
    if (!frame) return kIOReturnBadArgument;

    if (!gTouchEventDriver) {
        bool found = false;
        tb375fc_touch_hid_inspect_tree(&found);
        if (!gTouchEventDriver) return kIOReturnNotReady;
    }

    const uint8_t prev_btn = gPtrState.last_buttons;
    nvt_hid_pointer_report_t reps[2];
    const int nrep = nvt_pointer_update(&gPtrState, frame, now_uptime_ms(), reps);
    if (nrep <= 0) return kIOReturnSuccess;

    if (nrep == 2) {
        /* Space paired reports (hover->leftDown or rightDown->rightUp) by 12ms so
         * WindowServer / AppKit processes cursor hover on a distinct frame before click. */
        IOReturn rc0 = dispatch_pointer_report(&reps[0]);
        IOSleep(12);
        IOReturn rc1 = dispatch_pointer_report(&reps[1]);
        if (reps[1].buttons == 0x01u) {
            gDownSentMs = now_uptime_ms();
        }
        return (rc1 == kIOReturnSuccess) ? rc0 : rc1;
    }

    /* Guarantee >= 32ms minimum hold on quick single taps before releasing left button. */
    if (prev_btn == 0x01u && reps[0].buttons == 0x00u && gDownSentMs != 0ULL) {
        uint64_t now_t = now_uptime_ms();
        if (now_t >= gDownSentMs && (now_t - gDownSentMs) < 32u) {
            IOSleep(static_cast<uint32_t>(32u - (now_t - gDownSentMs)));
        }
        gDownSentMs = 0ULL;
    }
    return dispatch_pointer_report(&reps[0]);
}

IOReturn tb375fc_touch_hid_release_all(void)
{
    IOReturn rc = kIOReturnSuccess;
    if (gPtrStateInited && (gPtrState.last_buttons != 0u || gPrevDispatchedButtons != 0u)) {
        nvt_hid_pointer_report_t rel = { 0x00u, gPtrState.last_x, gPtrState.last_y, 0 };
        rc = dispatch_pointer_report(&rel);
    }
    nvt_pointer_init(&gPtrState);
    gPtrStateInited = true;
    gDownSentMs = 0ULL;
    gHasRelLastPos = false;
    return rc;
}

void tb375fc_touch_hid_inspect_tree(bool *event_svc_found_out)
{
    if (event_svc_found_out) *event_svc_found_out = (gTouchEventDriver != nullptr);
    if (!gTouchHidDevice) return;
    static bool sEventDriverAttempted = false;
    OSIterator *c_it = gTouchHidDevice->getChildIterator(gIOServicePlane);
    if (!c_it) return;
    while (IORegistryEntry *iface = OSDynamicCast(IORegistryEntry, c_it->getNextObject())) {
        const char *icls = iface->getMetaClass() ? iface->getMetaClass()->getClassName() : "?";
        bool foundChild = false;
        OSIterator *g_it = iface->getChildIterator(gIOServicePlane);
        if (g_it) {
            while (IORegistryEntry *esvc = OSDynamicCast(IORegistryEntry, g_it->getNextObject())) {
                const char *ecls = esvc->getMetaClass() ? esvc->getMetaClass()->getClassName() : "?";
                IOService *esvcSvc = OSDynamicCast(IOService, esvc);
                if (!gTouchEventDriver && esvcSvc && strcmp(ecls, "IOHIDEventDriver") == 0) {
                    esvcSvc->retain();
                    gTouchEventDriver = esvcSvc;
                }
                IOLog("Tb375fcTouch[hid-tree]: iface=%s eventSvc=%s drv=%p\n",
                      icls, ecls, (void *)gTouchEventDriver);
                foundChild = true;
                if (event_svc_found_out) *event_svc_found_out = true;
            }
            g_it->release();
        }
        /* macOS 27 kernelcache omits IOHIDEventDriver's generic Mouse IOKitPersonalities
         * (moved to DriverKit, which depends on kernelmanagerd). Prelinked com.apple.iokit.IOHIDFamily
         * still ships concrete IOHIDEventDriver::alloc(), so instantiate and bind it directly
         * WITHOUT Built-In/DisplayIntegrated so hidd treats it as an external macOS Mouse! */
        if (!foundChild && !sEventDriverAttempted && strcmp(icls, "IOHIDInterface") == 0) {
            sEventDriverAttempted = true;
            IOService *ifaceSvc = OSDynamicCast(IOService, iface);
            OSObject *rawDrv = OSMetaClass::allocClassWithName("IOHIDEventDriver");
            IOService *drv = OSDynamicCast(IOService, rawDrv);
            if (ifaceSvc && drv) {
                OSDictionary *dprops = OSDictionary::withCapacity(2);
                bool inited = dprops && drv->init(dprops);
                if (dprops) dprops->release();
                bool attached = inited && drv->attach(ifaceSvc);
                bool started = attached && drv->start(ifaceSvc);
                if (started) {
                    drv->retain();
                    gTouchEventDriver = drv;
                    drv->registerService();
                    IOLog("Tb375fcTouchHidMacos: attached Mouse IOHIDEventDriver=%p to IOHIDInterface=%p (OK)\n",
                          (void *)drv, (void *)ifaceSvc);
                    if (event_svc_found_out) *event_svc_found_out = true;
                } else {
                    IOLog("Tb375fcTouchHidMacos: Mouse IOHIDEventDriver init=%d attach=%d start=%d FAILED\n",
                          (int)inited, (int)attached, (int)started);
                    if (attached) drv->detach(ifaceSvc);
                }
                drv->release();
            } else {
                IOLog("Tb375fcTouchHidMacos: allocClassWithName(IOHIDEventDriver) failed (raw=%p iface=%p)\n",
                      (void *)rawDrv, (void *)ifaceSvc);
                if (rawDrv) rawDrv->release();
            }
        }
    }
    c_it->release();
}

/* Stylus stubs for macOS (touch pointer first) */
IOService *tb375fc_stylus_hid_allocate(void) { return nullptr; }
IOReturn tb375fc_stylus_hid_send(const nvt_stylus_t *st, nvt_rotation_t rot, bool *in_range_out)
{
    (void)st; (void)rot;
    if (in_range_out) *in_range_out = false;
    return kIOReturnSuccess;
}
IOReturn tb375fc_stylus_hid_release(void) { return kIOReturnSuccess; }
void tb375fc_stylus_hid_inspect_tree(bool *event_svc_found_out)
{
    if (event_svc_found_out) *event_svc_found_out = true;
}

}  // extern "C"
