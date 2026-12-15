/**
 * DynamicMtkFbDxe - Universal MediaTek MT6789 (Helio G99) OVL0 GOP Driver
 *
 * Reads the active framebuffer base address, resolution, stride, and pixel
 * format directly from the MT6789 Display Overlay (disp_ovl0 @ 0x14005000,
 * with fallback to disp_ovl0_2l @ 0x14006000) initialized by the vendor LK
 * bootloader. Dynamically maps and reserves that physical region as
 * EfiReservedMemoryType BEFORE RamManagerDxe runs, so a single UEFI binary
 * works across EVERY Helio G99 panel (1080x2460, 1088x2400, 1088x2408,
 * 1200x2000, 1080x2340, etc.) without any hardcoded display parameters.
 *
 * SPDX-License-Identifier: BSD-2-Clause-Patent
 */

#include <Uefi.h>

#include <Library/ArmLib.h>
#include <Library/ArmMmuLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/FrameBufferBltLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/MemoryMapHelperLib.h>
#include <Library/UefiBootServicesTableLib.h>

#include <Configuration/BootDevices.h>

// Verified MT6789 OVL0 register offsets (disp_ovl0 @ 0x14005000)
#define OVL_ENABLE                0x00Cu
#define OVL_ROI_SIZE              0x020u
#define OVL_SOURCE_ENABLE         0x02Cu
#define OVL_LAYER_CONTROL         0x030u
#define OVL_LAYER_SIZE            0x038u
#define OVL_LAYER_PITCH           0x044u
#define OVL_LAYER_ADDRESS         0xF40u
#define OVL_LAYER_ADDRESS_MSB     0xF4Cu
#define OVL_LAYER_STRIDE          0x020u
#define OVL_LAYER_COUNT           4u

#define OVL_LAYER_CONSTANT_COLOR  BIT28
#define OVL_LAYER_RGB_SWAP        BIT24
#define OVL_FORMAT_MASK           0x0000F000u
#define OVL_FORMAT_SHIFT          12u

typedef struct {
  EFI_PHYSICAL_ADDRESS  BaseAddress;
  UINT64                BufferSize;
  UINT32                Width;
  UINT32                Height;
  UINT32                PixelsPerScanLine;
  UINT32                BytesPerPixel;
  BOOLEAN               RgbSwap;
} MTK_OVL_FB_INFO;

STATIC FRAME_BUFFER_CONFIGURE *mFrameBufferConfig = NULL;

