# 许可证说明

本仓库是混合许可证的源码集合。本说明不替代、也不重新授权任何文件原有的条款；文件头的版权声明和 SPDX 标识优先。

## 本项目新增与派生文件

本仓库直接基于 **[Yish1/UniXNU-meizu21](https://github.com/Yish1/UniXNU-meizu21)**（D447，`311391e`）。`board/`、`scripts/`、`tools/`、`docs/`、新增驱动（`MeizuAicyRing.inc`、`MeizuMBack.inc`、`MeizuAmpCalibration.h`）及根目录下由本项目编写、没有其他版权声明的文件，按 [LICENSE](LICENSE)（BSD-2-Clause-Patent，与 UniXNU / Yish1 上游一致）授权。

## 第三方代码

| 位置 | 来源 | 许可证 |
| --- | --- | --- |
| `kernel/patches`、`kernel/overlay` 中修改或沿用的 XNU 文件 | Apple XNU | APSL 2.0，见 [kernel/APPLE_LICENSE](kernel/APPLE_LICENSE) |
| `kernel/overlay/iokit/Kernel/meizu21-ufs-root/`、`pexpert/arm/Meizu21Spi.*` 等板级驱动 | UniXNU-houji 及其引用的 UniXNU 组件 | 多为 BSD-2-Clause-Patent，部分 MIT；见各文件 SPDX 和同目录 `LICENSE` |
| `kernel/overlay/iokit/Kernel/meizu21-ufs-root/vendor/AdrenoFirmware`、`vendor/Ace5Gmu` | UniXNU AdrenoFirmware / Ace5Gmu | BSD-2-Clause-Patent |
| `kernel/overlay/bsd/sweet_hfs/` | Apple HFS | APSL 2.0 |
| `kernel/overlay/bsd/pthread/sweet_libpthread/` | Apple libpthread | APSL 2.0 |
| `kernel/overlay/libkern/crypto/sweet_bearssl/` | BearSSL | MIT，见 `LICENSE.txt` |
| `kernel/overlay/bsd/miscfs/apfs/libdeflate/` | libdeflate | MIT，见 `COPYING` |
| `kernel/overlay/bsd/miscfs/apfs/libzbitmap/` | libzbitmap | 见文件头（GPL-2.0+ OR MIT） |
| `bootloader/` | UniXNU DarwinBoot | 见上游 `LICENSE` 与文件头 |
| `graphics/runtime/` | metal2vulkan（UniXNU 分支） | 上游的 LGPL-3.0 / GPL 组合，见上游 `LICENSE*` |
| `board/graphics/bridge-v2/` | UniXNU AdrenoMetal 桥接库 | 见 `bridge/licenses/` 与文件头 |
| `board/graphics/metal/` | UniXNU AdrenoMetal 前端 | MIT，见 `LICENSE` |
| `board/components/MeizuDesktopCompat.c` | 用户空间兼容库 | MIT，见 `MeizuDesktopCompat.LICENSE` |
| `board/jobs/*.plist` | iOS 16.5 的 launchd 任务描述，按本项目需要修改（去掉定时、改为按需启动等） | 来源于苹果系统镜像的配置文件，仅为兼容所需而保留；如有疑虑可改为从你自己的 IPSW 生成 |
| `graphics/turnip/` | Mesa | 见 Mesa `docs/license.rst`，修改文件保留原声明 |
| `external/Ath12kWifi.patch` | Linux ath12k 的移植 | BSD-3-Clause-Clear（随上游） |
| `external/hakios-reference.patch`、`external/uefi-meizu21-native.patch`、`external/UniXNU-meizu21-research.patch` | 各自上游 | 随上游仓库 |

没有明确许可标识的第三方派生文件，需要结合原始来源核对；本仓库没有完成逐文件的许可证审计。如果发现署名或许可遗漏，请提 issue。

## 不在仓库里的内容

本仓库**不包含**：iOS 系统镜像（IPSW、根卷、dyld 共享缓存）、Xcode SDK / KDK、苹果或高通的二进制文件、手机厂商固件（GPU、功放、震动、触摸、UEFI 等）、Wi-Fi / 蓝牙固件、任何分区备份。[proprietary-files.txt](proprietary-files.txt) 只记录这些输入的名字、来源和 SHA-256。用这些输入生成的头文件和镜像同样不能提交或再分发。

用本仓库构建出的 boot 镜像会包含厂商固件转出的数据（GPU 微码、功放固件、Wi-Fi / 蓝牙固件），**请勿公开分发构建产物**。
