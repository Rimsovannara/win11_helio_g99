/** @file
  Universal MediaTek Helio G99 (MT6789) DeviceBootManagerLib.

  When no bootable OS (Windows 11 ARM64 / WinPE \EFI\BOOT\BOOTAA64.EFI) is
  found on UFS or microSD, automatically launches the Project Mu UEFI Boot
  Manager Menu instead of stalling 10 seconds and shutting down / reboot-looping.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Library/DebugLib.h>
#include <Library/DeviceBootManagerLib.h>
#include <Library/MsBootOptionsLib.h>
#include <Library/UefiBootManagerLib.h>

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

  // Connect all storage/block/FS handles (UFS + microSD + GPT + FAT) before entering menu
  EfiBootManagerConnectAll ();
  EfiBootManagerRefreshAllBootOption ();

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
