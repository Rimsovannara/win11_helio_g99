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
//   BIT11=unipro_sysclk, BIT12=unipro_tick, BIT13=u_bclk(ufs_mp), BIT28=ifrao_ufs, BIT29=ifrao_u_aes
//   and ti,syscon-reset offsets (from MT6789 DTB):
//   hci_rst: 0x130/0x134 BIT15; unipro_rst: 0x140/0x144 BIT7; crypto_rst: 0x150/0x154 BIT21
#define MT6789_INFRACFG_AO_BASE      0x10001000ULL
#define INFRACFG_AO_CG2_CLR          0x0A8u
#define INFRACFG_AO_CG2_STA          0x0ACu
#define INFRACFG_AO_UFS_CG_MASK      (BIT11 | BIT12 | BIT13 | BIT28 | BIT29)
#define INFRACFG_AO_UFS_HCI_RST_SET  0x130u
#define INFRACFG_AO_UFS_HCI_RST_CLR  0x134u
#define INFRACFG_AO_UFS_HCI_RST_BIT  BIT15
#define INFRACFG_AO_UNIPRO_RST_SET   0x140u
#define INFRACFG_AO_UNIPRO_RST_CLR   0x144u
#define INFRACFG_AO_UNIPRO_RST_BIT   BIT7
#define INFRACFG_AO_CRYPTO_RST_SET   0x150u
#define INFRACFG_AO_CRYPTO_RST_CLR   0x154u
#define INFRACFG_AO_CRYPTO_RST_BIT   BIT21

// MT6789 boot-device strap (verified from LK platform_quiesce 0x00280c: BIT10==0 -> UFS boot)
#define MT6789_BOOT_DEV_STRAP_REG    0x100056F0ULL
#define MT6789_BOOT_DEV_EMMC_BIT     BIT10

// MediaTek BL31 EL3 SiP SMC64 for UFS control (verified from MT6789 ufs-mediatek-mod.ko):
//   MTK_SIP_KERNEL_UFS_CONTROL = 0xC2000276
//   cmd = BIT(1) (2): UFS_MTK_SIP_DEVICE_RESET (val=0 assert UFS_RST_N LOW, val=1 release HIGH)
#define MTK_SIP_KERNEL_UFS_CONTROL   0xC2000276ULL
#define UFS_MTK_SIP_DEVICE_RESET     2ULL

#define MT6789_UFSHCI_BASE           0x11270000ULL
#define MT6789_UFSHCI_SIZE           0x3000ULL
#define UFSHCI_REG_CAP               0x00u
#define UFSHCI_REG_VER               0x08u
#define UFSHCI_REG_AHIT              0x18u
#define UFSHCI_REG_IS                0x20u
#define UFSHCI_REG_IE                0x24u
#define UFSHCI_REG_HCS               0x30u
#define UFSHCI_REG_HCE               0x34u
#define UFSHCI_REG_UTRLRSR           0x60u
#define UFSHCI_REG_UTMRLRSR          0x80u
#define UFSHCI_REG_XOUFS_CTRL        0x140u
#define UFSHCI_XOUFS_REFCLK_CTRL     BIT7

