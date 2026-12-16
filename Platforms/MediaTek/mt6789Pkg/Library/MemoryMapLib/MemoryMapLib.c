#include <Library/IoLib.h>
#include <Library/MemoryMapLib.h>

#define MTK_OVL0_BASE       0x14005000ULL
#define MTK_OVL0_2L_BASE    0x14006000ULL
#define OVL_EN_OFF          0x00Cu
#define OVL_SRC_CON_OFF     0x02Cu
#define OVL_L_CON_OFF       0x030u
#define OVL_L_SRC_SIZE_OFF  0x038u
#define OVL_L_PITCH_OFF     0x044u
#define OVL_L_ADDR_OFF      0xF40u
#define OVL_L_ADDR_MSB_OFF  0xF4Cu
#define OVL_L_STRIDE        0x020u

STATIC BOOLEAN mDynamicFbProbed = FALSE;

STATIC
EFI_MEMORY_REGION_DESCRIPTOR
gMemoryDescriptor[] = {
  // Name, Address, Length, HobOption, ResourceType, ResourceAttribute, MemoryType, ArmAttribute

  // DDR Regions (Universal MT6789 SoC Map — total RAM auto-sized via EMI in RamManagerLib;
  // "Display Reserved" is dynamically patched below from live disp_ovl0 before MMU init!)
  {"UEFI FD",            0x50000000, 0x00200000, AddMem, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK},
  {"UEFI Stack",         0x50200000, 0x00040000, AddMem, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK},
  {"DXE Heap",           0x50280000, 0x03C00000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv,   WRITE_BACK},
  {"BL31",               0x48200000, 0x00200000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_BACK},
  {"TrustZone Mem",      0x70000000, 0x06000000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_BACK},
  {"TZ GZ MCUPM Rsvd",   0x7D000000, 0x03000000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_BACK},
  {"SCP IPC",            0x8F000000, 0x005A0000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_BACK},
  {"SSPM IPC",           0x9F560000, 0x00110000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_BACK},
  {"SSPM Mem",           0x9FE70000, 0x00180000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_BACK},
  {"SCP Mem",            0xBF800000, 0x00400000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_BACK},
  {"ATF Log",            0xBFE00000, 0x00200000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_BACK},
  {"Display Reserved",   0xFE000000, 0x01000000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_THROUGH},

  // Register Regions (Universal MT6789 Peripheral MMIO)
  {"GIC Distributor",    0x0C000000, 0x00040000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE},
  {"GIC Redistributors", 0x0C040000, 0x00200000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE},
  {"Top Ck Gen",         0x10000000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE},
  {"Infra Cfg AO",       0x10001000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE},
  {"Pinctrl",            0x10005000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE},
  {"WatchDog Timer",     0x10007000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE},
  {"AP Mixed",           0x1000C000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE},
  {"Keypad",             0x10010000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE},
  {"PMIC Wrapper",       0x10026000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE},
  {"EMI",                0x10219000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE},
  {"UART-0",             0x11002000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE},
  {"MSDC-0",             0x11230000, 0x00010000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE},
  {"MSDC-1",             0x11240000, 0x00010000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE},
  {"UFSHCI",             0x11270000, 0x00003000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE},
  {"MSDC Top-1",         0x11EF0000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE},
  {"MSDC Top-0",         0x11F50000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE},
  {"Display OVL",        0x14005000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE},
  {"Display OVL 2L",     0x14006000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO,   NS_DEVICE}
};

