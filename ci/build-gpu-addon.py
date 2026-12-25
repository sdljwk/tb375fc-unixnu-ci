#!/usr/bin/env python3
"""CI builder for standalone Pure NativeMetal-on-Mali-G615 arm64e-apple-ios27.0 NativeAdrenoMetal.bundle.

Builds strictly from public open-source inputs on macOS CI (Xcode 26.6 + Meson/Ninja + Rust):
  1. 16 Mesa 85fda3b36405 Panfrost Valhall v11 static compiler/lib archives (arm64e-apple-ios27.0)
  2. libair_to_valhall_ios27.a (Apple AIR/metallib -> Mesa NIR -> Valhall v11 ISA)
  3. libcsf_mali_v11_ios27.a (Mali CSF v11 command stream & Tiler/Fragment job builder)
  4. libnative_metal_mali_ffi.a (Rust arm64e-apple-ios with -Z build-std)
  5. ObjC++ NativeMaliMetalV2.mm + Tb375fcIos27Tunings.mm + Tb375fcVideoToolbox.mm + RustPacBoundary.c
  6. Links NativeAdrenoMetal.bundle, runs rust-pac-rewrite.py + strip + macho-self-bind-weak-imports.py,
     ad-hoc 4K codesigns, verifies Mach-O ABI, and writes trust.json with CDHash.
"""
import argparse
import json
import os
from pathlib import Path
import plistlib
import re
import shutil
import stat
import subprocess
import sys


MESA_TARGETS = [
    "src/panfrost/lib/libpanfrost_lib.a",
    "src/panfrost/lib/libpan-arch-v11.a",
    "src/panfrost/lib/libpan-format-v11.a",
    "src/panfrost/model/libpanfrost_model_lib.a",
    "src/panfrost/compiler/libpanfrost_compiler.a",
    "src/panfrost/compiler/bifrost/libpanfrost_bifrost.a",
    "src/panfrost/compiler/bifrost/libpanfrost_bifrost_disasm.a",
    "src/panfrost/compiler/bifrost/valhall/libpanfrost_valhall_disasm.a",
    "src/panfrost/compiler/midgard/libpanfrost_midgard.a",
    "src/panfrost/compiler/midgard/libpanfrost_midgard_disasm.a",
    "src/compiler/nir/libnir.a",
    "src/compiler/libcompiler.a",
    "src/util/libmesa_util.a",
    "src/util/libmesa_util_simd.a",
    "src/util/blake3/libblake3.a",
    "src/c11/impl/libmesa_util_c11.a",
]

MESA_ABI_DEFINES = [
    "-DHAVE_FUNC_ATTRIBUTE_PACKED=1",
    "-DHAVE_FUNC_ATTRIBUTE_UNUSED=1",
    "-DHAVE_FUNC_ATTRIBUTE_FORMAT=1",
    "-DHAVE_FUNC_ATTRIBUTE_CONST=1",
    "-DHAVE_FUNC_ATTRIBUTE_FLATTEN=1",
    "-DHAVE_FUNC_ATTRIBUTE_PURE=1",
    "-DHAVE_FUNC_ATTRIBUTE_NORETURN=1",
    "-DHAVE___BUILTIN_UNREACHABLE=1",
    "-DHAVE___BUILTIN_EXPECT=1",
    "-DHAVE___BUILTIN_CLZ=1",
    "-DHAVE___BUILTIN_CLZLL=1",
    "-DHAVE___BUILTIN_CTZ=1",
    "-DHAVE___BUILTIN_FFS=1",
    "-DHAVE___BUILTIN_FFSLL=1",
    "-DHAVE___BUILTIN_POPCOUNT=1",
    "-DHAVE___BUILTIN_POPCOUNTLL=1",
    "-DHAVE___BUILTIN_BSWAP32=1",
    "-DHAVE___BUILTIN_BSWAP64=1",
    "-DHAVE_PTHREAD=1",
    "-DHAVE_STRUCT_TIMESPEC=1",
    "-DHAVE_TIMESPEC_GET=1",
    "-DUSE_GCC_ATOMIC_BUILTINS=1",
]