STATIC
EFI_STATUS
EFIAPI
DynamicFbQueryMode (
  IN  EFI_GRAPHICS_OUTPUT_PROTOCOL          *This,
  IN  UINT32                                 ModeNumber,
  OUT UINTN                                 *SizeOfInfo,
  OUT EFI_GRAPHICS_OUTPUT_MODE_INFORMATION **Info)
{
  EFI_STATUS Status;

  if (This == NULL || SizeOfInfo == NULL || Info == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  if (ModeNumber >= This->Mode->MaxMode) {
    return EFI_INVALID_PARAMETER;
  }

  Status = gBS->AllocatePool (
                  EfiBootServicesData,
                  sizeof (EFI_GRAPHICS_OUTPUT_MODE_INFORMATION),
                  (VOID **)Info
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  *SizeOfInfo = sizeof (EFI_GRAPHICS_OUTPUT_MODE_INFORMATION);
  CopyMem (*Info, This->Mode->Info, sizeof (EFI_GRAPHICS_OUTPUT_MODE_INFORMATION));
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
DynamicFbSetMode (
  IN EFI_GRAPHICS_OUTPUT_PROTOCOL *This,
  IN UINT32                        ModeNumber)
{
  if (This == NULL || ModeNumber >= This->Mode->MaxMode) {
    return EFI_INVALID_PARAMETER;
  }
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
DynamicFbGopBlt (
  IN EFI_GRAPHICS_OUTPUT_PROTOCOL      *This,
  IN EFI_GRAPHICS_OUTPUT_BLT_PIXEL     *BltBuffer,
  IN EFI_GRAPHICS_OUTPUT_BLT_OPERATION  BltOperation OPTIONAL,
  IN UINTN                              SourceX,
  IN UINTN                              SourceY,
  IN UINTN                              DestinationX,
  IN UINTN                              DestinationY,
  IN UINTN                              Width,
  IN UINTN                              Height,
  IN UINTN                              Delta OPTIONAL)
{
  EFI_STATUS Status;
  EFI_TPL    Tpl;

  Tpl = gBS->RaiseTPL (TPL_NOTIFY);

  Status = FrameBufferBlt (
             mFrameBufferConfig,
             BltBuffer,
             BltOperation,
             SourceX,
             SourceY,
             DestinationX,
             DestinationY,
             Width,
             Height,
             Delta
             );

  if (!EFI_ERROR (Status) && BltOperation != EfiBltVideoToBltBuffer && Height > 0) {
    UINTN StrideBytes = This->Mode->Info->PixelsPerScanLine * 4;
    if (This->Mode->Info->PixelFormat == PixelBitMask &&
        This->Mode->Info->PixelInformation.RedMask == 0x0000F800) {
      StrideBytes = This->Mode->Info->PixelsPerScanLine * 2;
    } else if (This->Mode->Info->PixelFormat == PixelBitMask &&
               (This->Mode->Info->PixelInformation.RedMask == 0x00FF0000 ||
                This->Mode->Info->PixelInformation.BlueMask == 0x00FF0000)) {
      StrideBytes = This->Mode->Info->PixelsPerScanLine * 3;
    }
    UINTN DirtyOffset = DestinationY * StrideBytes;
    UINTN DirtyBytes  = Height * StrideBytes;
    if (DirtyOffset + DirtyBytes <= This->Mode->FrameBufferSize) {
      WriteBackDataCacheRange (
        (VOID *)(UINTN)(This->Mode->FrameBufferBase + DirtyOffset),
        DirtyBytes
        );
    }
  }

  gBS->RestoreTPL (Tpl);
  return Status;
}

STATIC EFI_GRAPHICS_OUTPUT_PROTOCOL mFrameBuffer = {
  DynamicFbQueryMode,
  DynamicFbSetMode,
  DynamicFbGopBlt,
  NULL
};

STATIC
BOOLEAN
ProbeOvlBlock (
  IN  EFI_PHYSICAL_ADDRESS  OvlBase,
  IN  UINT32                LayerCount,
  OUT MTK_OVL_FB_INFO      *FbInfo)
{
  UINT32 EnableReg;
  UINT32 SrcEnable;
  UINT32 RoiReg;

  EnableReg = MmioRead32 (OvlBase + OVL_ENABLE);
  SrcEnable = MmioRead32 (OvlBase + OVL_SOURCE_ENABLE);
  RoiReg    = MmioRead32 (OvlBase + OVL_ROI_SIZE);

  DEBUG ((
    EFI_D_WARN,
    "DynamicMtkFbDxe: OVL@0x%llx EN=0x%x SRC=0x%x ROI=%ux%u\n",
    OvlBase,
    EnableReg,
    SrcEnable,
    RoiReg & 0xFFFFu,
    (RoiReg >> 16) & 0xFFFFu
    ));

  if ((EnableReg & 1u) == 0 || SrcEnable == 0) {
    return FALSE;
  }

  for (UINT32 Layer = 0; Layer < LayerCount; Layer++) {
    if ((SrcEnable & (1u << Layer)) == 0) {
      continue;
    }

    UINT32 Offset   = Layer * OVL_LAYER_STRIDE;
    UINT32 Ctrl     = MmioRead32 (OvlBase + OVL_LAYER_CONTROL + Offset);
    UINT32 SizeReg  = MmioRead32 (OvlBase + OVL_LAYER_SIZE + Offset);
    UINT32 PitchReg = MmioRead32 (OvlBase + OVL_LAYER_PITCH + Offset);
    UINT32 AddrLo   = MmioRead32 (OvlBase + OVL_LAYER_ADDRESS + Offset);
    UINT32 AddrHi   = MmioRead32 (OvlBase + OVL_LAYER_ADDRESS_MSB + Offset) & 0xFu;

    UINT32 Width  = SizeReg & 0xFFFFu;
    UINT32 Height = (SizeReg >> 16) & 0xFFFFu;
    UINT32 Pitch  = PitchReg & 0xFFFFu;
    UINT64 Addr   = (((UINT64)AddrHi) << 32) | (UINT64)AddrLo;

    if (Width < 320 || Height < 320 || Addr < 0x40000000ULL) {
      continue;
    }

    // Clear constant-color (BIT28) and per-pixel alpha blending (BIT8), force full opacity (0xFF)
    // so EDK2 FrameBufferBltLib pixels with alpha=0x00 render visibly instead of black (edk2-mtk #6)
    UINT32 CleanCtrl = (Ctrl & ~(OVL_LAYER_CONSTANT_COLOR | BIT8 | 0xFFu)) | 0xFFu;
    if (CleanCtrl != Ctrl) {
      MmioWrite32 (OvlBase + OVL_LAYER_CONTROL + Offset, CleanCtrl);
    }

    UINT32 Format = (Ctrl & OVL_FORMAT_MASK) >> OVL_FORMAT_SHIFT;
    UINT32 Bpp;
    switch (Format) {
      case 0:  Bpp = 2; break; // RGB565
      case 1:  Bpp = 3; break; // RGB888
      default: Bpp = 4; break; // XRGB8888 / ARGB8888
    }

    UINT32 PixelsPerScanLine = Width;
    if (Pitch >= Width * Bpp && (Pitch % Bpp) == 0) {
      PixelsPerScanLine = Pitch / Bpp;
    } else if (Pitch < Width * Bpp) {
      Pitch = Width * Bpp;
    }

    FbInfo->BaseAddress       = (EFI_PHYSICAL_ADDRESS)Addr;
    FbInfo->Width             = Width;
    FbInfo->Height            = Height;
    FbInfo->PixelsPerScanLine = PixelsPerScanLine;
    FbInfo->BytesPerPixel     = Bpp;
    FbInfo->BufferSize        = (UINT64)Pitch * (UINT64)Height;
    FbInfo->RgbSwap           = ((Ctrl & OVL_LAYER_RGB_SWAP) != 0);

    DEBUG ((
      EFI_D_WARN,
      "DynamicMtkFbDxe: Layer %u -> FB=0x%llx %ux%u stride=%u bpp=%u rgbSwap=%u size=0x%llx\n",
      Layer,
      FbInfo->BaseAddress,
      FbInfo->Width,
      FbInfo->Height,
      FbInfo->PixelsPerScanLine,
      FbInfo->BytesPerPixel,
      FbInfo->RgbSwap ? 1u : 0u,
      FbInfo->BufferSize
      ));
    return TRUE;
  }

  return FALSE;
}

STATIC
EFI_STATUS
MapAndReserveFrameBuffer (
  IN EFI_PHYSICAL_ADDRESS  BaseAddress,
  IN UINT64                BufferSize)
{
  EFI_STATUS                       Status;
  EFI_PHYSICAL_ADDRESS             MapBase;
  EFI_PHYSICAL_ADDRESS             MapEnd;
  UINT64                           MapLen;
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR  GcdDesc;
  EFI_PHYSICAL_ADDRESS             AllocAddr;

  MapBase = BaseAddress & ~(EFI_PHYSICAL_ADDRESS)0xFFFULL;
  MapEnd  = ALIGN_VALUE (BaseAddress + BufferSize, SIZE_4KB);
  MapLen  = MapEnd - MapBase;

  // MemoryMapLib probes disp_ovl0 before MMU init and maps "Display Reserved" as
  // WRITE_THROUGH + EfiReservedMemoryType. If already covered, avoid touching live TTBR0.
  EFI_MEMORY_REGION_DESCRIPTOR EarlyFb;
  ZeroMem (&EarlyFb, sizeof (EarlyFb));
  if (!EFI_ERROR (LocateMemoryRegionByName ("Display Reserved", &EarlyFb)) &&
      EarlyFb.Address != 0 &&
      MapBase >= EarlyFb.Address &&
      MapEnd <= EarlyFb.Address + EarlyFb.Length) {
    DEBUG ((EFI_D_WARN, "DynamicMtkFbDxe: FB 0x%llx..0x%llx already mapped & reserved by SEC\n", MapBase, MapEnd));
    return EFI_SUCCESS;
  }

  Status = gDS->GetMemorySpaceDescriptor (MapBase, &GcdDesc);
  if (EFI_ERROR (Status) || GcdDesc.GcdMemoryType == EfiGcdMemoryTypeNonExistent) {
    Status = gDS->AddMemorySpace (
                    EfiGcdMemoryTypeSystemMemory,
                    MapBase,
                    MapLen,
                    EFI_MEMORY_UC | EFI_MEMORY_WC | EFI_MEMORY_WT | EFI_MEMORY_WB
                    );
    if (EFI_ERROR (Status) && Status != EFI_ACCESS_DENIED) {
      DEBUG ((EFI_D_ERROR, "DynamicMtkFbDxe: AddMemorySpace(0x%llx, 0x%llx) failed: %r\n", MapBase, MapLen, Status));
    }
  }

  Status = ArmSetMemoryAttributes (
             MapBase,
             MapLen,
             EFI_MEMORY_WT,
             0
             );
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "DynamicMtkFbDxe: ArmSetMemoryAttributes failed: %r\n", Status));
  }

  Status = gDS->SetMemorySpaceAttributes (MapBase, MapLen, EFI_MEMORY_WT);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_WARN, "DynamicMtkFbDxe: SetMemorySpaceAttributes returned: %r\n", Status));
  }

  // Reserve FB pages so RamManagerDxe never marks active display memory as EfiConventionalMemory
  AllocAddr = MapBase;
  Status = gBS->AllocatePages (
                  AllocateAddress,
                  EfiReservedMemoryType,
                  EFI_SIZE_TO_PAGES (MapLen),
                  &AllocAddr
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_WARN, "DynamicMtkFbDxe: AllocatePages(Reserved, 0x%llx) returned: %r\n", MapBase, Status));
  }

  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
