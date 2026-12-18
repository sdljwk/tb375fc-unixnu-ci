/** @file
  TB375FC: find the boot-image payload FAT volume in DRAM and publish it.

  Why this driver exists
  ----------------------
  UniXNURamDiskDxe learns the ramdisk range from the device tree the vendor
  bootloader hands over in x0, through a GUID HOB that Mu-Silicium SEC never
  builds on MT6897 (Sec/AArch64/ModuleEntryPoint.S replaces x0 with the stack
  base before the C entry). UniXNU then falls back to its built-in menu, which
  has no payload entry, and BDS ends with "failed to find an operating system".

  What is published
  -----------------
  Plan A: mtkloader unpacks the payload FAT volume from the UEPL container
  into the LK ramdisk window at a fixed address, and points /chosen at it:

      0x40000000  firmware volume, 8 MiB (the loader relocates itself here)
      0x66F00000  payload FAT volume, 62 MiB   <- this driver

  The volume is therefore not searched for: the address is LK's ramdisk
  window, and MemoryMapLib.c reserves 0x66F00000-0x6AEFFFFF ("Boot Ramdisk")
  so neither the UEFI stack nor the DXE heap can overwrite it.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/DevicePath.h>

//
// gEfiEventExitBootServicesGuid (27ABF055-B1B8-4C26-8048-748F37BAA2BD).
// Declared in MdePkg/Include/Guid/EventGroup.h, but the definition lives in a
// library this module does not link against (lld-link: undefined symbol), so
// the value is repeated here.
//
STATIC CONST EFI_GUID  mExitBootServicesGuid = {
  0x27ABF055, 0xB1B8, 0x4C26, { 0x80, 0x48, 0x74, 0x8F, 0x37, 0xBA, 0xA2, 0xBD }
};

#define TB375FC_PLANB_BASE     0x40800150ULL   /* Plan B: FAT volume appended directly behind FD */
#define TB375FC_RAMDISK_BASE   0x66F00000ULL   /* LK ramdisk window: UEPL payload destination */
#define TB375FC_BLOCK_SIZE     512U
#define TB375FC_LABEL          "TB375FC"

//
// Bring-up beacon. This board has no reachable UART while the firmware runs
// (the user's "serial" is the USB gadget that only exists in Linux), and the
// UniXNU menu owns the panel, so a hang after the menu is drawn leaves no
// trace at all. Paint a band the moment ExitBootServices is signalled: that
// is the last instant the firmware still runs, and it tells the two failure
// modes apart - band visible means the hang is past the hand-off (DarwinBoot
// or XNU), band absent means the firmware itself stopped before jumping.
//
// 0xFD37E000 is the "Display Reserved" region in MemoryMapLib.c (ZUXOS 1.5.10.123
// frame 1 = 0xFBED4000 + 0x014AA000, the frame the panel actually scans), 2944 x 1840 x 32 bpp.
//
#define TB375FC_FB_BASE        0xFD37E000ULL
#define TB375FC_FB_WIDTH       2944U
#define TB375FC_BEACON_ROWS    64U
#define TB375FC_BEACON_COLOR   0xFFFF00FFU      /* magenta, BGRA */


STATIC EFI_BLOCK_IO_MEDIA  mMedia;
STATIC UINT8               mRawDevicePath[sizeof (VENDOR_DEVICE_PATH) + sizeof (EFI_DEVICE_PATH_PROTOCOL)];
STATIC UINT64              mVolumeBase;

STATIC
EFI_STATUS
EFIAPI
RamDiskReadBlocks (
  IN EFI_BLOCK_IO_PROTOCOL  *This,
  IN UINT32                 MediaId,
  IN EFI_LBA                Lba,
  IN UINTN                  BufferSize,
  OUT VOID                  *Buffer
  );

STATIC
EFI_STATUS
EFIAPI
RamDiskWriteBlocks (
  IN EFI_BLOCK_IO_PROTOCOL  *This,
  IN UINT32                 MediaId,
  IN EFI_LBA                Lba,
  IN UINTN                  BufferSize,
  IN VOID                   *Buffer
  );

STATIC
EFI_STATUS
EFIAPI
RamDiskFlushBlocks (
  IN EFI_BLOCK_IO_PROTOCOL  *This
  );

STATIC EFI_BLOCK_IO_PROTOCOL  mBlockIo = {
  EFI_BLOCK_IO_PROTOCOL_REVISION,
  &mMedia,
  (EFI_BLOCK_RESET)     RamDiskFlushBlocks,
  RamDiskReadBlocks,
  RamDiskWriteBlocks,
  RamDiskFlushBlocks
};