def run(cmd, **kw):
    print("+", " ".join(str(c) for c in cmd), flush=True)
    subprocess.run([str(c) for c in cmd], check=True, **kw)


def read(cmd):
    return subprocess.check_output([str(c) for c in cmd], text=True).strip()


def build_mesa(mesa_src: Path, panvk_dir: Path, mesa_build: Path, sdk: str, clang: str, clangxx: str, ar: str, strip: str, target_triple: str):
    # Always copy v11.xml & darwin_shim and apply mesa-panvk-darwin.patch into mesa_src
    # (even when mesa_build static libs are restored from cache, downstream C/C++ builds include mesa_src headers!)
    v11_dst = mesa_src / "src/panfrost/genxml/v11.xml"
    if not v11_dst.is_file():
        shutil.copyfile(panvk_dir / "v11.xml", v11_dst)
    shim_dir = mesa_src / "src/panfrost/vulkan/darwin_shim"
    shim_dir.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(panvk_dir / "xf86drm.h", shim_dir / "xf86drm.h")
    shutil.copyfile(panvk_dir / "panthor_darwin_shim.c", shim_dir / "panthor_darwin_shim.c")

    marker = mesa_src / ".tb375fc_patched"
    if not marker.is_file():
        run(["git", "-C", mesa_src, "apply", "--whitespace=nowarn", str(panvk_dir / "mesa-panvk-darwin.patch")])
        marker.write_text("ok\n")

    if all((mesa_build / t).is_file() for t in MESA_TARGETS):
        print("[1/5] Mesa Panfrost Valhall v11 static libs cached — skipping Meson/Ninja!", flush=True)
        return

    # Stub out mesa_clc / vtn_bindgen2 / panfrost_compile so meson setup succeeds without host LLVM-CLC
    # (our 16 static compiler/lib targets never invoke them!)
    stub_bin = mesa_build.parent / "meson-stubs"
    stub_bin.mkdir(parents=True, exist_ok=True)
    for name in ("mesa_clc", "vtn_bindgen2", "panfrost_compile"):
        sp = stub_bin / name
        sp.write_text("#!/bin/sh\nexit 0\n")
        sp.chmod(sp.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)

    flags = ["-target", target_triple, "-isysroot", sdk, "-fstack-protector-strong", "-DPANTHOR_DARWIN=1"]
    cross = mesa_build.parent / f"mesa-{target_triple}.cross"
    cross.write_text(
        "[binaries]\n"
        f"c = {clang!r}\n"
        f"cpp = {clangxx!r}\n"
        f"objc = {clang!r}\n"
        f"ar = {ar!r}\n"
        f"strip = {strip!r}\n"
        "pkg-config = '/usr/bin/false'\n"
        "[host_machine]\n"
        "system = 'darwin'\n"
        "cpu_family = 'aarch64'\n"
        "cpu = 'arm64'\n"
        "endian = 'little'\n"
        "[properties]\n"
        "needs_exe_wrapper = true\n"
        "[built-in options]\n"
        + "".join(
            f"{k} = {flags!r}\n"
            for k in ("c_args", "cpp_args", "objc_args", "c_link_args", "cpp_link_args", "objc_link_args")
        )
    )

    env = os.environ.copy()
    env["PATH"] = f"{stub_bin}:{env.get('PATH', '')}"
    env.update(CC=clang, CXX=clangxx, CFLAGS="", CXXFLAGS="", CPPFLAGS="", LDFLAGS="")

    options = [
        "-Dgallium-drivers=",
        "-Dvulkan-drivers=panfrost",
        "-Dplatforms=macos",
        "-Dmesa-clc=system",
        "-Dprecomp-compiler=system",
        "-Dglx=disabled",
        "-Degl=disabled",
        "-Dgbm=disabled",
        "-Dopengl=false",
        "-Dgles1=disabled",
        "-Dgles2=disabled",
        "-Dllvm=disabled",
        "-Dxmlconfig=disabled",
        "-Dshader-cache=enabled",
        "-Dtools=",
        "-Dbuild-tests=false",
        "-Dvideo-codecs=",
        "-Dvulkan-layers=",
        "-Dlibunwind=disabled",
        "-Dlmsensors=disabled",
        "-Dvalgrind=disabled",
        "-Dexpat=disabled",
        "-Dzstd=disabled",
        "-Dbuildtype=release",
        "-Db_ndebug=true",
    ]
    mesa_build.mkdir(parents=True, exist_ok=True)
    if not (mesa_build / "build.ninja").is_file():
        run(["meson", "setup", mesa_build, mesa_src, "--wrap-mode=nodownload", "--cross-file", cross, *options], env=env)
    run(["ninja", "-C", mesa_build, "-j", str(os.cpu_count() or 4), *MESA_TARGETS], env=env)
    for t in MESA_TARGETS:
        assert (mesa_build / t).is_file(), f"Missing Mesa target {t}"
    print("[1/5] Built all 16 Mesa Panfrost Valhall v11 static libs!", flush=True)