STATIC
BOOLEAN
ProbeOvlFrameBufferEarly (
  IN  UINT64  OvlBase,
  IN  UINT32  LayerCount,
  OUT UINT64 *OutBase,
  OUT UINT64 *OutLength)
{
  UINT32 En  = MmioRead32 (OvlBase + OVL_EN_OFF);
  UINT32 Src = MmioRead32 (OvlBase + OVL_SRC_CON_OFF);

  if ((En & 1u) == 0 || Src == 0) {
    return FALSE;
  }

  for (UINT32 Layer = 0; Layer < LayerCount; Layer++) {
    if ((Src & (1u << Layer)) == 0) {
      continue;
    }

    UINT32 Off    = Layer * OVL_L_STRIDE;
    UINT32 Ctrl   = MmioRead32 (OvlBase + OVL_L_CON_OFF + Off);
    UINT32 Size   = MmioRead32 (OvlBase + OVL_L_SRC_SIZE_OFF + Off);
    UINT32 Pitch  = MmioRead32 (OvlBase + OVL_L_PITCH_OFF + Off) & 0xFFFFu;
    UINT32 AddrLo = MmioRead32 (OvlBase + OVL_L_ADDR_OFF + Off);
    UINT32 AddrHi = MmioRead32 (OvlBase + OVL_L_ADDR_MSB_OFF + Off) & 0xFu;

    UINT32 Width  = Size & 0xFFFFu;
    UINT32 Height = (Size >> 16) & 0xFFFFu;
    UINT64 Addr   = (((UINT64)AddrHi) << 32) | (UINT64)AddrLo;

    if (Width < 320 || Height < 320 || Addr < 0x40000000ULL) {
      continue;
    }

    // Disable OVL per-pixel alpha blending (BIT8) & constant-color (BIT28) so 0x00RRGGBB
    // pixels written by EDK2 GraphicsConsole/FrameBufferBltLib render 100% opaque (edk2-mtk #6)
    UINT32 NewCtrl = (Ctrl & ~(BIT28 | BIT8 | 0xFFu)) | 0xFFu;
    if (NewCtrl != Ctrl) {
      MmioWrite32 (OvlBase + OVL_L_CON_OFF + Off, NewCtrl);
    }

    UINT32 Fmt = (Ctrl >> 12) & 0xFu;
    UINT32 Bpp = (Fmt == 0) ? 2u : ((Fmt == 1) ? 3u : 4u);
    if (Pitch < Width * Bpp) {
      Pitch = Width * Bpp;
    }

    UINT64 RawLen  = (UINT64)Pitch * (UINT64)Height;
    UINT64 BaseAl  = Addr & ~0xFFFULL;
    UINT64 EndAl   = ((Addr + RawLen) + 0xFFFULL) & ~0xFFFULL;
    UINT64 LenAl   = EndAl - BaseAl;

    // Zero FrameBufferSerialPortLib's (XPos, YPos) cursor stored at the final 8 bytes of
    // "Display Reserved" BEFORE SEC runs: stale non-zero DRAM there causes an immediate
    // out-of-bounds Data Abort on the first DEBUG() character in DEBUG builds!
    if (LenAl >= 16ULL) {
      MmioWrite64 (BaseAl + LenAl - 8ULL, 0ULL);
    }

    *OutBase       = BaseAl;
    *OutLength     = LenAl;
    return TRUE;
  }

  return FALSE;
}

VOID
GetMemoryMap (
  OUT EFI_MEMORY_REGION_DESCRIPTOR **MemoryDescriptor,
  OUT UINT8                         *MemoryDescriptorCount)
{
  if (!mDynamicFbProbed) {
    UINT64 FbBase = 0;
    UINT64 FbLen  = 0;

    mDynamicFbProbed = TRUE;
    if (ProbeOvlFrameBufferEarly (MTK_OVL0_BASE, 4u, &FbBase, &FbLen) ||
        ProbeOvlFrameBufferEarly (MTK_OVL0_2L_BASE, 2u, &FbBase, &FbLen)) {
      for (UINTN i = 0; i < ARRAY_SIZE (gMemoryDescriptor); i++) {
        CONST CHAR8 *Name = gMemoryDescriptor[i].Name;
        if (Name != NULL && Name[0] == 'D' && Name[8] == 'R') {
          gMemoryDescriptor[i].Address = FbBase;
          gMemoryDescriptor[i].Length  = FbLen;
          break;
        }
      }
    }
  }

  *MemoryDescriptor      = gMemoryDescriptor;
  *MemoryDescriptorCount = ARRAY_SIZE (gMemoryDescriptor);
}
