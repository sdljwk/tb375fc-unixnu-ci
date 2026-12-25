/*
 * SPDX-License-Identifier: BSD-2-Clause-Patent
 * TB375FC / MT6897 early XNU flight recorder, xnu-12377 arm64(e).
 *
 * Port of Tb375fcDiagDxe.c UfsWrite and the hardware-tested XNU 16.5 driver
 * hakios.tb375fc_ufs_ro.c read_block_or_fr/issue_fr_write. Addresses and LUN
 * come from this device, not sheng. See Tb375fcDiag.h for integration/layout.
 * Writes only the two log slots inside the authorized mrdump window.
 *
 * DMA uses small, page-aligned kernel BSS buffers, translated with kvtophys;
 * never mistake a kernel virtual pointer for a physical DMA address. Cache
 * maintenance is to PoC, as in stage0/ufs_ro.c. One 4 KiB WRITE(10) at a time
 * also works with the PWM-G1 link left by LK (no link/power-mode changes).
 */
#include "Tb375fcDiag.h"
#include <stddef.h>

/* Same ABI as machine_routines.h / arm/pmap.h on arm64 XNU. Keeping this
 * archive independent of generated XNU headers permits a freestanding build.
 */
extern uintptr_t ml_io_map(uintptr_t pa, uintptr_t size);
extern uint64_t kvtophys(uintptr_t va);
extern int tb375fc_ufs_write_mrdump_block(uint32_t lba, const void *in);
void tb375fc_diag_fb_yield(void);

#define UFS_PA      0x112b0000u
#define MRD_LBA     31170552u
#define MRD_BLOCKS  65536u
#define BLOCK       TB375FC_DIAG_BLOCK
#define LOG_BYTES   TB375FC_DIAG_LOG_BYTES
#define LOG_BLOCK   TB375FC_DIAG_SLOT_BLOCK
#define SLOT_BLOCKS TB375FC_DIAG_SLOT_BLOCKS
#define CAP  0x00u
#define AHIT 0x18u
#define IS   0x20u
#define IE   0x24u
#define HCS  0x30u
#define HCE  0x34u
#define BA   0x50u
#define BAU  0x54u
#define DBR  0x58u
#define CLR  0x5cu
#define RSR  0x60u
#define CNR  0x64u
#define TMDBR 0x78u
#define UIC_UE (1u << 2)
#define FATAL ((1u << 11) | (1u << 12) | (1u << 16) | (1u << 17))
#define RESP 512u
#define PRDT 1024u
#define LUN 2u
#define ALIGN_DMA __attribute__((aligned(16384)))

_Static_assert(LOG_BLOCK >= 12u * 5291u, "overlaps screenshot slots");
_Static_assert(LOG_BLOCK + 2u * SLOT_BLOCKS <= 64512u, "overlaps UEFI log");
_Static_assert(LOG_BYTES == (SLOT_BLOCKS - 1u) * BLOCK, "log slot size");

static uint32_t list[256] ALIGN_DMA;
static uint8_t command[2048] ALIGN_DMA;
static uint8_t bounce[BLOCK] ALIGN_DMA;
/* Two independent tails, as UniXNU-uke UkeLastLog's msgbuf capture plus the
 * early console. Tap msgbuf at its producer instead of sampling msg_bufx:
 * this preserves exact wrap boundaries and never takes the BSD log lock.
 * Section labels fit in the 128 bytes left in the existing on-disk payload.
 */
#define CON_BYTES 8192u
#define MSG_BYTES 12288u
#define GPU_BYTES (LOG_BYTES - 128u - CON_BYTES - MSG_BYTES)
_Static_assert(CON_BYTES + MSG_BYTES + GPU_BYTES + 128u == LOG_BYTES, "diag split");
static uint8_t ring[CON_BYTES], log_ring[MSG_BYTES], gpu_ring[GPU_BYTES], snapshot[LOG_BYTES];
static char gpu_line[240];
static uint32_t gpu_line_len;
static uint64_t gpu_total;
static uint32_t ring_lock, io_lock, enabled, stopped, vm_called;
static uint32_t dropped, panic_seen, error_code = TB375FC_DIAG_NOT_READY;
static uint32_t seq, writes, errors;
static uint64_t total, log_total, boot_counter, frequency, last_flush;
static uintptr_t hci;
static uint64_t list_pa, command_pa, bounce_pa;

static uint64_t ticks(void)
{
    uint64_t n;
    __asm__ volatile("mrs %0, cntpct_el0" : "=r"(n));
    return n;
}

static uint64_t irq_save(void)
{
    uint64_t daif;
    __asm__ volatile("mrs %0, daif\n\tmsr daifset, #3" : "=r"(daif) :: "memory");
    return daif;
}

static void irq_restore(uint64_t daif)
{
    __asm__ volatile("msr daif, %0" :: "r"(daif) : "memory");
}

static int try_lock(uint32_t *lock)
{
    return !__atomic_exchange_n(lock, 1u, __ATOMIC_ACQUIRE);
}

