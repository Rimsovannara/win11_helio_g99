# Windows 11 ARM64 — Universal Helio G99 (`MT6789`)

[![Download Latest](https://img.shields.io/github/v/release/Rimsovannara/win11_helio_g99?label=Download%20UEFI&style=for-the-badge&color=0078D4)](https://github.com/Rimsovannara/win11_helio_g99/releases/latest)
[![CI Build](https://img.shields.io/github/actions/workflow/status/Rimsovannara/win11_helio_g99/build-uefi.yml?style=for-the-badge&label=CI%20Build)](https://github.com/Rimsovannara/win11_helio_g99/actions)

One **universal Project Mu / Silicium UEFI + ACPI 6.3 platform** engineered for **all MediaTek Helio G99 (`MT6789`) devices** — zero hardcoded panel resolution, framebuffer address, or RAM size.

**Live-verified on Infinix Note 30 (`X6833B`):** Boots **Project Mu UEFI**, enumerates **internal UFS 2.2 (all 70 block devices)**, and boots **Windows 11 24H2 ARM64 WinPE (`26100.4349`)** to `X:\Windows\System32>`.

---

## Platform Summary

| Item | Details |
| :--- | :--- |
| **Target SoC** | All MediaTek Helio G99 (`MT6789`) |
| **Test Device** | Infinix Note 30 (`X6833B`, 8 GB, UFS 2.2) |
| **Display** | Dynamic `disp_ovl0` (`DynamicMtkFbDxe`) |
| **Memory** | Auto 4 / 6 / 8 / 12 GB via EMI |
| **GPU ACPI** | `ACPI\SANI0062` (Mali-G57 MC2 WDDM 2.9) |
| **UFS ACPI** | `ACPI\CC_010901` (inbox `storufs.sys`) |
| **Storage** | `MtkUfsHostControllerDxe` + `MsdcDxe` |
| **Firmware** | BootShim ARM64 + Header `v4` & `v0` |

---

## Quick Test (Non-Destructive)

Download from [**Releases**](https://github.com/Rimsovannara/win11_helio_g99/releases/latest):
- **Android 12–16 (GKI 5.10+):** `UEFI-MT6789-Universal-boot-v4.img` (`RELEASE`) or `UEFI-MT6789-Universal-DEBUG-boot-v4.img` (`DEBUG` console)
- **Legacy Android 11/12:** `UEFI-MT6789-Universal-boot-v0.img`

<details>
<summary><b>Option A — Fastboot RAM Boot (most G99 devices)</b></summary>

```bash
adb reboot bootloader
fastboot boot UEFI-MT6789-Universal-boot-v4.img
```

</details>

<details>
<summary><b>Option B — Unused Slot B (Infinix / Tecno / Transsion)</b></summary>

Keeps Primary Slot A Android 100% untouched. Back up `boot_b` first:

```bash
# In custom recovery (ADB):
dd if=/dev/block/by-name/boot_b of=/tmp/boot_b_backup.img
dd if=/tmp/UEFI-MT6789-Universal-boot-v4.img of=/dev/block/by-name/boot_b bs=4096 conv=fsync
adb reboot bootloader
fastboot --set-active=b && fastboot reboot
```

Return to Android anytime: hold **Power + Vol Down** → `fastboot --set-active=a && fastboot reboot`.

</details>

---

<details>
<summary><b>Universal MT6789 Architecture & Hardware Support</b></summary>

- **Dynamic OVL0 Display:** Early `MemoryMapLib` + `DynamicMtkFbDxe` probe `disp_ovl0` (`0x14005000`) / `disp_ovl0_2l` (`0x14006000`) before MMU init, disable OVL per-pixel alpha blending (`BIT8`), and auto-detect framebuffer base, resolution, stride, and BGR/RGB format on any panel (`1080×2460`, `1088×2400`, `1088×2408`, `1200×2000`, `1080×2340`).
- **Universal BootShim:** 128-byte position-independent ARM64 relocator disables MT6789 WDT (`0x10007000`) and relocates UEFI to `0x50000000` (clear of LK/DTB/BL31 `0x40000000..0x48400000`).
- **Dynamic RAM & CPU:** Auto-sizes 4/6/8/12 GB LPDDR4X via EMI (`EMI_CONA`/`EMI_CONH`); 8-core DynamIQ MADT (`6× A55 + 2× A76`, `0x0000..0x0700`), GICv3 (`0x0C000000` / `0x0C040000`), 13 MHz GTDT (`29/30/27/26`), HW-Reduced PSCI FADT.
- **Storage & GPU ACPI:** `MtkUfsHostControllerDxe` (`0x11270000`, `TOPCKGEN`/`INFRACFG_AO` clock ungating, BL31 SMC64 `0xC2000276` reset release, UniPro HS-G3 Rate-B link, `<4 GB` UC DMA + 64B bounce buffers, HPB `bLUEnable == 0x02` LUN fix, auto-skips on eMMC devices), `MsdcDxe` (eMMC/microSD), and DSDT exposing `ACPI\SANI0062`, `UFS0` (`_CID "CC_010901"`), `MSD0`, `MSD1`, `USB0`, `UAR0`.
- **Buttons:** Universal MT6789 PMIC `PWRKEY` + `HOMEKEY` / HW Keypad Matrix `KP_MEM1` (`0x10010004`).

</details>

<details>
<summary><b>Roadmap & Credits</b></summary>

- **Phase 1 (Done — Live on `X6833B`):** Universal MT6789 Project Mu UEFI (`DynamicMtkFbDxe` + EMI RAM + ACPI 6.3 + `ACPI\SANI0062`)
- **Phase 2 (Done — Live on `X6833B`):** Internal UFS 2.2 bring-up (all 70 block devices, auto-boot `\EFI\BOOT\BOOTAA64.EFI`)
- **Phase 3 (Active — `uefi-r20`):** Windows 11 24H2 ARM64 WinPE already boots live (`X:\Windows\System32>`); testing `ACPI\CC_010901` inbox `storufs.sys` binding to install full Windows 11 Pro
- **Phase 4:** Mali-G57 MC2 WDDM 2.9 (`mt6789-mali-winarm64`), USB OTG, and touch (`NVT-ts`)

**Credits:** Project Silicium (`Mu-Silicium`), `linux-mediatek/edk2-mtk`, `ahsanihlwn/mt6789-mali-winarm64`, and **RimSovannra**.

</details>

---

*Built and tested on real Helio G99 (`X6833B`) hardware by **RimSovannra**.*
