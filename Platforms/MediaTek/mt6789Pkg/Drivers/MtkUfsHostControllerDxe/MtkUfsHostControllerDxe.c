/** @file
  Universal MediaTek Helio G99 (MT6789) UFS 2.2 Host Controller DXE Driver.

  Implements EDKII_UFS_HOST_CONTROLLER_PROTOCOL on the MT6789 UFSHCI 2.1
  controller (0x11270000, size 0x3000) so EDK2's standard UfsPassThruDxe,
  ScsiBusDxe, and ScsiDiskDxe enumerate internal UFS LUNs & GPT partitions
  universally across all UFS-equipped MT6789 devices. On eMMC-only MT6789
  devices where UFSHCI is absent/unpowered, exits cleanly with EFI_UNSUPPORTED
  so MsdcDxe handles eMMC/microSD without interference.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Library/ArmMmuLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>
#include <Library/DevicePathLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/DevicePath.h>
#include <Protocol/PciIo.h>
#include <Protocol/UfsHostController.h>
#include <Protocol/UfsHostControllerPlatform.h>

// Verified directly from MediaTek MT6789 clk-mt6789.ko & clk-mt6789-bus.ko:
// TOPCKGEN (0x10000000) CLK_CFG_9 (0xD0 / CLR 0xD8 / UPD1 0x08):
//   aes_ufsfde_sel: gate=BIT23, upd=BIT19; ufs_sel: gate=BIT31, upd=BIT20
#define MT6789_TOPCKGEN_BASE         0x10000000ULL
#define TOPCKGEN_CLK_CFG_UPDATE1     0x008u
#define TOPCKGEN_CLK_CFG_9_CLR       0x0D8u
#define TOPCKGEN_UFS_GATE_MASK       (BIT23 | BIT31)
#define TOPCKGEN_UFS_UPD_MASK        (BIT19 | BIT20)

// INFRACFG_AO (0x10001000) MODULE_SW_CG_2 (CLR 0x0A8 / STA 0x0AC):
//   BIT11=unipro_sysclk, BIT12=unipro_tick, BIT13=u_bclk, BIT28=ifrao_ufs, BIT29=ifrao_u_aes
#define MT6789_INFRACFG_AO_BASE      0x10001000ULL
#define INFRACFG_AO_CG2_CLR          0x0A8u
#define INFRACFG_AO_CG2_STA          0x0ACu
#define INFRACFG_AO_UFS_CG_MASK      (BIT11 | BIT12 | BIT13 | BIT28 | BIT29)

#define MT6789_UFSHCI_BASE    0x11270000ULL
#define MT6789_UFSHCI_SIZE    0x3000ULL
#define UFSHCI_REG_CAP        0x00u
#define UFSHCI_REG_VER        0x08u
#define UFSHCI_REG_IS         0x20u
#define UFSHCI_REG_IE         0x24u
#define UFSHCI_REG_HCS        0x30u
#define UFSHCI_REG_HCE        0x34u
#define UFSHCI_REG_UTRLRSR    0x60u
#define UFSHCI_REG_UTMRLRSR   0x80u

#pragma pack(1)
typedef struct {
  VENDOR_DEVICE_PATH          Vendor;
  EFI_DEVICE_PATH_PROTOCOL    End;
} MTK_UFS_DEVICE_PATH;
#pragma pack()

STATIC MTK_UFS_DEVICE_PATH  mMtkUfsDevicePath = {
  {
    {
      HARDWARE_DEVICE_PATH,
      HW_VENDOR_DP,
      {
        (UINT8)(sizeof (VENDOR_DEVICE_PATH)),
        (UINT8)((sizeof (VENDOR_DEVICE_PATH)) >> 8)
      }
    },
    // Unique Vendor GUID for MT6789 UFSHCI (0x11270000)
    { 0x67891127, 0x5546, 0x5348, { 0x43, 0x49, 0x4D, 0x54, 0x36, 0x37, 0x38, 0x39 } }
  },
  {
    END_DEVICE_PATH_TYPE,
    END_ENTIRE_DEVICE_PATH_SUBTYPE,
    {
      (UINT8)(END_DEVICE_PATH_LENGTH),
      (UINT8)((END_DEVICE_PATH_LENGTH) >> 8)
    }
  }
};

STATIC
EFI_STATUS
EFIAPI
MtkUfsHcGetMmioBar (
  IN  EDKII_UFS_HOST_CONTROLLER_PROTOCOL  *This,
  OUT UINTN                               *MmioBar
  )
{
  if ((This == NULL) || (MmioBar == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  *MmioBar = (UINTN)MT6789_UFSHCI_BASE;
  return EFI_SUCCESS;
}

typedef struct {
  EDKII_UFS_HOST_CONTROLLER_OPERATION  Operation;
  VOID                                 *HostAddress;
  VOID                                 *BounceBuffer;
  UINTN                                BouncePages;
  UINTN                                NumberOfBytes;
} MTK_UFS_MAP_INFO;

STATIC
EFI_STATUS
EFIAPI
MtkUfsHcAllocateBuffer (
  IN  EDKII_UFS_HOST_CONTROLLER_PROTOCOL  *This,
  IN  EFI_ALLOCATE_TYPE                   Type,
  IN  EFI_MEMORY_TYPE                     MemoryType,
  IN  UINTN                               Pages,
  OUT VOID                                **HostAddress,
  IN  UINT64                              Attributes
  )
{
  EFI_PHYSICAL_ADDRESS  Addr;
  EFI_STATUS            Status;
  UINTN                 Size;

  if ((This == NULL) || (HostAddress == NULL) || (Pages == 0)) {
    return EFI_INVALID_PARAMETER;
  }

  if ((Attributes & ~(EFI_PCI_IO_ATTRIBUTE_MEMORY_WRITE_COMBINE | EFI_PCI_IO_ATTRIBUTE_MEMORY_CACHED)) != 0) {
    return EFI_UNSUPPORTED;
  }

  // Keep DMA descriptors (UTRL/UTMRL/UCD/PRDT) strictly below 4 GB and mark UNCACHED (EFI_MEMORY_UC)
  // because MT6789 UFSHCI DMA is non-coherent with ARM64 CPU caches and UfsPassThruDxe accesses
  // CommonBuffer descriptors directly without per-command cache flush/invalidate!
  Addr   = 0xFFFFFFFFULL;
  Status = gBS->AllocatePages (AllocateMaxAddress, MemoryType, Pages, &Addr);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Size = EFI_PAGES_TO_SIZE (Pages);
  ZeroMem ((VOID *)(UINTN)Addr, Size);
  WriteBackInvalidateDataCacheRange ((VOID *)(UINTN)Addr, Size);

  Status = ArmSetMemoryAttributes (Addr, Size, EFI_MEMORY_UC, 0);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "MtkUfsHcDxe: ArmSetMemoryAttributes(UC, 0x%lx, 0x%x) failed: %r\n", Addr, Size, Status));
  }
  MemoryFence ();

  *HostAddress = (VOID *)(UINTN)Addr;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
MtkUfsHcFreeBuffer (
  IN  EDKII_UFS_HOST_CONTROLLER_PROTOCOL  *This,
  IN  UINTN                               Pages,
  IN  VOID                                *HostAddress
  )
{
  EFI_PHYSICAL_ADDRESS  Addr;
  UINTN                 Size;

  if ((This == NULL) || (HostAddress == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  Addr = (EFI_PHYSICAL_ADDRESS)(UINTN)HostAddress;
  Size = EFI_PAGES_TO_SIZE (Pages);
  ArmSetMemoryAttributes (Addr, Size, EFI_MEMORY_WB, 0);
  MemoryFence ();

  return gBS->FreePages (Addr, Pages);
}

STATIC
EFI_STATUS
EFIAPI
MtkUfsHcMap (
  IN     EDKII_UFS_HOST_CONTROLLER_PROTOCOL   *This,
  IN     EDKII_UFS_HOST_CONTROLLER_OPERATION  Operation,
  IN     VOID                                 *HostAddress,
  IN OUT UINTN                                *NumberOfBytes,
  OUT    EFI_PHYSICAL_ADDRESS                 *DeviceAddress,
  OUT    VOID                                 **Mapping
  )
{
  MTK_UFS_MAP_INFO      *MapInfo;
  EFI_PHYSICAL_ADDRESS  BounceAddr;
  EFI_STATUS            Status;
  UINTN                 BouncePages;

  if ((This == NULL) || (HostAddress == NULL) || (NumberOfBytes == NULL) ||
      (DeviceAddress == NULL) || (Mapping == NULL))
  {
    return EFI_INVALID_PARAMETER;
  }

  if ((Operation != EdkiiUfsHcOperationBusMasterRead) &&
      (Operation != EdkiiUfsHcOperationBusMasterWrite) &&
      (Operation != EdkiiUfsHcOperationBusMasterCommonBuffer))
  {
    return EFI_INVALID_PARAMETER;
  }

  MapInfo = AllocateZeroPool (sizeof (MTK_UFS_MAP_INFO));
  if (MapInfo == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  MapInfo->Operation     = Operation;
  MapInfo->HostAddress   = HostAddress;
  MapInfo->NumberOfBytes = *NumberOfBytes;

  // Bounce-buffer any >4 GB data buffer below 4 GB for 32-bit safe UFSHCI DMA
  if ((Operation != EdkiiUfsHcOperationBusMasterCommonBuffer) &&
      (((UINT64)(UINTN)HostAddress + *NumberOfBytes) > 0x100000000ULL))
  {
    BouncePages = EFI_SIZE_TO_PAGES (*NumberOfBytes);
    BounceAddr  = 0xFFFFFFFFULL;
    Status      = gBS->AllocatePages (AllocateMaxAddress, EfiBootServicesData, BouncePages, &BounceAddr);
    if (EFI_ERROR (Status)) {
      FreePool (MapInfo);
      return Status;
    }

    MapInfo->BounceBuffer = (VOID *)(UINTN)BounceAddr;
    MapInfo->BouncePages  = BouncePages;
    if (Operation == EdkiiUfsHcOperationBusMasterRead) {
      CopyMem (MapInfo->BounceBuffer, HostAddress, *NumberOfBytes);
      WriteBackDataCacheRange (MapInfo->BounceBuffer, *NumberOfBytes);
    } else {
      WriteBackInvalidateDataCacheRange (MapInfo->BounceBuffer, *NumberOfBytes);
    }

    *DeviceAddress = BounceAddr;
    *Mapping       = MapInfo;
    return EFI_SUCCESS;
  }

  if (Operation == EdkiiUfsHcOperationBusMasterRead) {
    WriteBackDataCacheRange (HostAddress, *NumberOfBytes);
  } else if (Operation == EdkiiUfsHcOperationBusMasterWrite) {
    WriteBackInvalidateDataCacheRange (HostAddress, *NumberOfBytes);
  } else {
    // CommonBuffer was already mapped EFI_MEMORY_UC in AllocateBuffer
    MemoryFence ();
  }

  *DeviceAddress = (EFI_PHYSICAL_ADDRESS)(UINTN)HostAddress;
  *Mapping       = MapInfo;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
MtkUfsHcUnmap (
  IN  EDKII_UFS_HOST_CONTROLLER_PROTOCOL  *This,
  IN  VOID                                *Mapping
  )
{
  MTK_UFS_MAP_INFO  *MapInfo;

  if (This == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  if (Mapping != NULL) {
    MapInfo = (MTK_UFS_MAP_INFO *)Mapping;
    if (MapInfo->BounceBuffer != NULL) {
      if (MapInfo->Operation == EdkiiUfsHcOperationBusMasterWrite) {
        InvalidateDataCacheRange (MapInfo->BounceBuffer, MapInfo->NumberOfBytes);
        CopyMem (MapInfo->HostAddress, MapInfo->BounceBuffer, MapInfo->NumberOfBytes);
      }
      gBS->FreePages ((EFI_PHYSICAL_ADDRESS)(UINTN)MapInfo->BounceBuffer, MapInfo->BouncePages);
    } else if (MapInfo->Operation == EdkiiUfsHcOperationBusMasterWrite) {
      InvalidateDataCacheRange (MapInfo->HostAddress, MapInfo->NumberOfBytes);
    }
    FreePool (MapInfo);
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
MtkUfsHcFlush (
  IN  EDKII_UFS_HOST_CONTROLLER_PROTOCOL  *This
  )
{
  if (This == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  MemoryFence ();
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
MtkUfsHcMmioRead (
  IN     EDKII_UFS_HOST_CONTROLLER_PROTOCOL        *This,
  IN     EDKII_UFS_HOST_CONTROLLER_PROTOCOL_WIDTH  Width,
  IN     UINT64                                    Offset,
  IN     UINTN                                     Count,
  IN OUT VOID                                      *Buffer
  )
{
  UINTN   Index;
  UINTN   Stride;
  UINT64  Addr;

  if ((This == NULL) || (Buffer == NULL) || (Width >= EfiUfsHcWidthMaximum)) {
    return EFI_INVALID_PARAMETER;
  }

  Stride = (UINTN)1u << (UINTN)Width;
  if ((Offset >= MT6789_UFSHCI_SIZE) || ((UINT64)Count * Stride > MT6789_UFSHCI_SIZE - Offset)) {
    return EFI_UNSUPPORTED;
  }

  Addr = MT6789_UFSHCI_BASE + Offset;
  for (Index = 0; Index < Count; Index++) {
    switch (Width) {
      case EfiUfsHcWidthUint8:
        ((UINT8 *)Buffer)[Index] = MmioRead8 ((UINTN)(Addr + Index));
        break;
      case EfiUfsHcWidthUint16:
        ((UINT16 *)Buffer)[Index] = MmioRead16 ((UINTN)(Addr + Index * 2u));
        break;
      case EfiUfsHcWidthUint32:
        ((UINT32 *)Buffer)[Index] = MmioRead32 ((UINTN)(Addr + Index * 4u));
        break;
      case EfiUfsHcWidthUint64:
        ((UINT64 *)Buffer)[Index] = MmioRead64 ((UINTN)(Addr + Index * 8u));
        break;
      default:
        return EFI_INVALID_PARAMETER;
    }
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
MtkUfsHcMmioWrite (
  IN     EDKII_UFS_HOST_CONTROLLER_PROTOCOL        *This,
  IN     EDKII_UFS_HOST_CONTROLLER_PROTOCOL_WIDTH  Width,
  IN     UINT64                                    Offset,
  IN     UINTN                                     Count,
  IN OUT VOID                                      *Buffer
  )
{
  UINTN   Index;
  UINTN   Stride;
  UINT64  Addr;

  if ((This == NULL) || (Buffer == NULL) || (Width >= EfiUfsHcWidthMaximum)) {
    return EFI_INVALID_PARAMETER;
  }

  Stride = (UINTN)1u << (UINTN)Width;
  if ((Offset >= MT6789_UFSHCI_SIZE) || ((UINT64)Count * Stride > MT6789_UFSHCI_SIZE - Offset)) {
    return EFI_UNSUPPORTED;
  }

  Addr = MT6789_UFSHCI_BASE + Offset;
  for (Index = 0; Index < Count; Index++) {
    switch (Width) {
      case EfiUfsHcWidthUint8:
        MmioWrite8 ((UINTN)(Addr + Index), ((UINT8 *)Buffer)[Index]);
        break;
      case EfiUfsHcWidthUint16:
        MmioWrite16 ((UINTN)(Addr + Index * 2u), ((UINT16 *)Buffer)[Index]);
        break;
      case EfiUfsHcWidthUint32:
        MmioWrite32 ((UINTN)(Addr + Index * 4u), ((UINT32 *)Buffer)[Index]);
        break;
      case EfiUfsHcWidthUint64:
        MmioWrite64 ((UINTN)(Addr + Index * 8u), ((UINT64 *)Buffer)[Index]);
        break;
      default:
        return EFI_INVALID_PARAMETER;
    }
  }

  return EFI_SUCCESS;
}

STATIC EDKII_UFS_HOST_CONTROLLER_PROTOCOL  mMtkUfsHcProtocol = {
  MtkUfsHcGetMmioBar,
  MtkUfsHcAllocateBuffer,
  MtkUfsHcFreeBuffer,
  MtkUfsHcMap,
  MtkUfsHcUnmap,
  MtkUfsHcFlush,
  MtkUfsHcMmioRead,
  MtkUfsHcMmioWrite
};

STATIC EDKII_UFS_HC_PLATFORM_PROTOCOL  mMtkUfsHcPlatformProtocol = {
  EDKII_UFS_HC_PLATFORM_PROTOCOL_VERSION,
  NULL,
  NULL,
  EdkiiUfsCardRefClkFreq26Mhz,
  TRUE,
  TRUE
};

EFI_STATUS
EFIAPI
MtkUfsHostControllerDxeEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  UINT32      Cg2Sta;
  UINT32      Cap;
  UINT32      Ver;
  UINT32      Hcs;
  UINT32      Hce;
  EFI_HANDLE  Handle;
  EFI_STATUS  Status;

  // Ungate MT6789 TOPCKGEN (ufs_sel + aes_ufsfde_sel) and INFRACFG_AO (ifrao_ufs + unipro + aes)
  // BEFORE touching 0x11270000 — LK clock-gates UFSHCI before kernel handoff, so an unclocked
  // AXI read to 0x11270000 would stall the bus and trigger a hardware reset!
  MmioWrite32 ((UINTN)(MT6789_TOPCKGEN_BASE + TOPCKGEN_CLK_CFG_9_CLR), TOPCKGEN_UFS_GATE_MASK);
  MmioWrite32 ((UINTN)(MT6789_TOPCKGEN_BASE + TOPCKGEN_CLK_CFG_UPDATE1), TOPCKGEN_UFS_UPD_MASK);
  MmioWrite32 ((UINTN)(MT6789_INFRACFG_AO_BASE + INFRACFG_AO_CG2_CLR), INFRACFG_AO_UFS_CG_MASK);
  MemoryFence ();
  MicroSecondDelay (50);
  Cg2Sta = MmioRead32 ((UINTN)(MT6789_INFRACFG_AO_BASE + INFRACFG_AO_CG2_STA));

  DEBUG ((
    DEBUG_INFO,
    "MtkUfsHcDxe: INFRACFG_AO CG2_STA=0x%08x\n",
    Cg2Sta
  ));

  Cap = MmioRead32 ((UINTN)(MT6789_UFSHCI_BASE + UFSHCI_REG_CAP));
  Ver = MmioRead32 ((UINTN)(MT6789_UFSHCI_BASE + UFSHCI_REG_VER));
  Hcs = MmioRead32 ((UINTN)(MT6789_UFSHCI_BASE + UFSHCI_REG_HCS));
  Hce = MmioRead32 ((UINTN)(MT6789_UFSHCI_BASE + UFSHCI_REG_HCE));

  DEBUG ((
    DEBUG_INFO,
    "MtkUfsHcDxe: UFSHCI@0x%lx CAP=0x%08x VER=0x%08x HCS=0x%08x HCE=0x%08x\n",
    MT6789_UFSHCI_BASE,
    Cap,
    Ver,
    Hcs,
    Hce
  ));

  // Require LK to have already enabled UFSHCI (HCE.HCE=1) and brought the link up (HCS.DP=1).
  // On eMMC-only MT6789 devices, UFSHCI is unpowered or HCE/DP=0, so we exit cleanly.
  if ((Cap == 0u) || (Cap == 0xFFFFFFFFu) || (Ver == 0u) || (Ver == 0xFFFFFFFFu) ||
      ((Hce & BIT0) == 0u) || ((Hcs & BIT0) == 0u))
  {
    DEBUG ((DEBUG_WARN, "MtkUfsHcDxe: UFSHCI link not active (eMMC device?), skipping UFS.\n"));
    return EFI_UNSUPPORTED;
  }

  // Stop LK's active UTRL/UTMRL rings and mask/clear stale interrupts BEFORE UfsPassThruDxe
  // reprograms UTRLBA/UTMRLBA (UFSHCI 2.1 requires UTRLRSR=0/UTMRLRSR=0 before updating base addrs),
  // while keeping HCE=1 and the live M-PHY HS-G3 UniPro link completely intact!
  MmioWrite32 ((UINTN)(MT6789_UFSHCI_BASE + UFSHCI_REG_IE), 0u);
  MmioWrite32 ((UINTN)(MT6789_UFSHCI_BASE + UFSHCI_REG_UTRLRSR), 0u);
  MmioWrite32 ((UINTN)(MT6789_UFSHCI_BASE + UFSHCI_REG_UTMRLRSR), 0u);
  {
    UINT32  StaleIs = MmioRead32 ((UINTN)(MT6789_UFSHCI_BASE + UFSHCI_REG_IS));
    if (StaleIs != 0u) {
      MmioWrite32 ((UINTN)(MT6789_UFSHCI_BASE + UFSHCI_REG_IS), StaleIs);
    }
  }
  MemoryFence ();

  // Install EDKII_UFS_HC_PLATFORM_PROTOCOL v3 (SkipHceReenable + SkipLinkStartup) FIRST
  // so UfsPassThruDxe preserves LK's live MT6789 M-PHY HS-G3 link instead of resetting HCE=0!
  Status = gBS->InstallProtocolInterface (
                  &ImageHandle,
                  &gEdkiiUfsHcPlatformProtocolGuid,
                  EFI_NATIVE_INTERFACE,
                  &mMtkUfsHcPlatformProtocol
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "MtkUfsHcDxe: Install UfsHcPlatformProtocol failed: %r\n", Status));
    return Status;
  }

  Handle = NULL;
  Status = gBS->InstallMultipleProtocolInterfaces (
                  &Handle,
                  &gEfiDevicePathProtocolGuid,
                  &mMtkUfsDevicePath,
                  &gEdkiiUfsHostControllerProtocolGuid,
                  &mMtkUfsHcProtocol,
                  NULL
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "MtkUfsHcDxe: InstallMultipleProtocolInterfaces failed: %r\n", Status));
    return Status;
  }

  DEBUG ((DEBUG_INFO, "MtkUfsHcDxe: Installed UFS HC + Platform v3 (SkipHce/SkipLink) cleanly.\n"));
  return EFI_SUCCESS;
}