static void unlock(uint32_t *lock)
{
    __atomic_store_n(lock, 0u, __ATOMIC_RELEASE);
}

/* Direct live framebuffer console at verified ZUXOS 1.5.10.123 scanout base 0xFC16F000.
 * Maps top 12 MiB (rows 0..1068 of 2944x1840x32), draws 3x scaled 5x7 ASCII glyphs
 * (18x27 px -> 160 cols x 36 rows) below the green handoff bar, and yields automatically
 * when NativeLegacyDisplay activates. */
#define FB_PA         0xFC16F000u
#define FB_MAP_BYTES  0x00C00000u
#define FB_STRIDE_PX  2944u
#define FB_TOP_Y      40u
#define FB_SCALE      3u
#define FB_CELL_W     (6u * FB_SCALE)
#define FB_CELL_H     (9u * FB_SCALE)
#define FB_COLS       160u
#define FB_ROWS       36u
#define FB_BG         0xFF0A1424u
#define FB_FG         0xFFFFFFFFu
#define FB_CURSOR_BAR 0xFF20AA55u

static uintptr_t fb_va;
static uint32_t fb_lock, fb_yielded, fb_col, fb_row;

/* Compact 5x7 ASCII font (0x20..0x7E), 5 columns per glyph, bit0=top..bit6=bottom. */
static const uint8_t font5x7[96][5] = {
    {0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x5F,0x00,0x00},{0x00,0x07,0x00,0x07,0x00},{0x14,0x7F,0x14,0x7F,0x14},
    {0x24,0x2A,0x7F,0x2A,0x12},{0x23,0x13,0x08,0x64,0x62},{0x36,0x49,0x55,0x22,0x50},{0x00,0x05,0x03,0x00,0x00},
    {0x00,0x1C,0x22,0x41,0x00},{0x00,0x41,0x22,0x1C,0x00},{0x14,0x08,0x3E,0x08,0x14},{0x08,0x08,0x3E,0x08,0x08},
    {0x00,0x50,0x30,0x00,0x00},{0x08,0x08,0x08,0x08,0x08},{0x00,0x60,0x60,0x00,0x00},{0x20,0x10,0x08,0x04,0x02},
    {0x3E,0x51,0x49,0x45,0x3E},{0x00,0x42,0x7F,0x40,0x00},{0x42,0x61,0x51,0x49,0x46},{0x21,0x41,0x45,0x4B,0x31},
    {0x18,0x14,0x12,0x7F,0x10},{0x27,0x45,0x45,0x45,0x39},{0x3C,0x4A,0x49,0x49,0x30},{0x01,0x71,0x09,0x05,0x03},
    {0x36,0x49,0x49,0x49,0x36},{0x06,0x49,0x49,0x29,0x1E},{0x00,0x36,0x36,0x00,0x00},{0x00,0x56,0x36,0x00,0x00},
    {0x08,0x14,0x22,0x41,0x00},{0x14,0x14,0x14,0x14,0x14},{0x00,0x41,0x22,0x14,0x08},{0x02,0x01,0x51,0x09,0x06},
    {0x32,0x49,0x79,0x41,0x3E},{0x7E,0x11,0x11,0x11,0x7E},{0x7F,0x49,0x49,0x49,0x36},{0x3E,0x41,0x41,0x41,0x22},
    {0x7F,0x41,0x41,0x22,0x1C},{0x7F,0x49,0x49,0x49,0x41},{0x7F,0x09,0x09,0x09,0x01},{0x3E,0x41,0x49,0x49,0x7A},
    {0x7F,0x08,0x08,0x08,0x7F},{0x00,0x41,0x7F,0x41,0x00},{0x20,0x40,0x41,0x3F,0x01},{0x7F,0x08,0x14,0x22,0x41},
    {0x7F,0x40,0x40,0x40,0x40},{0x7F,0x02,0x0C,0x02,0x7F},{0x7F,0x04,0x08,0x10,0x7F},{0x3E,0x41,0x41,0x41,0x3E},
    {0x7F,0x09,0x09,0x09,0x06},{0x3E,0x41,0x51,0x21,0x5E},{0x7F,0x09,0x19,0x29,0x46},{0x46,0x49,0x49,0x49,0x31},
    {0x01,0x01,0x7F,0x01,0x01},{0x3F,0x40,0x40,0x40,0x3F},{0x1F,0x20,0x40,0x20,0x1F},{0x3F,0x40,0x38,0x40,0x3F},
    {0x63,0x14,0x08,0x14,0x63},{0x07,0x08,0x70,0x08,0x07},{0x61,0x51,0x49,0x45,0x43},{0x00,0x7F,0x41,0x41,0x00},
    {0x02,0x04,0x08,0x10,0x20},{0x00,0x41,0x41,0x7F,0x00},{0x04,0x02,0x01,0x02,0x04},{0x40,0x40,0x40,0x40,0x40},
    {0x00,0x01,0x02,0x04,0x00},{0x20,0x54,0x54,0x54,0x78},{0x7F,0x48,0x44,0x44,0x38},{0x38,0x44,0x44,0x44,0x20},
    {0x38,0x44,0x44,0x48,0x7F},{0x38,0x54,0x54,0x54,0x18},{0x08,0x7E,0x09,0x01,0x02},{0x0C,0x52,0x52,0x52,0x3E},
    {0x7F,0x08,0x04,0x04,0x78},{0x00,0x44,0x7D,0x40,0x00},{0x20,0x40,0x44,0x3D,0x00},{0x7F,0x10,0x28,0x44,0x00},
    {0x00,0x41,0x7F,0x40,0x00},{0x7C,0x04,0x18,0x04,0x78},{0x7C,0x08,0x04,0x04,0x78},{0x38,0x44,0x44,0x44,0x38},
    {0x7C,0x14,0x14,0x14,0x08},{0x08,0x14,0x14,0x18,0x7C},{0x7C,0x08,0x04,0x04,0x08},{0x48,0x54,0x54,0x54,0x20},
    {0x04,0x3F,0x44,0x40,0x20},{0x3C,0x40,0x40,0x20,0x7C},{0x1C,0x20,0x40,0x20,0x1C},{0x3C,0x40,0x30,0x40,0x3C},
    {0x44,0x28,0x10,0x28,0x44},{0x0C,0x50,0x50,0x50,0x3C},{0x44,0x64,0x54,0x4C,0x44},{0x00,0x08,0x36,0x41,0x00},
    {0x00,0x00,0x7F,0x00,0x00},{0x00,0x41,0x36,0x08,0x00},{0x08,0x04,0x08,0x10,0x08},{0x00,0x00,0x00,0x00,0x00}
};

