/*
 * Weak hook defaults for the TB375FC iPadOS 27.0.1 desktop kernel.
 *
 * Persistent Data storage hooks (native_ufs_store_*) are implemented in
 * package/Tb375fcPersistStore.cpp. Optional GPU / DPU / trace / display-wake
 * hooks are provided here with hidden weak visibility so static arm64e kernel
 * linking emits zero LC_DYLD_CHAINED_FIXUPS imports (required by XnuPrelink).
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define HIDDEN_WEAK __attribute__((weak, visibility("hidden")))

volatile uint32_t boot_log_rounds;
HIDDEN_WEAK volatile uint32_t native_ufs_dpu_state = 0;

HIDDEN_WEAK bool native_adreno_fences(uint32_t *submitted, uint32_t *retired)
{
    (void)submitted; (void)retired;
    return false;
}

HIDDEN_WEAK bool native_adreno_fences_detail(uint32_t *a, uint32_t *b, uint32_t *c)
{
    (void)a; (void)b; (void)c;
    return false;
}

HIDDEN_WEAK int native_gpu_trace_enabled(void)
{
    return 0;
}

HIDDEN_WEAK void native_gpu_trace_record(uint32_t event, uint32_t pid, const uint64_t *values, uint32_t count)
{
    (void)event; (void)pid; (void)values; (void)count;
}

HIDDEN_WEAK uint32_t native_ufs_dpu_map(unsigned slot, const uint64_t *pages, unsigned count)
{
    (void)slot; (void)pages; (void)count;
    return 0;
}

HIDDEN_WEAK void tb375fc_display_kick_vsync(void)
{
}

HIDDEN_WEAK void tb375fc_mali_note_ui_activity(void)
{
}

HIDDEN_WEAK void tb375fc_mali_note_display_power(bool on)
{
    (void)on;
}

HIDDEN_WEAK uint64_t tb375fc_mali_ws_submitted_seq(void)
{
    return 0;
}

HIDDEN_WEAK uint32_t tb375fc_mali_wait_ws_seq(uint64_t wantSeq, uint32_t max_us)
{
    (void)wantSeq; (void)max_us;
    return 0;
}

HIDDEN_WEAK uint32_t tb375fc_mali_wait_ws_idle(uint32_t max_us)
{
    (void)max_us;
    return 0;
}

/* macOS 27.3 ArmCpu / RamBlock / exit-trace / optional desktop driver weak defaults */
HIDDEN_WEAK void *arm64_platform_idle_enter_hook = 0;
HIDDEN_WEAK void *arm64_platform_idle_resume_hook = 0;
HIDDEN_WEAK void *arm64_platform_sleep_hook = 0;
HIDDEN_WEAK volatile int native_external_display_active = 0;
HIDDEN_WEAK volatile int native_legacy_panel_off = 0;
HIDDEN_WEAK volatile int sheng_system_sleeping = 0;

HIDDEN_WEAK void native_exit_trace(void *p, int rv)
{
    (void)p; (void)rv;
}

HIDDEN_WEAK int sheng_sched_has_active_gpu_render(void)
{
    return 0;
}

HIDDEN_WEAK int native_ufs_store_readv(uint64_t lba, const void *iov, uint32_t count)
{
    (void)lba; (void)iov; (void)count;
    return -1;
}

HIDDEN_WEAK void native_legacy_display_late_probe(void) {}
HIDDEN_WEAK void tb375fc_aks_probe(void) {}

/* Weak defaults for GopFramebuffer NativeLegacyDisplay optional GPU/DPU hooks */
HIDDEN_WEAK uint32_t tb375fc_get_orient_state(void) { return 0u; }
HIDDEN_WEAK void sheng_gpu_note_display_wait(void) {}
HIDDEN_WEAK int sheng_dpu_vblank_register(void (*cb)(void *), void *ctx) { (void)cb; (void)ctx; return -1; }
HIDDEN_WEAK void sheng_dpu_vblank_arm(bool enable) { (void)enable; }
HIDDEN_WEAK uint64_t sheng_dpu_vblank_last_abs(void) { return 0; }
HIDDEN_WEAK bool native_adreno_both_rings_fences(uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d) { (void)a; (void)b; (void)c; (void)d; return false; }
HIDDEN_WEAK bool native_adreno_ring_done_lockfree(uint32_t ring_done[2], uint32_t *recovery_epoch) { (void)ring_done; (void)recovery_epoch; return false; }
HIDDEN_WEAK bool native_dpu_ubwc_ready(void) { return false; }
HIDDEN_WEAK void native_dpu_set_scanout_slot(unsigned slot, uint64_t physical) { (void)slot; (void)physical; }
HIDDEN_WEAK bool native_dpu_retain_ubwc_companion(uint64_t anchor_pa, void **out_comp, uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d) { (void)anchor_pa; (void)out_comp; (void)a; (void)b; (void)c; (void)d; return false; }
HIDDEN_WEAK bool native_dpu_ubwc_companion_matches(uint64_t anchor_pa, const void *comp_desc, bool cur_active) { (void)anchor_pa; (void)comp_desc; (void)cur_active; return false; }
HIDDEN_WEAK void sheng_display_standby_notify(bool off) { (void)off; }
HIDDEN_WEAK void sheng_display_standby_wait_awake(void) {}
HIDDEN_WEAK void native_adreno_scanout_released(void) {}

/* Final 4 weak defaults for GopDisplaySupport / Tb375fcTouchProbe */
HIDDEN_WEAK volatile int gTb375fcDisplayOff = 0;
HIDDEN_WEAK volatile uint64_t native_legacy_pipe_stats[8] = {0};
HIDDEN_WEAK int tb375fc_stylus_dispatch_gesture(uint32_t kind) { (void)kind; return 0; }
HIDDEN_WEAK void *tb375fc_stylus_mgmt_hid_allocate(void) { return 0; }
HIDDEN_WEAK void tb375fc_backlight_probe(void) {}
HIDDEN_WEAK void tb375fc_buttons_probe(void) {}
HIDDEN_WEAK void tb375fc_mali_probe(void) {}
HIDDEN_WEAK void tb375fc_touch_probe(void) {}

/* AppleKeyStoreState (NativeKeyStoreEvents.cpp) board callbacks for macOS 27.3. */
void native_keyevents_open_refused(void) {}
bool native_aks_state_enabled(void) { return true; }
uint32_t native_aks_lock_state(void) { return 4u; } /* bit 2: unlocked since boot */
int native_aks_per_user_not_found(void) { return 1; }
int native_aks_soft_screen_lock(void) { return 3; }
void native_aks_call(uint32_t selector, int32_t result) { (void)selector; (void)result; }
void native_aks_call_detail(uint32_t selector, uint32_t scalar_in_count, uint64_t scalar_in0, int32_t result) {
    (void)selector; (void)scalar_in_count; (void)scalar_in0; (void)result;
}
void native_aks_opened(void) {}
size_t native_aks_device_id(uint8_t *out, size_t capacity) {
    static const uint8_t kId[16] = {
        0x54, 0x42, 0x33, 0x37, 0x35, 0x46, 0x43, 0x00,
        0x4d, 0x54, 0x36, 0x38, 0x39, 0x37, 0x27, 0x03
    };
    size_t n = capacity < sizeof(kId) ? capacity : sizeof(kId);
    for (size_t i = 0; i < n; i++) out[i] = kId[i];
    return n;
}