def build_air_to_valhall(nm_dir: Path, mesa_src: Path, mesa_build: Path, out_dir: Path, sdk: str, clangxx: str, ar: str, target_triple: str) -> Path:
    air_dir = nm_dir / "air-to-valhall"
    obj_dir = out_dir / "air-objs"
    obj_dir.mkdir(parents=True, exist_ok=True)
    incs = [
        air_dir / "include", air_dir / "src",
        mesa_src / "include", mesa_src / "src", mesa_src / "src/compiler",
        mesa_src / "src/compiler/nir", mesa_src / "src/panfrost",
        mesa_src / "src/panfrost/compiler", mesa_src / "src/panfrost/lib",
        mesa_src / "src/panfrost/model",
        mesa_build / "src", mesa_build / "src/compiler", mesa_build / "src/compiler/nir",
        mesa_build / "src/panfrost/compiler/bifrost", mesa_build / "src/panfrost/genxml",
        mesa_build / "src/util/format",
    ]
    cxxflags = [
        "-target", target_triple, "-isysroot", sdk,
        "-std=c++20", "-O2", "-DNDEBUG", "-fstack-protector-strong",
        "-DNM_AIR_HAS_MESA=1", *MESA_ABI_DEFINES,
        "-Wno-unused-parameter", "-Wno-missing-field-initializers",
        "-Wno-deprecated-declarations", "-Wno-c99-designator", "-Wno-reorder-init-list",
    ] + [f"-I{p}" for p in incs]
    srcs = [
        "bitcode_reader.cpp", "mtlb_parser.cpp", "air_metadata.cpp",
        "air_to_nir.cpp", "valhall_pipeline.cpp", "air_to_nir_cabi.cpp", "air_cache.cpp",
    ]
    objs = []
    for name in srcs:
        o = obj_dir / (Path(name).stem + ".o")
        run([clangxx, *cxxflags, "-c", air_dir / "src" / name, "-o", o])
        objs.append(o)
    lib_a = out_dir / "libair_to_valhall_ios27.a"
    lib_a.unlink(missing_ok=True)
    run([ar, "rcs", lib_a, *objs])
    print(f"[2/5] Built {lib_a.name} ({lib_a.stat().st_size:,} B)", flush=True)
    return lib_a


