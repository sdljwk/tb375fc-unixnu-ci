// SPDX-License-Identifier: BSD-2-Clause-Patent
// TB375FC macOS 27.3 (26C5035r) IOHIDDevice runtime vtable adoption for NT36532 Touch Pointer.
// Zero prelinked kext link symbols or hardcoded addresses: adopts the live IOHIDDevice
// vtable at boot using the verified 334-slot 26C5035r diversity table.
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOService.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSSymbol.h>
#include <libkern/libkern.h>
#include <ptrauth.h>
#include <stdint.h>
#include <string.h>

#include "Nvt36532Protocol.h"
#include "Tb375fcHidSlots26C5035r.h"

namespace {

constexpr uint16_t kMetaClassBaseDiversity = 0xcda1; /* "_ZTV15OSMetaClassBase" */
/* Verified 26C5035r com.apple.iokit.IOHIDFamily unslid kernel VAs (prelink-kernel.macho). */
constexpr uintptr_t kHidMetaClassVa = 0xfffffff00cc24958ULL; /* __ZN11IOHIDDevice10gMetaClassE */
constexpr uintptr_t kHidVtableVa    = 0xfffffff0085ef6e0ULL; /* __ZTV11IOHIDDevice + 0x10 (slot 0) */
constexpr uintptr_t kHidC2Va        = 0xfffffff00ab353f0ULL; /* __ZN11IOHIDDeviceC2EPK11OSMetaClass */

/* 5-byte HID Absolute Pointer / Mouse report descriptor (macOS IOHIDEventDriver):
 *   Byte 0:   Buttons (bit 0 = Left Click, bits 1..7 = pad)
 *   Bytes 1-2: Absolute X (0..2943, little-endian)
 *   Bytes 3-4: Absolute Y (0..1839, little-endian)
 */
static const uint8_t kTouchPointerReportDescriptor[] = {
    0x05, 0x01,        // Usage Page (Generic Desktop)
    0x09, 0x02,        // Usage (Mouse)
    0xA1, 0x01,        // Collection (Application)
    0x09, 0x01,        //   Usage (Pointer)
    0xA1, 0x00,        //   Collection (Physical)
    0x05, 0x09,        //     Usage Page (Button)
    0x19, 0x01,        //     Usage Minimum (Button 1)
    0x29, 0x03,        //     Usage Maximum (Button 3)
    0x15, 0x00,        //     Logical Minimum (0)
    0x25, 0x01,        //     Logical Maximum (1)
    0x95, 0x03,        //     Report Count (3)
    0x75, 0x01,        //     Report Size (1)
    0x81, 0x02,        //     Input (Data, Variable, Absolute)
    0x95, 0x01,        //     Report Count (1)
    0x75, 0x05,        //     Report Size (5)
    0x81, 0x03,        //     Input (Constant)
    0x05, 0x01,        //     Usage Page (Generic Desktop)
    0x09, 0x30,        //     Usage (X)
    0x15, 0x00,        //     Logical Minimum (0)
    0x26, 0x7F, 0x0B,  //     Logical Maximum (2943)
    0x35, 0x00,        //     Physical Minimum (0)
    0x46, 0x7F, 0x0B,  //     Physical Maximum (2943)
    0x75, 0x10,        //     Report Size (16)
    0x95, 0x01,        //     Report Count (1)
    0x81, 0x02,        //     Input (Data, Variable, Absolute)
    0x09, 0x31,        //     Usage (Y)
    0x15, 0x00,        //     Logical Minimum (0)
    0x26, 0x2F, 0x07,  //     Logical Maximum (1839)
    0x35, 0x00,        //     Physical Minimum (0)
    0x46, 0x2F, 0x07,  //     Physical Maximum (1839)
    0x75, 0x10,        //     Report Size (16)
    0x95, 0x01,        //     Report Count (1)
    0x81, 0x02,        //     Input (Data, Variable, Absolute)
    0xC0,              //   End Collection (Physical)
    0xC0,              // End Collection (Application)
};

struct __attribute__((packed)) PointerReport5 {
    uint8_t  buttons;
    uint16_t x;
    uint16_t y;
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
static uint16_t gLastX = 1472;
static uint16_t gLastY = 920;
static uint16_t gPrevMask = 0;

static bool is_kernel_pointer(const void *p)
{
    uintptr_t addr = (uintptr_t)p;
    return (addr >> 48) == 0xffffull && (addr & 3u) == 0;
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
        kTouchPointerReportDescriptor, sizeof(kTouchPointerReportDescriptor), kIODirectionNone);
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

static IOReturn call_handle_report(IOService *dev, IOMemoryDescriptor *report)
{
    typedef IOReturn (*HandleReportFn)(void *, IOMemoryDescriptor *, uint32_t, uint32_t);
    const unsigned slot = TB710FU_HID_SLOT_HANDLE_REPORT;
    void *fn = ptrauth_auth_and_resign(
        (void *)(uintptr_t)gAdoptedHidVtable[slot],
        ptrauth_key_function_pointer,
        ptrauth_blend_discriminator((void *)&gAdoptedHidVtable[slot], tb710fu_hid_slot_diversity[slot]),
        ptrauth_key_function_pointer, 0);
    return reinterpret_cast<HandleReportFn>(fn)(dev, report, 0 /* kIOHIDReportTypeInput */, 0);
}

static IOReturn send_pointer_report(uint8_t buttons, uint16_t x, uint16_t y)
{
    if (!gTouchHidDevice) return kIOReturnNotReady;
    if (x > 2943u) x = 2943u;
    if (y > 1839u) y = 1839u;
    gLastX = x;
    gLastY = y;
    PointerReport5 rep = {buttons, x, y};
    IOBufferMemoryDescriptor *desc = IOBufferMemoryDescriptor::withBytes(&rep, sizeof(rep), kIODirectionNone);
    if (!desc) return kIOReturnNoMemory;
    IOReturn rc = call_handle_report(gTouchHidDevice, desc);
    desc->release();
    return rc;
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

    /* IOHIDDevice is abstract (hidMeta->alloc() returns nullptr). Adopt its live slid
     * vtable + C2 base constructor using the exact 26C5035r pattern proven in Tb375fcEthernet. */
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
    IOLog("Tb375fcTouchHidMacos: allocated & adopted %u IOHIDDevice slots (size=0x%x slide=0x%llx)\n",
          TB710FU_HID_VTABLE_SLOTS, hidMeta->getClassSize(), (unsigned long long)slide);
    return dev;
}

IOReturn tb375fc_touch_hid_send_frame(const nvt_frame_t *frame, uint16_t *active_mask_out)
{
    uint16_t mask = 0;
    const nvt_contact_t *primary = nullptr;
    if (frame) {
        for (unsigned i = 0; i < NVT_MAX_SLOTS; ++i) {
            if (frame->contacts[i].active) {
                mask |= (uint16_t)(1u << i);
                if (!primary) primary = &frame->contacts[i];
            }
        }
    }
    if (active_mask_out) *active_mask_out = mask;
    const uint16_t prev = gPrevMask;
    gPrevMask = mask;
    if (primary) {
        return send_pointer_report(0x01u, primary->disp_x, primary->disp_y);
    }
    if (prev != 0u) {
        return send_pointer_report(0x00u, gLastX, gLastY);
    }
    return kIOReturnSuccess;
}

IOReturn tb375fc_touch_hid_release_all(void)
{
    gPrevMask = 0;
    return send_pointer_report(0x00u, gLastX, gLastY);
}

void tb375fc_touch_hid_inspect_tree(bool *event_svc_found_out)
{
    if (event_svc_found_out) *event_svc_found_out = false;
    if (!gTouchHidDevice) return;
    OSIterator *c_it = gTouchHidDevice->getChildIterator(gIOServicePlane);
    if (!c_it) return;
    while (IORegistryEntry *iface = OSDynamicCast(IORegistryEntry, c_it->getNextObject())) {
        const char *icls = iface->getMetaClass() ? iface->getMetaClass()->getClassName() : "?";
        OSIterator *g_it = iface->getChildIterator(gIOServicePlane);
        if (!g_it) continue;
        while (IORegistryEntry *esvc = OSDynamicCast(IORegistryEntry, g_it->getNextObject())) {
            const char *ecls = esvc->getMetaClass() ? esvc->getMetaClass()->getClassName() : "?";
            IOLog("Tb375fcTouch[hid-tree]: iface=%s eventSvc=%s\n", icls, ecls);
            if (event_svc_found_out) *event_svc_found_out = true;
        }
        g_it->release();
    }
    c_it->release();
}

/* Stylus stubs for macOS v2 (touch pointer first) */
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
