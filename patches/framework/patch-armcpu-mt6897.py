#!/usr/bin/env python3
"""Patch UniXNU drivers/ArmCpu/ArmCpu.cpp for MediaTek MT6897 (TB375FC) 8-core SMP.

Verified against UniXNU/ArmCpu@13a27d44:
  1. Flush cpu_ttep and native_pac_keys to PoC (DRAM) before PSCI CPU_ON:
     secondary cores read both with MMU/caches OFF in common_start().
  2. Enable all 16 SGIs in GICR_ISENABLER0 and run a safe Group-1-only self-SGI
     probe on the boot CPU (never touching ICC_SGI0R_EL1/ICC_HPPIR0_EL1, which
     trap to EL3 on MT6897 TF-A) to auto-select the working NS Group-1 SGI ID
     (gIpiSgiId) and log GIC/SGI state.
"""
import sys
from pathlib import Path


def replace_once(text: str, old: str, new: str, label: str) -> str:
    cnt = text.count(old)
    if cnt != 1:
        raise SystemExit(f"patch-armcpu-mt6897: [{label}] expected 1 match, got {cnt}")
    return text.replace(old, new, 1)


def patch_armcpu(src: str) -> str:
    if "MT6897_SMP_PATCHED" in src:
        print("INFO: ArmCpu.cpp already patched for MT6897")
        return src

    # 1. Declare cpu_ttep and native_pac_keys externs
    src = replace_once(
        src,
        'extern "C" char LowResetVectorBase[], LowResetVectorEnd[], ResetHandlerData[], const_boot_args[];',
        'extern "C" char LowResetVectorBase[], LowResetVectorEnd[], ResetHandlerData[], const_boot_args[];\n'
        '/* MT6897_SMP_PATCHED */\n'
        'extern "C" uint64_t cpu_ttep;\n'
        'extern "C" uint64_t native_pac_keys[11];',
        "externs",
    )

    # 2. Add gIpiSgiId and armcpu_sgi_selfprobe declaration
    src = replace_once(
        src,
        'static bool gSelfIpi = false;               // boot-arg armcpu-self-ipi=1: every core sends itself SGI 0 from initCPU',
        'static bool gSelfIpi = false;               // boot-arg armcpu-self-ipi=1: every core sends itself SGI from initCPU\n'
        'static uint32_t gIpiSgiId = 0;              // MT6897: auto-selected Group-1 NS SGI INTID (0..15)\n'
        'extern "C" void armcpu_sgi_selfprobe (uint64_t *out);',
        "gIpiSgiId",
    )

    # 3. Enable SGIs 0..15 + PPI 27 in redistributor
    src = replace_once(
        src,
        'static const uint32_t kSgiPpiEnable = 1U | (1U << 27);',
        'static const uint32_t kSgiPpiEnable = 0xffffU | (1U << 27);',
        "kSgiPpiEnable",
    )

    # 4. Run Group-1-only self-SGI probe on boot CPU right after initCPU(true)
    #    Temporarily mask cntv_ctl_el0 (PPI 27 has higher priority 0x60 than SGIs 0x80)
    #    so a pending virtual timer tick cannot hide SGI delivery in ICC_HPPIR1_EL1.
    src = replace_once(
        src,
        '  armcpu_registered = 1;\n'
        '  if (!bootInitialized) { initCPU (true); }\n'
        '  registerService ();',
        '  armcpu_registered = 1;\n'
        '  if (!bootInitialized) { initCPU (true); }\n'
        '  if (!skipGic) {\n'
        '    uint64_t saved_tctl = 0;\n'
        '    __asm__ volatile ("mrs %0, cntv_ctl_el0" : "=r" (saved_tctl));\n'
        '    __asm__ volatile ("msr cntv_ctl_el0, %0\\n\\tisb" :: "r" (saved_tctl | 2ULL) : "memory");\n'
        '    uint64_t sgi_probe[10] = {};\n'
        '    armcpu_sgi_selfprobe (sgi_probe);\n'
        '    __asm__ volatile ("msr cntv_ctl_el0, %0\\n\\tisb" :: "r" (saved_tctl) : "memory");\n'
        '    if (sgi_probe[1] != 0) {\n'
        '      gIpiSgiId = static_cast<uint32_t> (__builtin_ctzll (sgi_probe[1]));\n'
        '    }\n'
        '    printf ("ArmCpu: GIC grp0=0x%x en0=0x%x ctlr=0x%x typer=0x%x mod0=0x%x sgi_g1=0x%llx -> IPI_SGI=%u smp=%u self_ipi=%u\\n",\n'
        '            armcpu_gic_boot[0], armcpu_gic_boot[1], armcpu_gic_boot[2], armcpu_gic_boot[3], armcpu_gic_boot[4],\n'
        '            static_cast<unsigned long long> (sgi_probe[1]), gIpiSgiId, gSmpWanted ? 1U : 0U, gSelfIpi ? 1U : 0U);\n'
        '    if (gSelfIpi && sgi_probe[1] != 0) { signalCPU (this); }\n'
        '  }\n'
        '  registerService ();',
        "boot_sgi_probe",
    )

    # 5. Match gIpiSgiId in ArmCpu::interrupt()
    src = replace_once(
        src,
        '    } else if ((id & 0xffffff) == 0) {',
        '    } else if ((id & 0xffffff) == gIpiSgiId) {',
        "interrupt_sgi_id",
    )

    # 6. Encode gIpiSgiId in ArmCpu::signalCPU()
    src = replace_once(
        src,
        '  uint64_t sgi = ((aff & 0xff00000000ULL) << 16) | ((aff & 0xff0000) << 16) |\n'
        '                 ((aff & 0xff00) << 8) | (1ULL << (aff & 0xff));',
        '  uint64_t sgi = ((aff & 0xff00000000ULL) << 16) | ((aff & 0xff0000) << 16) |\n'
        '                 (static_cast<uint64_t> (gIpiSgiId & 0xfU) << 24) |\n'
        '                 ((aff & 0xff00) << 8) | (1ULL << (aff & 0xff));',
        "signalCPU_sgi_id",
    )

    # 7. Never touch Group 0 sysregs (icc_sgi0r_el1 / icc_hppir0_el1) in armcpu_sgi_selfprobe:
    #    MT6897 TF-A has SCR_EL3.FIQ=1 and Group 0 accesses from NS-EL1 trap to EL3.
    src = replace_once(
        src,
        '      if ((h & 0xffffff) == intid) {\n'
        '        out[1] |= 1ULL << intid;\n'
        '        __asm__ volatile ("mrs %0, icc_iar1_el1" : "=r" (v));\n'
        '        __asm__ volatile ("msr icc_eoir1_el1, %0\\n\\tisb" :: "r" (v) : "memory");\n'
        '        continue;\n'
        '      }\n'
        '      __asm__ volatile ("dsb ishst\\n\\tmsr icc_sgi0r_el1, %0\\n\\tisb" :: "r" (sgi) : "memory");\n'
        '      for (unsigned polls = 0; polls < 400; polls++) {\n'
        '        __asm__ volatile ("mrs %0, icc_hppir0_el1" : "=r" (h));\n'
        '        if ((h & 0xffffff) == intid) { break; }\n'
        '        __asm__ volatile ("isb" ::: "memory");\n'
        '      }\n'
        '      if ((h & 0xffffff) == intid) {\n'
        '        out[2] |= 1ULL << intid;\n'
        '        __asm__ volatile ("mrs %0, icc_iar0_el1" : "=r" (v));\n'
        '        __asm__ volatile ("msr icc_eoir0_el1, %0\\n\\tisb" :: "r" (v) : "memory");\n'
        '      }',
        '      if ((h & 0xffffff) == intid) {\n'
        '        out[1] |= 1ULL << intid;\n'
        '        __asm__ volatile ("mrs %0, icc_iar1_el1" : "=r" (v));\n'
        '        __asm__ volatile ("msr icc_eoir1_el1, %0\\n\\tisb" :: "r" (v) : "memory");\n'
        '      }\n'
        '      // MT6897 TF-A: skip Group 0 sysregs (icc_sgi0r_el1 / icc_hppir0_el1) to avoid EL3 trap.',
        "selfprobe_no_grp0",
    )

    # 8. Flush cpu_ttep and native_pac_keys before PSCI CPU_ON
    src = replace_once(
        src,
        '  cleanToMemory (LowResetVectorBase, 0x10000);   // reset vector, start_cpu and the code up to the MMU enable\n'
        '  cleanToMemory (ResetHandlerData, 0x1000);\n'
        '  cleanToMemory (const_boot_args, 0x1000);',
        '  cleanToMemory (LowResetVectorBase, 0x10000);   // reset vector, start_cpu and the code up to the MMU enable\n'
        '  cleanToMemory (ResetHandlerData, 0x1000);\n'
        '  cleanToMemory (const_boot_args, 0x1000);\n'
        '  cleanToMemory (&cpu_ttep, sizeof (cpu_ttep));\n'
        '  cleanToMemory (native_pac_keys, sizeof (native_pac_keys));',
        "flush_cpu_ttep_pac",
    )

    return src


def main() -> None:
    if len(sys.argv) != 2:
        raise SystemExit(f"usage: {sys.argv[0]} <path/to/ArmCpu.cpp>")
    path = Path(sys.argv[1])
    dst = patch_armcpu(path.read_text(encoding="utf-8"))
    path.write_text(dst, encoding="utf-8")
    print(f"PASS: patched {path} for MT6897 8-core SMP (cpu_ttep+PAC PoC flush + safe G1 SGI probe)")


if __name__ == "__main__":
    main()