def build_csf_mali_v11(nm_dir: Path, mesa_src: Path, mesa_build: Path, panvk_dir: Path, out_dir: Path, sdk: str, clang: str, ar: str, target_triple: str) -> Path:
    csf_dir = nm_dir / "csf-mali-v11"
    obj_dir = out_dir / "csf-objs"
    obj_dir.mkdir(parents=True, exist_ok=True)
    incs = [
        csf_dir / "include", csf_dir / "src",
        nm_dir / "air-to-valhall/include", nm_dir / "schema/include",
        panvk_dir, mesa_src / "src/panfrost/vulkan/darwin_shim",
        mesa_src / "include", mesa_src / "src", mesa_src / "src/compiler",
        mesa_src / "src/compiler/nir", mesa_src / "src/panfrost",
        mesa_src / "src/panfrost/lib", mesa_src / "src/panfrost/compiler",
        mesa_src / "src/panfrost/model",
        mesa_build / "src", mesa_build / "src/compiler", mesa_build / "src/compiler/nir",
        mesa_build / "src/panfrost", mesa_build / "src/panfrost/genxml",
        mesa_build / "src/util/format",
    ]
    cflags = [
        "-target", target_triple, "-isysroot", sdk,
        "-std=gnu11", "-O2", "-DNDEBUG", "-DPAN_ARCH=11", *MESA_ABI_DEFINES,
        "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-missing-field-initializers",
        "-Wno-unused-function", "-Wno-padded",
    ] + [f"-I{p}" for p in incs]
    objs = []
    for name in ("descriptors_mali_v11.c", "csf_mali_v11_shaders.c", "csf_mali_v11.c"):
        o = obj_dir / (Path(name).stem + ".o")
        run([clang, *cflags, "-c", csf_dir / "src" / name, "-o", o])
        objs.append(o)
    lib_a = out_dir / "libcsf_mali_v11_ios27.a"
    lib_a.unlink(missing_ok=True)
    run([ar, "rcs", lib_a, *objs])
    print(f"[3/5] Built {lib_a.name} ({lib_a.stat().st_size:,} B)", flush=True)
    return lib_a


