#!/usr/bin/env bash
#
# TB375FC Plan B boot image: gzip(BootShim + UEFI FD + payload FAT volume).
#
# Why the payload rides in the kernel stream
# ------------------------------------------
# Measured on the unit (2026-12-07): this LK decompresses the boot image kernel
# field to kernel_addr 0x40000000 and never delivers the boot ramdisk. A v4
# header and a v2 header with ramdisk_addr 0x66f00000 both left the payload FAT
# volume absent from every mapped RAM window (0x40000000-0x487C7FFC swept), and
# a self-made vendor_boot v4 with a 62 MiB vendor ramdisk hangs LK on the first
# screen. Appending the payload to the kernel stream makes the layout a build
# product instead of a bootloader promise:
#
#   0x40000000  BootShim                 0x150      (BootShim.S + ARM64 header)
#   0x40000150  UEFI FD                  0x800000   ([uefi_fd].size)
#   0x40800150  payload FAT volume       0x3E00000  (62 MiB, [payload] size_mib)
#   0x44600150  end of the decompressed stream
#
# Tb375fcRamDiskDxe reads the FAT at 0x40800150 (TB375FC_RAMDISK_BASE) and
# MemoryMapLib.c reserves 0x40800000-0x44601000, so the three sizes below are
# asserted against the inputs and must always change together with those files.
#
# Run from the UniXNU checkout root after "Build kernel" and "Build payload":
#   DEVICE_DIR=$PWD/device MU=$RUNNER_TEMP/Mu-Silicium \
#     bash device/ci/make-bootimg-fd-payload.sh
#
# Replaces out/**/boot/boot.img and boot.json (the Plan A image that
# ci/build-firmware.sh packs before the payload exists).
set -euo pipefail

MU="${MU:-${RUNNER_TEMP:?RUNNER_TEMP is not set}/Mu-Silicium}"
DEVICE="${DEVICE_DIR:-$PWD/device}"

FD_BASE=0x40000000
FD_SIZE=$((0x00800000))
SHIM_SIZE=$((0x150))
PAYLOAD_SIZE=$((62 * 1024 * 1024))
STREAM_SIZE=$((SHIM_SIZE + FD_SIZE + PAYLOAD_SIZE))   # 0x4600150
PARTITION_SIZE=$((64 * 1024 * 1024))                  # boot_a, dd of /dev/block/by-name/boot_a

FD="$MU/Build/tb375fcPkg/DEBUG_CLANGPDB/FV/SILICIUM_UEFI.fd"
PAYLOAD=$(find out -type f -name payload.img -print -quit 2>/dev/null || true)
DTB="${RUNNER_TEMP:?}/tb375fc-board.dtb"
echo "== boot images found:"
find out -type f -path '*/boot/boot.img' -print 2>/dev/null || true
BOOT_IMG=$(find out -type f -path '*/boot/boot.img' -print -quit 2>/dev/null || true)
if [ -z "$BOOT_IMG" ]; then
  BOOT_IMG="out/tb375fc/boot/boot.img"
fi
BOOT_JSON="$(dirname "$BOOT_IMG")/boot.json"

# ci/build-firmware.sh (the pre-build step) already compiles the board tree; do
# it here too so the packer can run on its own.
if [ ! -f "$DTB" ]; then
  dtc -I dts -O dtb -i "$DEVICE/soc/mt6897/dts" -o "$DTB" "$DEVICE/dts/tb375fc.dts"
fi

for file in "$FD" "$DTB"; do
  [ -f "$file" ] || { echo "missing: $file"; exit 1; }
done
[ -n "$PAYLOAD" ] || { echo "payload.img not found under out/; run ./unixnu build payload first"; exit 1; }

# ---- inputs ---------------------------------------------------------------
fd_bytes=$(wc -c < "$FD" | tr -d ' ')
payload_bytes=$(wc -c < "$PAYLOAD" | tr -d ' ')
if [ "$fd_bytes" -ne "$FD_SIZE" ]; then
  echo "FD is $fd_bytes bytes, [uefi_fd].size in Resources/Configs/tb375fc.toml is $FD_SIZE"
  exit 1
fi
if [ "$payload_bytes" -ne "$PAYLOAD_SIZE" ]; then
  echo "payload.img is $payload_bytes bytes, [payload] size_mib in board.toml says $PAYLOAD_SIZE"
  exit 1
