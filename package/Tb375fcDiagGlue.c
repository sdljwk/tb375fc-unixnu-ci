/*
 * TB375FC: the boot_progress hook points (patches/xnu-12377/tb375fc-diag-hooks.patch, DEVELOPMENT
 * kernel only) feed the mrdump recorder Tb375fcDiag.c. This file holds no UFS code; it only decides
 * when the recorder is called:
 *   boot_progress_init (after PE_init_platform)  -> tb375fc_diag_early_init
 *   stage "arm_vm_init returned"                 -> tb375fc_diag_vm_ready (once)
 *   every stage                                  -> tb375fc_diag_stage (RAM + flush)
 *   _cnputc tap                                  -> tb375fc_diag_putc (console unchanged)
 *   log_putc_locked(msgbufp) tap                  -> tb375fc_diag_msgbuf_putc (separate RAM tail)
 *   exec stages / process exits                  -> formatted lines through putc (flushed by poll)
 *   boot_progress_start (after clock_service_create) -> a thread calling tb375fc_diag_poll each second
 *   panic: after SavePanicInfo (1), panic_spin_forever (2) -> paniclog tail, then tb375fc_diag_panic
 */
#include <stdint.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <mach/mach_types.h>
#include <kern/thread.h>
#include <arm/thread.h>
#include <arm/machine_routines.h>
#include "Tb375fcDiag.h"

extern void IOSleep(unsigned milliseconds);
extern char *debug_buf_base, *debug_buf_ptr;
/* osfmk/kern/debug.c: the panic being handled; bsd/kern/subr_prf.c: vsnprintf. With no panic region
 * (gPanicBase unset on this board) the paniclog stays empty, so the string is formatted here. */
extern const char *debugger_panic_str, *debugger_message;
extern va_list *debugger_panic_args;
extern unsigned long debugger_panic_caller;
extern void IOLog(const char *, ...);
extern int vsnprintf(char *, size_t, const char *, va_list);
extern uintptr_t ml_io_map(uintptr_t pa, uintptr_t size);
__attribute__((weak)) extern volatile uint32_t armcpu_smp_requested;
__attribute__((weak)) extern volatile uint32_t armcpu_smp_running;
__attribute__((weak)) extern volatile uint32_t armcpu_smp_step[16];
__attribute__((weak)) extern volatile uint32_t armcpu_smp_fail[16];
__attribute__((weak)) extern volatile uint32_t armcpu_core_sgi[16];

/*
 * Watchdog lifetime. stage0 armed TOPRGU (~30 s, LK's mode bits); UEFI's Tb375fcDiagDxe pets it until
 * ExitBootServices. Without a kernel pet the run ends ~30 s later, inside IOKitInitializeTime's fixed
 * 30 s wait for IORTC (no RTC driver yet; devloop 20261108T163643Z). The poll thread writes only the
 * RESTART key (as Tb375fcDiagDxe; never the mode register) for WDT_PET_SECONDS, then stops, so a hung
 * kernel still resets to LOS.
 */
#define WDT_PA          0x1C00A000u
#define WDT_RESTART     0x08u
#define WDT_RESTART_KEY 0x1971u
#define WDT_PET_SECONDS 3600u
static uintptr_t wdt;