static void fb_clear_row(uint32_t row, uint32_t color)
{
    if (!fb_va || row >= FB_ROWS) return;
    volatile uint32_t *base = (volatile uint32_t *)fb_va;
    uint32_t y0 = FB_TOP_Y + row * FB_CELL_H;
    for (uint32_t dy = 0; dy < FB_CELL_H; dy++) {
        volatile uint32_t *line = base + (size_t)(y0 + dy) * FB_STRIDE_PX;
        for (uint32_t x = 0; x < FB_COLS * FB_CELL_W; x++) line[x] = color;
    }
}

static void fb_putc_locked(char ch)
{
    if (!fb_va || __atomic_load_n(&fb_yielded, __ATOMIC_ACQUIRE)) return;
    if (ch == '\r') { fb_col = 0; return; }
    if (ch == '\n') {
        fb_col = 0;
        fb_row = (fb_row + 1u) % FB_ROWS;
        fb_clear_row(fb_row, FB_BG);
        fb_clear_row((fb_row + 1u) % FB_ROWS, FB_CURSOR_BAR);
        return;
    }
    if (fb_col >= FB_COLS) {
        fb_col = 0;
        fb_row = (fb_row + 1u) % FB_ROWS;
        fb_clear_row(fb_row, FB_BG);
        fb_clear_row((fb_row + 1u) % FB_ROWS, FB_CURSOR_BAR);
    }
    unsigned idx = ((unsigned char)ch >= 0x20u && (unsigned char)ch <= 0x7eu) ? ((unsigned char)ch - 0x20u) : 0u;
    const uint8_t *g = font5x7[idx];
    volatile uint32_t *base = (volatile uint32_t *)fb_va;
    uint32_t x0 = 16u + fb_col * FB_CELL_W;
    uint32_t y0 = FB_TOP_Y + fb_row * FB_CELL_H;
    for (uint32_t gy = 0; gy < 7u; gy++) {
        for (uint32_t gx = 0; gx < 5u; gx++) {
            uint32_t c = ((g[gx] >> gy) & 1u) ? FB_FG : FB_BG;
            for (uint32_t sy = 0; sy < FB_SCALE; sy++) {
                volatile uint32_t *p = base + (size_t)(y0 + gy * FB_SCALE + sy) * FB_STRIDE_PX + x0 + gx * FB_SCALE;
                p[0] = c; p[1] = c; p[2] = c;
            }
        }
    }
    fb_col++;
}

static void fb_emit_char(char ch)
{
    if (!__atomic_load_n(&fb_va, __ATOMIC_ACQUIRE) || __atomic_load_n(&fb_yielded, __ATOMIC_ACQUIRE)) return;
    uint64_t irq = irq_save();
    if (try_lock(&fb_lock)) {
        fb_putc_locked(ch);
        unlock(&fb_lock);
    }
    irq_restore(irq);
}

void tb375fc_diag_fb_yield(void)
{
    __atomic_store_n(&fb_yielded, 1u, __ATOMIC_RELEASE);
}

