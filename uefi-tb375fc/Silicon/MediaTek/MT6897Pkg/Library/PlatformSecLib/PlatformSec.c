/**
  Copyright (c) 2011-2012, ARM Limited. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Library/IoLib.h>
#include <Library/MemoryMapHelperLib.h>
#include <Library/PlatformSecLib.h>

#include "PlatformRegisters.h"

VOID
DisableWatchDogTimer ()
{
  EFI_STATUS                   Status;
  EFI_MEMORY_REGION_DESCRIPTOR WDogRegion;

  // Locate "WatchDog Timer" Memory Region
  Status = LocateMemoryRegionByName ("WatchDog Timer", &WDogRegion);
  if (EFI_ERROR (Status)) {
    return;
  }

  // Disable WatchDog Timer
  MmioWrite32 (WDogRegion.Address, WDT_MODE_KEY);
}

VOID
PlatformInitialize ()
{
  EFI_MEMORY_REGION_DESCRIPTOR FbRegion;

  // Disable WatchDog Timer
  DisableWatchDogTimer ();

  // Bring-up visual heartbeat: paint a 16-row cyan bar at top of Frame 1
  // so SEC entry is immediately visible even if DXE stops later.
  if (!EFI_ERROR (LocateMemoryRegionByName ("Display Reserved", &FbRegion))) {
    volatile UINT32 *Px = (volatile UINT32 *)(UINTN)FbRegion.Address;
    for (UINTN i = 0; i < 2944U * 16U; i++) {
      Px[i] = 0xFF00FFFFU;
    }
  }
}
