# UniXNU · meizu21

Native iOS 16.5 (20F66) on the **Meizu 21** (Snapdragon 8 Gen 3 / SM8650, Adreno 750), with a self-built XNU 8796.141.3 (Darwin 22), part of the [UniXNU](https://github.com/UniXNU/UniXNU) ecosystem. The main documentation is in Chinese ([README.md](README.md)); the device record [porting.toml](porting.toml) is in English.

> Development project, not a daily driver. Flashing erases userdata. This repository contains no iOS image, SDK, vendor firmware or partition backup, and does not bypass any Apple account or device authentication.

## Status (D447)

Working on the device: boot to lock screen and home screen, persistent Data volume, eight CPUs with EPSS DVFS, 11152 MiB RAM for iOS, native 1080×2340 display with direct flip and panel sleep, Goodix touch, keys, Wi-Fi (scan, WPA2, DHCP, DNS), Bluetooth (bluetoothd, A2DP headsets), GPU-accelerated rendering (Metal through metal2vulkan and Turnip), photo editing, widgets, haptics, speaker output, battery level.

Partial or missing: speaker quality is poor; Wi-Fi password may be asked again after reboot; first launch of an app shows black until it draws; PosterBoard occasionally crashes once at boot; Weather / App Store need Apple device authentication (out of scope); camera, modem, GNSS, sensors, microphone, fingerprint and AirDrop are not supported; no CPU power collapse (warm in standby).

## Layout

| Path | Content |
| --- | --- |
| `kernel/` | XNU: patch and overlay on apple-oss-distributions/xnu `1b191cb5` |
| `bootloader/` | DarwinBoot: patch and overlay on UniXNU/DarwinBoot `85332b31` |
| `graphics/` | Patches on UniXNU/metal2vulkan `87a869f7` and Mesa `85fda3b3` |
| `board/` | Board code: kernel components, process 1, compat library, Metal and audio plug-ins, build scripts |
| `external/` | Local changes to third-party checkouts used by the build |
| `scripts/` | `assemble.sh` (workspace), `build-release.sh` (release boot image) |
| `tools/windows/` | Flash and restore scripts |
| `sources.lock.json`, `proprietary-files.txt` | Upstream pins; private inputs with hashes |

```bash
scripts/assemble.sh work
cd work && python3 native/meizu21/tools/make-private-inputs.py && bash build/build-release.sh
```

See [docs/building.md](docs/building.md) and [docs/flashing.md](docs/flashing.md).

## Credits

UniXNU and its components (DarwinBoot, AdrenoMetal, metal2vulkan, Ath12kWifi, Adreno740, AdrenoFirmware); [UniXNU-houji](https://github.com/lonzzi/UniXNU-houji) (Xiaomi 14, SM8650), the base of the kernel assembly; [unixnu-meizu21](https://github.com/XiaoChen8371/unixnu-meizu21), an earlier Meizu 21 port; [hakios-xnu-kernel](https://github.com/oosexgang/hakios-xnu-kernel); uefi-sheng and UniXNU-sm8650-common; Mesa; Apple XNU; Linux ath12k, hci_qca and Cirrus amplifier drivers as hardware references.

## License

Mixed; see [COPYING.md](COPYING.md). Files written for this project are BSD-2-Clause-Patent ([LICENSE](LICENSE)).
