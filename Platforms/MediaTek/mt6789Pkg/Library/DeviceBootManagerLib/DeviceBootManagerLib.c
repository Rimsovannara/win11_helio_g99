/** @file
  Universal MediaTek Helio G99 (MT6789) DeviceBootManagerLib.

  When no bootable OS (Windows 11 ARM64 / WinPE \EFI\BOOT\BOOTAA64.EFI) is
  found on UFS or microSD, connects all storage handles, briefly displays
  detected BlockIo / SimpleFileSystem counts, and automatically launches the
  Project Mu UEFI Boot Manager Menu instead of shutting down / reboot-looping.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/DebugLib.h>
#include <Library/DeviceBootManagerLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/MsBootOptionsLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootManagerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/ScsiPassThruExt.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/UfsHostController.h>

EFI_HANDLE
EFIAPI
DeviceBootManagerBeforeConsole (
  OUT EFI_DEVICE_PATH_PROTOCOL  **DevicePath,
  OUT BDS_CONSOLE_CONNECT_ENTRY **PlatformConsoles
  )
{
  return NULL;
}

EFI_DEVICE_PATH_PROTOCOL **
EFIAPI
DeviceBootManagerAfterConsole (
  VOID
  )
{
  return NULL;
}

EFI_DEVICE_PATH_PROTOCOL **
EFIAPI
DeviceBootManagerOnDemandConInConnect (
  VOID
  )
{
  return NULL;
}

VOID
EFIAPI
DeviceBootManagerProcessBootCompletion (
  OUT EFI_BOOT_MANAGER_LOAD_OPTION  *BootOption
  )
{
  return;
}

EFI_STATUS
EFIAPI
DeviceBootManagerPriorityBoot (
  IN OUT EFI_BOOT_MANAGER_LOAD_OPTION  *BootOption
  )
{
  return EFI_SUCCESS;
}

VOID
EFIAPI
DeviceBootManagerUnableToBoot (
  VOID
  )
{
  EFI_STATUS                    Status;
  EFI_BOOT_MANAGER_LOAD_OPTION  LoadOption;
  EFI_HANDLE                    *Handles;
  UINTN                         UfsHcCount  = 0;
  UINTN                         ScsiPtCount = 0;
  UINTN                         BlkCount    = 0;
  UINTN                         FsCount     = 0;

  EfiBootManagerConnectAll ();
  EfiBootManagerRefreshAllBootOption ();

  Handles = NULL;
  if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEdkiiUfsHostControllerProtocolGuid, NULL, &UfsHcCount, &Handles)) &&
      (Handles != NULL))
  {
    FreePool (Handles);
  }

  Handles = NULL;
  if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiExtScsiPassThruProtocolGuid, NULL, &ScsiPtCount, &Handles)) &&
      (Handles != NULL))
  {
    FreePool (Handles);
  }

  Handles = NULL;
  if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &BlkCount, &Handles)) &&
      (Handles != NULL))
  {
    FreePool (Handles);
  }

  Handles = NULL;
  if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &FsCount, &Handles)) &&
      (Handles != NULL))
  {
    FreePool (Handles);
  }

  if ((gST != NULL) && (gST->ConOut != NULL)) {
    gST->ConOut->SetAttribute (gST->ConOut, EFI_TEXT_ATTR (EFI_LIGHTCYAN, EFI_BLACK));
    gST->ConOut->ClearScreen (gST->ConOut);
    Print (L"\r\n  MediaTek Helio G99 (MT6789) Universal UEFI\r\n");
    Print (L"  UFS HC: %u  |  ScsiPT: %u  |  BlockIo/Parts: %u  |  FAT32 FS: %u\r\n", UfsHcCount, ScsiPtCount, BlkCount, FsCount);
    if (UfsHcCount > 0) {
      Print (
        L"  UFSHCI HCS=0x%08x HCE=0x%08x IS=0x%08x RSR=0x%08x\r\n",
        MmioRead32 (0x11270030u),
        MmioRead32 (0x11270034u),
        MmioRead32 (0x11270020u),
        MmioRead32 (0x11270060u)
      );
    }
    Print (L"  No \\EFI\\BOOT\\BOOTAA64.EFI found -> opening Project Mu Boot Manager...\r\n");
    MicroSecondDelay (2500000);
  }

  for (;;) {
    Status = MsBootOptionsLibGetBootManagerMenu (&LoadOption, NULL);
    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_ERROR, "MT6789 DeviceBootManagerLib: MsBootOptionsLibGetBootManagerMenu failed: %r\n", Status));
      break;
    }

    EfiBootManagerBoot (&LoadOption);
    EfiBootManagerFreeLoadOption (&LoadOption);
  }
}

VOID
EFIAPI
DeviceBootManagerBdsEntry (
  VOID
  )
{
  return;
}
