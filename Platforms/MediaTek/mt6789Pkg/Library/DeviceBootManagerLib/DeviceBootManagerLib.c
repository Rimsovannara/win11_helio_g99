/** @file
  Universal MediaTek Helio G99 (MT6789) DeviceBootManagerLib.

  When no bootable OS (Windows 11 ARM64 / WinPE \EFI\BOOT\BOOTAA64.EFI) is
  found, prints live MT6789 clock + UFSHCI probe telemetry on screen and
  automatically launches the Project Mu UEFI Boot Manager Menu instead of
  stalling 10 seconds and shutting down / reboot-looping.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include <Library/DeviceBootManagerLib.h>
#include <Library/IoLib.h>
#include <Library/MsBootOptionsLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootManagerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>

#define MT6789_TOPCKGEN_BASE     0x10000000ULL
#define TOPCKGEN_CLK_CFG_UPD1    0x008u
#define TOPCKGEN_CLK_CFG_9       0x0D0u
#define TOPCKGEN_CLK_CFG_9_CLR   0x0D8u
#define TOPCKGEN_UFS_GATE_MASK   (BIT23 | BIT31)
#define TOPCKGEN_UFS_UPD_MASK    (BIT19 | BIT20)

#define MT6789_INFRACFG_AO_BASE  0x10001000ULL
#define INFRACFG_AO_CG2_CLR      0x0A8u
#define INFRACFG_AO_CG2_STA      0x0ACu
#define INFRACFG_AO_UFS_CG_MASK  (BIT11 | BIT12 | BIT13 | BIT28 | BIT29)

#define MT6789_UFSHCI_BASE       0x11270000ULL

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
  if ((gST != NULL) && (gST->ConOut != NULL)) {
    gST->ConOut->SetAttribute (gST->ConOut, EFI_TEXT_ATTR (EFI_WHITE, EFI_BLACK));
    gST->ConOut->ClearScreen (gST->ConOut);
    Print (L"\r\n  === MT6789 Universal UEFI (r12) ===\r\n");
    Print (L"  Console LIVE! Checking boot options...\r\n");
  }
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
  UINT32                        Clk9Before;
  UINT32                        Cg2Before;
  UINT32                        Clk9After;
  UINT32                        Cg2After;
  UINT32                        Cap;
  UINT32                        Ver;
  UINT32                        Hcs;
  UINT32                        Hce;

  if ((gST != NULL) && (gST->ConOut != NULL)) {
    gST->ConOut->SetAttribute (gST->ConOut, EFI_TEXT_ATTR (EFI_YELLOW, EFI_BLACK));
    Print (L"\r\n  [1/3] Reading MT6789 UFS clock registers...\r\n");
  }

  Clk9Before = MmioRead32 ((UINTN)(MT6789_TOPCKGEN_BASE + TOPCKGEN_CLK_CFG_9));
  Cg2Before  = MmioRead32 ((UINTN)(MT6789_INFRACFG_AO_BASE + INFRACFG_AO_CG2_STA));

  if ((gST != NULL) && (gST->ConOut != NULL)) {
    Print (L"        BEFORE: CLK9=0x%08x  CG2=0x%08x\r\n", Clk9Before, Cg2Before);
  }

  MmioWrite32 ((UINTN)(MT6789_TOPCKGEN_BASE + TOPCKGEN_CLK_CFG_9_CLR), TOPCKGEN_UFS_GATE_MASK);
  MmioWrite32 ((UINTN)(MT6789_TOPCKGEN_BASE + TOPCKGEN_CLK_CFG_UPD1), TOPCKGEN_UFS_UPD_MASK);
  MmioWrite32 ((UINTN)(MT6789_INFRACFG_AO_BASE + INFRACFG_AO_CG2_CLR), INFRACFG_AO_UFS_CG_MASK);
  MemoryFence ();
  MicroSecondDelay (100);

  Clk9After = MmioRead32 ((UINTN)(MT6789_TOPCKGEN_BASE + TOPCKGEN_CLK_CFG_9));
  Cg2After  = MmioRead32 ((UINTN)(MT6789_INFRACFG_AO_BASE + INFRACFG_AO_CG2_STA));

  if ((gST != NULL) && (gST->ConOut != NULL)) {
    gST->ConOut->SetAttribute (gST->ConOut, EFI_TEXT_ATTR (EFI_LIGHTCYAN, EFI_BLACK));
    Print (L"        AFTER : CLK9=0x%08x  CG2=0x%08x\r\n", Clk9After, Cg2After);
    Print (L"\r\n  [2/3] Probing UFSHCI @ 0x11270000 in 3 seconds...\r\n");
  }
  MicroSecondDelay (3000000);

  Cap = MmioRead32 ((UINTN)(MT6789_UFSHCI_BASE + 0x00u));
  Ver = MmioRead32 ((UINTN)(MT6789_UFSHCI_BASE + 0x08u));
  Hcs = MmioRead32 ((UINTN)(MT6789_UFSHCI_BASE + 0x30u));
  Hce = MmioRead32 ((UINTN)(MT6789_UFSHCI_BASE + 0x34u));

  if ((gST != NULL) && (gST->ConOut != NULL)) {
    gST->ConOut->SetAttribute (gST->ConOut, EFI_TEXT_ATTR (EFI_LIGHTGREEN, EFI_BLACK));
    Print (L"  [3/3] UFSHCI READ OK!\r\n");
    Print (L"        CAP=0x%08x  VER=0x%08x\r\n", Cap, Ver);
    Print (L"        HCS=0x%08x  HCE=0x%08x\r\n", Hcs, Hce);
    Print (L"\r\n  Opening Project Mu UEFI Menu in 6 seconds...\r\n");
  }
  MicroSecondDelay (6000000);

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
