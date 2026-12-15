# Windows 11 ARM64 — Universal MediaTek Helio G99 (MT6789)

One **universal Project Mu / Silicium UEFI + ACPI 6.3 platform** engineered to run **Windows 11 ARM64** across **all MediaTek Helio G99 (`MT6789`) smartphones and tablets** — verified on **Infinix Note 30 (`X6833B`)**.

Built by **RimSovannra**.

---

## Why One Image Works on All Helio G99 Devices

| Subsystem | Universal Detection |
|---|---|
| **Display & Resolution** | `DynamicMtkFbDxe` probes live `disp_ovl0` (`0x14005000`) / `disp_ovl0_2l` (`0x14006000`) registers initialized by LK — auto-detects framebuffer base, width, height, stride, and BGR/RGB format on **any panel** (`1080×2460`, `1088×2400`, `1088×2408`, `1200×2000`, `1080×2340`) |
| **RAM (4 / 6 / 8 / 12 GB)** | `RamManagerLib` reads MT6789 EMI (`0x10219000` `EMI_CONA`/`EMI_CONH`) at boot |
| **CPU & Interrupts** | ARMv8.2-A DynamIQ 8-core (`6× A55 + 2× A76`, MPIDR `0x0000..0x0700`), GICv3 (`0x0C000000` / `0x0C040000`), PSCI SMC |
| **GPU (WDDM 2.9 / DX11 / Vulkan)** | DSDT exposes `ACPI\SANI0062` with the exact Mali-G57 MC2 + MT6789 display scanout `_CRS` contract for `mt6789-mali-winarm64` |
| **Storage & Peripherals** | UEFI `MsdcDxe` (microSD / eMMC) + ACPI nodes for `UFS0` (`0x11270000`), `MSD0`, `MSD1`, `USB0` (`0x11200000`), `UAR0` (`0x11002000`) |
| **Buttons** | Universal MT6789 PMIC `PWRKEY` (Select / long-press ESC) + `HOMEKEY` / HW Keypad Matrix `KP_MEM1` (`0x10010004`) |

---

## Safe Non-Destructive Quick Test (RAM Boot)

> Never flashes `boot` — your Android installation remains 100% untouched.

1. Download the latest release from **Releases**:
   - **Android 12–16 / GKI 5.10+ G99 devices** (Infinix Note 30 `X6833B`, Redmi Note 13 Pro 4G, POCO M5, Tecno Pova/Camon G99, Samsung A15/A16/A24, etc.): `UEFI-MT6789-Universal-boot-v4.img`
   - **Older Android 11/12 header-v2 G99 bootloaders**: `UEFI-MT6789-Universal-boot-v2.img`
2. Reboot to bootloader and RAM-boot UEFI:

```bash
adb reboot bootloader
fastboot boot UEFI-MT6789-Universal-boot-v4.img
```

3. Use **Volume Up / Volume Down** to navigate and **Power** to select (**long-press Power** for `ESC`).

---

## Roadmap

- **Phase 1 (Current):** Universal `MT6789` Project Mu UEFI (`DynamicMtkFbDxe` + EMI RAM + full Windows 11 ARM64 ACPI 6.3 tables + `ACPI\SANI0062`)
- **Phase 2:** Windows 11 ARM64 WinPE RAMDisk boot & ACPI/CPU/RAM verification on `X6833B`
- **Phase 3:** Universal storage (`MtkUfs.sys` / `MtkMsdc.sys`) + Mali-G57 MC2 WDDM 2.9 integration (`mt6789-mali-winarm64`)
- **Phase 4:** USB OTG host/device + modular touch panel drivers (starting with Novatek `NVT-ts`)

---

## Credits

- **Project Silicium (`Mu-Silicium`)** — Project Mu / MT6789 silicon foundation
- **`ahsanihlwn/mt6789-mali-winarm64`** — MT6789 Mali-G57 MC2 WDDM 2.9 + OVL0 scanout research
- **RimSovannra** — Universal MT6789 UEFI, `DynamicMtkFbDxe`, ACPI 6.3 platform, and Infinix `X6833B` bring-up
