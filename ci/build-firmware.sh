#!/usr/bin/env bash
# Build the TB375FC Mu-Silicium firmware volume in CI:
# Mu-Silicium 964a886f + the board package overlay + Mu_Basecore release/202511 (forced, see porting notes).
set -euo pipefail
MU="$RUNNER_TEMP/Mu-Silicium"
EDK2="$RUNNER_TEMP/edk2-202511"
rm -rf "$MU" "$EDK2"
echo "== clone Mu-Silicium 964a886f"
git clone --quiet https://github.com/Project-Silicium/Mu-Silicium.git "$MU"
git -C "$MU" checkout --quiet 964a886f3d1ad3f35137435b11287c8d6827437b
git -C "$MU" submodule update --init --depth 1 Common/Mu Common/Mu_OEM_Sample Silicium-ACPI Binaries
echo "== clone Mu_Basecore 7e2a44a (release/202511)"
git clone --quiet --filter=blob:none https://github.com/microsoft/mu_basecore.git "$EDK2"
git -C "$EDK2" checkout --quiet 7e2a44a7129856365a8d71eff83de38877b47e66
git -C "$EDK2" submodule update --init --depth 1 BaseTools/Source/C/BrotliCompress/brotli MdeModulePkg/Library/BrotliCustomDecompressLib/brotli MdePkg/Library/BaseFdtLib/libfdt MdePkg/Library/MipiSysTLib/mipisyst SecurityPkg/DeviceSecurity/SpdmLib/libspdm
echo "== overlay the TB375FC platform package"
cp -a "$DEVICE_DIR/uefi-tb375fc/Platforms/." "$MU/Platforms/"
cp -a "$DEVICE_DIR/uefi-tb375fc/Silicon/." "$MU/Silicon/"
cp -a "$DEVICE_DIR/uefi-tb375fc/Resources/." "$MU/Resources/"
dtc -I dts -O dtb -i "$DEVICE_DIR/soc/mt6897/dts" -o "$MU/Resources/DTBs/tb375fc.dtb" "$MU/Resources/DTBs/dts/tb375fc.dts"
echo "== apply TB375FC DarwinBoot Entry.S PoC cache-clean patch"
patch -p1 -N -d drivers/DarwinBoot < "$DEVICE_DIR/uefi-tb375fc/patches/darwinboot-entry-poc.patch"
echo "== EDK II build"
./unixnu build firmware --uefi "$MU" --edk2 "$EDK2" --skip-preflight
FD="$MU/Build/tb375fcPkg/DEBUG_CLANGPDB/FV/SILICIUM_UEFI.fd"
if [ ! -f "$FD" ]; then echo "FD not found at $FD"; ls -R "$MU/Build" | head -50; exit 1; fi
ls -l "$FD"; sha256sum "$FD"
echo "== BootShim + board DTB + boot.img (Plan A: FD as the gzip kernel, zero ramdisk)"
cp -a "$DEVICE_DIR/uefi-tb375fc/BootShim/BootShim.S" "$MU/BootShim/BootShim.S"
dtc -I dts -O dtb -i "$DEVICE_DIR/soc/mt6897/dts" -o "$RUNNER_TEMP/tb375fc-board.dtb" "$DEVICE_DIR/dts/tb375fc.dts"
./unixnu bootimg --uefi "$MU" --dtb "$RUNNER_TEMP/tb375fc-board.dtb"
find "$PWD/out" -name 'boot*.img' -newer "$FD" -print -exec ls -l {} \; -exec sha256sum {} \;