fi
echo "== inputs: FD $fd_bytes B, payload $payload_bytes B ($PAYLOAD), dtb $(wc -c < "$DTB" | tr -d ' ') B"

# ---- BootShim -------------------------------------------------------------
SCRATCH=$(mktemp -d "${TMPDIR:-/tmp}/tb375fc-planb.XXXXXX")
trap 'rm -rf "$SCRATCH"' EXIT

if command -v llvm-objcopy >/dev/null 2>&1; then
  LLVM_BIN=""
else
  LLVM_BIN="$(brew --prefix llvm)/bin/"
fi

clang --target=aarch64-none-elf -c \
  -DFD_BASE="$FD_BASE" \
  -DFD_SIZE="$FD_SIZE" \
  -DREQUIRES_KERNEL_HEADER=1 \
  -DARM64_IMAGE_SIZE="$STREAM_SIZE" \
  "$DEVICE/uefi-tb375fc/BootShim/BootShim.S" -o "$SCRATCH/shim.o"
"${LLVM_BIN}llvm-objcopy" -O binary "$SCRATCH/shim.o" "$SCRATCH/shim.bin"

shim_bytes=$(wc -c < "$SCRATCH/shim.bin" | tr -d ' ')
if [ "$shim_bytes" -ne "$SHIM_SIZE" ]; then
  echo "BootShim is $shim_bytes bytes, the layout (and Tb375fcRamDisk.c) assume $SHIM_SIZE"
  exit 1
fi
payload_label=$("${LLVM_BIN}llvm-nm" -n "$SCRATCH/shim.o" | awk '$3 == "_Payload" { print $1; exit }')
if [ -z "$payload_label" ] || [ "$((0x$payload_label))" -ne "$SHIM_SIZE" ]; then
  echo "_Payload sits at 0x${payload_label:-<missing>}, not at the end of the shim ($SHIM_SIZE)"
  exit 1
fi
echo "== BootShim $shim_bytes B, payload base 0x$(printf '%x' $((FD_BASE + SHIM_SIZE + FD_SIZE)))"

# ---- kernel stream --------------------------------------------------------
# The ARM64 header only describes the stream when the packer says so
# (-DARM64_IMAGE_SIZE above); check it here instead of trusting the define.
SHIM_BIN="$SCRATCH/shim.bin" FD_FILE="$FD" PAYLOAD_FILE="$PAYLOAD" DTB_FILE="$DTB" \
 KERNEL_OUT="$SCRATCH/Image.gz-dtb" EXPECT_STREAM="$STREAM_SIZE" EXPECT_BASE="$FD_BASE" \
python3 - <<'PY'
import gzip
import os
import struct
import sys

shim = open(os.environ['SHIM_BIN'], 'rb').read()
fd = open(os.environ['FD_FILE'], 'rb').read()
payload = open(os.environ['PAYLOAD_FILE'], 'rb').read()
dtb = open(os.environ['DTB_FILE'], 'rb').read()

expect = int(os.environ['EXPECT_STREAM'], 0)
base = int(os.environ['EXPECT_BASE'], 0)
if len(shim) + len(fd) + len(payload) != expect:
    sys.exit('stream is %#x bytes, the layout says %#x' % (len(shim) + len(fd) + len(payload), expect))
if shim[56:60] != b'ARM\x64':
    sys.exit('BootShim has no ARM64 image header (REQUIRES_KERNEL_HEADER was 0?)')
text_offset, image_size = struct.unpack_from('<QQ', shim, 8)
if text_offset != base or image_size != expect:
    sys.exit('BootShim header: text_offset %#x image_size %#x, expected %#x/%#x'
             % (text_offset, image_size, base, expect))
if dtb[:4] != b'\xd0\x0d\xfe\xed' or struct.unpack_from('>I', dtb, 4)[0] != len(dtb):
    sys.exit('invalid compiled device tree')

blob = gzip.compress(shim + fd + payload, mtime=0)
with open(os.environ['KERNEL_OUT'], 'wb') as out:
    out.write(blob + dtb)
print('== kernel stream %d -> %d gzip + %d dtb bytes' % (expect, len(blob), len(dtb)))
PY

