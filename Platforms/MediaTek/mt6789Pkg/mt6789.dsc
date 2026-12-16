##
#  Universal MediaTek Helio G99 (MT6789) Project Mu / Silicium UEFI
#  Works across ALL MT6789 devices (Infinix, Tecno, itel, Xiaomi, Redmi,
#  POCO, Samsung, Realme, Motorola, etc.) via dynamic OVL0 framebuffer
#  probing and dynamic EMI RAM sizing.
#
#  SPDX-License-Identifier: BSD-2-Clause-Patent
##

[Defines]
  PLATFORM_NAME                  = mt6789
  PLATFORM_GUID                  = E46789A1-5B1C-4D2E-9F88-3A7C1D2E6789
  PLATFORM_VERSION               = 1.0
  DSC_SPECIFICATION              = 0x00010005
  OUTPUT_DIRECTORY               = Build/mt6789Pkg
  SUPPORTED_ARCHITECTURES        = AARCH64
  BUILD_TARGETS                  = RELEASE|DEBUG
  SKUID_IDENTIFIER               = DEFAULT
  FLASH_DEFINITION               = mt6789Pkg/mt6789.fdf
  USE_CUSTOM_DISPLAY_DRIVER      = 1

!include MT6789Pkg/MT6789Pkg.dsc.inc

[PcdsFixedAtBuild]
  #
  # DDR Memory
  #
  gArmTokenSpaceGuid.PcdSystemMemoryBase|0x40000000

  #
  # UEFI Stack (at 0x50200000, clear of LK / kernel / DTB / BL31 0x40000000..0x48400000)
  #
  gArmPlatformTokenSpaceGuid.PcdCPUCoresStackBase|0x50200000
  gArmPlatformTokenSpaceGuid.PcdCPUCorePrimaryStackSize|0x40000

  #
  # MT6789 ARM Generic Timer GICv3 PPIs (CNTFRQ_EL0 is read dynamically in Mu_Basecore)
  #
  gArmTokenSpaceGuid.PcdArmArchTimerSecIntrNum|29
  gArmTokenSpaceGuid.PcdArmArchTimerIntrNum|30
  gArmTokenSpaceGuid.PcdArmArchTimerVirtIntrNum|27
  gArmTokenSpaceGuid.PcdArmArchTimerHypIntrNum|26

  #
  # SMBIOS (Universal MT6789)
  #
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemManufacturer|"MediaTek"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemModel|"Helio G99 Universal (MT6789)"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemRetailModel|"mt6789"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemRetailSku|"MT6789_Universal"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemBoardModel|"MT6789"

  #
  # Fallback Frame Buffer PCDs (DynamicMtkFbDxe probes live OVL0 registers at runtime)
  #
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferWidth|1080
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferHeight|2400
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferColorDepth|32

  #
  # Boot Manager Timeout = 0 (MT6789 timer IRQ workaround — matches edk2-mtk MT6789Pkg)
  #
  gEfiMdePkgTokenSpaceGuid.PcdPlatformBootTimeOut|0

[LibraryClasses]
  #
  # Memory Libraries
  #
  MemoryMapLib|mt6789Pkg/Library/MemoryMapLib/MemoryMapLib.inf

  #
  # Boot Manager (auto-open Project Mu UEFI Menu when no OS is installed yet)
  #
  DeviceBootManagerLib|mt6789Pkg/Library/DeviceBootManagerLib/DeviceBootManagerLib.inf

  #
  # Input Libraries
  #
  KeypadDeviceLib|mt6789Pkg/Library/KeypadDeviceLib/KeypadDeviceLib.inf

  #
  # UFS / SCSI Libraries
  #
  UefiScsiLib|MdePkg/Library/UefiScsiLib/UefiScsiLib.inf

[Components]
  #
  # Universal Dynamic OVL0 Display Driver
  #
  mt6789Pkg/Drivers/DynamicMtkFbDxe/DynamicMtkFbDxe.inf

  #
  # Universal MT6789 UFS 2.2 Host Controller (with TOPCKGEN + INFRACFG_AO clock ungating)
  # + Standard EDK2 UFS/SCSI Stack
  #
  mt6789Pkg/Drivers/MtkUfsHostControllerDxe/MtkUfsHostControllerDxe.inf
  MdeModulePkg/Bus/Ufs/UfsPassThruDxe/UfsPassThruDxe.inf
  MdeModulePkg/Bus/Scsi/ScsiBusDxe/ScsiBusDxe.inf
  MdeModulePkg/Bus/Scsi/ScsiDiskDxe/ScsiDiskDxe.inf

  #
  # Universal MT6789 Windows 11 ARM64 ACPI Tables
  #
  mt6789Pkg/AcpiTables/AcpiTables.inf

  #
  # Input
  #
  SiliciumPkg/Drivers/KeypadDxe/KeypadDxe.inf
  SiliciumPkg/Drivers/KeypadDeviceDxe/KeypadDeviceDxe.inf
