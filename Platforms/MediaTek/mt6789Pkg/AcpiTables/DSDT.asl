/*
 * Universal MediaTek Helio G99 (MT6789) Windows 11 ARM64 DSDT
 * Every base address, window size, and GICv3 GSI (SPI + 32) is verified
 * directly against MT6789 DTS, Infinix X6833B stock DTB, and
 * ahsanihlwn/mt6789-mali-winarm64 (MtkDispResources.c / MtkDispSoc.c).
 *
 * SPDX-License-Identifier: BSD-2-Clause-Patent
 */

DefinitionBlock ("DSDT.aml", "DSDT", 2, "MTK   ", "MT6789  ", 0x00006789)
{
    Scope (\_SB)
    {
        //
        // 8-Core DynamIQ CPU Topology (6x Cortex-A55 + 2x Cortex-A76)
        // MPIDRs defined in MADT: 0x0000 .. 0x0700
        //
        Device (CPU0) { Name (_HID, "ACPI0007") Name (_UID, 0) Method (_STA, 0, NotSerialized) { Return (0x0F) } }
        Device (CPU1) { Name (_HID, "ACPI0007") Name (_UID, 1) Method (_STA, 0, NotSerialized) { Return (0x0F) } }
        Device (CPU2) { Name (_HID, "ACPI0007") Name (_UID, 2) Method (_STA, 0, NotSerialized) { Return (0x0F) } }
        Device (CPU3) { Name (_HID, "ACPI0007") Name (_UID, 3) Method (_STA, 0, NotSerialized) { Return (0x0F) } }
        Device (CPU4) { Name (_HID, "ACPI0007") Name (_UID, 4) Method (_STA, 0, NotSerialized) { Return (0x0F) } }
        Device (CPU5) { Name (_HID, "ACPI0007") Name (_UID, 5) Method (_STA, 0, NotSerialized) { Return (0x0F) } }
        Device (CPU6) { Name (_HID, "ACPI0007") Name (_UID, 6) Method (_STA, 0, NotSerialized) { Return (0x0F) } }
        Device (CPU7) { Name (_HID, "ACPI0007") Name (_UID, 7) Method (_STA, 0, NotSerialized) { Return (0x0F) } }

        //
        // ARM Mali-G57 MC2 GPU + MT6789 Display Scanout Engine
        // Exact Base Profile _CRS contract for ahsanihlwn/mt6789-mali-winarm64
        // (WDDM 2.9 + Direct3D 10/11 + Vulkan 1.3 PanVK v9)
        //
        Device (GPU0)
        {
            Name (_HID, "SANI0062")
            Name (_UID, 0)
            Name (_CCA, 0)

            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }

            Name (_CRS, ResourceTemplate ()
            {
                // Mali-G57 MC2 register bank
                Memory32Fixed (ReadWrite, 0x13000000, 0x00004000)

                // MT6789 Display Subsystem base 6 writable windows (MtkDispResources.c)
                Memory32Fixed (ReadWrite, 0x14000000, 0x00001000) // dispsys_config
                Memory32Fixed (ReadWrite, 0x14003000, 0x00001000) // smi_larb0
                Memory32Fixed (ReadWrite, 0x14005000, 0x00001000) // disp_ovl0
                Memory32Fixed (ReadWrite, 0x14013000, 0x00001000) // dsi0
                Memory32Fixed (ReadWrite, 0x14016000, 0x00001000) // disp_iommu
                Memory32Fixed (ReadWrite, 0x10228000, 0x00004000) // gce

                // 6 single-GSI Exclusive Level ActiveHigh interrupts:
                // Mali GPU/MMU/JOB/EVENT/PWR (SPI 396..400 + 32) + DSI0 (SPI 301 + 32)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 428 }
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 429 }
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 430 }
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 431 }
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 432 }
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 333 }
            })
        }

        //
        // MediaTek MT6789 UFS 2.2 Host Controller (UFSHCI)
        // SPI 137 -> GSI 169; _CID "CC_010901" makes Windows 11 ARM64 acpi.sys
        // emit ACPI\CC_010901 so Microsoft's signed inbox storufs.sys
        // ([Generic.NTarm64], FeatureFlags=0) binds automatically with zero
        // vendor quirks or test-signing required.
        // (_CLS alone only emits ACPI\CLS_0001&SUBCLS_0009&PI_01 in acpi.sys.)
        //
        Device (UFS0)
        {
            Name (_HID, "MTK6789")
            Name (_CID, "CC_010901")
            Name (_CLS, Package (3) { 0x01, 0x09, 0x01 })
            Name (_UID, 0)
            Name (_CCA, 0)

            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }

            Name (_CRS, ResourceTemplate ()
            {
                Memory32Fixed (ReadWrite, 0x11270000, 0x00003000)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 169 }
            })
        }

        //
        // MediaTek MT6789 MSDC0 (eMMC) - SPI 131 -> GSI 163
        //
        Device (MSD0)
        {
            Name (_HID, "MTK678A")
            Name (_UID, 0)
            Name (_CCA, 0)

            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }

            Name (_CRS, ResourceTemplate ()
            {
                Memory32Fixed (ReadWrite, 0x11230000, 0x00010000)
                Memory32Fixed (ReadWrite, 0x11F50000, 0x00001000)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 163 }
            })
        }

        //
        // MediaTek MT6789 MSDC1 (microSD) - SPI 135 -> GSI 167
        //
        Device (MSD1)
        {
            Name (_HID, "MTK678B")
            Name (_UID, 1)
            Name (_CCA, 0)

            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }

            Name (_CRS, ResourceTemplate ()
            {
                Memory32Fixed (ReadWrite, 0x11240000, 0x00001000)
                Memory32Fixed (ReadWrite, 0x11EF0000, 0x00001000)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 167 }
            })
        }

        //
        // MediaTek MT6789 USB 2.0 OTG (MUSBMHDRC + TPHY) - SPI 128 -> GSI 160
        //
        Device (USB0)
        {
            Name (_HID, "MTK678C")
            Name (_UID, 0)
            Name (_CCA, 0)

            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }

            Name (_CRS, ResourceTemplate ()
            {
                Memory32Fixed (ReadWrite, 0x11200000, 0x00010000)
                Memory32Fixed (ReadWrite, 0x11F40000, 0x00010000)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 160 }
            })
        }

        //
        // MediaTek MT6789 UART0 (APUART0) - SPI 141 -> GSI 173
        // Referenced by DBG2 (\_SB.UAR0)
        //
        Device (UAR0)
        {
            Name (_HID, "MTK678D")
            Name (_UID, 0)

            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }

            Name (_CRS, ResourceTemplate ()
            {
                Memory32Fixed (ReadWrite, 0x11002000, 0x00001000)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 173 }
            })
        }
    }
}