# ---- boot image -----------------------------------------------------------
mkdir -p "$(dirname "$BOOT_IMG")"
: > "$SCRATCH/empty"
python3 "$MU/Resources/Scripts/mkbootimg.py" \
  --kernel "$SCRATCH/Image.gz-dtb" \
  --ramdisk "$SCRATCH/empty" \
  --header_version 4 \
  --pagesize 4096 \
  --base "$FD_BASE" \
  --kernel_offset 0 \
  --ramdisk_offset 0x26f00000 \
  --tags_offset 0x07c80000 \
  --cmdline "" \
  -o "$BOOT_IMG"

# ---- verify by unpacking --------------------------------------------------
BOOT_IMG="$BOOT_IMG" BOOT_JSON="$BOOT_JSON" KERNEL_FILE="$SCRATCH/Image.gz-dtb" \
 DTB_FILE="$DTB" FD_FILE="$FD" PAYLOAD_FILE="$PAYLOAD" SHIM_BIN="$SCRATCH/shim.bin" \
 STREAM_SIZE="$STREAM_SIZE" PARTITION_SIZE="$PARTITION_SIZE" \
python3 - <<'PY'
import hashlib
import json
import os
import struct
import sys
import zlib

path = os.environ['BOOT_IMG']
data = open(path, 'rb').read()
partition = int(os.environ['PARTITION_SIZE'])
if len(data) > partition:
    sys.exit('boot.img is %d bytes, the boot_a partition is %d' % (len(data), partition))
if data[:8] != b'ANDROID!':
    sys.exit('boot image magic missing')

version = struct.unpack_from('<I', data, 40)[0]
kernel_size, ramdisk_size, _, header_size = struct.unpack_from('<4I', data, 8)
if version != 4:
    sys.exit('header_version is %d, expected 4' % version)
if ramdisk_size != 0:
    sys.exit('ramdisk_size is %d, expected 0' % ramdisk_size)
if header_size != 1584:
    sys.exit('header_size is %d, expected 1584' % header_size)

start = 4096 * max(1, -(-header_size // 4096))
kernel = data[start:start + kernel_size]

unpacker = zlib.decompressobj(16 + zlib.MAX_WBITS)
stream = unpacker.decompress(kernel)
if not unpacker.eof or unpacker.unused_data != open(os.environ['DTB_FILE'], 'rb').read():
    sys.exit('gzip stream and appended device tree do not round-trip')

shim = open(os.environ['SHIM_BIN'], 'rb').read()
fd = open(os.environ['FD_FILE'], 'rb').read()
payload = open(os.environ['PAYLOAD_FILE'], 'rb').read()
if stream != shim + fd + payload:
    sys.exit('the decompressed stream is not shim + FD + payload')
if len(stream) != int(os.environ['STREAM_SIZE']):
    sys.exit('decompressed stream is %#x bytes' % len(stream))


def sha(blob):
    return hashlib.sha256(blob).hexdigest()


report = {
    'layout': {
        'boot_shim': '0x40000000 (%d bytes)' % len(shim),
        'uefi_fd': '0x40000150 (%d bytes)' % len(fd),
        'payload': '0x40800150 (%d bytes)' % len(payload),
        'end': '0x%x' % (0x40800150 + len(payload)),
    },
    'kernel_sha256': sha(kernel),
    'kernel_bytes': len(kernel),
    'stream_bytes': len(stream),
    'ramdisk_bytes': ramdisk_size,
    'header_version': version,
    'kernel_address': '0x0',
    'tags_address': '0x0',
    'image_sha256': sha(data),
    'image_bytes': len(data),
    'fd_sha256': sha(fd),
    'dtb_sha256': sha(open(os.environ['DTB_FILE'], 'rb').read()),
    'payload_sha256': sha(payload),
    'payload_bytes': len(payload),
    'shim_bytes': len(shim),
    'plan': 'B',
    'hardware_tested': False,
}
with open(os.environ['BOOT_JSON'], 'w') as out:
    json.dump(report, out, indent=2)
    out.write('\n')

print('== %s: %d bytes (partition limit %d), sha256 %s'
      % (path, len(data), partition, report['image_sha256']))
print('== payload 0x40800150..0x%x, compressed kernel %d bytes'
      % (0x40800150 + len(payload), len(kernel)))
PY
