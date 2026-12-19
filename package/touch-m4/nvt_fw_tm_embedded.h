/* SPDX-License-Identifier: BSD-2-Clause-Patent
 * Clean-room placeholder slot for local post-build injection of device-extracted
 * novatek_ts_fw_tm.bin (245,760 bytes). Zero vendor firmware bytes in git.
 */
#ifndef NVT_FW_TM_EMBEDDED_H
#define NVT_FW_TM_EMBEDDED_H
#include <stddef.h>
#include <stdint.h>

static const uint8_t kNvtFwTm[245760] __attribute__((used, aligned(16), section("__TEXT,__const"))) = {
    'N','V','T','F','W','_','S','L','O','T','_','V','1','\0'
};
static const size_t kNvtFwTmLen = sizeof(kNvtFwTm);
#endif
