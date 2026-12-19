/*
 * Weak hook defaults for the TB375FC iPadOS 27.0.1 desktop kernel.
 *
 * Persistent Data storage hooks (native_ufs_store_*) are implemented in
 * package/Tb375fcPersistStore.cpp. Optional GPU / DPU / trace / display-wake
 * hooks are provided here with hidden weak visibility so static arm64e kernel
 * linking emits zero LC_DYLD_CHAINED_FIXUPS imports (required by XnuPrelink).
 */
#include <stdbool.h>
#include <stdint.h>

#define HIDDEN_WEAK __attribute__((weak, visibility("hidden")))

volatile uint32_t boot_log_rounds;
HIDDEN_WEAK volatile uint32_t native_ufs_dpu_state = 0;

int sheng_boot_watchdog_policy(void *process, uint64_t scratch);

int sheng_boot_watchdog_policy(void *process, uint64_t scratch)
{
    (void)process; (void)scratch;
    return 0;
}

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