def build_rust_ffi(nm_dir: Path, target_dir: Path, sdk: str, platform: str) -> Path:
    env = os.environ.copy()
    env["RUSTC_BOOTSTRAP"] = "1"
    env["IPHONEOS_DEPLOYMENT_TARGET"] = "27.0"
    env["MACOSX_DEPLOYMENT_TARGET"] = "15.0" if platform == "macos" else "14.0"
    env["SDKROOT"] = sdk
    rust_triple = "arm64e-apple-darwin" if platform == "macos" else "arm64e-apple-ios"
    run([
        "cargo", "-Z", "build-std=std,panic_unwind",
        "build", "--release",
        "--manifest-path", nm_dir / "Cargo.toml",
        "-p", "native-metal-mali-ffi",
        "--target", rust_triple,
        "--target-dir", target_dir,
    ], env=env)
    lib_a = target_dir / f"{rust_triple}/release/libnative_metal_mali_ffi.a"
    assert lib_a.is_file(), f"Missing {lib_a}"
    print(f"[4/5] Built {lib_a.name} ({lib_a.stat().st_size:,} B)", flush=True)
    return lib_a


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--upstream", required=True, type=Path, help="liimagination/UniXNU-tb375fc checkout")
    ap.add_argument("--framework", required=True, type=Path, help="UniXNU/UniXNU checkout (with drivers/AdrenoMetal)")
    ap.add_argument("--mesa-src", required=True, type=Path, help="Mesa 85fda3b36405 checkout")
    ap.add_argument("--work", required=True, type=Path, help="Build working directory")
    ap.add_argument("--out", required=True, type=Path, help="Output directory for NativeAdrenoMetal.bundle + trust.json")
    ap.add_argument("--platform", choices=("ios", "macos"), default="ios", help="Target platform (ios or macos)")
    args = ap.parse_args()
    args.upstream = args.upstream.resolve()
    args.framework = args.framework.resolve()
    args.mesa_src = args.mesa_src.resolve()
    args.work = args.work.resolve()
    args.out = args.out.resolve()

    is_macos = args.platform == "macos"
    sdk_name = "macosx" if is_macos else "iphoneos"
    target_triple = "arm64e-apple-macos15.0" if is_macos else "arm64e-apple-ios27.0"

    sdk = read(["xcrun", "--sdk", sdk_name, "--show-sdk-path"])
    clang = read(["xcrun", "--sdk", sdk_name, "--find", "clang"])
    clangxx = read(["xcrun", "--sdk", sdk_name, "--find", "clang++"])
    ar = read(["xcrun", "--sdk", sdk_name, "--find", "ar"])
    strip = read(["xcrun", "--sdk", sdk_name, "--find", "strip"])
    objcopy = shutil.which("llvm-objcopy") or "/opt/homebrew/opt/llvm/bin/llvm-objcopy"
    assert Path(objcopy).is_file(), f"llvm-objcopy not found: {objcopy}"

    nm_dir = args.upstream / "drivers/ipados27-nativemali"
    panvk_dir = args.upstream / "userspace/panvk-darwin"
    mesa_build = args.work / ("mesa-macos-build" if is_macos else "mesa-ios27-build")
    rust_target = args.work / "rust-target"
    obj_dir = args.work / "bundle-objs"
    obj_dir.mkdir(parents=True, exist_ok=True)

    # 1..4: Mesa, air-to-valhall, csf-mali-v11, Rust FFI
    build_mesa(args.mesa_src, panvk_dir, mesa_build, sdk, clang, clangxx, ar, strip, target_triple)
    air_a = build_air_to_valhall(nm_dir, args.mesa_src, mesa_build, args.work, sdk, clangxx, ar, target_triple)
    csf_a = build_csf_mali_v11(nm_dir, args.mesa_src, mesa_build, panvk_dir, args.work, sdk, clang, ar, target_triple)
    rust_a = build_rust_ffi(nm_dir, rust_target, sdk, args.platform)

    # 5. PAC-rename Rust staticlib callback symbols + link bundle
    pac_renames = {
        "_pthread_create": "_nmb_pac_pthread_create",
        "__tlv_atexit": "_nmb_pac_tlv_atexit",
        "_atexit": "_nmb_pac_atexit",
        "___cxa_atexit": "_nmb_pac_cxa_atexit",
        "__dyld_register_func_for_add_image": "_nmb_pac_dyld_register_func_for_add_image",
        "__Unwind_Backtrace": "_nmb_pac_Unwind_Backtrace",
        "_dlsym": "_nmb_pac_dlsym",
    }
    pac_rust_a = obj_dir / "libnative_metal_mali_ffi_pac.a"
    run([objcopy, *[f"--redefine-sym={a}={b}" for a, b in pac_renames.items()], rust_a, pac_rust_a])

    boundary_o = obj_dir / "RustPacBoundary.o"
    run([
        clang, "-target", target_triple, "-isysroot", sdk,
        "-O2", "-g", "-std=c11", "-fstack-protector-strong",
        f"-I{args.mesa_src / 'include'}",
        "-c", args.framework / "drivers/AdrenoMetal/bridge/RustPacBoundary.c",
        "-o", boundary_o,
    ])

    common_objc_flags = [
        clangxx, "-target", target_triple, "-isysroot", sdk,
        "-O2", "-DNDEBUG", "-std=gnu++20", "-fobjc-arc", "-fstack-protector-strong",
        "-Wno-deprecated-declarations", "-Wno-unused-parameter",
        "-Wno-unused-function", "-Wno-missing-field-initializers",
        f'-DNATIVE_METAL_BUILD_ID="tb375fc-{"macos27" if is_macos else "ipados27"}-nativemetal-mali-v11-ci"',
        f"-I{nm_dir / 'objc'}",
        f"-I{nm_dir / 'schema/include'}",
        f"-I{nm_dir / 'air-to-valhall/include'}",
        f"-I{nm_dir / 'csf-mali-v11/include'}",
        f"-I{nm_dir / 'vdec'}",
        f"-I{args.upstream / 'drivers/gpu'}",
    ]
    v2_src = nm_dir / "objc/NativeMaliMetalV2.mm"
    if is_macos:
        compat_h = Path(__file__).resolve().parent / "macos15-metal4-compat.h"
        common_objc_flags.extend(["-include", str(compat_h)])
        v2_patched = obj_dir / "NativeMaliMetalV2_macos.mm"
        v2_text = v2_src.read_text().replace("pso.reflection;", "[(id)pso reflection];")
        mac_log_anchor = "    id deviceObj = nm_v2_make_metal_device(state);\n#if TARGET_OS_IPHONE\n    if (state->_dev) {\n"
        assert v2_text.count(mac_log_anchor) == 1, "NativeMaliMetalV2.mm init anchor changed"
        v2_text = v2_text.replace(
            mac_log_anchor,
            "    id deviceObj = nm_v2_make_metal_device(state);\n"
            "#if !TARGET_OS_IPHONE\n"
            "    if (state->_dev) {\n"
            "        const char *mprog = getprogname();\n"
            "        char bootMsg[160]{};\n"
            "        snprintf(bootMsg, sizeof(bootMsg),\n"
            '                 "[nm-mali-v2] init pid=%d proc=%s chip=0x%08x cores=%u coh=%u dev=%p",\n'
            '                 (int)getpid(), mprog ? mprog : "?",\n'
            "                 state->_devInfo.chip_id, state->_devInfo.gpu_core_count, state->_devInfo.owned_coherent,\n"
            "                 (__bridge void *)deviceObj);\n"
            "        nm_v2_device_debug_log(state->_dev, bootMsg);\n"
            "    }\n"
            "#endif\n"
            "#if TARGET_OS_IPHONE\n"
            "    if (state->_dev) {\n",
            1,
        )
        v2_patched.write_text(v2_text)
        v2_src = v2_patched
    v2_o = obj_dir / "NativeMaliMetalV2.o"
    run([*common_objc_flags, "-x", "objective-c++", "-c", v2_src, "-o", v2_o])
    objc_objs = [v2_o]
    if not is_macos:
        tune_o = obj_dir / "Tb375fcIos27Tunings.o"
        vt_o = obj_dir / "Tb375fcVideoToolbox.o"
        run([*common_objc_flags, "-x", "objective-c++", "-c", nm_dir / "objc/Tb375fcIos27Tunings.mm", "-o", tune_o])
        run([*common_objc_flags, "-x", "objective-c++", "-c", nm_dir / "vdec/Tb375fcVideoToolbox.mm", "-o", vt_o])
        objc_objs.extend([tune_o, vt_o])

    args.out.mkdir(parents=True, exist_ok=True)
    bundle = args.out / "NativeAdrenoMetal.bundle"
    if bundle.exists():
        shutil.rmtree(bundle)
    if is_macos:
        (bundle / "Contents/MacOS").mkdir(parents=True)
        (bundle / "Contents/Resources").mkdir(parents=True)
        exe = bundle / "Contents/MacOS/NativeAdrenoMetal"
        plist_path = bundle / "Contents/Info.plist"
        meta_path = bundle / "Contents/Resources/gpu-build.json"
    else:
        bundle.mkdir(parents=True)
        exe = bundle / "NativeAdrenoMetal"
        plist_path = bundle / "Info.plist"
        meta_path = bundle / "gpu-build.json"
    link_map = obj_dir / "NativeAdrenoMetal.map"

    if is_macos:
        has_iogpu_sdk = (Path(sdk) / "System/Library/PrivateFrameworks/IOGPU.framework").exists()
        extra_ld_flags = [
            *(
                ["-F", f"{sdk}/System/Library/PrivateFrameworks", "-framework", "IOGPU"]
                if has_iogpu_sdk
                else [
                    "-Wl,-U,_OBJC_CLASS_$_IOGPUMetalDevice",
                    "-Wl,-U,_OBJC_METACLASS_$_IOGPUMetalDevice",
                ]
            ),
            "-Wl,-U,_OBJC_CLASS_$_MTLFunctionReflection",
            "-Wl,-U,_OBJC_METACLASS_$_MTLFunctionReflection",
        ]
    else:
        extra_ld_flags = []

    run([
        clangxx, "-target", target_triple, "-isysroot", sdk, "-bundle",
        *objc_objs, boundary_o,
        pac_rust_a, csf_a, air_a,
        *[mesa_build / t for t in MESA_TARGETS],
        f"-Wl,-map,{link_map}", "-Wl,-dead_strip",
        *extra_ld_flags,
        "-lz", "-lm", "-lpthread", "-lobjc",
        "-framework", "Foundation", "-framework", "Metal", "-framework", "IOSurface",
        "-framework", "IOKit", "-framework", "CoreFoundation",
        "-o", exe,
    ])

    run([sys.executable, args.framework / "scripts/rust-pac-rewrite.py", exe, link_map, "libnative_metal_mali_ffi_pac.a"])
    run([strip, "-x", exe])
    run([sys.executable, Path(__file__).resolve().parent / "macho-self-bind-weak-imports.py", exe])

    meta_path.write_text(json.dumps({
        "target": "macos-27.3-26C5035r" if is_macos else "ipados-27.0.1-24A446",
        "runtime": "nativemetal-v2-mali-g615-v11",
        "compiler": "air-to-valhall-mesa-nir-85fda3b3",
        "emitter": "csf-mali-v11-direct",
        "vulkan": False,
        "m2v": False,
    }, indent=2) + "\n")
    plist_path.write_bytes(plistlib.dumps(dict(
        CFBundleIdentifier="org.blu-sharky.NativeAdrenoMetal",
        CFBundleExecutable="NativeAdrenoMetal",
        CFBundlePackageType="BNDL",
        CFBundleVersion="1",
        CFBundleShortVersionString="1",
        NSPrincipalClass="NativeAdrenoMetalDevice",
        **({
            "LSMinimumSystemVersion": "15.0",
            "CFBundleSupportedPlatforms": ["MacOSX"],
        } if is_macos else {
            "MinimumOSVersion": "27.0",
            "CFBundleSupportedPlatforms": ["iPhoneOS"],
        }),
    ), fmt=plistlib.FMT_XML))

    run([
        "codesign", "--force", "--sign", "-", "--pagesize", "4096",
        "--identifier", "org.blu-sharky.NativeAdrenoMetal", bundle,
    ])
    run(["codesign", "--verify", "--strict", bundle])
    detail = subprocess.run(
        ["codesign", "--display", "--verbose=4", str(bundle)],
        capture_output=True, text=True, check=True,
    ).stderr
    cdhash = re.search(r"^CDHash=([a-f0-9]{40})$", detail, re.M)[1]
    assert re.search(r"^Page size=4096$", detail, re.M), detail

    # Strict Mach-O ABI verification (arm64e, expected platform, zero Vulkan/LLVM dylibs)
    hdr = exe.read_bytes()[:16]
    magic = int.from_bytes(hdr[0:4], "little")
    cputype = int.from_bytes(hdr[4:8], "little")
    subtype = int.from_bytes(hdr[8:12], "little") & 0xFFFFFF
    assert (magic, cputype, subtype) == (0xFEEDFACF, 0x100000C, 2), f"Not arm64e: {exe}"
    ol = read(["otool", "-l", exe])
    expected_plat = r"platform (?:1|MACOS)\b" if is_macos else r"platform (?:2|IOS)\b"
    assert re.search(rf"cmd LC_BUILD_VERSION\s+cmdsize \d+\s+{expected_plat}", ol), f"Wrong platform:\n{ol[:1200]}"
    oL = read(["otool", "-L", exe])
    bad_libs = ("AppKit.framework", "libvulkan", "libLLVM") if is_macos else (
        "CoreFoundation.framework/Versions/", "Foundation.framework/Versions/",
        "Metal.framework/Versions/", "IOSurface.framework/Versions/",
        "AppKit.framework", "IOGPU.framework", "libvulkan", "libLLVM",
    )
    for bad in bad_libs:
        assert bad not in oL, f"Forbidden dependency {bad} in {exe}:\n{oL}"

    trust = {
        "bundle_cdhash": cdhash,
        "exe_bytes": exe.stat().st_size,
        "stack": "native-mali-v11",
    }
    (args.out / "trust.json").write_text(json.dumps(trust, indent=2) + "\n")
    print(oL)
    print("[5/5] PASS:", json.dumps(trust, indent=2), flush=True)


if __name__ == "__main__":
    main()
