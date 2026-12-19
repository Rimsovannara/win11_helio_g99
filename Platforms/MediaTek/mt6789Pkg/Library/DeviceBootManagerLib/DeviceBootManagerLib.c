/** @file
  Universal MediaTek Helio G99 (MT6789) DeviceBootManagerLib.

  Connects all storage controllers (UFS 2.2 / eMMC / microSD), directly
  discovers and launches \EFI\BOOT\BOOTAA64.EFI (Windows 11 ARM64 / WinPE /
  UEFI Shell) from any mounted FAT32 ESP, and if no bootable OS succeeds,
  prints a clean static storage diagnostic summary (waiting for a key press
  before opening Project Mu Boot Manager Menu).

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Guid/FileInfo.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DeviceBootManagerLib.h>
#include <Library/DevicePathLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/MsBootOptionsLib.h>
#include <Library/PrintLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootManagerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/DiskIo.h>
#include <Protocol/ScsiPassThruExt.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/UfsHostController.h>

STATIC
VOID
WaitForAnyKey (
  VOID
  )
{
  EFI_INPUT_KEY  Key;

  if ((gST == NULL) || (gST->ConIn == NULL)) {
    MicroSecondDelay (8000000);
    return;
  }

  // Drain stale keys first
  while (!EFI_ERROR (gST->ConIn->ReadKeyStroke (gST->ConIn, &Key))) {
  }

  for (;;) {
    if (!EFI_ERROR (gST->ConIn->ReadKeyStroke (gST->ConIn, &Key))) {
      break;
    }
    MicroSecondDelay (50000);
  }
}

STATIC
VOID
WriteDiagToEsp (
  IN EFI_FILE_PROTOCOL  *Root,
  IN CONST CHAR8        *Text
  )
{
  EFI_FILE_PROTOCOL  *LogFile;
  UINTN              Len;
  EFI_STATUS         Status;

  if ((Root == NULL) || (Text == NULL)) {
    return;
  }

  LogFile = NULL;
  Status  = Root->Open (
                    Root,
                    &LogFile,
                    L"\\uefi_boot.log",
                    EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE,
                    0
                    );
  if (!EFI_ERROR (Status) && (LogFile != NULL)) {
    Len = AsciiStrLen (Text);
    LogFile->Write (LogFile, &Len, (VOID *)Text);
    LogFile->Flush (LogFile);
    LogFile->Close (LogFile);
  }
}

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
  EFI_STATUS                       Status;
  EFI_BOOT_MANAGER_LOAD_OPTION     LoadOption;
  EFI_HANDLE                       *Handles;
  EFI_HANDLE                       *FsHandles   = NULL;
  EFI_HANDLE                       *BlkHandles  = NULL;
  UINTN                            UfsHcCount   = 0;
  UINTN                            ScsiPtCount  = 0;
  UINTN                            DiskIoCount  = 0;
  UINTN                            BlkCount     = 0;
  UINTN                            RawBlkCount  = 0;
  UINTN                            PartBlkCount = 0;
  UINTN                            FsCount      = 0;
  UINTN                            Idx;
  EFI_STATUS                       LastBootErr  = EFI_NOT_FOUND;
  CHAR16                           *LastBootPath = L"\\EFI\\BOOT\\BOOTAA64.EFI";
  CHAR8                            LogBuf[512];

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
  if (!EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiDiskIoProtocolGuid, NULL, &DiskIoCount, &Handles)) &&
      (Handles != NULL))
  {
    FreePool (Handles);
  }

  gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &BlkCount, &BlkHandles);
  for (Idx = 0; Idx < BlkCount; Idx++) {
    EFI_BLOCK_IO_PROTOCOL  *BlkIo = NULL;
    if (!EFI_ERROR (gBS->HandleProtocol (BlkHandles[Idx], &gEfiBlockIoProtocolGuid, (VOID **)&BlkIo)) &&
        (BlkIo != NULL) && (BlkIo->Media != NULL))
    {
      if (BlkIo->Media->LogicalPartition) {
        PartBlkCount++;
      } else {
        RawBlkCount++;
      }
    }
  }

  gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &FsCount, &FsHandles);

  // Try directly booting \EFI\BOOT\BOOTAA64.EFI (Windows 11 ARM64 / WinPE / UEFI Shell)
  // from every mounted FAT32 ESP!
  for (Idx = 0; Idx < FsCount; Idx++) {
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Fs   = NULL;
    EFI_FILE_PROTOCOL                *Root = NULL;
    EFI_FILE_PROTOCOL                *File = NULL;
    EFI_DEVICE_PATH_PROTOCOL         *FileDp;
    EFI_HANDLE                       ImageHandle = NULL;

    Status = gBS->HandleProtocol (FsHandles[Idx], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs);
    if (EFI_ERROR (Status) || (Fs == NULL)) {
      continue;
    }

    Status = Fs->OpenVolume (Fs, &Root);
    if (EFI_ERROR (Status) || (Root == NULL)) {
      LastBootErr = Status;
      continue;
    }

    Status = Root->Open (Root, &File, LastBootPath, EFI_FILE_MODE_READ, 0);
    if (!EFI_ERROR (Status) && (File != NULL)) {
      File->Close (File);

      AsciiSPrint (
        LogBuf,
        sizeof (LogBuf),
        "MT6789 UEFI: UFS=%u HCS=0x%08x HCE=0x%08x IS=0x%08x ScsiPT=%u Blk=%u (Raw=%u Part=%u) FS=%u -> Loading \\EFI\\BOOT\\BOOTAA64.EFI\r\n",
        UfsHcCount,
        (UfsHcCount > 0) ? MmioRead32 (0x11270030u) : 0u,
        (UfsHcCount > 0) ? MmioRead32 (0x11270034u) : 0u,
        (UfsHcCount > 0) ? MmioRead32 (0x11270020u) : 0u,
        ScsiPtCount,
        BlkCount,
        RawBlkCount,
        PartBlkCount,
        FsCount
        );
      WriteDiagToEsp (Root, LogBuf);

      if ((gST != NULL) && (gST->ConOut != NULL)) {
        gST->ConOut->SetAttribute (gST->ConOut, EFI_TEXT_ATTR (EFI_LIGHTCYAN, EFI_BLACK));
        Print (
          L"\r\n  MT6789 UEFI: UFS HCS=0x%08x | Loading %s...\r\n",
          (UfsHcCount > 0) ? MmioRead32 (0x11270030u) : 0u,
          LastBootPath
        );
      }

      FileDp = FileDevicePath (FsHandles[Idx], LastBootPath);
      if (FileDp != NULL) {
        Status = gBS->LoadImage (TRUE, gImageHandle, FileDp, NULL, 0, &ImageHandle);
        FreePool (FileDp);
        if (!EFI_ERROR (Status)) {
          if ((gST != NULL) && (gST->ConOut != NULL)) {
            Print (L"  MT6789 UEFI: Starting %s...\r\n", LastBootPath);
          }
          Root->Close (Root);
          Status = gBS->StartImage (ImageHandle, NULL, NULL);
          LastBootErr = Status;
        } else {
          AsciiSPrint (LogBuf, sizeof (LogBuf), "MT6789 UEFI: LoadImage failed: %r\r\n", Status);
          WriteDiagToEsp (Root, LogBuf);
          Root->Close (Root);
          LastBootErr = Status;
        }
      } else {
        Root->Close (Root);
        LastBootErr = EFI_OUT_OF_RESOURCES;
      }
    } else {
      Root->Close (Root);
    }
  }

  // If no OS booted, show a static diagnostic screen (stays paused until any key is pressed!)
  if ((gST != NULL) && (gST->ConOut != NULL)) {
    gST->ConOut->SetAttribute (gST->ConOut, EFI_TEXT_ATTR (EFI_LIGHTCYAN, EFI_BLACK));
    gST->ConOut->ClearScreen (gST->ConOut);
    Print (L"\r\n  MediaTek Helio G99 (MT6789) Universal UEFI\r\n");
    Print (L"  ============================================\r\n");
    Print (L"  UFS HC: %u | ScsiPT: %u | DiskIo: %u\r\n", UfsHcCount, ScsiPtCount, DiskIoCount);
    Print (L"  BlockIo: %u (Raw LUNs: %u | GPT Parts: %u)\r\n", BlkCount, RawBlkCount, PartBlkCount);
    Print (L"  FAT32 FS: %u | Boot Attempt Status: %r\r\n", FsCount, LastBootErr);
    if (UfsHcCount > 0) {
      Print (
        L"  UFSHCI: HCS=0x%08x HCE=0x%08x IS=0x%08x RSR=0x%08x\r\n",
        MmioRead32 (0x11270030u),
        MmioRead32 (0x11270034u),
        MmioRead32 (0x11270020u),
        MmioRead32 (0x11270060u)
      );
    }

    // Probe each Raw LUN's LBA 0 (MBR) & LBA 1 (GPT) so we can see exact disk read health
    Print (L"\r\n  Raw Disk Probe:\r\n");
    for (Idx = 0; Idx < BlkCount; Idx++) {
      EFI_BLOCK_IO_PROTOCOL  *BlkIo = NULL;
      if (!EFI_ERROR (gBS->HandleProtocol (BlkHandles[Idx], &gEfiBlockIoProtocolGuid, (VOID **)&BlkIo)) &&
          (BlkIo != NULL) && (BlkIo->Media != NULL) && !BlkIo->Media->LogicalPartition)
      {
        UINT32  BlkSz = BlkIo->Media->BlockSize;
        UINT64  Last  = BlkIo->Media->LastBlock;
        Print (L"  - LUN BlkSz=%u LastLBA=%lu (MediaId=%u)\r\n", BlkSz, Last, BlkIo->Media->MediaId);
        if ((BlkSz >= 512u) && (BlkSz <= 16384u) && (Last > 16u)) {
          UINT8  *Buf = AllocateZeroPool (BlkSz);
          if (Buf != NULL) {
            EFI_STATUS  St0 = BlkIo->ReadBlocks (BlkIo, BlkIo->Media->MediaId, 0, BlkSz, Buf);
            UINT16      Sig = (UINT16)(Buf[510] | ((UINT16)Buf[511] << 8));
            UINT8       Typ = Buf[446 + 4];
            Print (L"      LBA0=%r Sig=0x%04x MbrType=0x%02x\r\n", St0, Sig, Typ);
            EFI_STATUS  St1 = BlkIo->ReadBlocks (BlkIo, BlkIo->Media->MediaId, 1, BlkSz, Buf);
            UINT64      GptSig = 0;
            CopyMem (&GptSig, Buf, 8);
            Print (L"      LBA1=%r GptSig=0x%016lx\r\n", St1, GptSig);
            FreePool (Buf);
          }
        }
      }
    }

    Print (L"\r\n  Press any Volume/Power key to open Project Mu Boot Manager...\r\n");
    WaitForAnyKey ();
  }

  if (BlkHandles != NULL) {
    FreePool (BlkHandles);
  }
  if (FsHandles != NULL) {
    FreePool (FsHandles);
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
