#!/usr/bin/env python3
"""Build TB375FC macOS 27.3 (26C5035r, arm64e) Desktop Services Archive:
  - Tb375fcEthernet.cpp       (en0 IOEthernetController via runtime vtable adoption)
  - Tb375fcPower.cpp          (MT6897 AppleSmartBattery + MT6375 2.5A charger + disp_pwm0)
  - Tb375fcTouchProbe.cpp     (MT6897 SPI2 + Novatek NT36532 + EINT9 + NVTFW_SLOT_V1)
  - Tb375fcTouchHidMacos.cpp  (26C5035r IOHIDDevice runtime vtable adoption -> Pointer)
  - Mt6897Spi.c, Nvt36532Protocol.c, NvtFwSlot.c
  - Tb375fcMacosBootstrap.cpp (STARTUP(IOKIT) worker starting Display + en0 + Touch)
"""
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import subprocess
import tempfile


def load_helper(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def sha(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def generate_eth_slots(fixture: Path, out_header: Path):
    abi = json.loads(fixture.read_text())
    slots = abi["slots"]
    bindings = abi["bindings"]
    diversities = ", ".join(f"{int(d, 16):#06x}" for _, d in slots)
    out_header.write_text(
        "#pragma once\n"
        "#include <stdint.h>\n"
        f'#define TB710FU_ETH_INSTANCE_SIZE {int(abi["instance_size"], 16):#x}u\n'
        f"#define TB710FU_ETH_SLOT_COUNT {len(slots)}u\n"
        f'#define TB710FU_ETH_METACLASS_VA {int(bindings["__ZN20IOEthernetController10gMetaClassE"], 16):#x}ULL\n'
        f'#define TB710FU_ETH_VTABLE_VA {int(abi["vtable"], 16):#x}ULL\n'
        f'#define TB710FU_ETH_C2_VA {int(bindings["__ZN20IOEthernetControllerC2EPK11OSMetaClass"], 16):#x}ULL\n'
        "static const uint16_t tb710fu_eth_slot_diversity[TB710FU_ETH_SLOT_COUNT] = {\n"
        f"    {diversities}\n"
        "};\n"
    )


def compile_one(build_mod, rec, src: Path, obj: Path, includes: list[Path], extra: list[str] | None = None):
    extra = extra or []
    inc_flags = [x for i in includes for x in ("-I", str(i))]
    cmd = build_mod.compile_command(rec, src, obj, inc_flags, ["-Wno-error", "-Os", *extra])
    cmd = ["--target=arm64e-apple-ios27.0" if str(v).startswith("--target=") else v for v in cmd]
    res = subprocess.run(cmd, cwd=rec["directory"], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    obj.with_suffix(".log").write_text(res.stdout)
    if res.returncode:
        raise SystemExit(f"Compile FAILED for {src.name}:\n" + res.stdout[-8000:])


def main():
    device = Path(os.environ["UNIXNU_DEVICE"]).resolve()
    tree = Path.cwd().resolve()
    records = tree / "build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837"
    cxx_rec = json.loads((records / "iokit/DEVELOPMENT/IOPlatformExpert.cpo.json").read_text().strip().rstrip(","))
    c_rec = json.loads((records / "bsd/DEVELOPMENT/bsd_init.o.json").read_text().strip().rstrip(","))
    build_mod = load_helper("tb375fc_svc_compile", tree / "scripts/build-sheng-source-drivers.py")

    out = tree / "build/tb375fc-macos-services"
    out.mkdir(parents=True, exist_ok=True)
    archive = out / "libTb375fcMacosServices.a"
    archive.unlink(missing_ok=True)

    generate_eth_slots(device / "scripts/net-ether-26C5035r.json", out / "Tb375fcEthernetSlots.h")

    xnu_inc = [tree / ".cache/xnu-work/osfmk", tree / ".cache/xnu-work/libkern"]
    eth_inc = [out, device / "package/macos-eth", *xnu_inc]
    pwr_inc = [device / "package/macos-power", *xnu_inc]
    touch_inc = [device / "package/touch-m4", device / "package", *xnu_inc]
    boot_inc = [device / "package/macos-gop", *xnu_inc]
    mali_inc = [device / "package/mali-m5", device / "package", *xnu_inc]
    gop_mod = load_helper("tb375fc_gop_defer", device / "scripts/build-tb375fc-macos-gop.py")

    objs: list[Path] = []
    # 1. Ethernet (en0)
    eth_o = out / "Tb375fcEthernet.o"
    compile_one(build_mod, cxx_rec, device / "package/macos-eth/Tb375fcEthernet.cpp", eth_o, eth_inc)
    objs.append(eth_o)

    # 2. Power / Battery / Charger / Backlight
    pwr_o = out / "Tb375fcPower.o"
    compile_one(build_mod, cxx_rec, device / "package/macos-power/Tb375fcPower.cpp", pwr_o, pwr_inc)
    objs.append(pwr_o)

    # 3. Touch (MT6897 SPI2 + NT36532 + EINT9 + macOS IOHIDDevice runtime adoption)
    for cname in ("Mt6897Spi.c", "Nvt36532Protocol.c"):
        co = out / (Path(cname).stem + ".o")
        compile_one(build_mod, c_rec, device / "package/touch-m4" / cname, co, touch_inc)
        objs.append(co)
    for cppname in ("Tb375fcTouchProbe.cpp", "Tb375fcTouchHidMacos.cpp"):
        co = out / (Path(cppname).stem + ".o")
        compile_one(build_mod, cxx_rec, device / "package/touch-m4" / cppname, co, touch_inc, ["-DTB375FC_MACOS27=1"])
        objs.append(co)

    # 4. Mali-G615 CSF GPU + VDEC + Runtime AGXAccelerator (26C5035r)
    mali_o = out / "Tb375fcMaliDriver.o"
    compile_one(
        build_mod, cxx_rec, device / "package/mali-m5/Tb375fcMaliDriver.cpp", mali_o, mali_inc,
        ["-DTb375fcMaliUserClient=AGXDeviceUserClient"],
    )
    mali_late = out / "Tb375fcMaliDriver.late.o"
    gop_mod.defer_constructor(mali_o, mali_late, "__GLOBAL__sub_I_Tb375fcMaliDriver.cpp")
    objs.append(mali_late)
    for cppname in ("Tb375fcMaliProbeGlue.cpp", "Tb375fcAgxAccelMacos.cpp"):
        co = out / (Path(cppname).stem + ".o")
        compile_one(build_mod, cxx_rec, device / "package/mali-m5" / cppname, co, mali_inc)
        objs.append(co)

    # 5. Desktop Bootstrap (starts en0 -> Display -> Touch + Mali GPU)
    boot_o = out / "Tb375fcMacosBootstrap.o"
    compile_one(build_mod, cxx_rec, device / "package/macos-gop/Tb375fcMacosBootstrap.cpp", boot_o, boot_inc)
    objs.append(boot_o)

    subprocess.run(["xcrun", "ar", "rcs", str(archive), *map(str, objs)], check=True)
    digest = sha(archive)

    link_target = records / "mach.development.bcm2837.unstripped.noctf"
    stamp = records / ".tb375fc-macos-services-link-input.json"
    stamp_text = json.dumps({"archive_sha256": digest}, indent=2) + "\n"
    prev = stamp.read_text() if stamp.is_file() else ""
    if prev != stamp_text:
        link_target.unlink(missing_ok=True)
        with tempfile.NamedTemporaryFile(mode="w", dir=records, prefix=stamp.name + ".", delete=False) as tf:
            tmp = Path(tf.name)
            tf.write(stamp_text)
        os.replace(tmp, stamp)
        print(f"TB375FC macOS services archive changed: invalidated {link_target}")
    print(f"TB375FC macOS services archive passed: {archive} ({digest[:12]})")


if __name__ == "__main__":
    main()