/**
  Check whether Address starts a FAT boot sector carrying the payload label.

  @param[in]  Address  Candidate sector address.
  @param[out] Size     Volume size in bytes when the sector matches.

  @retval TRUE   The sector is a FAT boot sector labelled TB375FC.
  @retval FALSE  Anything else.
**/
STATIC
BOOLEAN
IsPayloadFat (
  IN  UINTN   Address,
  OUT UINT64  *Size
  )
{
  UINT8   Sector[TB375FC_BLOCK_SIZE];
  UINT16  Signature;
  UINT16  SectorCount16;
  UINT32  SectorCount32;
  UINTN   Index;
  BOOLEAN LabelFound;

  if ((Address == 0) || (Address > 0xFFFFFFFFFFULL)) {
    return FALSE;
  }

  CopyMem (Sector, (VOID *)Address, TB375FC_BLOCK_SIZE);

  Signature = (UINT16)(Sector[510] | (Sector[511] << 8));
  if (Signature != 0xAA55) {
    return FALSE;
  }

  /* FAT16 keeps the label at 0x2B, FAT32 at 0x47. */
  LabelFound = FALSE;
  for (Index = 0; Index < sizeof (TB375FC_LABEL) - 1; Index++) {
    if (Sector[0x2B + Index] != (UINT8)TB375FC_LABEL[Index]) {
      LabelFound = FALSE;
      break;
    }

    LabelFound = TRUE;
  }

  if (!LabelFound) {
    for (Index = 0; Index < sizeof (TB375FC_LABEL) - 1; Index++) {
      if (Sector[0x47 + Index] != (UINT8)TB375FC_LABEL[Index]) {
        LabelFound = FALSE;
        break;
      }

      LabelFound = TRUE;
    }
  }

  if (!LabelFound) {
    return FALSE;
  }

  SectorCount16 = (UINT16)(Sector[19] | (Sector[20] << 8));
  SectorCount32 = (UINT32)Sector[32] | ((UINT32)Sector[33] << 8) |
                  ((UINT32)Sector[34] << 16) | ((UINT32)Sector[35] << 24);
  *Size = SectorCount16 != 0
            ? (UINT64)SectorCount16 * TB375FC_BLOCK_SIZE
            : (UINT64)SectorCount32 * TB375FC_BLOCK_SIZE;
  return (*Size >= TB375FC_BLOCK_SIZE) && (*Size <= 0x40000000ULL);
}

/**
  Publish Address as a read-only block device.

  @param[in] Base  Volume start.
  @param[in] Size  Volume length in bytes.

  @retval EFI_SUCCESS  The protocols were installed.
**/
STATIC
EFI_STATUS
Publish (
  IN UINT64  Base,
  IN UINT64  Size
  )
{
  EFI_STATUS                Status;
  EFI_HANDLE                Handle;
  VENDOR_DEVICE_PATH        *Vendor;
  EFI_DEVICE_PATH_PROTOCOL  *End;

  mVolumeBase             = Base;
  mMedia.MediaId          = 1;
  mMedia.RemovableMedia   = FALSE;
  mMedia.MediaPresent     = TRUE;
  mMedia.LogicalPartition = FALSE;
  mMedia.ReadOnly         = TRUE;
  mMedia.WriteCaching     = FALSE;
  mMedia.BlockSize        = TB375FC_BLOCK_SIZE;
  mMedia.IoAlign          = 1;
  mMedia.LastBlock        = Size / TB375FC_BLOCK_SIZE - 1;

  Vendor = (VENDOR_DEVICE_PATH *)mRawDevicePath;
  Vendor->Header.Type      = HARDWARE_DEVICE_PATH;
  Vendor->Header.SubType   = HW_VENDOR_DP;
  Vendor->Header.Length[0] = (UINT8)sizeof (VENDOR_DEVICE_PATH);
  Vendor->Header.Length[1] = 0;
  CopyGuid (&Vendor->Guid, &gEfiCallerIdGuid);

  End = (EFI_DEVICE_PATH_PROTOCOL *)(mRawDevicePath + sizeof (VENDOR_DEVICE_PATH));
  End->Type      = END_DEVICE_PATH_TYPE;
  End->SubType   = END_ENTIRE_DEVICE_PATH_SUBTYPE;
  End->Length[0] = (UINT8)sizeof (EFI_DEVICE_PATH_PROTOCOL);
  End->Length[1] = 0;

  Handle = NULL;
  Status = gBS->InstallMultipleProtocolInterfaces (
                  &Handle,
                  &gEfiDevicePathProtocolGuid,
                  (EFI_DEVICE_PATH_PROTOCOL *)mRawDevicePath,
                  &gEfiBlockIoProtocolGuid,
                  &mBlockIo,
                  NULL
                  );

  DEBUG ((
    DEBUG_ERROR,
    "TB375FC: payload volume 0x%lx (%lu bytes) -> block device (%r)\n",
    Base,
    Size,
    Status
    ));

  return Status;
}

