/** @file
  TB375FC: clear the per-pixel alpha bit and the LK overlay layer that LK leaves
  enabled on OVL0/OVL1. Without this the UniXNU menu draws into a layer the panel
  does not show (the screen stays at the Lenovo logo / black).

  Register facts (measured on hardware, see the HakiOS handoff logs):
    OVL0 base 0x14402000, OVL1 base 0x14602000
    L0_CON   +0x030: bit 8 = per-pixel alpha (LK leaves 0x21ff)
    SRC_CON  +0x02c: bit 1 = LK's "Orange State" overlay layer (LK leaves 0x3)
**/
#include <Uefi.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiDriverEntryPoint.h>
#include <Library/IoLib.h>
#include <Library/DebugLib.h>

#define TB_OVL0_BASE   0x14402000ULL
#define TB_OVL1_BASE   0x14602000ULL
#define TB_OVL_L0_CON  0x030
#define TB_OVL_SRC_CON 0x02c

STATIC
VOID
TbFixOvl (
  IN UINT64 Base
  )
{
  UINT32 Con;
  UINT32 Src;

  Con = MmioRead32 ((UINTN)(Base + TB_OVL_L0_CON));
  if ((Con & (1u << 8)) != 0) {
    MmioWrite32 ((UINTN)(Base + TB_OVL_L0_CON), Con & ~(1u << 8));
    DEBUG ((DEBUG_INFO, "Tb375fcDisplayFix: L0_CON %08x -> %08x\n", Con, MmioRead32 ((UINTN)(Base + TB_OVL_L0_CON))));
  }
  Src = MmioRead32 ((UINTN)(Base + TB_OVL_SRC_CON));
  if ((Src & (1u << 1)) != 0) {
    MmioWrite32 ((UINTN)(Base + TB_OVL_SRC_CON), Src & ~(1u << 1));
    DEBUG ((DEBUG_INFO, "Tb375fcDisplayFix: SRC_CON %08x -> %08x\n", Src, MmioRead32 ((UINTN)(Base + TB_OVL_SRC_CON))));
  }
}

EFI_STATUS
EFIAPI
Tb375fcDisplayFixEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  TbFixOvl (TB_OVL0_BASE);
  TbFixOvl (TB_OVL1_BASE);
  return EFI_SUCCESS;
}