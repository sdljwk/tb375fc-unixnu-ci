/**
  Lenovo TB375FC (MediaTek MT6897 / Dimensity 8300) static memory map.

  Nothing in this file is inherited from another board: every address below
  comes from this unit. Sources, referred to as E1..E4:

    E1  hw-tmp/iomem.txt                live /proc/iomem (root adb, Android 16)
    E2  hw-tmp/decoded/live-fdt.dts     live device tree (dtc of /sys/firmware/fdt)
    E3  inputs/manifest.json            stock vendor_boot.img header parse
    E4  inputs/manifest.json +
        boot-and-dtbo-report.json       stock boot.img header parse

  DRAM is 8 GiB from 0x40000000 (E1: "40000000-4807ffff : System RAM" is the
  first interval, the map runs to 0x23fffffff).

  LK hands the image over at the kernel_addr of the stock vendor_boot header
  (E3: kernel_addr 0x40000000, ramdisk_addr 0x66f00000, tags_addr 0x47c80000,
  page_size 4096, cmdline "bootopt=64S3,32N2,64N2"), cross-checked against the
  live tree (E2 /chosen: linux,initrd-start 0x66f00000,
  linux,initrd-end 0x68b246ed). LK decompresses the gzip kernel field to
  0x40000000 and branches there, so the firmware volume starts at that address:

    0x40000000  FD_BASE, from Resources/Configs/tb375fc.toml [uefi_fd].base
    0x40000150  FD_SIZE 8 MiB, so the firmware volume ends at 0x40800000
    0x40800150  payload FAT volume (Plan B), 62 MiB, reserved
    0x44601000  UEFI stack, 0x40000 (PcdCPUCoresStackBase)
    0x44641000  DXE heap, up to the LK DTB reservation at 0x47c80000

  E1 proves the window is free: inside "40000000-4807ffff : System RAM" the
  only reserved runs start at 0x47c80000.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryMapLib.h>

//
// The FD window must start at the LK kernel_addr of the stock vendor_boot
// header (E3). Its length comes from PcdFdSize, and the UEFI stack begins where
// it ends, so nothing below is pinned to a particular FD size.
//
#define TB375FC_FD_BASE            0x40000000ULL
#define TB375FC_FD_AREA_END        0x47C00000ULL
#define TB375FC_STACK_SIZE         0x00040000ULL
//
// Plan B: the payload FAT volume rides behind the firmware volume inside the
// boot image kernel stream (ci/make-bootimg-fd-payload.sh), so LK puts it at
// FD_BASE + sizeof(BootShim) + FD_SIZE = 0x40000000 + 0x150 + 0x00800000.
// 62 MiB from there ends at 0x44600150; the UEFI stack moves above it
// (PcdCPUCoresStackBase in tb375fc.dsc) so neither the stack nor the heap can
// overwrite the volume before UniXNU reads unixnu.toml.
//
#define TB375FC_PAYLOAD_BASE       0x40800150ULL
#define TB375FC_PAYLOAD_RESERVED   0x40800000ULL
#define TB375FC_PAYLOAD_SIZE       0x03E00000ULL
#define TB375FC_PAYLOAD_END        0x44601000ULL

STATIC
EFI_MEMORY_REGION_DESCRIPTOR
gMemoryDescriptor[] = {
  // Name, Address, Length, HobOption, ResourceType, ResourceAttribute, MemoryType, ArmAttribute

  //
  // --- DDR, exactly as Linux reports it in hw-tmp/iomem.txt ---------------
  //
  // The first three addresses are rewritten at run time from
  // PcdFdBaseAddress / PcdFdSize, so only they carry a placeholder.
  // Each Conv entry mirrors one "System RAM" interval of /proc/iomem; each
  // Reserv entry mirrors an interval Linux lists as "reserved" or the live
  // tree declares under /reserved-memory. The MMU map therefore reproduces
  // the map Android runs with.
  //

  // 0x40000000-0x4807ffff (System RAM)
  // The three UEFI entries below are rewritten from PcdFdBaseAddress /
  // PcdFdSize at run time; the numbers here are only placeholders that the
  // sort step needs. Their real extent is FD_BASE .. 0x47c00000, whatever the
  // configured FD size is.
  {"UEFI FD",            0x40000000, 0x00800000, AddMem, SYS_MEM, SYS_MEM_CAP, BsCode, WRITE_BACK},    // FD_BASE / FD_SIZE
  {"Payload",            0x40800000, 0x03E01000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_BACK},    // payload FAT volume, 0x40800150..0x44600150
  {"UEFI Stack",         0x44601000, 0x00040000, AddMem, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK},    // PcdCPUCoresStackBase
  {"DXE Heap",           0x44641000, 0x035BF000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv,   WRITE_BACK},    // stack end .. 0x47c00000
  {"DDR Kernel Tail",    0x47C00000, 0x00080000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv,   WRITE_BACK_XN}, // 0x47c00000-0x47c7ffff
  // LK DTB + tags. E3: dtb_addr 0x47c80000, dt payload 411812 bytes.
  // E1: "47c80000-47d15fff : reserved". The entry spans the whole 4 MiB LK
  // DTB mblock so the DXE heap cannot reach it.
  {"LK DTB",             0x47C80000, 0x00400000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_BACK},    // 0x47c80000-0x4807ffff
  // 0x48080000-0x4817ffff (reserved, E1)
  {"AEE Debug KInfo",    0x48080000, 0x00010000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_BACK},    // E2 /reserved-memory/mblock-1
  {"PStore",             0x48090000, 0x000E0000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_THROUGH_XN}, // E2 /reserved-memory/mblock-2
  {"MiniRdDump",         0x48170000, 0x00010000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_BACK},    // E2 /reserved-memory/mblock-3

  // 0x48180000-0x23fffffff: generated strictly from live HA2KJFEB ZUXOS 1.5.10.123 FDT + /proc/iomem.
  // Every mblock-* /reserved-memory node is Reserv; every free DRAM run is Conv; zero gaps across all 8 GiB.
  {"DDR Free 0",         0x48180000, 0x00281000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv,   WRITE_BACK_XN}, // 0x48180000-0x48400fff
  {"Crypto HW",          0x48401000, 0x00001000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_BACK},    // mblock-6-crypto_hw
  {"DDR Free 1",         0x48402000, 0x003FE000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv,   WRITE_BACK_XN}, // 0x48402000-0x487fffff
  {"BL31",               0x48800000, 0x00200000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_BACK},    // mblock-4-BL31-reserved
  {"DDR Free 2",         0x48A00000, 0x1E500000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv,   WRITE_BACK_XN}, // 0x48a00000-0x66efffff
  // LK boot ramdisk / mtkloader UEPL LZMA payload window: 128 MiB at 0x66f00000..0x6eefffff.
  {"Boot Ramdisk",       0x66F00000, 0x08000000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_BACK},    // 0x66f00000-0x6eefffff
  {"DDR Free 3",         0x6EF00000, 0x010FE000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv,   WRITE_BACK_XN}, // 0x6ef00000-0x6fffdfff
  {"Security Dice",      0x6FFFE000, 0x00001000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_BACK},    // mblock-12-security_dice_common
  {"DDR Free 4",         0x6FFFF000, 0x00001000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv,   WRITE_BACK_XN}, // 0x6ffff000-0x6fffffff
  {"TEE Reserved",       0x70000000, 0x05000000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_BACK},    // mblock-25-tee-reserved
  {"DDR Free 5",         0x75000000, 0x05000000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv,   WRITE_BACK_XN}, // 0x75000000-0x79ffffff
  {"ADSP Reserved",      0x7A000000, 0x01230000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_BACK},    // mblock-36-adsp_image_reserved
  {"DDR Free 6",         0x7B230000, 0x009D0000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv,   WRITE_BACK_XN}, // 0x7b230000-0x7bbfffff
  {"GPU SMMU TEE",       0x7BC00000, 0x03D00000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_BACK},    // mblock-44/20/5/37/13/24 (GPUEB+SMMU+aee_lk+GPU+tee-secmem)
  {"DDR Free 7",         0x7F900000, 0x00100000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv,   WRITE_BACK_XN}, // 0x7f900000-0x7f9fffff
  {"MCUPM Reserved",     0x7FA00000, 0x00400000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_BACK},    // mblock-23/22 MCUPM
  {"DDR Free 8",         0x7FE00000, 0x000FF000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv,   WRITE_BACK_XN}, // 0x7fe00000-0x7fefefff
  {"CSFFW EMI CCU",      0x7FEFF000, 0x00201000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_BACK},    // mblock-43/9/32
  {"DDR Free 9",         0x80100000, 0x0CB00000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv,   WRITE_BACK_XN}, // 0x80100000-0x8cbfffff
  {"CONNSYS WiFi SCP",   0x8CC00000, 0x02120000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_BACK},    // mblock-38/39/40
  {"DDR Free 10",        0x8ED20000, 0x00030000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv,   WRITE_BACK_XN}, // 0x8ed20000-0x8ed4ffff
  {"APU SCP Share",      0x8ED50000, 0x00B48000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_BACK},    // mblock-34/31
  {"DDR Free 11",        0x8F898000, 0x00068000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv,   WRITE_BACK_XN}, // 0x8f898000-0x8f8fffff
  {"APU Secure",         0x8F900000, 0x00700000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_BACK},    // mblock-35/33
  {"DDR Free 12",        0x90000000, 0x0F06F000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv,   WRITE_BACK_XN}, // 0x90000000-0x9f06efff
  {"SSPM MET Res",       0x9F06F000, 0x00F90000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_BACK},    // mblock-46/41/21
  {"DDR Free 13",        0x9FFFF000, 0x1EB01000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv,   WRITE_BACK_XN}, // 0x9ffff000-0xbeafffff
  {"VCP SCP ATF",        0xBEB00000, 0x01500000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_BACK},    // mblock-29/30/11
  {"UEPL Ramdisk 192M",  0xC0000000, 0x0C000000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_BACK_XN}, // 0xc0000000-0xcbffffff (192 MiB macOS 27.3 FAT32 UEPL)
  {"DDR Free 14",        0xCC000000, 0x2C000000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv,   WRITE_BACK_XN}, // 0xcc000000-0xf7ffffff
  {"ADSP Shared",        0xF8000000, 0x00530000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_BACK},    // mblock-42-adsp_shared_reserved
  {"DDR Free 15",        0xF8530000, 0x032D0000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv,   WRITE_BACK_XN}, // 0xf8530000-0xfb7fffff
  {"DFD SoC Dump",       0xFB800000, 0x00300000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_BACK},    // mblock-28-platform-debug_dfdsoc_dump
  {"DDR Free 16",        0xFBB00000, 0x00100000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv,   WRITE_BACK_XN}, // 0xfbb00000-0xfbbfffff
  {"DFD MCU Dump",       0xFBC00000, 0x00280000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_BACK},    // mblock-7-platform-debug_dfdmcu_dump
  {"DDR Free 17",        0xFBE80000, 0x00014000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv,   WRITE_BACK_XN}, // 0xfbe80000-0xfbe93fff
  {"SLBC Shared",        0xFBE94000, 0x00040000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_BACK},    // mblock-45-platform-debug_slbc_shared

  // Framebuffer (ZUXOS 1.5.10.123 live FDT mblock-14-framebuffer: 0xFBED4000 + 0x0412B000 = 0xFFFFF000).
  // Verified on unit (v5 green bar landed at row 1608 = 0xFD37E000 - 0xFC16F000): active scanout row 0 is 0xFC16F000!
  {"Display Pre",        0xFBED4000, 0x0029B000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_THROUGH_XN}, // 0xfbed4000-0xfc16efff
  {"Display Reserved",   0xFC16F000, 0x03E90000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_THROUGH_XN}, // 0xfc16f000-0xffffefff

  // High DRAM bank above 4 GiB:
  // /proc/iomem reports 0x12ffb0000-0x12fffffff reserved, so mark it Reserv.
  // That leaves 0x100000000-0x12ffaffff (767 MiB < 1 GiB) and 0x130000000-0x23bbfffff (4.18 GiB clean),
  // so DarwinBoot places the 1 GiB XNU window cleanly at 0x130004000, matching dts/tb375fc.dts memory@130000000.
  {"DDR Top Page",       0xFFFFF000, 0x00001000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv,   WRITE_BACK_XN},
  {"DDR Bank 1a",       0x100000000,0x02FFB0000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv,   WRITE_BACK_XN}, // 0x100000000-0x12ffaffff
  {"DDR Bank 1 Res",    0x12FFB0000,0x000050000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_BACK},    // 0x12ffb0000-0x12fffffff
  {"DDR Bank 1b",       0x130000000,0x10BC00000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv,   WRITE_BACK_XN}, // 0x130000000-0x23bbfffff
  {"Secure Top",        0x23BC00000,0x04400000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_BACK},    // 0x23bc00000-0x23fffffff

  //
  // --- Register windows ---------------------------------------------------
  //
  // Addresses and sizes are the reg properties of the corresponding /soc
  // nodes in E2; the trailing comment names the node.
  //
  {"GIC Distributor",    0x0C400000, 0x00040000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE}, // /interrupt-controller reg[0]
  {"GIC Redistributor",  0x0C440000, 0x00200000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE}, // /interrupt-controller reg[1]
  {"Top Ck Gen",         0x10000000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE}, // /soc/topckgen@10000000
  {"Infra Cfg AO",       0x10001000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE}, // /soc/infracfg-ao@10001000
  {"Pinctrl",            0x10005000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE}, // /soc/pinctrl@10005000
  {"EMI",                0x10219000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE}, // /soc/emi@10219000
  {"UART0",              0x11001000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE}, // /soc/serial@11001000
  {"UART1",              0x11002000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE}, // /soc/serial@11002000
  {"UFS Host",           0x112B0000, 0x00003000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE}, // /soc/ufshci@112b0000
  {"UFS AO Cfg",         0x112B8000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE}, // /soc/ufshci@112b0000 reg[1]
  {"UFS PDN Cfg",        0x112BB000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE}, // /soc/ufshci@112b0000 reg[2]
  {"Display MMSYS",      0x14000000, 0x00020000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE}, // /soc/dispsys-config@14000000
  {"SPMI Master",        0x1CC04000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE}, // /soc/spmi@1cc04000 (pmif)
  // The hardware block is 0x100 bytes, but ArmConfigureMmu/updateRegionMapping
  // rejects any region whose start OR length is not 4 KiB aligned
  // ("regionStart:0x1c00a000 or RegionLength:0x100 are not page aligned",
  // "failed to configure MMU! status = invalid parameter", observed on the
  // first runnable firmware). The mapping is rounded up to one 4 KiB page;
  // 0x1C00A000-0x1C00AFFF does not collide with the Keypad at 0x1C00E000.
  {"WatchDog Timer",     0x1C00A000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE}, // /soc/watchdog@1c00a000 (reg 0x100, page-rounded)
  {"Keypad",             0x1C00E000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE}  // /soc/kp@1c00e000
};
VOID
GetMemoryMap (
  OUT EFI_MEMORY_REGION_DESCRIPTOR **MemoryDescriptor,
  OUT UINT8                         *MemoryDescriptorCount)
{
  EFI_PHYSICAL_ADDRESS FdBase    = FixedPcdGet64 (PcdFdBaseAddress);
  UINT64               FdEnd     = FdBase + FixedPcdGet32 (PcdFdSize);
  UINT64               StackBase = FixedPcdGet64 (PcdCPUCoresStackBase);
  UINT64               HeapBase  = StackBase + TB375FC_STACK_SIZE;

  //
  // The FD window comes from Resources/Configs/tb375fc.toml ([uefi_fd]); it
  // must stay inside the LK kernel window at the kernel_addr of the stock
  // vendor_boot header, below the LK DTB reservation at 0x47c80000.
  //
  ASSERT (FdBase == TB375FC_FD_BASE);
  ASSERT (FdEnd > FdBase);
  //
  // Plan B: the stack no longer sits on the FD end, it sits above the payload
  // volume that the boot image carries behind the FD.
  //
  ASSERT (FdEnd <= TB375FC_PAYLOAD_RESERVED);
  ASSERT (StackBase == TB375FC_PAYLOAD_END);
  ASSERT (HeapBase < TB375FC_FD_AREA_END);

  for (UINTN Index = 0; Index < ARRAY_SIZE (gMemoryDescriptor); Index++) {
    EFI_MEMORY_REGION_DESCRIPTOR *Region = &gMemoryDescriptor[Index];

    if (AsciiStrCmp (Region->Name, "UEFI FD") == 0) {
      Region->Address = FdBase;
      Region->Length  = FixedPcdGet32 (PcdFdSize);
    } else if (AsciiStrCmp (Region->Name, "UEFI Stack") == 0) {
      Region->Address = StackBase;
    } else if (AsciiStrCmp (Region->Name, "DXE Heap") == 0) {
      Region->Address = HeapBase;
      Region->Length  = TB375FC_FD_AREA_END - HeapBase;
    }
  }

  // Pass Data
  *MemoryDescriptor      = gMemoryDescriptor;
  *MemoryDescriptorCount = ARRAY_SIZE (gMemoryDescriptor);
}