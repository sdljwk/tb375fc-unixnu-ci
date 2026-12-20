// SPDX-License-Identifier: BSD-2-Clause-Patent
// Stub header replacing TB710FU Qualcomm backlight hooks for TB375FC (MT6897).
// TB375FC backlight (disp_pwm0@1100e000) is driven by Tb375fcPower.cpp.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define TB710FU_BACKLIGHT_MAX_NITS 500u
#define TB710FU_SY7758_MAX_LEVEL 4095u

static inline bool tb710fu_backlight_start_native(int *percent) {
    if (percent) *percent = 80;
    return false;
}
static inline unsigned tb710fu_backlight_level_for_percent(unsigned percent) {
    return percent;
}
static inline unsigned tb710fu_backlight_milli_nits_for_level(unsigned level, unsigned max_nits) {
    return level * max_nits * 10u;
}
static inline bool tb710fu_backlight_power(bool on) {
    (void)on;
    return false;
}
static inline bool tb710fu_backlight_is_off(void) {
    return false;
}
extern "C" inline void tb710fu_backlight_submit_native(uint64_t val) {
    (void)val;
}
