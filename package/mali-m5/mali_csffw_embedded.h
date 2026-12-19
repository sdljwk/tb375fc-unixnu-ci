/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Clean-room placeholder slot for local post-build injection of device-extracted
 * mali_csffw.bin (290,816 bytes, Valhall CSF v2.5). Zero vendor firmware bytes in git.
 */
#pragma once
#include <stdint.h>

static const uint8_t kTb375fcMaliCsfFwData[290816] __attribute__((used, aligned(16), section("__TEXT,__const"))) = {
    'M','A','L','I','F','W','_','S','L','O','T','_','V','1','\0'
};
static const uint32_t kTb375fcMaliCsfFwSize = sizeof(kTb375fcMaliCsfFwData);
