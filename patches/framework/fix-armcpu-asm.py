#!/usr/bin/env python3
"""Fix Darwin ARM64 LLVM inline-asm ';' comment bug in UniXNU ArmCpu.cpp.

On Darwin ARM64, the integrated assembler treats ';' as a line comment marker,
silently dropping every instruction after ';' in multi-instruction inline asm
strings (including 'msr icc_sgi1r_el1' in ArmCpu::signalCPU and 'mrs cntvct_el0'
in counter()). Replace ';' with '\\n\\t' inside all __asm__ string literals.
"""
import re
import sys
from pathlib import Path


def fix_asm_semicolons(text: str) -> tuple[str, int]:
    fixed_blocks = 0

    def repl_block(match: re.Match[str]) -> str:
        nonlocal fixed_blocks
        block = match.group(0)
        changed = False

        def repl_str(sm: re.Match[str]) -> str:
            nonlocal changed
            inner = sm.group(1)
            if ";" not in inner:
                return sm.group(0)
            changed = True
            # Replace ';' (plus optional surrounding spaces) with '\n\t'
            new_inner = re.sub(r"\s*;\s*", r"\\n\\t", inner)
            return f'"{new_inner}"'

        new_block = re.sub(r'"([^"]*)"', repl_str, block)
        if changed:
            fixed_blocks += 1
        return new_block

    out = re.sub(r"__asm__\s*(?:volatile\s*)?\(.*?\);", repl_block, text, flags=re.S)
    # Also fix inverted operand numbers in armcpu_sgi_selfprobe (output %0=tb, input %1=sgi).
    bad_probe = r'__asm__ volatile ("msr icc_sgi1r_el1, %0\n\tisb\n\tmrs %1, cntvct_el0" : "=r" (tb) : "r" (sgi) : "memory");'
    good_probe = r'__asm__ volatile ("msr icc_sgi1r_el1, %1\n\tisb\n\tmrs %0, cntvct_el0" : "=r" (tb) : "r" (sgi) : "memory");'
    out = out.replace(bad_probe, good_probe)
    return out, fixed_blocks


def main() -> None:
    if len(sys.argv) != 2:
        raise SystemExit(f"usage: {sys.argv[0]} <path/to/ArmCpu.cpp>")
    path = Path(sys.argv[1])
    src = path.read_text(encoding="utf-8")
    dst, count = fix_asm_semicolons(src)
    if count < 15:
        raise SystemExit(f"Expected >=15 inline-asm ';' fixes in {path}, got {count}")
    # Verify zero remaining ';' inside any __asm__ literal
    _, rem = fix_asm_semicolons(dst)
    if rem != 0:
        raise SystemExit(f"Remaining inline-asm ';' blocks after fix: {rem}")
    if r'dsb ishst\n\tmsr icc_sgi1r_el1, %0\n\tisb' not in dst:
        raise SystemExit("Sanity check failed: ArmCpu::signalCPU SGI asm not found")
    path.write_text(dst, encoding="utf-8")
    print(f"PASS: fixed {count} Darwin ARM64 inline-asm ';' blocks in {path}")


if __name__ == "__main__":
    main()
