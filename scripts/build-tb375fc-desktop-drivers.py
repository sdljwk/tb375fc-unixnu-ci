#!/usr/bin/env python3
"""Build TB375FC iPadOS 27.0.1 (24A446, arm64e) Desktop Drivers:
  - libTb375fcGop.a       (120 Hz Dual-DSI NativeLegacyDisplay + NativeGOPPresenter + 24A446 PAC bindings)
  - libTb375fcBacklight.a (MT6897 disp_pwm0 + dual @0x36 I2C backlight control)
  - libTb375fcTouch.a     (Tianma NT36532 10-finger touch + active stylus + HW buttons + 24A446 PAC bindings)

Zero proprietary vendor binaries in git: Novatek firmware uses a clean-room 245,760-byte
NVTFW_SLOT_V1 placeholder in __DATA that is patched locally after CI download.
"""
import importlib.util
import json
from pathlib import Path
import re
import shutil
import struct
import subprocess

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "build/tb375fc-desktop"
OUT.mkdir(parents=True, exist_ok=True)
KIT = ROOT / "kits/tb375fc"


def load_helper(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def parse_bindings_vtable(asm_path: Path, vt_label: str) -> list[tuple[str, int, int, int]]:
    """Return list of (sym, key_int, div_int, addr_div_int) from .quad sym@AUTH(...) entries."""
    txt = asm_path.read_text()
    body = txt.split(vt_label, 1)[1]
    out = []
    for sym, key_s, div_s, addr_s in re.findall(r"\.quad\s+([^@\s]+)@AUTH\((\w+),\s*(\d+),\s*(addr|0)\)", body):
        key_i = {"ia": 0, "ib": 1, "da": 2, "db": 3}[key_s]
        out.append((sym, key_i, int(div_s), 1 if addr_s == "addr" else 0))
    return out


def align_object_pac(
    obj_path: Path,
    vt_sym: str,
    target_slots: list[tuple[str, int, int, int]],
    pure_callsite_divs: dict[int, int] | None = None,
    synth_slots: tuple[int, ...] | None = None,
) -> Path:
    """Align compiled arm64e Mach-O .o vtable PAC diversities and blraa/braa call sites to 24A446 ABI."""
    pure_callsite_divs = pure_callsite_divs or {}
    buf = bytearray(obj_path.read_bytes())
    ncmds = struct.unpack_from("<I", buf, 16)[0]
    off = 32
    commands = []
    for _ in range(ncmds):
        k, sz = struct.unpack_from("<II", buf, off)
        commands.append((k, off, sz))
        off += sz

    (symtab_off,) = [o for k, o, _ in commands if k == 2]
    symoff, symcount, stroff, _ = struct.unpack_from("<4I", buf, symtab_off + 8)
    vt_va = None
    for i in range(symcount):
        strx, _, _, _, va = struct.unpack_from("<IBBHQ", buf, symoff + 16 * i)
        at = stroff + strx
        name = buf[at : buf.index(b"\0", at)].decode("latin1")
        if name == vt_sym:
            vt_va = va
            break
    assert vt_va is not None, f"Symbol {vt_sym} not found in {obj_path}"

    sec_va = sec_fo = None
    text_va = text_sz = text_fo = None
    for k, o, _ in commands:
        if k == 0x19:
            nsects = struct.unpack_from("<I", buf, o + 64)[0]
            for i in range(nsects):
                at = o + 72 + i * 80
                sname = buf[at : at + 16].split(b"\x00", 1)[0].decode("latin1")
                sva, ssz, sfo = struct.unpack_from("<QQI", buf, at + 32)
                if sname == "__text":
                    text_va, text_sz, text_fo = sva, ssz, sfo
                if sva <= vt_va < sva + ssz:
                    sec_va, sec_fo = sva, sfo
    assert sec_fo is not None, f"Section for {vt_sym} not found in {obj_path}"

    div_remap: dict[int, tuple[int, int]] = {}
    patched_vt = 0
    for idx, (_sym, key_i, div_i, addr_i) in enumerate(target_slots):
        q_fo = sec_fo + (vt_va + 16 + idx * 8 - sec_va)
        raw_q = struct.unpack_from("<Q", buf, q_fo)[0]
        clang_div = (raw_q >> 32) & 0xFFFF
        eff_div = pure_callsite_divs.get(idx, div_i)
        exact_q = (1 << 63) | (key_i << 49) | (addr_i << 48) | (eff_div << 32)
        if synth_slots is not None:
            if idx in synth_slots and clang_div != eff_div:
                div_remap[clang_div] = (idx, eff_div)
        elif raw_q != exact_q:
            div_remap[clang_div] = (idx, eff_div)
        if raw_q != exact_q:
            struct.pack_into("<Q", buf, q_fo, exact_q)
            patched_vt += 1

    patched_cs = 0
    if text_fo is not None and div_remap:
        for p in range(0, text_sz - 4, 4):
            fo = text_fo + p
            insn, nxt = struct.unpack_from("<II", buf, fo)
            if (insn & 0xFFE0001E) == 0xF2E00010:
                rd = insn & 0x1F
                imm16 = (insn >> 5) & 0xFFFF
                if (nxt & 0xFFDFFC00) == 0xD71F0800 and (nxt & 0x1F) == rd and imm16 in div_remap:
                    _, apple_div = div_remap[imm16]
                    struct.pack_into("<I", buf, fo, (insn & ~(0xFFFF << 5)) | (apple_div << 5))
                    patched_cs += 1

    out_path = obj_path.with_suffix(".pac.o")
    out_path.write_bytes(bytes(buf))
    print(f"PAC-ALIGN {obj_path.name} ({vt_sym}): {len(target_slots)} slots, vt_patched={patched_vt}, callsite_patched={patched_cs}")
    return out_path


def make_late(objcopy: str, obj_path: Path, src_name: str) -> Path:
    late = obj_path.with_suffix(".late.o")
    subprocess.run(
        [
            objcopy,
            "--remove-section=__DATA,__mod_init_func",
            f"--globalize-symbol=__GLOBAL__sub_I_{src_name}",
            str(obj_path),
            str(late),
        ],
        check=True,
    )
    return late


def compile_one(build_mod, rec, src: Path, obj: Path, includes: list[str], extra: list[str] | None = None):
    extra = extra or []
    cmd = build_mod.compile_command(rec, src, obj, includes, ["-Wno-error", *extra])
    res = subprocess.run(cmd, cwd=rec["directory"], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    obj.with_suffix(".log").write_text(res.stdout)
    if res.returncode:
        raise SystemExit(f"Compile FAILED for {src}:\n" + res.stdout[-8000:])


def assemble_one(clang_bin: str, sdk: str, asm_src: Path, obj: Path):
    cmd = [clang_bin, "-arch", "arm64e", "-mkernel", "-isysroot", sdk, "-c", str(asm_src), "-o", str(obj)]
    res = subprocess.run(cmd, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if res.returncode:
        raise SystemExit(f"Assemble FAILED for {asm_src}:\n" + res.stdout[-4000:])


def main():
    build_mod = load_helper("tb_desktop_compile", ROOT / "scripts/build-sheng-source-drivers.py")
    cxx_rec = json.loads((ROOT / "build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json").read_text().strip().rstrip(","))
    c_rec = json.loads((ROOT / "build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/bsd/DEVELOPMENT/bsd_init.o.json").read_text().strip().rstrip(","))
    clang_bin = cxx_rec["arguments"][0]
    iphoneos_sdk = subprocess.check_output(["xcrun", "--sdk", "iphoneos", "--show-sdk-path"], text=True).strip()
    objcopy = shutil.which("llvm-objcopy") or "/opt/homebrew/opt/llvm/bin/llvm-objcopy"
    osfmk_inc = str(ROOT / ".cache/xnu-work/osfmk")

    # =========================================================================
    # 1. libTb375fcGop.a (120 Hz Dual-DSI Display)
    # =========================================================================
    gop_dir = KIT / "gop-m3"
    gop_out = OUT / "gop"
    gop_out.mkdir(exist_ok=True)
    gop_incs = ["-I", str(gop_dir), "-I", str(ROOT / "drivers/GopFramebuffer"), "-I", osfmk_inc]

    deferred_h = str(KIT / "stage4_deferred_metaclass.h")
    disp_o = gop_out / "NativeLegacyDisplay.o"
    compile_one(build_mod, cxx_rec, gop_dir / "NativeLegacyDisplay.cpp", disp_o, gop_incs, ["-include", deferred_h])
    gop_slots = parse_bindings_vtable(gop_dir / "gop-24A446-bindings.S", "__ZTV25IOMobileFramebufferLegacy:")
    assert len(gop_slots) == 379, len(gop_slots)
    disp_pac = align_object_pac(
        disp_o,
        "__ZTV19NativeLegacyDisplay",
        gop_slots,
        pure_callsite_divs={216: 0xBD70, 214: 0xB486, 257: 0x358B},
        synth_slots=(261, 307, 312, 319, 375),
    )
    disp_late = make_late(objcopy, disp_pac, "NativeLegacyDisplay.cpp")

    pres_o = gop_out / "NativeGOPPresenter.o"
    compile_one(build_mod, cxx_rec, ROOT / "drivers/GopFramebuffer/NativeGOPPresenter.cpp", pres_o, gop_incs)
    pres_late = make_late(objcopy, pres_o, "NativeGOPPresenter.cpp")

    glue_o = gop_out / "LegacyDisplayGlue24A446.o"
    compile_one(build_mod, cxx_rec, gop_dir / "LegacyDisplayGlue24A446.cpp", glue_o, gop_incs)

    gop_bind_o = gop_out / "gop-24A446-bindings.o"
    gop_abs_o = gop_out / "gop-24A446-abs.o"
    assemble_one(clang_bin, iphoneos_sdk, gop_dir / "gop-24A446-bindings.S", gop_bind_o)
    assemble_one(clang_bin, iphoneos_sdk, gop_dir / "gop-24A446-abs.S", gop_abs_o)

    # AppleKeyStoreState (late-init IOService + IOUserClient) & pre-launchd disabled.plist policy
    aks_dir = KIT / "aks-m2"
    aks_out = OUT / "aks"
    aks_out.mkdir(exist_ok=True)
    aks_incs = ["-I", str(aks_dir), "-I", osfmk_inc]
    aks_o = aks_out / "NativeKeyStoreEvents.o"
    compile_one(build_mod, cxx_rec, aks_dir / "NativeKeyStoreEvents.cpp", aks_o, aks_incs)
    aks_late = make_late(objcopy, aks_o, "NativeKeyStoreEvents.cpp")
    aks_glue_o = aks_out / "Tb375fcAksGlue.o"
    compile_one(build_mod, cxx_rec, aks_dir / "Tb375fcAksGlue.cpp", aks_glue_o, aks_incs)

    wd_o = aks_out / "Tb375fcWatchdogPolicy.o"
    compile_one(build_mod, c_rec, KIT / "Tb375fcWatchdogPolicy.c", wd_o, ["-I", str(KIT)])

    # =========================================================================
    # 1b. Mali-G615 CSF GPU + AGXAccelerator (IOAcceleratorES) + VDEC (mali-m5)
    # =========================================================================
    mali_dir = KIT / "mali-m5"
    mali_out = OUT / "mali"
    mali_out.mkdir(exist_ok=True)
    mali_incs = ["-I", str(mali_dir), "-I", osfmk_inc]

    mali_drv_o = mali_out / "Tb375fcMaliDriver.o"
    compile_one(build_mod, cxx_rec, mali_dir / "Tb375fcMaliDriver.cpp", mali_drv_o, mali_incs, ["-DTb375fcMaliUserClient=AGXDeviceUserClient"])
    mali_drv_late = make_late(objcopy, mali_drv_o, "Tb375fcMaliDriver.cpp")

    vdec_o = mali_out / "Tb375fcVdec.o"
    compile_one(build_mod, cxx_rec, mali_dir / "Tb375fcVdec.cpp", vdec_o, mali_incs)

    agx_o = mali_out / "Tb375fcAgxAccel.o"
    compile_one(build_mod, cxx_rec, mali_dir / "Tb375fcAgxAccel.cpp", agx_o, mali_incs, ["-include", deferred_h])
    agx_pac = align_object_pac(agx_o, "__ZTV14AGXAccelerator", gop_slots[:168])
    agx_late = make_late(objcopy, agx_pac, "Tb375fcAgxAccel.cpp")

    mali_glue_o = mali_out / "Tb375fcMaliProbeGlue.o"
    compile_one(build_mod, cxx_rec, mali_dir / "Tb375fcMaliProbeGlue.cpp", mali_glue_o, mali_incs)

    agx_bind_o = mali_out / "agx-24A446-bindings.o"
    agx_abs_o = mali_out / "agx-24A446-abs.o"
    assemble_one(clang_bin, iphoneos_sdk, mali_dir / "agx-24A446-bindings.S", agx_bind_o)
    assemble_one(clang_bin, iphoneos_sdk, mali_dir / "agx-24A446-abs.S", agx_abs_o)

    gop_arc = OUT / "libTb375fcGop.a"
    gop_arc.unlink(missing_ok=True)
    subprocess.run([
        "xcrun", "ar", "rcs", str(gop_arc),
        str(disp_late), str(pres_late), str(glue_o), str(gop_bind_o), str(gop_abs_o),
        str(aks_late), str(aks_glue_o), str(wd_o),
        str(mali_drv_late), str(vdec_o), str(agx_late), str(mali_glue_o), str(agx_bind_o), str(agx_abs_o),
    ], check=True)
    print("PASS:", gop_arc)

    # =========================================================================
    # 2. libTb375fcBacklight.a (MT6897 disp_pwm0 + dual @0x36 I2C)
    # =========================================================================
    bl_dir = KIT / "backlight-m7"
    bl_out = OUT / "backlight"
    bl_out.mkdir(exist_ok=True)
    bl_incs = ["-I", str(bl_dir), "-I", osfmk_inc]

    bl_o = bl_out / "Tb375fcBacklight.o"
    compile_one(build_mod, cxx_rec, bl_dir / "Tb375fcBacklight.cpp", bl_o, bl_incs)
    bl_late = make_late(objcopy, bl_o, "Tb375fcBacklight.cpp")

    blp_o = bl_out / "Tb375fcBacklightProbe.o"
    compile_one(build_mod, cxx_rec, bl_dir / "Tb375fcBacklightProbe.cpp", blp_o, bl_incs)

    bl_arc = OUT / "libTb375fcBacklight.a"
    bl_arc.unlink(missing_ok=True)
    subprocess.run(["xcrun", "ar", "rcs", str(bl_arc), str(bl_late), str(blp_o)], check=True)
    print("PASS:", bl_arc)

    # =========================================================================
    # 3. libTb375fcTouch.a (NT36532 Touch + Active Stylus + HW Buttons)
    # =========================================================================
    t_dir = KIT / "touch-m4"
    t_out = OUT / "touch"
    t_out.mkdir(exist_ok=True)
    t_incs = ["-I", str(t_dir), "-I", osfmk_inc]
    hid_slots = parse_bindings_vtable(t_dir / "touch-24A446-bindings.S", "__ZTV11IOHIDDevice:")
    assert len(hid_slots) == 207, len(hid_slots)

    touch_objs = []
    for src_name, vt_sym in [
        ("Tb375fcTouchHid.cpp", "__ZTV15Tb375fcTouchHid"),
        ("Tb375fcStylusHid.cpp", "__ZTV16Tb375fcStylusHid"),
        ("Tb375fcButtonsHid.cpp", "__ZTV17Tb375fcButtonsHid"),
    ]:
        o = t_out / (Path(src_name).stem + ".o")
        compile_one(build_mod, cxx_rec, t_dir / src_name, o, t_incs, ["-include", deferred_h])
        pac_o = align_object_pac(o, vt_sym, hid_slots)
        late_o = make_late(objcopy, pac_o, src_name)
        touch_objs.append(str(late_o))

    for src_name, rec in [
        ("Tb375fcTouchProbe.cpp", cxx_rec),
        ("Tb375fcButtonsProbe.cpp", cxx_rec),
        ("Mt6897Spi.c", c_rec),
        ("Nvt36532Protocol.c", c_rec),
    ]:
        o = t_out / (Path(src_name).stem + ".o")
        compile_one(build_mod, rec, t_dir / src_name, o, t_incs)
        touch_objs.append(str(o))

    t_bind_o = t_out / "touch-24A446-bindings.o"
    t_abs_o = t_out / "touch-24A446-abs.o"
    assemble_one(clang_bin, iphoneos_sdk, t_dir / "touch-24A446-bindings.S", t_bind_o)
    assemble_one(clang_bin, iphoneos_sdk, t_dir / "touch-24A446-abs.S", t_abs_o)
    touch_objs.extend([str(t_bind_o), str(t_abs_o)])

    t_arc = OUT / "libTb375fcTouch.a"
    t_arc.unlink(missing_ok=True)
    subprocess.run(["xcrun", "ar", "rcs", str(t_arc), *touch_objs], check=True)
    print("PASS:", t_arc)


if __name__ == "__main__":
    main()
