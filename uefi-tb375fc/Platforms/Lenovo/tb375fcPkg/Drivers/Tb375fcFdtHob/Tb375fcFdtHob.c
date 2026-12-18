/** @file
  TB375FC: rebuild the Mu-Silicium "entry argument" HOB that carries LK's DTB.

  Why this driver exists
  ----------------------
  UniXNURamDiskDxe publishes the boot-image ramdisk as a block device by
  reading /chosen/linux,initrd-start and /chosen/linux,initrd-end from the
  device tree the vendor bootloader hands over in x0, which it retrieves from
  a GUID HOB (DAEE82E6-8090-4E72-BFB9-78C13CD4E359).

  On MT6897 the Silicium SEC entry (Sec/AArch64/ModuleEntryPoint.S) uses x0
  for its EL probe and then calls the C entry with x0 = x3, so the DTB
  pointer never reaches SEC and that HOB is never built. Measured on the unit
  on 2026-12-06: the panel prints
      UNIXNURAMDISK: no entry argument HOB
  and UniXNU falls back to its built-in configuration, which has no payload
  entry ("exit" -> BDS -> "failed to find an operating system").

  This driver runs before UniXNURamDiskDxe (it is listed earlier in DXE.inc)
  and finds the DTB the vendor LK leaves in its tags window: the TB375FC boot
  image header uses tags_addr 0x47c80000 and the live device tree is 613 KiB,
  so the FDT lives in 0x47c00000..0x48000000. It validates the FDT header and
  builds the same GUID HOB, after which the stock UniXNURamDiskDxe works
  unchanged.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/HobLib.h>
#include <Library/IoLib.h>

STATIC CONST EFI_GUID  mEntryArgHobGuid = {
  0xDAEE82E6, 0x8090, 0x4E72, { 0xBF, 0xB9, 0x78, 0xC1, 0x3C, 0xD4, 0xE3, 0x59 }
};

#define FDT_MAGIC        0xD00DFEEDU
#define FDT_SCAN_START   0x47C00000U
#define FDT_SCAN_END     0x48000000U
#define FDT_SCAN_STEP    8U
#define FDT_MAX_SIZE     0x00400000U

/**
  Check that Address looks like a flattened device tree of plausible size.

  @param[in] Address  Candidate address, 8-byte aligned.
  @param[out] Size    TotalSize taken from the header when it validates.

  @retval TRUE   Address carries a usable FDT header.
  @retval FALSE  Anything else.
**/
STATIC
BOOLEAN
IsFdt (
  IN  UINTN   Address,
  OUT UINT32  *Size
  )
{
  UINT32  Magic;
  UINT32  TotalSize;
  UINT32  OffStruct;
  UINT32  OffStrings;
  UINT32  Version;

  Magic = MmioRead32 (Address);
  if (Magic != FDT_MAGIC) {
    return FALSE;
  }

  TotalSize = SwapBytes32 (MmioRead32 (Address + 4));
  if ((TotalSize < 0x100) || (TotalSize > FDT_MAX_SIZE) || ((TotalSize & 3) != 0)) {
    return FALSE;
  }

  Version    = SwapBytes32 (MmioRead32 (Address + 20));
  OffStruct  = SwapBytes32 (MmioRead32 (Address + 8));
  OffStrings = SwapBytes32 (MmioRead32 (Address + 12));
  if ((Version < 16) || (OffStruct >= TotalSize) || (OffStrings >= TotalSize)) {
    return FALSE;
  }

  *Size = TotalSize;
  return TRUE;
}

/**
  Find the bootloader DTB in the LK tags window and publish the entry-argument
  HOB that UniXNURamDiskDxe expects.

  @retval EFI_SUCCESS   The HOB was built (or already existed).
  @retval EFI_NOT_FOUND No FDT in the window.
**/
EFI_STATUS
EFIAPI
Tb375fcFdtHobEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  UINTN   Address;
  UINT32  Size;
  VOID    *Hob;

  if (GetFirstGuidHob (&mEntryArgHobGuid) != NULL) {
    return EFI_SUCCESS;
  }

  for (Address = FDT_SCAN_START; Address < FDT_SCAN_END; Address += FDT_SCAN_STEP) {
    if (!IsFdt (Address, &Size)) {
      continue;
    }

    Hob = BuildGuidHob (&mEntryArgHobGuid, sizeof (UINT64));
    if (Hob == NULL) {
      DEBUG ((DEBUG_ERROR, "TB375FC: out of space for the entry argument HOB\n"));
      return EFI_OUT_OF_RESOURCES;
    }

    *(UINT64 *)Hob = (UINT64)Address;
    DEBUG ((
      DEBUG_ERROR,
      "TB375FC: bootloader DTB at 0x%lx (%u bytes), entry argument HOB built\n",
      (UINT64)Address,
      Size
      ));
    return EFI_SUCCESS;
  }

  DEBUG ((DEBUG_ERROR, "TB375FC: no bootloader DTB in 0x%x..0x%x\n", FDT_SCAN_START, FDT_SCAN_END));
  return EFI_NOT_FOUND;
}