// UIC DME Opcodes & MediaTek UniPro Attributes (verified from ufs-mediatek-mod.ko & lk_raw.bin)
#define UFS_UIC_DME_GET              0x01u
#define UFS_UIC_DME_SET              0x02u
#define UFS_ATTR_PA_LOCAL_TX_LCC_EN  0x155E0000u
#define UFS_ATTR_PA_ACTIVE_TX_LANES  0x15600000u
#define UFS_ATTR_PA_CONN_TX_LANES    0x15610000u
#define UFS_ATTR_PA_TX_GEAR          0x15680000u
#define UFS_ATTR_PA_TX_TERMINATION   0x15690000u
#define UFS_ATTR_PA_HS_SERIES        0x156A0000u
#define UFS_ATTR_PA_PWR_MODE         0x15710000u
#define UFS_ATTR_PA_ACTIVE_RX_LANES  0x15800000u
#define UFS_ATTR_PA_CONN_RX_LANES    0x15810000u
#define UFS_ATTR_PA_RX_GEAR          0x15830000u
#define UFS_ATTR_PA_RX_TERMINATION   0x15840000u
#define UFS_ATTR_PA_MAX_RX_HS_GEAR   0x15870000u
#define UFS_ATTR_VS_SAVEPWR_CTRL     0xD0A60000u
#define UFS_ATTR_VS_UNIPRO_LPM       0xD0A80000u
#define UFS_ATTR_VS_DEBUG_CTRL       0xD0A10000u
#define UFSHCI_IS_UPMS               BIT4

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

  // Bounce-buffer any >4 GB or non-64B-cacheline-aligned data buffer into page-aligned
  // <4 GB RAM so ARM64 DC CIVAC / DC IVAC never collides with adjacent heap metadata
  // and UFSHCI PRDT always receives a 4-byte-aligned <4 GB physical address!
  if ((Operation != EdkiiUfsHcOperationBusMasterCommonBuffer) &&
      ((((UINT64)(UINTN)HostAddress + *NumberOfBytes) > 0x100000000ULL) ||
       (((UINTN)HostAddress & 63u) != 0u) ||
       ((*NumberOfBytes & 63u) != 0u)))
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
      WriteBackDataCacheRange (MapInfo->BounceBuffer, EFI_PAGES_TO_SIZE (BouncePages));
    } else {
      WriteBackInvalidateDataCacheRange (MapInfo->BounceBuffer, EFI_PAGES_TO_SIZE (BouncePages));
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
        InvalidateDataCacheRange (MapInfo->BounceBuffer, EFI_PAGES_TO_SIZE (MapInfo->BouncePages));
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

STATIC
UINT64
MtkUfsCallSmc (
  IN UINT64  Fid,
  IN UINT64  Arg1,
  IN UINT64  Arg2
  )
{
  register UINT64  X0 __asm__("x0") = Fid;
  register UINT64  X1 __asm__("x1") = Arg1;
  register UINT64  X2 __asm__("x2") = Arg2;
  register UINT64  X3 __asm__("x3") = 0;
  register UINT64  X4 __asm__("x4") = 0;
  register UINT64  X5 __asm__("x5") = 0;
  register UINT64  X6 __asm__("x6") = 0;
  register UINT64  X7 __asm__("x7") = 0;

  __asm__ volatile (
    "smc #0\n"
    : "+r"(X0), "+r"(X1), "+r"(X2), "+r"(X3)
    : "r"(X4), "r"(X5), "r"(X6), "r"(X7)
    : "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory"
  );

  return X0;
}

STATIC
EFI_STATUS
MtkUfsDmeGet (
  IN  EDKII_UFS_HC_DRIVER_INTERFACE  *DriverInterface,
  IN  UINT32                         AttrArg1,
  OUT UINT32                         *Value
  )
{
  EDKII_UIC_COMMAND  Cmd;
  EFI_STATUS         Status;

  Cmd.Opcode = UFS_UIC_DME_GET;
  Cmd.Arg1   = AttrArg1;
  Cmd.Arg2   = 0;
  Cmd.Arg3   = 0;

  Status = DriverInterface->UfsExecUicCommand (DriverInterface, &Cmd);
  if (!EFI_ERROR (Status) && (Value != NULL)) {
    *Value = Cmd.Arg3;
  }

  return Status;
}

STATIC
EFI_STATUS
MtkUfsDmeSet (
  IN EDKII_UFS_HC_DRIVER_INTERFACE  *DriverInterface,
  IN UINT32                         AttrArg1,
  IN UINT32                         Value
  )
{
  EDKII_UIC_COMMAND  Cmd;

  Cmd.Opcode = UFS_UIC_DME_SET;
  Cmd.Arg1   = AttrArg1;
  Cmd.Arg2   = 0;
  Cmd.Arg3   = Value;

  return DriverInterface->UfsExecUicCommand (DriverInterface, &Cmd);
}

STATIC
EFI_STATUS
EFIAPI
MtkUfsHcPlatformCallback (
  IN     EFI_HANDLE                            ControllerHandle,
  IN     EDKII_UFS_HC_PLATFORM_CALLBACK_PHASE  CallbackPhase,
  IN OUT VOID                                  *CallbackData
  )
{
  EDKII_UFS_HC_DRIVER_INTERFACE  *DriverInterface;
  UINT32                         Val;
  UINT32                         Retry;
  UINT64                         SmcRetLow;
  UINT64                         SmcRetHigh;
  EFI_STATUS                     Status;

  DriverInterface = (EDKII_UFS_HC_DRIVER_INTERFACE *)CallbackData;

  switch (CallbackPhase) {
    case EdkiiUfsHcPreHce:
      // MT6789 LK's platform_quiesce() calls ufs_deinit(): POWEROFF_NOTIFY + ufs_reset_device_low(),
      // leaving the UFS 2.2 flash chip powered down and held in hardware reset (UFS_RST_N = LOW)
      // while leaving stale HCE=1/HCS.DP=1 in UFSHCI. Perform the exact MT6789 Linux kernel
      // (ufs-mediatek-mod.ko) bring-up sequence so the flash chip wakes cleanly!

      // 1. Stop any leftover rings and disable HCE before pulsing controller resets.
      MmioWrite32 ((UINTN)(MT6789_UFSHCI_BASE + UFSHCI_REG_IE), 0u);
      MmioWrite32 ((UINTN)(MT6789_UFSHCI_BASE + UFSHCI_REG_UTRLRSR), 0u);
      MmioWrite32 ((UINTN)(MT6789_UFSHCI_BASE + UFSHCI_REG_UTMRLRSR), 0u);
      if ((MmioRead32 ((UINTN)(MT6789_UFSHCI_BASE + UFSHCI_REG_HCE)) & BIT0) != 0u) {
        MmioWrite32 ((UINTN)(MT6789_UFSHCI_BASE + UFSHCI_REG_HCE), 0u);
        for (Retry = 0; Retry < 50u; Retry++) {
          if ((MmioRead32 ((UINTN)(MT6789_UFSHCI_BASE + UFSHCI_REG_HCE)) & BIT0) == 0u) {
            break;
          }
          MicroSecondDelay (1000);
        }
        MicroSecondDelay (5000);
      }

      // 2. Pulse MT6789 INFRACFG_AO UFS resets (hci_rst, crypto_rst, unipro_rst).
      MmioWrite32 ((UINTN)(MT6789_INFRACFG_AO_BASE + INFRACFG_AO_UFS_HCI_RST_SET), INFRACFG_AO_UFS_HCI_RST_BIT);
      MmioWrite32 ((UINTN)(MT6789_INFRACFG_AO_BASE + INFRACFG_AO_CRYPTO_RST_SET), INFRACFG_AO_CRYPTO_RST_BIT);
      MmioWrite32 ((UINTN)(MT6789_INFRACFG_AO_BASE + INFRACFG_AO_UNIPRO_RST_SET), INFRACFG_AO_UNIPRO_RST_BIT);
      MemoryFence ();
      MicroSecondDelay (110);
      MmioWrite32 ((UINTN)(MT6789_INFRACFG_AO_BASE + INFRACFG_AO_UNIPRO_RST_CLR), INFRACFG_AO_UNIPRO_RST_BIT);
      MmioWrite32 ((UINTN)(MT6789_INFRACFG_AO_BASE + INFRACFG_AO_CRYPTO_RST_CLR), INFRACFG_AO_CRYPTO_RST_BIT);
      MmioWrite32 ((UINTN)(MT6789_INFRACFG_AO_BASE + INFRACFG_AO_UFS_HCI_RST_CLR), INFRACFG_AO_UFS_HCI_RST_BIT);
      MemoryFence ();
      MicroSecondDelay (100);

      // 3. Disable auto-hibern8 (AHIT=0) and enable UFS refclk output (REG_UFS_XOUFS_CTRL |= BIT7).
      MmioWrite32 ((UINTN)(MT6789_UFSHCI_BASE + UFSHCI_REG_AHIT), 0u);
      MmioOr32 ((UINTN)(MT6789_UFSHCI_BASE + UFSHCI_REG_XOUFS_CTRL), UFSHCI_XOUFS_REFCLK_CTRL);
      MemoryFence ();

      // 4. Pulse UFS_RST_N LOW -> HIGH via BL31 ATF SMC64 (MTK_SIP_KERNEL_UFS_CONTROL).
      SmcRetLow = MtkUfsCallSmc (MTK_SIP_KERNEL_UFS_CONTROL, UFS_MTK_SIP_DEVICE_RESET, 0ULL);
      MicroSecondDelay (15);
      SmcRetHigh = MtkUfsCallSmc (MTK_SIP_KERNEL_UFS_CONTROL, UFS_MTK_SIP_DEVICE_RESET, 1ULL);
      MicroSecondDelay (15000);

      DEBUG ((
        DEBUG_INFO,
        "MtkUfsHcDxe: PreHce done (SMC rst low=0x%lx high=0x%lx, XOUFS=0x%08x)\n",
        SmcRetLow,
        SmcRetHigh,
        MmioRead32 ((UINTN)(MT6789_UFSHCI_BASE + UFSHCI_REG_XOUFS_CTRL))
      ));
      return EFI_SUCCESS;

    case EdkiiUfsHcPostHce:
      // Re-ensure AHIT=0, refclk enabled, stale IS cleared, and UFSHCI status bits enabled.
      MmioWrite32 ((UINTN)(MT6789_UFSHCI_BASE + UFSHCI_REG_AHIT), 0u);
      MmioOr32 ((UINTN)(MT6789_UFSHCI_BASE + UFSHCI_REG_XOUFS_CTRL), UFSHCI_XOUFS_REFCLK_CTRL);
      Val = MmioRead32 ((UINTN)(MT6789_UFSHCI_BASE + UFSHCI_REG_IS));
      if (Val != 0u) {
        MmioWrite32 ((UINTN)(MT6789_UFSHCI_BASE + UFSHCI_REG_IS), Val);
      }
      MmioWrite32 ((UINTN)(MT6789_UFSHCI_BASE + UFSHCI_REG_IE), 0x00030E75u);
      MemoryFence ();
      DEBUG ((
        DEBUG_INFO,
        "MtkUfsHcDxe: PostHce HCS=0x%08x HCE=0x%08x IS=0x%08x\n",
        MmioRead32 ((UINTN)(MT6789_UFSHCI_BASE + UFSHCI_REG_HCS)),
        MmioRead32 ((UINTN)(MT6789_UFSHCI_BASE + UFSHCI_REG_HCE)),
        MmioRead32 ((UINTN)(MT6789_UFSHCI_BASE + UFSHCI_REG_IS))
      ));
      return EFI_SUCCESS;

    case EdkiiUfsHcPreLinkStartup:
      if ((DriverInterface == NULL) || (DriverInterface->UfsExecUicCommand == NULL)) {
        return EFI_INVALID_PARAMETER;
      }

      // Exact MediaTek pre-link UniPro sequence (verified from MT6789 ufs-mediatek-mod.ko):
      // 1. Disable UniPro LPM (0xD0A8 = 0)
      Status = MtkUfsDmeSet (DriverInterface, UFS_ATTR_VS_UNIPRO_LPM, 0u);
      if (EFI_ERROR (Status)) {
        DEBUG ((DEBUG_WARN, "MtkUfsHcDxe: DME_SET(0xD0A8, 0) returned %r\n", Status));
      }

      // 2. Disable PA_Local_TX_LCC_Enable (0x155E = 0) — required on MTK UniPro
      Status = MtkUfsDmeSet (DriverInterface, UFS_ATTR_PA_LOCAL_TX_LCC_EN, 0u);
      if (EFI_ERROR (Status)) {
        DEBUG ((DEBUG_WARN, "MtkUfsHcDxe: DME_SET(0x155E, 0) returned %r\n", Status));
      }

      // 3. Clear BIT6 in VS_SAVEPOWERCONTROL (0xD0A6) before link startup
      Val    = 0;
      Status = MtkUfsDmeGet (DriverInterface, UFS_ATTR_VS_SAVEPWR_CTRL, &Val);
      if (!EFI_ERROR (Status)) {
        Status = MtkUfsDmeSet (DriverInterface, UFS_ATTR_VS_SAVEPWR_CTRL, Val & ~BIT6);
      }
      if (EFI_ERROR (Status)) {
        DEBUG ((DEBUG_WARN, "MtkUfsHcDxe: VS_SAVEPWR_CTRL update returned %r\n", Status));
      }

      DEBUG ((DEBUG_INFO, "MtkUfsHcDxe: PreLinkStartup complete.\n"));
      return EFI_SUCCESS;

    case EdkiiUfsHcPostLinkStartup:
      if ((DriverInterface != NULL) && (DriverInterface->UfsExecUicCommand != NULL)) {
        UINT32  TxLanes = 1u;
        UINT32  RxLanes = 1u;
        UINT32  MaxGear = 3u;
        UINT32  Upmcrs  = 0u;

        Val = 0;
        if (!EFI_ERROR (MtkUfsDmeGet (DriverInterface, UFS_ATTR_VS_DEBUG_CTRL, &Val))) {
          MtkUfsDmeSet (DriverInterface, UFS_ATTR_VS_DEBUG_CTRL, Val & ~BIT5);
        }

        // Switch UniPro link from slow PWM-G1 (~0.5 MB/s) to Fast High-Speed HS-G3 Rate B
        // (~300-500 MB/s, exact sequence from MT6789 lk_raw.bin ufshcd_uic_pwr_ctrl 0x33140..0x3331c)
        // so large Windows 11 boot.wim / OS reads complete in ~2 seconds instead of 18+ minutes!
        if (!EFI_ERROR (MtkUfsDmeGet (DriverInterface, UFS_ATTR_PA_CONN_TX_LANES, &Val)) && (Val >= 1u) && (Val <= 2u)) {
          TxLanes = Val;
        }
        if (!EFI_ERROR (MtkUfsDmeGet (DriverInterface, UFS_ATTR_PA_CONN_RX_LANES, &Val)) && (Val >= 1u) && (Val <= 2u)) {
          RxLanes = Val;
        }
        if (!EFI_ERROR (MtkUfsDmeGet (DriverInterface, UFS_ATTR_PA_MAX_RX_HS_GEAR, &Val)) && (Val >= 1u) && (Val <= 3u)) {
          MaxGear = Val;
        }

        MtkUfsDmeSet (DriverInterface, UFS_ATTR_PA_TX_TERMINATION, 1u);
        MtkUfsDmeSet (DriverInterface, UFS_ATTR_PA_RX_TERMINATION, 1u);
        MtkUfsDmeSet (DriverInterface, UFS_ATTR_PA_TX_GEAR, MaxGear);
        MtkUfsDmeSet (DriverInterface, UFS_ATTR_PA_RX_GEAR, MaxGear);
        MtkUfsDmeSet (DriverInterface, UFS_ATTR_PA_ACTIVE_TX_LANES, TxLanes);
        MtkUfsDmeSet (DriverInterface, UFS_ATTR_PA_ACTIVE_RX_LANES, RxLanes);
        MtkUfsDmeSet (DriverInterface, UFS_ATTR_PA_HS_SERIES, 2u); // Rate B
        // Set JEDEC DL FC0/TC0/AFC0 protection timeouts before FAST_MODE switch
        MtkUfsDmeSet (DriverInterface, 0x15B00000u, 0x1FFFu);
        MtkUfsDmeSet (DriverInterface, 0x15B10000u, 0xFFFFu);
        MtkUfsDmeSet (DriverInterface, 0x15B20000u, 0x7FFFu);
        MtkUfsDmeSet (DriverInterface, 0x15B30000u, 0x1FFFu);
        MtkUfsDmeSet (DriverInterface, 0x15B40000u, 0xFFFFu);
        MtkUfsDmeSet (DriverInterface, 0x15B50000u, 0x7FFFu);

        // Clear stale UPMS bit, trigger FAST_MODE (0x11), and wait for IS.UPMS completion
        MmioWrite32 ((UINTN)(MT6789_UFSHCI_BASE + UFSHCI_REG_IS), UFSHCI_IS_UPMS);
        MemoryFence ();
        Status = MtkUfsDmeSet (DriverInterface, UFS_ATTR_PA_PWR_MODE, 0x11u);
        if (!EFI_ERROR (Status)) {
          for (Retry = 0; Retry < 500u; Retry++) {
            if ((MmioRead32 ((UINTN)(MT6789_UFSHCI_BASE + UFSHCI_REG_IS)) & UFSHCI_IS_UPMS) != 0u) {
              MmioWrite32 ((UINTN)(MT6789_UFSHCI_BASE + UFSHCI_REG_IS), UFSHCI_IS_UPMS);
              break;
            }
            MicroSecondDelay (1000);
          }
          Upmcrs = (MmioRead32 ((UINTN)(MT6789_UFSHCI_BASE + UFSHCI_REG_HCS)) >> 8) & 0x7u;
        }

        DEBUG ((
          DEBUG_INFO,
          "MtkUfsHcDxe: HS-G%u Rate-B (%uT/%uR) switch Status=%r UPMCRS=%u HCS=0x%08x\n",
          MaxGear,
          TxLanes,
          RxLanes,
          Status,
          Upmcrs,
          MmioRead32 ((UINTN)(MT6789_UFSHCI_BASE + UFSHCI_REG_HCS))
        ));
      }
      return EFI_SUCCESS;

    default:
      return EFI_SUCCESS;
  }
}

STATIC EDKII_UFS_HC_PLATFORM_PROTOCOL  mMtkUfsHcPlatformProtocol = {
  EDKII_UFS_HC_PLATFORM_PROTOCOL_VERSION,
  NULL,
  MtkUfsHcPlatformCallback,
  EdkiiUfsCardRefClkFreq26Mhz,
  FALSE,
  FALSE
};

EFI_STATUS
EFIAPI
MtkUfsHostControllerDxeEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  UINT32      Cg2Sta;
  UINT32      Strap;
  UINT32      Cap;
  UINT32      Ver;
  UINT32      Hcs;
  UINT32      Hce;
  EFI_HANDLE  Handle;
  EFI_STATUS  Status;

  // Ungate MT6789 TOPCKGEN (ufs_sel + aes_ufsfde_sel) and INFRACFG_AO (ifrao_ufs + unipro + aes)
  // BEFORE touching 0x11270000 so AXI reads never stall the bus.
  MmioWrite32 ((UINTN)(MT6789_TOPCKGEN_BASE + TOPCKGEN_CLK_CFG_9_CLR), TOPCKGEN_UFS_GATE_MASK);
  MmioWrite32 ((UINTN)(MT6789_TOPCKGEN_BASE + TOPCKGEN_CLK_CFG_UPDATE1), TOPCKGEN_UFS_UPD_MASK);
  MmioWrite32 ((UINTN)(MT6789_INFRACFG_AO_BASE + INFRACFG_AO_CG2_CLR), INFRACFG_AO_UFS_CG_MASK);
  MemoryFence ();
  MicroSecondDelay (50);
  Cg2Sta = MmioRead32 ((UINTN)(MT6789_INFRACFG_AO_BASE + INFRACFG_AO_CG2_STA));
  Strap  = MmioRead32 ((UINTN)MT6789_BOOT_DEV_STRAP_REG);

  DEBUG ((
    DEBUG_INFO,
    "MtkUfsHcDxe: INFRACFG_AO CG2_STA=0x%08x BOOT_STRAP=0x%08x\n",
    Cg2Sta,
    Strap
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

  // On eMMC-only MT6789 devices, BOOT_STRAP BIT10 is 1 (eMMC) and UFSHCI is uninitialized/unpowered;
  // exit cleanly so MsdcDxe handles eMMC/microSD without interference.
  if ((Cap == 0u) || (Cap == 0xFFFFFFFFu) || (Ver == 0u) || (Ver == 0xFFFFFFFFu) ||
      (((Strap & MT6789_BOOT_DEV_EMMC_BIT) != 0u) && ((Hce & BIT0) == 0u)))
  {
    DEBUG ((DEBUG_WARN, "MtkUfsHcDxe: Non-UFS MT6789 device detected, skipping UFS.\n"));
    return EFI_UNSUPPORTED;
  }

  // Install EDKII_UFS_HC_PLATFORM_PROTOCOL with full MT6789 PreHce / PreLinkStartup callbacks
  // (re-asserts/releases UFS_RST_N via BL31 SMC 0xC2000276 after LK's ufs_deinit(), resets HCI,
  // configures UniPro attributes, and runs clean DME_LINKSTARTUP).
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

  DEBUG ((DEBUG_INFO, "MtkUfsHcDxe: Installed UFS HC + MT6789 Platform Callback cleanly.\n"));
  return EFI_SUCCESS;
}
