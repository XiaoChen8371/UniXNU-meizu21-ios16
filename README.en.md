# UniXNU · meizu21 (iOS 16.5 Extended)

Native iOS 16.5 (20F66) port and hardware extensions for the **Meizu 21** (Snapdragon 8 Gen 3 / SM8650, Adreno 750) running self-built XNU 8796.141.3 (Darwin 22).

> **Upstream attribution:** This repository is built directly on top of **[Yish1/UniXNU-meizu21](https://github.com/Yish1/UniXNU-meizu21)** (D447 release, commit `311391e`) and the [UniXNU](https://github.com/UniXNU/UniXNU) ecosystem, preserving upstream git history and license notices. Main documentation is in Chinese ([README.md](README.md)); the device record [porting.toml](porting.toml) is in English.

> Development project, not a daily driver. A full install erases the target data partition (`userdata` or dual-boot `unixnu`); boot-only updates keep user data. This repository contains **no** Apple iOS images, SDKs, prebuilt 96 MiB `boot.img`, vendor firmware, or partition backups, and does not bypass Apple account or device authentication.

## Additions Over [Yish1/UniXNU-meizu21](https://github.com/Yish1/UniXNU-meizu21) (D447)

- **UEFI Dual-Boot Menu & GPT Splitter** (`board/components/MeizuDualBootMenu.c`, `MeizuGptSplitter.c`, `board/tools/plan-dualboot-gpt.py`): graphical iOS 16.5 / Flyme 12.6 boot menu with safe LUN0/LUN4 A/B switching, 1 MiB-aligned `userdata` + `unixnu` splitter, and silent boot progress bar (`osfmk/console/video_console.c`). *(Device verified)*
- **Hardware mBack Pressure Key** (`kernel/overlay/iokit/Kernel/meizu21-ufs-root/MeizuMBack.inc`): CS_PRESS M68 sensor mapped to iOS physical Home (`sweet_hid_key(3)`) with mEngine haptic feedback, `kern.meizu_mback` sysctl, and `mback` serial command. *(Device verified)*
- **Aicy RGB Ring** (`kernel/overlay/iokit/Kernel/meizu21-ufs-root/MeizuAicyRing.inc`): AW20072 16-LED ring with calibrated Flyme 15:10:8 charging effect, 120 Hz bass+RMS monochrome music rhythm, real-time Now Playing album artwork color sync, and mBack flash (`kern.meizu_ring` / `ring`). *(Device verified)*
- **Wi-Fi Auto-Save & Boot Auto-Reconnect** (`MeizuAth12k.inc`, `MeizuAth12kA80211.inc`, root-only `kern.meizu_wifi` sysctl, `MeizuIpaInstaller.m`): persists verified `NW_RES_OK` networks (`0600`) and reconnects automatically after reboot while guarding against unsolicited `wifid` disconnects. *(Device verified)*
- **IPA Sideloading & LAN Web Control Panel (`:8088`)** (`board/components/MeizuIpaInstaller.m`): DER ad-hoc signing, persistent `ApplicationType=System` (fixes sideloaded app letterboxing), Aicy Ring / mBack / Wi-Fi UI, PC↔Phone Wi-Fi file transfer (`MeizuTransfer` in Files.app) + `Photos.framework` import, and privacy-filtered `/api/diag/oslog`. *(Device verified)*
- **Metal & Wallpaper Pipeline Fixes (`v27–v32`)** (`SweetSurface.cpp` selector 13 limits, `board/graphics/MeizuMetalFix.m`, `board/graphics/build-metal-fix.py`): `<MTL*>` protocol conformances, Turnip heap/aliasable wiring, PaperBoardUI ATX→PNG fallback, MZPB v2 colorimetry, and `420f/420v -> 32BGRA` IOSurface conversion (`v27–v31` tested on device; `v32` compiled and offline-verified, pending device flash).
- **Interactive Guided Dual-Boot Wizard & Android Return Module** (`tools/meizu21-wizard.py`, `tools/windows/meizu21-wizard.ps1`, `board/android/meizu21-dualboot-return/`): step-by-step terminal wizard covering risk warnings, Fastboot entry guidance, custom Android/iOS GiB partition allocation bar, image verification, flashing, and auto-packaging/pushing the Android 16 AIDL `IBootControl` Magisk/KernelSU/SukiSU dual-boot return module (`--demo` supported offline); plus non-interactive CLI tools (`tools/flash-meizu21.py` & `tools/windows/flash-meizu21.ps1`). *(Host verified)*

## CLI Flashing Quick Start

```bash
# Interactive guided 6-step dual-boot wizard (recommended; --demo previews without a phone)
python3 tools/meizu21-wizard.py
python3 tools/meizu21-wizard.py --demo

# Non-interactive Python 3 CLI (Linux / macOS / Windows)
python3 tools/flash-meizu21.py verify ./boot.img --deep
python3 tools/flash-meizu21.py info
python3 tools/flash-meizu21.py boot ./boot.img --slot b --set-active --dry-run
python3 tools/flash-meizu21.py boot ./boot.img --slot b --set-active
python3 tools/flash-meizu21.py rollback ./stock/boot.img --stock --slot b
```

```powershell
# Native Windows PowerShell CLI (no Python required)
.\tools\windows\flash-meizu21.ps1 -Action verify -Image .\boot.img
.\tools\windows\flash-meizu21.ps1 -Action boot -Image .\boot.img -Slot b -SetActive -DryRun
.\tools\windows\flash-meizu21.ps1 -Action boot -Image .\boot.img -Slot b -SetActive
.\tools\windows\flash-meizu21.ps1 -Action rollback -Image .\stock\boot.img -Stock -Slot b
```

See [docs/stage12-features.md](docs/stage12-features.md), [docs/building.md](docs/building.md), and [docs/flashing.md](docs/flashing.md).

## Credits & License

Directly based on **[Yish1/UniXNU-meizu21](https://github.com/Yish1/UniXNU-meizu21)** (D447) and the [UniXNU](https://github.com/UniXNU/UniXNU) ecosystem (DarwinBoot, AdrenoMetal, metal2vulkan, Ath12kWifi, Adreno740, AdrenoFirmware), plus [UniXNU-houji](https://github.com/lonzzi/UniXNU-houji), [unixnu-meizu21](https://github.com/XiaoChen8371/unixnu-meizu21), [hakios-xnu-kernel](https://github.com/oosexgang/hakios-xnu-kernel), uefi-sheng, Mesa, and Apple XNU.

Mixed licenses; see [COPYING.md](COPYING.md) and [LICENSE](LICENSE) (BSD-2-Clause-Patent for files added by this project).