RegisterDynamicMtkFb (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE *SystemTable)
{
  EFI_STATUS                    Status;
  EFI_MEMORY_REGION_DESCRIPTOR  OvlRegion;
  MTK_OVL_FB_INFO               FbInfo;
  BOOLEAN                       Found = FALSE;
  UINTN                         BltConfigSize = 0;

  ZeroMem (&FbInfo, sizeof (FbInfo));

  // 1. Probe primary disp_ovl0 (0x14005000)
  ZeroMem (&OvlRegion, sizeof (OvlRegion));
  if (!EFI_ERROR (LocateMemoryRegionByName ("Display OVL", &OvlRegion)) && OvlRegion.Address != 0) {
    Found = ProbeOvlBlock (OvlRegion.Address, OVL_LAYER_COUNT, &FbInfo);
  }

  // 2. Fallback to disp_ovl0_2l (0x14006000) if LK drew logo on 2-layer OVL
  if (!Found) {
    ZeroMem (&OvlRegion, sizeof (OvlRegion));
    if (!EFI_ERROR (LocateMemoryRegionByName ("Display OVL 2L", &OvlRegion)) && OvlRegion.Address != 0) {
      Found = ProbeOvlBlock (OvlRegion.Address, 2u, &FbInfo);
    }
  }

  if (!Found) {
    DEBUG ((EFI_D_ERROR, "DynamicMtkFbDxe: No active OVL0/OVL0_2L framebuffer layer found!\n"));
    return EFI_NOT_FOUND;
  }

  // 3. Map & reserve framebuffer physical memory before RamManagerDxe runs
  MapAndReserveFrameBuffer (FbInfo.BaseAddress, FbInfo.BufferSize);

  // 4. Allocate GOP structures
  Status = gBS->AllocatePool (
                  EfiBootServicesData,
                  sizeof (EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE),
                  (VOID **)&mFrameBuffer.Mode
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }
  ZeroMem (mFrameBuffer.Mode, sizeof (EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE));

  Status = gBS->AllocatePool (
                  EfiBootServicesData,
                  sizeof (EFI_GRAPHICS_OUTPUT_MODE_INFORMATION),
                  (VOID **)&mFrameBuffer.Mode->Info
                  );
  if (EFI_ERROR (Status)) {
    gBS->FreePool (mFrameBuffer.Mode);
    return Status;
  }
  ZeroMem (mFrameBuffer.Mode->Info, sizeof (EFI_GRAPHICS_OUTPUT_MODE_INFORMATION));

  // 5. Populate GOP Mode & Info directly from live hardware state
  mFrameBuffer.Mode->MaxMode         = 1;
  mFrameBuffer.Mode->Mode            = 0;
  mFrameBuffer.Mode->SizeOfInfo      = sizeof (EFI_GRAPHICS_OUTPUT_MODE_INFORMATION);
  mFrameBuffer.Mode->FrameBufferBase = FbInfo.BaseAddress;
  mFrameBuffer.Mode->FrameBufferSize = FbInfo.BufferSize;

  mFrameBuffer.Mode->Info->Version              = 0;
  mFrameBuffer.Mode->Info->HorizontalResolution = FbInfo.Width;
  mFrameBuffer.Mode->Info->VerticalResolution   = FbInfo.Height;
  mFrameBuffer.Mode->Info->PixelsPerScanLine    = FbInfo.PixelsPerScanLine;

  if (FbInfo.BytesPerPixel == 4) {
    mFrameBuffer.Mode->Info->PixelFormat = FbInfo.RgbSwap
      ? PixelRedGreenBlueReserved8BitPerColor
      : PixelBlueGreenRedReserved8BitPerColor;
  } else if (FbInfo.BytesPerPixel == 3) {
    mFrameBuffer.Mode->Info->PixelFormat                   = PixelBitMask;
    mFrameBuffer.Mode->Info->PixelInformation.RedMask      = FbInfo.RgbSwap ? 0x000000FF : 0x00FF0000;
    mFrameBuffer.Mode->Info->PixelInformation.GreenMask    = 0x0000FF00;
    mFrameBuffer.Mode->Info->PixelInformation.BlueMask     = FbInfo.RgbSwap ? 0x00FF0000 : 0x000000FF;
    mFrameBuffer.Mode->Info->PixelInformation.ReservedMask = 0x00000000;
  } else {
    mFrameBuffer.Mode->Info->PixelFormat                   = PixelBitMask;
    mFrameBuffer.Mode->Info->PixelInformation.RedMask      = 0x0000F800;
    mFrameBuffer.Mode->Info->PixelInformation.GreenMask    = 0x000007E0;
    mFrameBuffer.Mode->Info->PixelInformation.BlueMask     = 0x0000001F;
    mFrameBuffer.Mode->Info->PixelInformation.ReservedMask = 0x00000000;
  }

  // 6. Configure FrameBufferBltLib
  FrameBufferBltConfigure (
    (VOID *)(UINTN)FbInfo.BaseAddress,
    mFrameBuffer.Mode->Info,
    NULL,
    &BltConfigSize
    );

  mFrameBufferConfig = AllocatePool (BltConfigSize);
  if (mFrameBufferConfig == NULL) {
    gBS->FreePool (mFrameBuffer.Mode->Info);
    gBS->FreePool (mFrameBuffer.Mode);
    return EFI_OUT_OF_RESOURCES;
  }

  Status = FrameBufferBltConfigure (
             (VOID *)(UINTN)FbInfo.BaseAddress,
             mFrameBuffer.Mode->Info,
             mFrameBufferConfig,
             &BltConfigSize
             );
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "DynamicMtkFbDxe: FrameBufferBltConfigure failed: %r\n", Status));
    FreePool (mFrameBufferConfig);
    gBS->FreePool (mFrameBuffer.Mode->Info);
    gBS->FreePool (mFrameBuffer.Mode);
    return Status;
  }

  // Clear stale vendor logo so UEFI console/menu renders cleanly
  ZeroMem ((VOID *)(UINTN)FbInfo.BaseAddress, (UINTN)FbInfo.BufferSize);
  WriteBackDataCacheRange ((VOID *)(UINTN)FbInfo.BaseAddress, (UINTN)FbInfo.BufferSize);

  // 7. Install GOP + DevicePath
  Status = gBS->InstallMultipleProtocolInterfaces (
                  &ImageHandle,
                  &gEfiDevicePathProtocolGuid,
                  &DisplayDevicePath,
                  &gEfiGraphicsOutputProtocolGuid,
                  &mFrameBuffer,
                  NULL
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "DynamicMtkFbDxe: InstallMultipleProtocolInterfaces failed: %r\n", Status));
    ASSERT_EFI_ERROR (Status);
  }

  return EFI_SUCCESS;
}