void tb375fc_glue_init(void);
void tb375fc_glue_start(void);
void tb375fc_glue_stage(const char *);
void tb375fc_glue_putc(char);
void tb375fc_glue_msgbuf(char);
void tb375fc_glue_process(int, const char *, const char *);
void tb375fc_glue_exit(int, const char *, int, unsigned, uint64_t);
void tb375fc_glue_panic(int);
void tb375fc_glue_user_fault(int, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
void tb375fc_glue_critical_exit(int, const char *);
void tb375fc_glue_syscall(int, const char *, unsigned, int, int, const uint64_t *);
/* copyin()/copyinstr() come from the kernel headers (libkern/copyio.h, kern/misc_protos.h). */

#define PANIC_TAIL 16384u

static uint32_t vm_done, thread_started, panic_calls;

static bool
same(const char *a, const char *b)
{
	while (*a && *a == *b) {
		a++;
		b++;
	}
	return *a == *b;
}

static void
put_str(const char *s)
{
	for (unsigned n = 0; s && *s && n < 256; n++) {
		tb375fc_diag_putc(*s++);
	}
}

static void
put_dec(int64_t v)
{
	char buf[24];
	unsigned n = 0;
	uint64_t u = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
	if (v < 0) {
		tb375fc_diag_putc('-');
	}
	do {
		buf[n++] = (char)('0' + u % 10);
		u /= 10;
	} while (u && n < sizeof(buf));
	while (n) {
		tb375fc_diag_putc(buf[--n]);
	}
}

void
tb375fc_glue_init(void)
{
	tb375fc_diag_early_init();
}

void
tb375fc_glue_stage(const char *s)
{
	/*
	 * Breadcrumb that survives the reset without UFS: pet TOPRGU at every stage from arm_vm_init on.
	 * The return to LOS comes ~30 s after the last pet, so its time says how far the kernel got
	 * (147.5 s with no kernel pet at all; devloop 20261108T165010Z and the other no-log runs).
	 */
	if (!vm_done && same(s, "arm_vm_init returned")) {
		wdt = ml_io_map(WDT_PA, 0x1000);
	}
	if (wdt && !thread_started) {
		*(volatile uint32_t *)(wdt + WDT_RESTART) = WDT_RESTART_KEY;
		__asm__ volatile ("dsb sy" ::: "memory");
	}
	tb375fc_diag_stage(s);
	if (!vm_done && same(s, "arm_vm_init returned")) {
		vm_done = 1;
		int e = tb375fc_diag_vm_ready();
		if (e) {
			put_str("[tbdiag] vm_ready error ");
			put_dec(e);
			tb375fc_diag_putc('\n');
		}
	}
}

void
tb375fc_glue_putc(char c)
{
	tb375fc_diag_putc(c);
}

static char mline[192];
static unsigned mlen;
static uint32_t nag_lines;

static bool
line_has(const char *line, unsigned len, const char *needle)
{
	unsigned n = 0;
	while (needle[n]) {
		n++;
	}
	for (unsigned i = 0; i + n <= len; i++) {
		unsigned j = 0;
		while (j < n && line[i + j] == needle[j]) {
			j++;
		}
		if (j == n) {
			return true;
		}
	}
	return false;
}

void
tb375fc_glue_msgbuf(char c)
{
	mline[mlen++] = c;
	if (c != '\n' && mlen < sizeof(mline)) {
		return;
	}
	if (line_has(mline, mlen, "handleNagTimerExpiry") && nag_lines++ >= 2) {
		mlen = 0;
		return;
	}
	for (unsigned i = 0; i < mlen; i++) {
		tb375fc_diag_msgbuf_putc(mline[i]);
	}
	mlen = 0;
}

void
tb375fc_glue_process(int pid, const char *name, const char *stage)
{
	/* Avoid flooding uncached MMIO FB console (IRQs off per glyph/row clear) for 260+ routine
	 * macOS daemon execs; keep launchd, WindowServer, loginwindow, and early pids (< 32). */
	if (pid >= 32 && name && !same(name, "WindowServer") && !same(name, "loginwindow")) {
		return;
	}
	put_str("[exec] ");
	put_str(name);
	tb375fc_diag_putc('[');
	put_dec(pid);
	put_str("] ");
	put_str(stage);
	tb375fc_diag_putc('\n');
}

#define L1_RING_N 64u
struct l1_sys_rec {
	void *th;
	uint16_t code;
	int16_t err;
	char detail[64];
};
static struct l1_sys_rec l1_ring[L1_RING_N];
static uint32_t l1_ring_idx;
static volatile uint32_t l1_frozen;

static void
put_hex(uint64_t v);

void
tb375fc_glue_exit(int pid, const char *name, int rv, unsigned ns, uint64_t code)
{
	if (pid == 1) {
		__atomic_store_n(&l1_frozen, 1, __ATOMIC_RELAXED);
		void *me = (void *)current_thread();
		uint32_t end = __atomic_load_n(&l1_ring_idx, __ATOMIC_RELAXED);
		uint32_t start = end > L1_RING_N ? end - L1_RING_N : 0;
		put_str("[l1-tail] same-thread syscalls:\n");
		uint32_t shown = 0;
		for (uint32_t i = start; i < end; i++) {
			struct l1_sys_rec *r = &l1_ring[i % L1_RING_N];
			if (r->th != me) {
				continue;
			}
			shown++;
			put_str("[l1] #");
			put_dec((int64_t)r->code);
			put_str(" err=");
			put_dec((int64_t)r->err);
			if (r->detail[0]) {
				put_str(" ");
				put_str(r->detail);
			}
			tb375fc_diag_putc('\n');
		}
		if (shown == 0) {
			put_str("[l1] (no same-thread syscalls in ring)\n");
		}
		arm_saved_state_t *ss = find_user_regs(current_thread());
		if (ss) {
			uint64_t upc = get_saved_state_pc(ss);
			put_str("[l1-reg] pc=");
			put_hex(upc);
			put_str(" lr=");
			put_hex(get_saved_state_lr(ss));
			put_str(" fp=");
			put_hex(get_saved_state_fp(ss));
			tb375fc_diag_putc('\n');
			/* 26C5035r libsystem_c _abort_report_np stores crash msg ptr at gCRAnnotations.message = pc + 0x6abaab78 */
			uint64_t cr_ptr = 0;
			if (copyin((user_addr_t)(upc + 0x6abaab78ULL), &cr_ptr, sizeof(cr_ptr)) == 0 && cr_ptr > 0x10000ULL) {
				char crmsg[192];
				vm_size_t done = 0;
				if (copyinstr((user_addr_t)cr_ptr, crmsg, sizeof(crmsg), &done) == 0 || done) {
					crmsg[sizeof(crmsg) - 1] = 0;
					put_str("[l1-CR] ");
					put_str(crmsg);
					tb375fc_diag_putc('\n');
				}
			}
			uint64_t fp = get_saved_state_fp(ss);
			for (int f = 0; f < 8 && fp != 0 && (fp & 7) == 0; f++) {
				uint64_t frame[2];
				if (copyin((user_addr_t)fp, frame, sizeof(frame)) != 0) {
					break;
				}
				put_str("[l1-bt] #");
				put_dec(f);
				put_str(" ");
				put_hex(frame[1] & 0x00007fffffffffffULL);
				tb375fc_diag_putc('\n');
				if (frame[0] <= fp) {
					break;
				}
				fp = frame[0];
			}
		}
	}
	if (pid != 1 && rv == 0 && (!name || (!same(name, "WindowServer") && !same(name, "loginwindow")))) {
		return;
	}
	put_str("[exit] ");
	put_str(name);
	tb375fc_diag_putc('[');
	put_dec(pid);
	put_str("] rv=");
	put_dec(rv);
	put_str(" reason=");
	put_dec(ns);
	tb375fc_diag_putc('/');
	put_dec((int64_t)code);
	tb375fc_diag_putc('\n');
}

static void
put_hex(uint64_t v)
{
	put_str("0x");
	for (int shift = 60; shift >= 0; shift -= 4) {
		tb375fc_diag_putc("0123456789abcdef"[(v >> shift) & 15]);
	}
}

/* User-mode breakpoints/aborts (sleh.c hooks): the first ones are the EL0 crash evidence. */
#define UFAULT_BUDGET 48u
static uint32_t ufault_lines;

void
tb375fc_glue_user_fault(int kind, uint64_t pc, uint64_t lr, uint64_t sp, uint64_t esr, uint64_t far)
{
	if (__atomic_fetch_add(&ufault_lines, 1, __ATOMIC_RELAXED) >= UFAULT_BUDGET) {
		return;
	}
	put_str(kind ? "[ufault] abort pc=" : "[ufault] brk pc=");
	put_hex(pc);
	put_str(" lr=");
	put_hex(lr);
	put_str(" sp=");
	put_hex(sp);
	put_str(" esr=");
	put_hex(esr);
	if (kind) {
		put_str(" far=");
		put_hex(far);
	}
	tb375fc_diag_putc('\n');
}

void
tb375fc_glue_critical_exit(int pid, const char *msg)
{
	put_str("[crit] pid ");
	put_dec(pid);
	put_str(": ");
	put_str(msg ? msg : "?");
	tb375fc_diag_putc('\n');
}

/*
 * BSD syscalls (bsd/dev/arm/systemcalls.c). Every pid prints its first SYS_PER_PID returns (the
 * first one proves EL0 ran), within a global budget so the console tail keeps earlier lines.
 * The syscall each pid is currently inside is kept and reported by the poll thread: that is the
 * wait point when a process stops making progress.
 */
#define SYS_PIDS    256
#define SYS_PER_PID 12u
#define SYS_BUDGET  420u
static uint16_t sys_inflight[SYS_PIDS];
static uint32_t sys_count[SYS_PIDS];
static char sys_name[SYS_PIDS][17];
static uint32_t sys_lines;
static uint64_t sys_total;

/*
 * __sysctl (202): name = int[namelen] MIB; sysctlbyname (274): name string. launchd sat in 202
 * forever in devloop 20261109T103639Z, so each call names what it asked for.
 */
#define SYSCTL_BUDGET 160u
static uint32_t sysctl_lines;

static void
trace_sysctl(int pid, const char *name, unsigned code, const uint64_t *args)
{
	if (__atomic_fetch_add(&sysctl_lines, 1, __ATOMIC_RELAXED) >= SYSCTL_BUDGET) {
		return;
	}
	put_str("[sysctl] ");
	put_str(name ? name : "?");
	tb375fc_diag_putc('[');
	put_dec(pid);
	put_str("] ");
	if (code == 202) {
		int mib[12];
		uint64_t n = args[1];
		if (n > 12) {
			n = 12;
		}
		if (n && copyin(args[0], mib, (size_t)n * sizeof(int)) == 0) {
			put_str("mib=");
			for (uint64_t i = 0; i < n; i++) {
				if (i) {
					tb375fc_diag_putc('.');
				}
				put_dec(mib[i]);
			}
		} else {
			put_str("mib=<copyin failed>");
		}
		put_str(" len=");
		put_dec((int64_t)args[1]);
		put_str(args[4] ? " set" : " get");
		/* {0,3} is name-to-OID (sysctlbyname in libc): the new buffer is the name. */
		if (n == 2 && mib[0] == 0 && mib[1] == 3 && args[4]) {
			char str[64];
			uint64_t len = args[5] < sizeof(str) - 1 ? args[5] : sizeof(str) - 1;
			if (copyin(args[4], str, (size_t)len) == 0) {
				str[len] = 0;
				put_str(" name=");
				put_str(str);
			}
		}
	} else {
		char str[64];
		vm_size_t done = 0;
		if (copyinstr(args[0], str, sizeof(str), &done) == 0 || done) {
			str[sizeof(str) - 1] = 0;
			put_str("name=");
			put_str(str);
		} else {
			put_str("name=<copyin failed>");
		}
		put_str(args[4] ? " set" : " get");
	}
	tb375fc_diag_putc('\n');
}

void
tb375fc_glue_syscall(int pid, const char *name, unsigned code, int err, int phase, const uint64_t *args)
{
	if (pid < 0 || pid >= SYS_PIDS) {
		return;
	}
	if (phase == 0 && args && (code == 202 || code == 274)) {
		trace_sysctl(pid, name, code, args);
	}
	if (phase == 0) {
		if (pid == 1 && args && !__atomic_load_n(&l1_frozen, __ATOMIC_RELAXED)) {
			if (code == 4 || code == 397) {
				if ((args[0] == 1 || args[0] == 2) && args[1] && args[2] > 0) {
					char wbuf[120];
					size_t n = args[2] < sizeof(wbuf) - 1 ? (size_t)args[2] : sizeof(wbuf) - 1;
					if (copyin(args[1], wbuf, n) == 0) {
						wbuf[n] = 0;
						put_str("[l1-w] ");
						put_str(wbuf);
						if (n == 0 || wbuf[n - 1] != '\n') {
							tb375fc_diag_putc('\n');
						}
					}
				}
			}
			if (code == 37 || code == 328 || code == 520 || code == 521) {
				__atomic_store_n(&l1_frozen, 1, __ATOMIC_RELAXED);
				put_str("[l1-kill] code=");
				put_dec((int64_t)code);
				put_str(" a0=");
				put_hex(args[0]);
				put_str(" a1=");
				put_hex(args[1]);
				put_str(" a2=");
				put_hex(args[2]);
				if (code == 521 && args[4]) {
					char rstr[80];
					vm_size_t done = 0;
					if (copyinstr(args[4], rstr, sizeof(rstr), &done) == 0 || done) {
						rstr[sizeof(rstr) - 1] = 0;
						put_str(" reason=");
						put_str(rstr);
					}
				}
				tb375fc_diag_putc('\n');
			}
			uint32_t slot = __atomic_fetch_add(&l1_ring_idx, 1, __ATOMIC_RELAXED) % L1_RING_N;
			l1_ring[slot].th = (void *)current_thread();
			l1_ring[slot].code = (uint16_t)code;
			l1_ring[slot].err = -1;
			l1_ring[slot].detail[0] = 0;
			uint64_t str_addr = 0;
			if (code == 5 || code == 33 || code == 274 || code == 338 || code == 340 || code == 381 || code == 398 || code == 441) {
				str_addr = args[0];
			} else if (code == 244 || code == 463 || code == 466 || code == 470) {
				str_addr = args[1];
			}
			if (code == 202 && args[1] == 2 && args[4] && args[5] > 0) {
				int mib2[2];
				if (copyin(args[0], mib2, sizeof(mib2)) == 0 && mib2[0] == 0 && mib2[1] == 3) {
					size_t sl = args[5] < sizeof(l1_ring[slot].detail) - 1 ? (size_t)args[5] : sizeof(l1_ring[slot].detail) - 1;
					if (copyin(args[4], l1_ring[slot].detail, sl) == 0) {
						l1_ring[slot].detail[sl] = 0;
					}
				}
			} else if (str_addr) {
				vm_size_t done = 0;
				if (copyinstr(str_addr, l1_ring[slot].detail, sizeof(l1_ring[slot].detail), &done) == 0 || done) {
					l1_ring[slot].detail[sizeof(l1_ring[slot].detail) - 1] = 0;
				} else {
					l1_ring[slot].detail[0] = 0;
				}
			}
		}
		sys_inflight[pid] = (uint16_t)(code + 1);
		__atomic_fetch_add(&sys_total, 1, __ATOMIC_RELAXED);
		if (name) {
			int i = 0;
			for (; i < 16 && name[i]; i++) {
				sys_name[pid][i] = name[i];
			}
			sys_name[pid][i] = 0;
		}
		return;
	}
	if (pid == 1 && !__atomic_load_n(&l1_frozen, __ATOMIC_RELAXED)) {
		void *me = (void *)current_thread();
		uint32_t cur = __atomic_load_n(&l1_ring_idx, __ATOMIC_RELAXED);
		for (uint32_t back = 1; back <= 4 && cur >= back; back++) {
			uint32_t slot = (cur - back) % L1_RING_N;
			if (l1_ring[slot].th == me && l1_ring[slot].code == (uint16_t)code && l1_ring[slot].err == -1) {
				l1_ring[slot].err = (int16_t)err;
				if ((code == 202 || code == 274) && err != 0 && l1_ring[slot].detail[0]) {
					put_str("[l1-sc-err] ");
					put_str(l1_ring[slot].detail);
					put_str(" err=");
					put_dec(err);
					tb375fc_diag_putc('\n');
				}
				break;
			}
		}
	}
	sys_inflight[pid] = 0;
	if (__atomic_fetch_add(&sys_count[pid], 1, __ATOMIC_RELAXED) >= SYS_PER_PID) {
		return;
	}
	if (__atomic_fetch_add(&sys_lines, 1, __ATOMIC_RELAXED) >= SYS_BUDGET) {
		return;
	}
	put_str("[sys] ");
	put_str(name ? name : "?");
	tb375fc_diag_putc('[');
	put_dec(pid);
	put_str("] ");
	put_dec(code);
	put_str(" err=");
	put_dec(err);
	tb375fc_diag_putc('\n');
}

static void
report_waits(unsigned seconds)
{
	unsigned shown = 0;
	put_str("[wait] t=");
	put_dec(seconds);
	put_str(" syscalls=");
	put_dec((int64_t)sys_total);
	tb375fc_diag_putc('\n');
	for (int pid = 0; pid < SYS_PIDS && shown < 24; pid++) {
		unsigned c = sys_inflight[pid];
		if (!c && !sys_count[pid]) {
			continue;
		}
		put_str("[wait]   ");
		put_str(sys_name[pid][0] ? sys_name[pid] : "?");
		tb375fc_diag_putc('[');
		put_dec(pid);
		put_str("] n=");
		put_dec(sys_count[pid]);
		if (c) {
			put_str(" in=");
			put_dec(c - 1);
		}
		tb375fc_diag_putc('\n');
		shown++;
	}
}

void
tb375fc_diag_sleep_ms(uint32_t ms)
{
	IOSleep(ms);
}

static void
report_smp(unsigned seconds, bool to_iolog)
{
	const volatile uint32_t *p_run = &armcpu_smp_running;
	const volatile uint32_t *p_step = armcpu_smp_step;
	const volatile uint32_t *p_req = &armcpu_smp_requested;
	const volatile uint32_t *p_fail = armcpu_smp_fail;
	const volatile uint32_t *p_sgi = armcpu_core_sgi;
	if (!p_run || !p_step) {
		return;
	}
	uint32_t req = p_req ? *p_req : 0u;
	uint32_t run = *p_run;
	put_str("[smp] t=");
	put_dec(seconds);
	put_str(" req=");
	put_dec(req);
	put_str(" run=");
	put_dec(run);
	put_str(" step=");
	for (unsigned i = 1; i < 8; i++) {
		if (i > 1) tb375fc_diag_putc('/');
		put_dec(p_step[i]);
	}
	if (p_sgi) {
		put_str(" sgi=");
		for (unsigned i = 0; i < 8; i++) {
			if (i > 0) tb375fc_diag_putc('/');
			put_dec(p_sgi[i]);
		}
	}
	tb375fc_diag_putc('\n');
	if (to_iolog) {
		IOLog("Tb375fcSmp: t=%u req=%u running=%u step=%u/%u/%u/%u/%u/%u/%u fail=%u/%u/%u/%u/%u/%u/%u sgi=%u/%u/%u/%u/%u/%u/%u/%u\n",
		      seconds, req, run,
		      p_step[1], p_step[2], p_step[3],
		      p_step[4], p_step[5], p_step[6], p_step[7],
		      p_fail ? p_fail[1] : 0u,
		      p_fail ? p_fail[2] : 0u,
		      p_fail ? p_fail[3] : 0u,
		      p_fail ? p_fail[4] : 0u,
		      p_fail ? p_fail[5] : 0u,
		      p_fail ? p_fail[6] : 0u,
		      p_fail ? p_fail[7] : 0u,
		      p_sgi ? p_sgi[0] : 0u,
		      p_sgi ? p_sgi[1] : 0u,
		      p_sgi ? p_sgi[2] : 0u,
		      p_sgi ? p_sgi[3] : 0u,
		      p_sgi ? p_sgi[4] : 0u,
		      p_sgi ? p_sgi[5] : 0u,
		      p_sgi ? p_sgi[6] : 0u,
		      p_sgi ? p_sgi[7] : 0u);
	}
}

static void
poll_thread(__unused void *param, __unused wait_result_t wr)
{
	unsigned flush_err_logs = 0;
	for (unsigned seconds = 0;; seconds++) {
		if (wdt && seconds < WDT_PET_SECONDS) {
			*(volatile uint32_t *)(wdt + WDT_RESTART) = WDT_RESTART_KEY;
			__asm__ volatile ("dsb sy" ::: "memory");
		} else if (wdt && seconds == WDT_PET_SECONDS) {
			tb375fc_diag_stage("tbdiag watchdog no longer petted");
		}
		if (seconds == 5u || seconds == 15u || seconds == 30u || seconds == 60u) {
			report_smp(seconds, true);
		}
		if (seconds && seconds % 30 == 0) {
			report_waits(seconds);
		}
		IOSleep(1000);
		/* Flush every 1s for 0..29s, every 2s for 30..119s, then every 30s to avoid
		 * contending with APFS on Tb375fcUfs io_lock during steady-state desktop use.
		 * Panics still flush immediately via tb375fc_glue_panic(). */
		bool do_flush = (seconds < 30u) ||
		                (seconds < 120u && (seconds & 1u) == 0u) ||
		                ((seconds % 30u) == 0u);
		if (do_flush) {
			int rc = tb375fc_diag_flush_sleepable();
			if (rc != 0 && flush_err_logs < 12u) {
				flush_err_logs++;
				put_str("[tbdiag] flush err=");
				put_dec(rc);
				put_str(" t=");
				put_dec(seconds);
				tb375fc_diag_putc('\n');
				if (seconds >= 5u && flush_err_logs <= 8u) {
					IOLog("[tbdiag] flush err=%d t=%u\n", rc, seconds);
				}
			}
		}
	}
}

void
tb375fc_glue_start(void)
{
	thread_t th;
	if (thread_started++) {
		return;
	}
	if (!wdt) {
		wdt = ml_io_map(WDT_PA, 0x1000);
	}
	tb375fc_diag_stage(wdt ? "tbdiag watchdog petted for 120 s" : "tbdiag watchdog map FAILED");
	if (kernel_thread_start_priority(poll_thread, NULL, 81, &th) == KERN_SUCCESS) {
		thread_deallocate(th);
		tb375fc_diag_stage("tbdiag poll thread started");
	} else {
		tb375fc_diag_stage("tbdiag poll thread FAILED");
	}
}

void
tb375fc_glue_panic(int phase)
{
	if (panic_calls++ >= 3) {
		return;
	}
	if (panic_calls == 1) {
		static char text[1024];
		put_str("\n--- panic ---\ncaller 0x");
		for (int shift = 60; shift >= 0; shift -= 4) {
			tb375fc_diag_putc("0123456789abcdef"[(debugger_panic_caller >> shift) & 15]);
		}
		tb375fc_diag_putc('\n');
		if (debugger_message) {
			put_str("message: ");
			put_str(debugger_message);
			tb375fc_diag_putc('\n');
		}
		if (debugger_panic_str) {
			text[0] = 0;
			if (debugger_panic_args) {
				va_list ap;
				va_copy(ap, *debugger_panic_args);
				vsnprintf(text, sizeof(text), debugger_panic_str, ap);
				va_end(ap);
			}
			const char *s = text[0] ? text : debugger_panic_str;
			for (unsigned n = 0; *s && n < sizeof(text); n++) {
				tb375fc_diag_putc(*s++);
			}
			tb375fc_diag_putc('\n');
		}
	}
	if (phase == 1 || panic_calls == 1) {
		const char *b = debug_buf_base, *e = debug_buf_ptr;
		if (b && e > b && (uintptr_t)(e - b) < (16u << 20)) {
			if ((uintptr_t)(e - b) > PANIC_TAIL) {
				b = e - PANIC_TAIL;
			}
			put_str("\n--- paniclog ---\n");
			while (b < e) {
				tb375fc_diag_putc(*b ? *b : ' ');
				b++;
			}
			tb375fc_diag_putc('\n');
		}
	}
	tb375fc_diag_panic(phase == 1 ? "paniclog written" : "panic_spin_forever");
}
