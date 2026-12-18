/** @file
  MediaTek MT6897 UART0 (0x11001000) as an EDK II SerialPortLib.

  The vendor bootloader programs UART0 (mt6577-uart, 8250-compatible, 32-bit
  register stride) before it hands over, and nothing in EDK II knows the UART
  clock rate of this SoC yet. This library is therefore passive: it never
  writes LCR/DLL/DLM/HIGHSPEED and only polls LSR before touching THR. An
  unconfigured port prints nothing, which is strictly better than
  reprogramming a divisor from a guessed clock and corrupting a line that the
  bootloader may already have set up at 921600 8N1.

  Evidence on the TB375FC (2026-12-06): four mt6577-uart ports at
  0x11001000/0x11002000/0x11003000/0x11004000 (ttyS0..ttyS3, IRQ 443..446),
  and the user's Linux boot image runs console=ttyS0,921600n8 on UART0.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/IoLib.h>
#include <Library/SerialPortLib.h>

#define MTK_UART0_BASE      0x11001000U
#define MTK_UART_STRIDE     4U
#define MTK_UART_REG(Off)   (MTK_UART0_BASE + (Off) * MTK_UART_STRIDE)

#define MTK_UART_THR        0x00U   /* RBR read / THR write / DLL */
#define MTK_UART_LSR        0x14U
#define MTK_UART_LSR_DR     0x01U
#define MTK_UART_LSR_THRE   0x20U

/* Bound the wait for THRE so a dead port cannot hang the boot. */
#define MTK_UART_SPIN       2000000U

RETURN_STATUS
EFIAPI
SerialPortInitialize (
  VOID
  )
{
  return RETURN_SUCCESS;
}

UINTN
EFIAPI
SerialPortWrite (
  IN UINT8  *Buffer,
  IN UINTN  NumberOfBytes
  )
{
  UINTN  Index;
  UINTN  Guard;

  for (Index = 0; Index < NumberOfBytes; Index++) {
    Guard = 0;
    while ((MmioRead32 (MTK_UART_REG (MTK_UART_LSR)) & MTK_UART_LSR_THRE) == 0) {
      if (++Guard > MTK_UART_SPIN) {
        return Index;
      }
    }

    MmioWrite32 (MTK_UART_REG (MTK_UART_THR), Buffer[Index]);
  }

  return NumberOfBytes;
}

UINTN
EFIAPI
SerialPortRead (
  OUT UINT8  *Buffer,
  IN  UINTN  NumberOfBytes
  )
{
  UINTN  Count;

  Count = 0;
  while ((Count < NumberOfBytes) &&
         ((MmioRead32 (MTK_UART_REG (MTK_UART_LSR)) & MTK_UART_LSR_DR) != 0))
  {
    Buffer[Count++] = (UINT8)MmioRead32 (MTK_UART_REG (MTK_UART_THR));
  }

  return Count;
}

BOOLEAN
EFIAPI
SerialPortPoll (
  VOID
  )
{
  return (MmioRead32 (MTK_UART_REG (MTK_UART_LSR)) & MTK_UART_LSR_DR) != 0;
}

RETURN_STATUS
EFIAPI
SerialPortSetControl (
  IN UINT32  Control
  )
{
  return RETURN_UNSUPPORTED;
}

RETURN_STATUS
EFIAPI
SerialPortGetControl (
  OUT UINT32  *Control
  )
{
  if (Control == NULL) {
    return RETURN_INVALID_PARAMETER;
  }

  *Control = 0;
  return RETURN_SUCCESS;
}

RETURN_STATUS
EFIAPI
SerialPortSetAttributes (
  IN OUT UINT64             *BaudRate,
  IN OUT UINT32             *ReceiveFifoDepth,
  IN OUT UINT32             *Timeout,
  IN OUT EFI_PARITY_TYPE    *Parity,
  IN OUT UINT8              *DataBits,
  IN OUT EFI_STOP_BITS_TYPE *StopBits
  )
{
  return RETURN_UNSUPPORTED;
}