/**
  Read blocks from the located payload volume.
**/
STATIC
EFI_STATUS
EFIAPI
RamDiskReadBlocks (
  IN EFI_BLOCK_IO_PROTOCOL  *This,
  IN UINT32                 MediaId,
  IN EFI_LBA                Lba,
  IN UINTN                  BufferSize,
  OUT VOID                  *Buffer
  )
{
  if (Buffer == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  if (MediaId != mMedia.MediaId) {
    return EFI_MEDIA_CHANGED;
  }

  if ((BufferSize % TB375FC_BLOCK_SIZE) != 0) {
    return EFI_BAD_BUFFER_SIZE;
  }

  if ((Lba > mMedia.LastBlock) || ((BufferSize / TB375FC_BLOCK_SIZE) > (mMedia.LastBlock + 1 - Lba))) {
    return EFI_INVALID_PARAMETER;
  }

  CopyMem (Buffer, (VOID *)(UINTN)(mVolumeBase + Lba * TB375FC_BLOCK_SIZE), BufferSize);
  return EFI_SUCCESS;
}

/**
  Write blocks: the payload volume is read-only.
**/
STATIC
EFI_STATUS
EFIAPI
RamDiskWriteBlocks (
  IN EFI_BLOCK_IO_PROTOCOL  *This,
  IN UINT32                 MediaId,
  IN EFI_LBA                Lba,
  IN UINTN                  BufferSize,
  IN VOID                   *Buffer
  )
{
  return EFI_WRITE_PROTECTED;
}

/**
  Flush the block device: nothing to do for RAM.
**/
STATIC
EFI_STATUS
EFIAPI
RamDiskFlushBlocks (
  IN EFI_BLOCK_IO_PROTOCOL  *This
  )
{
  return EFI_SUCCESS;
}

/**
  Paint the bring-up band on the scanned framebuffer when ExitBootServices is
  signalled.

  The callback runs before the boot services are torn down, so gBS->Stall is
  legal here. The band is the only evidence this board can produce after the
  menu has taken the panel.
**/
STATIC
VOID
EFIAPI
Tb375fcExitBootBeacon (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  volatile UINT32  *Pixel;
  UINTN            Count;
  UINTN            Index;

  Pixel = (volatile UINT32 *)(UINTN)TB375FC_FB_BASE;
  Count = (UINTN)TB375FC_FB_WIDTH * TB375FC_BEACON_ROWS;
  for (Index = 0; Index < Count; Index++) {
    Pixel[Index] = TB375FC_BEACON_COLOR;
  }

  gBS->Stall (300000);
}

/**
  Locate the payload FAT volume and publish it.

  @param[in] ImageHandle  Standard entry parameter.
  @param[in] SystemTable  Standard entry parameter.

  @retval EFI_SUCCESS    A volume was published.
  @retval EFI_NOT_FOUND  No FAT volume labelled TB375FC is in DRAM.
**/
EFI_STATUS
EFIAPI
Tb375fcRamDiskEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS  Status;
  EFI_EVENT   Beacon;
  UINT64      Size;

  /*
    The payload only ever appears in the window the board config and the vendor
    boot image name. Scanning mapped RAM for it was tried on 2026-12-07 and the
    sweep takes a translation fault at 0x487C7FFC even after filtering the UEFI
    memory map, so it is gone: if the volume is not here, the bootloader did not
    load the boot ramdisk and the image header has to change instead.
  */

  //
  // Register the bring-up beacon first: it must survive whatever the payload
  // does later, and it works even when the volume is missing.
  //
  Status = gBS->CreateEventEx (
                  EVT_NOTIFY_SIGNAL,
                  TPL_NOTIFY,
                  Tb375fcExitBootBeacon,
                  NULL,
                  &mExitBootServicesGuid,
                  &Beacon
                  );
  DEBUG ((DEBUG_ERROR, "TB375FC: exit-boot beacon -> %r\n", Status));

  if (IsPayloadFat ((UINTN)TB375FC_PLANB_BASE, &Size)) {
    DEBUG ((DEBUG_ERROR, "TB375FC: Plan B payload FAT volume at 0x%lx (%lu bytes)\n", TB375FC_PLANB_BASE, Size));
    return Publish (TB375FC_PLANB_BASE, Size);
  }

  if (IsPayloadFat ((UINTN)TB375FC_RAMDISK_BASE, &Size)) {
    DEBUG ((DEBUG_ERROR, "TB375FC: UEPL payload FAT volume at 0x%lx (%lu bytes)\n", TB375FC_RAMDISK_BASE, Size));
    return Publish (TB375FC_RAMDISK_BASE, Size);
  }

  DEBUG ((DEBUG_ERROR, "TB375FC: no payload FAT volume at 0x%lx or 0x%lx\n", TB375FC_PLANB_BASE, TB375FC_RAMDISK_BASE));
  return EFI_NOT_FOUND;
}