static void zero(void *p, size_t n)
{
    uint8_t *b = p;
    while (n--) *b++ = 0;
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static uint32_t crc32(const uint8_t *p, size_t n)
{
    uint32_t crc = ~0u;
    while (n--) {
        crc ^= *p++;
        for (unsigned i = 0; i < 8; i++) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

static uint32_t elapsed_ms(uint64_t now)
{
    uint64_t d = now - boot_counter;
    return (uint32_t)((d / frequency) * 1000u + (d % frequency) * 1000u / frequency);
}

/* All DMA buffers are exclusively CPU-owned while this runs. CIVAC before
 * and after device writes prevents a dirty CPU line overwriting the response.
 */
static void cache_dma(void *p, size_t n)
{
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    uintptr_t step = (uintptr_t)4u << ((ctr >> 16) & 15u);
    uintptr_t end = (uintptr_t)p + n;
    for (uintptr_t a = (uintptr_t)p & ~(step - 1u); a < end; a += step)
        __asm__ volatile("dc civac, %0" :: "r"(a) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

static uint32_t rd(unsigned r)
{
    return *(volatile uint32_t *)(hci + r);
}

static void wr(unsigned r, uint32_t v)
{
    *(volatile uint32_t *)(hci + r) = v;
    __asm__ volatile("dsb sy" ::: "memory");
}

static int wait_bits(unsigned r, uint32_t mask, uint32_t want, uint64_t deadline)
{
    do {
        if ((rd(r) & mask) == want) return 1;
    } while (ticks() < deadline);
    return 0;
}

static void absorb_uic_error(void)
{
    if (rd(IS) & UIC_UE) {
        for (unsigned i = 0; i < 5; i++) (void)rd(0x38u + 4u * i);
        wr(IS, UIC_UE);
    }
}

/* Single allow-list predicate, applied to both the request and encoded CDB.
 * No externally supplied LBA, LUN, length or DMA address is accepted by APIs.
 */
static int __attribute__((unused)) write_permitted(uint32_t lba, uint32_t blocks)
{
    return blocks == 1 && lba >= MRD_LBA + LOG_BLOCK &&
        (uint64_t)lba + blocks <= (uint64_t)MRD_LBA + LOG_BLOCK + 2u * SLOT_BLOCKS &&
        (uint64_t)lba + blocks <= (uint64_t)MRD_LBA + MRD_BLOCKS;
}

static int dma_extent(void *p, size_t n, uint64_t *pa)
{
    *pa = kvtophys((uintptr_t)p);
    return *pa && !(*pa & (BLOCK - 1u)) &&
        kvtophys((uintptr_t)p + n - 1u) == *pa + n - 1u &&
        ((rd(CAP) & (1u << 24)) || !((*pa + n - 1u) >> 32));
}

static int fail(uint32_t why)
{
    __atomic_store_n(&error_code, why, __ATOMIC_RELAXED);
    return -(int)why;
}

/* Caller holds io_lock. Overall snapshot budget is one second, plus at most
 * 100 ms cleanup for each failed command. Never service/disable the watchdog.
 * Like the verified UEFI path, save/restore the firmware's transfer-list base.
 */
static int transfer_block(uint32_t lba, uint64_t deadline, int read)
{
    uint32_t status = TB375FC_DIAG_TIMEOUT;
    if (!read && !write_permitted(lba, 1)) return fail(TB375FC_DIAG_POLICY);
    if (ticks() >= deadline) return fail(TB375FC_DIAG_TIMEOUT);
    absorb_uic_error();
    uint32_t lo = rd(BA), hi = rd(BAU), old_is = rd(IS), cnr = rd(CNR);
    if (rd(HCE) != 1 || (rd(HCS) & 3u) != 3u || rd(RSR) != 1 ||
        rd(DBR) || rd(TMDBR) || rd(AHIT) || rd(IE) || (old_is & FATAL)) {
        __atomic_store_n(&enabled, 0u, __ATOMIC_RELEASE);
        return fail(TB375FC_DIAG_STATE);
    }
    zero(list, sizeof(list)); zero(command, sizeof(command));
    command[0] = 1; command[1] = read ? 0x40 : 0x20; command[2] = LUN;
    put32(command + 12, BLOCK);
    command[16] = read ? 0x28 : 0x2a; put32(command + 18, lba); command[24] = 1;
    uint32_t *prdt = (uint32_t *)(command + PRDT);
    prdt[0] = (uint32_t)bounce_pa; prdt[1] = (uint32_t)(bounce_pa >> 32); prdt[3] = BLOCK - 1u;
    list[0] = (1u << 28) | (read ? 2u : 1u) << 25; list[2] = 15;
    list[4] = (uint32_t)command_pa; list[5] = (uint32_t)(command_pa >> 32);
    list[6] = (RESP / 4u) << 16 | RESP / 4u;
    list[7] = (PRDT / 4u) << 16 | 1u;
    if (command[16] != (read ? 0x28 : 0x2a) || command[2] != LUN || get32(command + 12) != BLOCK ||
        (!read && !write_permitted(get32(command + 18), (uint32_t)command[23] << 8 | command[24])))
        return fail(TB375FC_DIAG_POLICY);
    cache_dma(list, sizeof(list)); cache_dma(command, sizeof(command)); cache_dma(bounce, BLOCK);
    wr(RSR, 0);
    if (wait_bits(RSR, 1, 0, deadline) && !rd(DBR)) {
        wr(BA, (uint32_t)list_pa); wr(BAU, (uint32_t)(list_pa >> 32)); wr(RSR, 1);
        if (wait_bits(RSR, 1, 1, deadline)) {
            wr(DBR, 1);
            if (wait_bits(DBR, 1, 0, deadline)) {
                cache_dma(list, sizeof(list)); cache_dma(command, sizeof(command));
                const uint8_t *q = command + RESP;
                status = ((list[2] & 255u) || q[0] != 0x21 || q[2] != LUN || q[3] ||
                    q[6] || q[7] || (q[1] & 0x60u) || get32(q + 12)) ? TB375FC_DIAG_RESPONSE : 0u;
            }
        }
    }
    uint64_t cleanup = ticks() + frequency / 10u;
    if (rd(BA) == (uint32_t)list_pa && rd(BAU) == (uint32_t)(list_pa >> 32) && (rd(DBR) & 1u)) {
        wr(CLR, ~1u); (void)wait_bits(DBR, 1, 0, cleanup);
    }
    wr(RSR, 0);
    int restored = 0;
    if (wait_bits(RSR, 1, 0, cleanup) && !rd(DBR)) {
        wr(CNR, (rd(CNR) & ~cnr) & 1u);
        wr(IS, (rd(IS) & ~old_is) & 1u);
        wr(BA, lo); wr(BAU, hi); wr(RSR, 1);
        restored = wait_bits(RSR, 1, 1, cleanup) && rd(BA) == lo && rd(BAU) == hi &&
            !rd(DBR) && !rd(TMDBR) && !rd(IE) && !rd(AHIT) && rd(HCE) == 1 && (rd(HCS) & 3u) == 3u;
    }
    absorb_uic_error();
    if (!restored || (rd(IS) & FATAL)) {
        status = TB375FC_DIAG_RESTORE;
        __atomic_store_n(&enabled, 0u, __ATOMIC_RELEASE);
    }
    if (status) { errors++; return fail(status); }
    if (read) cache_dma(bounce, BLOCK);
    else writes++;
    return 0;
}

static int __attribute__((unused)) write_block(uint32_t lba, uint64_t deadline)
{
    return transfer_block(lba, deadline, 0);
}

/*
 * UniPro attribute access (UFSHCI 5.6 UIC DME_GET 0x01 / DME_PEER_GET 0x03 / DME_SET 0x02).
 * Same sequence as the 16.5 XNU driver (devices/tb375fc/drivers/storage/hakios.tb375fc_ufs_ro.c),
 * verified on this board: devloop 20261107T192245Z, pwrmode 0x11 gear 4 lanes 2/2.
 */
static int dme(unsigned op, unsigned attr, uint32_t value, uint32_t *out)
{
    uint64_t limit = ticks() + frequency / 10u;
    while (!(rd(HCS) & 8u)) if (ticks() > limit) return -1;            /* HCS.UCRDY */
    wr(IS, 1u << 10);                                                   /* IS.UCCS */
    wr(0x94u, attr << 16); wr(0x98u, 0); wr(0x9cu, value);
    wr(0x90u, op);
    limit = ticks() + frequency / 10u;
    while (!(rd(IS) & (1u << 10))) if (ticks() > limit) return -2;
    int result = (int)(rd(0x98u) & 255u);
    if (out) *out = rd(0x9cu);
    wr(IS, 1u << 10);
    return result;
}

/* PA_PWRMODE, then IS.UPMS and HCS.UPMCRS == PWR_LOCAL (ufshcd_uic_change_pwr_mode). */
static int change_pwr_mode(uint32_t mode)
{
    wr(IS, 1u << 4);
    int e = dme(2, 0x1571, mode, 0);
    if (e) return 100 + e;
    uint64_t limit = ticks() + frequency / 2u;
    while (!(rd(IS) & (1u << 4))) if (ticks() > limit) return -3;
    wr(IS, 1u << 4);
    uint32_t upmcrs = (rd(HCS) >> 8) & 7u;
    return upmcrs == 1 ? 0 : 200 + (int)upmcrs;
}

/* MT6897 Linux ufs_mtk_pre_pwr_change + ufshcd_change_power_mode (mediatek,ufs-pmc-via-fastauto):
 * HS-G1B FASTAUTO first, then the target gear FAST with PA_INITIAL_ADAPT for G4+. */
static int power_mode_hs(uint32_t lanes_tx, uint32_t lanes_rx, uint32_t gear)
{
    static const unsigned sync[] = { 0x1552, 0x1554, 0x1556, 0x15d0, 0x15d6 };
    static const unsigned user[] = { 0x15b0, 0x15b1, 0x15b2, 0x15b3, 0x15b4, 0x15b5, 0xd041, 0xd042, 0xd043 };
    static const uint32_t userv[] = { 8191, 65535, 32767, 8191, 65535, 32767, 8191, 65535, 32767 };
    int e;
#define S(a, v) do { if ((e = dme(2, (a), (v), 0))) return ((a) << 8) | (e & 255); } while (0)
    for (unsigned i = 0; i < 5; i++) {
        uint32_t v = 0;
        if (!dme(1, sync[i], 0, &v) && v < 0x48) S(sync[i], 0x48);
    }
    S(0x1569, 1); S(0x1568, 1); S(0x1584, 1); S(0x1583, 1);
    S(0x1560, lanes_tx); S(0x1580, lanes_rx); S(0x156a, 2); S(0x15d4, 3);
    for (unsigned i = 0; i < 9; i++) S(user[i], userv[i]);
    if ((e = change_pwr_mode(0x44))) return 0x10000 | (e & 0xffff);
    S(0x15d4, gear >= 4 ? 1 : 3);
    S(0x1583, gear); S(0x1580, lanes_rx); S(0x1584, 1);
    S(0x1568, gear); S(0x1560, lanes_tx); S(0x1569, 1); S(0x156a, 2);
    for (unsigned i = 0; i < 9; i++) S(user[i], userv[i]);
    if ((e = change_pwr_mode(0x11))) return 0x20000 | (e & 0xffff);
#undef S
    return 0;
}

/* Switch LK's PWM-G1 single-lane link (~9 ms per 4 KiB read) to the fastest common HS gear.
 * out[0..5] = result, pwrmode, txgear, rxgear, active tx lanes, active rx lanes (after). */
int tb375fc_diag_ufs_link_hs(int32_t out[6])
{
    static const unsigned attrs[] = { 0x1571, 0x1568, 0x1583, 0x1560, 0x1580, 0x156a, 0x1561, 0x1581, 0x1587 };
    uint32_t v[9] = {0}, peer = 0;
    if (!__atomic_load_n(&enabled, __ATOMIC_ACQUIRE)) return -(int)tb375fc_diag_last_error();
    uint64_t limit = ticks() + frequency;
    while (!try_lock(&io_lock)) if (ticks() > limit) return -(int)TB375FC_DIAG_BUSY;
    int r = 0;
    for (unsigned i = 0; i < 9 && !r; i++) if (dme(1, attrs[i], 0, &v[i])) r = -10 - (int)i;
    if (!r && dme(3, 0x1587, 0, &peer)) r = -20;
    if (!r && v[0] == 0x55 && v[6] && v[7] && v[6] <= 2 && v[7] <= 2 && v[8] && peer) {
        uint32_t gear = v[8] < peer ? v[8] : peer;
        if (gear > 5) gear = 5;
        r = power_mode_hs(v[6], v[7], gear);
    } else if (!r && v[0] != 0x55) {
        r = 1;                                  /* already not in PWM: leave it */
    }
    for (unsigned i = 0; i < 6; i++) (void)dme(1, attrs[i], 0, &v[i]);
    wr(IS, rd(IS) & ((1u << 10) | (1u << 4) | UIC_UE));
    absorb_uic_error();
    unlock(&io_lock);
    out[0] = r; out[1] = (int32_t)v[0]; out[2] = (int32_t)v[1]; out[3] = (int32_t)v[2];
    out[4] = (int32_t)v[3]; out[5] = (int32_t)v[4];
    return r < 0 ? r : 0;
}

int tb375fc_diag_ufs_read_block(uint32_t lba, void *out)
{
    if (!out) return -(int)TB375FC_DIAG_POLICY;
    if (!__atomic_load_n(&enabled, __ATOMIC_ACQUIRE)) return -(int)tb375fc_diag_last_error();
    if (!try_lock(&io_lock)) return -(int)TB375FC_DIAG_BUSY;
    int result = __atomic_load_n(&enabled, __ATOMIC_ACQUIRE) ?
        transfer_block(lba, ticks() + frequency, 1) : -(int)tb375fc_diag_last_error();
    if (!result) {
        uint8_t *p = out;
        for (unsigned i = 0; i < BLOCK; i++) p[i] = bounce[i];
    }
    unlock(&io_lock);
    return result;
}

static void append(const char *prefix, const char *text, int newline)
{
    uint64_t irq = irq_save();
    if (!try_lock(&ring_lock)) {
        __atomic_fetch_add(&dropped, 1u, __ATOMIC_RELAXED);
        irq_restore(irq);
        return;
    }
    const char *strings[2] = { prefix, text };
    for (unsigned s = 0; s < 2; s++) {
        const char *p = strings[s];
        /* Bounded for panic/stage callers; arguments must be valid C strings. */
        for (unsigned n = 0; p && *p && n < 512u; n++) {
            uint8_t c = (uint8_t)*p++;
            ring[total++ % CON_BYTES] = c;
            fb_emit_char((char)c);
        }
    }
    if (newline) {
        ring[total++ % CON_BYTES] = '\n';
        fb_emit_char('\n');
    }
    unlock(&ring_lock);
    irq_restore(irq);
}

void tb375fc_diag_early_init(void)
{
    /* Boot CPU only, once, before any console producers. BSS is already zero. */
    boot_counter = ticks();
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frequency));
    append("[tbdiag] ", "early RAM recorder", 1);
}

static void record_char(uint8_t *buffer, uint64_t *count, char c, uint32_t size)
{
    uint64_t irq = irq_save();
    if (try_lock(&ring_lock)) {
        buffer[(*count)++ % size] = (uint8_t)c;
        unlock(&ring_lock);
    } else __atomic_fetch_add(&dropped, 1u, __ATOMIC_RELAXED);
    irq_restore(irq);
}

void tb375fc_diag_putc(char c)
{
    record_char(ring, &total, c, CON_BYTES);
    fb_emit_char(c);
}

static int gpu_line_has(const char *tag)
{
    uint32_t tlen = 0;
    while (tag[tlen]) tlen++;
    if (!tlen || tlen > gpu_line_len) return 0;
    for (uint32_t i = 0; i + tlen <= gpu_line_len; i++) {
        uint32_t j = 0;
        while (j < tlen && gpu_line[i + j] == tag[j]) j++;
        if (j == tlen) return 1;
    }
    return 0;
}

static void gpu_filter_char(char c)
{
    if (c != '\n') {
        if (gpu_line_len < sizeof(gpu_line)) {
            gpu_line[gpu_line_len++] = c;
        }
        return;
    }
    static const char *const tags[] = {
        "Mali", "AGX", "NativeAdreno", "IOUC", "MACF", "iokit",
        "Metal", "GPU", "gpu", "addon", "panic", "M3-STAT", "Corpse",
        "Tb375fcTouch", "MT6897 ZC", "watchdog-policy",
        "owner Data", "WindowServer", "nm-mali", "nm-err", "nm-ycbcr",
        "ws-iosurf", "ws-splits", "mali-ws", "hid-tree", "tbdiag",
        "GopDisplay", "AppleDisplay"
    };
    int match = 0;
    for (unsigned t = 0; t < sizeof(tags) / sizeof(tags[0]); t++) {
        if (gpu_line_has(tags[t])) {
            match = 1;
            break;
        }
    }
    if (match) {
        for (uint32_t i = 0; i < gpu_line_len; i++) {
            record_char(gpu_ring, &gpu_total, gpu_line[i], GPU_BYTES);
        }
        record_char(gpu_ring, &gpu_total, '\n', GPU_BYTES);
    }
    gpu_line_len = 0;
}

void tb375fc_diag_msgbuf_putc(char c)
{
    /* Called under bsd_log_lock: RAM only, no printf, flush or blocking lock. */
    record_char(log_ring, &log_total, c, MSG_BYTES);
    gpu_filter_char(c);
    fb_emit_char(c);
}

/* Caller holds ring_lock; each section is chronological, not a merged timeline. */
static uint32_t snapshot_stream(uint32_t off, const char *title,
    const uint8_t *buffer, uint64_t count, uint32_t size)
{
    while (*title) snapshot[off++] = (uint8_t)*title++;
    uint32_t len = count < size ? (uint32_t)count : size;
    for (uint32_t i = 0; i < len; i++)
        snapshot[off++] = buffer[(count - len + i) % size];
    return off;
}

static int write_mrdump_block_retry(uint32_t lba, const void *in, int allow_sleep)
{
    int rc = tb375fc_ufs_write_mrdump_block(lba, in);
    if (!allow_sleep) return rc;
    /* Retry -TB375FC_UFS_BUSY (-2) by yielding CPU cleanly so APFS UFS owners finish. */
    for (unsigned attempt = 0; rc == -2 && attempt < 40u; attempt++) {
        tb375fc_diag_sleep_ms(5u);
        rc = tb375fc_ufs_write_mrdump_block(lba, in);
    }
    return rc;
}

static int diag_flush_internal(int allow_sleep)
{
    if (!__atomic_load_n(&enabled, __ATOMIC_ACQUIRE)) return -(int)tb375fc_diag_last_error();
    if (!try_lock(&io_lock)) return -(int)TB375FC_DIAG_BUSY;
    if (!__atomic_load_n(&enabled, __ATOMIC_ACQUIRE)) {
        unlock(&io_lock);
        return -(int)tb375fc_diag_last_error();
    }
    uint64_t irq = irq_save();
    if (!try_lock(&ring_lock)) {
        irq_restore(irq); unlock(&io_lock);
        return -(int)TB375FC_DIAG_BUSY;
    }
    uint64_t count = total + log_total;
    int wrapped = total > CON_BYTES || log_total > MSG_BYTES || gpu_total > GPU_BYTES;
    uint32_t len = snapshot_stream(0, "--- console ---\n", ring, total, CON_BYTES);
    len = snapshot_stream(len, "\n--- msgbuf ---\n", log_ring, log_total, MSG_BYTES);
    len = snapshot_stream(len, "\n--- gpu ---\n", gpu_ring, gpu_total, GPU_BYTES);
    unlock(&ring_lock); irq_restore(irq);

    uint64_t now = ticks();
    uint32_t next = seq + 1u, base = MRD_LBA + LOG_BLOCK + (next & 1u) * SLOT_BLOCKS;
    uint32_t previous_error = __atomic_load_n(&error_code, __ATOMIC_RELAXED);
    zero(bounce, BLOCK);
    int result = write_mrdump_block_retry(base, bounce, allow_sleep); /* invalidate target, keep other slot intact */
    for (uint32_t off = 0; !result && off < len; off += BLOCK) {
        zero(bounce, BLOCK);
        uint32_t n = len - off < BLOCK ? len - off : BLOCK;
        for (uint32_t i = 0; i < n; i++) bounce[i] = snapshot[off + i];
        result = write_mrdump_block_retry(base + 1u + off / BLOCK, bounce, allow_sleep);
    }
    if (!result) {
        zero(bounce, BLOCK);
        put32(bounce, TB375FC_DIAG_MAGIC); put32(bounce + 4, 1); put32(bounce + 8, next);
        put32(bounce + 12, elapsed_ms(now)); put32(bounce + 16, len);
        put32(bounce + 20, crc32(snapshot, len));
        put32(bounce + 24, (__atomic_load_n(&panic_seen, __ATOMIC_RELAXED) ? 1u : 0u) | (wrapped ? 2u : 0u));
        put32(bounce + 28, writes); put32(bounce + 32, errors);
        put32(bounce + 36, __atomic_load_n(&dropped, __ATOMIC_RELAXED));
        put32(bounce + 40, (uint32_t)count); put32(bounce + 44, (uint32_t)(count >> 32));
        put32(bounce + 48, (uint32_t)boot_counter); put32(bounce + 52, (uint32_t)(boot_counter >> 32));
        put32(bounce + 56, previous_error); put32(bounce + 60, crc32(bounce, 60));
        result = write_mrdump_block_retry(base, bounce, allow_sleep); /* only now is this slot a valid record */
    }
    if (!result) { seq = next; __atomic_store_n(&error_code, 0u, __ATOMIC_RELAXED); }
    last_flush = ticks();
    unlock(&io_lock);
    return result;
}

int tb375fc_diag_flush(void)
{
    return diag_flush_internal(0);
}

int tb375fc_diag_flush_sleepable(void)
{
    return diag_flush_internal(1);
}

int tb375fc_diag_vm_ready(void)
{
    if (__atomic_exchange_n(&vm_called, 1u, __ATOMIC_ACQ_REL))
        return fail(TB375FC_DIAG_STATE);
    if (!frequency || __atomic_load_n(&stopped, __ATOMIC_ACQUIRE))
        return fail(TB375FC_DIAG_NOT_READY);
    /* arm_vm_init has established kernel translation; ml_io_map can steal
     * early virtual space before STARTUP_SUB_KMEM (osfmk/arm/io_map.c). */
    hci = ml_io_map(UFS_PA, 0x3000u);
    if (!hci) return fail(TB375FC_DIAG_NOT_READY);
    uintptr_t mapped_fb = ml_io_map(FB_PA, FB_MAP_BYTES);
    if (mapped_fb) {
        fb_va = mapped_fb;
        for (uint32_t r = 0; r < FB_ROWS; r++) fb_clear_row(r, FB_BG);
        fb_col = 0;
        fb_row = 0;
        /* Replay buffered early boot stages before arm_vm_init */
        uint64_t n = total < CON_BYTES ? total : CON_BYTES;
        for (uint64_t i = 0; i < n; i++) {
            fb_putc_locked((char)ring[(total - n + i) % CON_BYTES]);
        }
    }
    if (!dma_extent(list, sizeof(list), &list_pa) ||
        !dma_extent(command, sizeof(command), &command_pa) ||
        !dma_extent(bounce, sizeof(bounce), &bounce_pa)) return fail(TB375FC_DIAG_DMA);
    __atomic_store_n(&error_code, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&enabled, 1u, __ATOMIC_RELEASE);
    append("[tbdiag] ", "VM ready; FB console + mrdump recorder enabled", 1);
    return tb375fc_diag_flush();
}

void tb375fc_diag_stage(const char *text)
{
    append("[stage] ", text, 1);
    (void)tb375fc_diag_flush();
}

void tb375fc_diag_panic(const char *text)
{
    __atomic_store_n(&panic_seen, 1u, __ATOMIC_RELAXED);
    append("[panic] ", text, 1);
    (void)tb375fc_diag_flush();
}

void tb375fc_diag_poll(void)
{
    /* Serialize the rate-limit read with flush's last_flush update. Flush
     * itself re-acquires the lock non-blockingly, so nested callbacks drop. */
    if (!frequency || !try_lock(&io_lock)) return;
    int due = ticks() - last_flush >= frequency;
    unlock(&io_lock);
    if (due) (void)tb375fc_diag_flush();
}

int tb375fc_diag_stop(void)
{
    if (!try_lock(&io_lock)) return -(int)TB375FC_DIAG_BUSY;
    __atomic_store_n(&stopped, 1u, __ATOMIC_RELEASE);
    __atomic_store_n(&enabled, 0u, __ATOMIC_RELEASE);
    (void)fail(TB375FC_DIAG_STOPPED);
    unlock(&io_lock);
    return 0;
}

uint32_t tb375fc_diag_last_error(void)
{
    return __atomic_load_n(&error_code, __ATOMIC_RELAXED);
}
