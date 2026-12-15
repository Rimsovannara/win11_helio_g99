# Windows 11 ARM64 — Universal MediaTek Helio G99 (MT6789)

One **universal Project Mu / Silicium UEFI + ACPI 6.3 platform** engineered to run **Windows 11 ARM64** across **all MediaTek Helio G99 (`MT6789`) smartphones and tablets** — **live-verified booting to Project Mu UEFI Menu on Infinix Note 30 (`X6833B`)**.

Built by **RimSovannra**.

---

## Live Hardware Status (`uefi-r4`)

- **Verified Device:** Infinix Note 30 (`X6833B` / MT6789 / 8 GB LPDDR4X / UFS 2.2 / `1080×2460` DSI video-mode panel)
- **Live Result:** Boots cleanly to **Project Mu UEFI Menu** via `DynamicMtkFbDxe` (dynamic `disp_ovl0` probing at `0xFDFFF000`, OVL0 alpha-blending disabled, `FD_BASE=0x50000000`, WDT-off ARM64 `BootShim`).

---

## Why One Image Works on All Helio G99 Devices

| Subsystem | Universal Detection |
|---|---|
| **Display & Resolution** | Early `MemoryMapLib` + `DynamicMtkFbDxe` probe live `disp_ovl0` (`0x14005000`) / `disp_ovl0_2l` (`0x14006000`) before MMU init, disable OVL per-pixel alpha blending (`BIT8`), and auto-detect framebuffer base, resolution, stride, and BGR/RGB format on **any panel** (`1080×2460`, `1088×2400`, `1088×2408`, `1200×2000`, `1080×2340`) |
| **Universal BootShim** | Position-independent 128-byte ARM64 relocator disables MT6789 WDT (`0x10007000`) and relocates UEFI to `0x50000000` (clear of LK/DTB/BL31 `0x40000000..0x48400000`) from any vendor load address |
| **RAM (4 / 6 / 8 / 12 GB)** | `RamManagerLib` reads MT6789 EMI (`0x10219000` `EMI_CONA`/`EMI_CONH`) at boot |
| **CPU & Interrupts** | ARMv8.2-A DynamIQ 8-core (`6× A55 + 2× A76`, MPIDR `0x0000..0x0700`), GICv3 (`0x0C000000` / `0x0C040000`), 13 MHz ARM Generic Timer (`29/30/27/26`), PSCI SMC |
| **GPU (WDDM 2.9 / DX11 / Vulkan)** | DSDT exposes `ACPI\SANI0062` with the exact Mali-G57 MC2 + MT6789 display scanout `_CRS` contract for `mt6789-mali-winarm64` |
| **Storage & Peripherals** | UEFI `MsdcDxe` (microSD / eMMC) + ACPI nodes for `UFS0` (`0x11270000`), `MSD0`, `MSD1`, `USB0` (`0x11200000`), `UAR0` (`0x11002000`) |
| **Buttons** | Universal MT6789 PMIC `PWRKEY` (Select / long-press ESC) + `HOMEKEY` / HW Keypad Matrix `KP_MEM1` (`0x10010004`) |

---

## Quick Test (Non-Destructive)

Download from **Releases**:
- **Android 12–16 / GKI 5.10+ G99 devices** (Infinix, Tecno, Xiaomi/Redmi/POCO, Samsung A15/A16/A24, Realme, Motorola):
  - `UEFI-MT6789-Universal-boot-v4.img` (fast `RELEASE` build)
  - `UEFI-MT6789-Universal-DEBUG-boot-v4.img` (on-screen framebuffer debug console)
- **Legacy Android 11/12 G99 bootloaders**: `UEFI-MT6789-Universal-boot-v0.img`

### Option A — RAM Boot (most G99 devices)

```bash
adb reboot bootloader
fastboot boot UEFI-MT6789-Universal-boot-v4.img
```

### Option B — Unused Slot B (Transsion / Infinix / Tecno LK where `fastboot boot` is disabled)

> Keeps your Primary Slot A Android 100% untouched. Back up `boot_b` first!

```bash
# In custom recovery (ADB):
dd if=/dev/block/by-name/boot_b of=/tmp/boot_b_backup.img
dd if=/tmp/UEFI-MT6789-Universal-boot-v4.img of=/dev/block/by-name/boot_b bs=4096 conv=fsync
adb reboot bootloader
fastboot --set-active=b && fastboot reboot
```

To return to Android anytime: hold **Power + Vol Down** → `fastboot --set-active=a && fastboot reboot`.

---

## Roadmap

- **Phase 1 (Done — Live Verified on `X6833B`):** Universal `MT6789` Project Mu UEFI (`DynamicMtkFbDxe` + EMI RAM + full Windows 11 ARM64 ACPI 6.3 tables + `ACPI\SANI0062`)
- **Phase 2 (Next):** UEFI internal UFS 2.2 (`MtkUfsHostControllerDxe`) + Windows 11 ARM64 WinPE RAMDisk / microSD boot & ACPI/CPU/RAM verification
- **Phase 3:** Universal storage (`MtkUfs.sys` / `MtkMsdc.sys`) + Mali-G57 MC2 WDDM 2.9 integration (`mt6789-mali-winarm64`)
- **Phase 4:** USB OTG host/device + modular touch panel drivers (starting with Novatek `NVT-ts`)

---

## Credits

- **Project Silicium (`Mu-Silicium`)** — Project Mu / MT6789 silicon foundation
- **`linux-mediatek/edk2-mtk`** — MT6789 `FD_BASE=0x50000000`, OVL0 alpha-blending, and timer IRQ bring-up research
- **`ahsanihlwn/mt6789-mali-winarm64`** — MT6789 Mali-G57 MC2 WDDM 2.9 + OVL0 scanout research
- **RimSovannra** — Universal MT6789 UEFI, `DynamicMtkFbDxe`, ACPI 6.3 platform, and Infinix `X6833B` bring-up
