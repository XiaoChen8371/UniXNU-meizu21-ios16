# 架构

## 启动链

```text
原厂 ABL（boot_<槽>）
  └─ UEFI 负载（原厂 UEFI 前导 + 本机 DXE 兼容：时钟、UFS、SCM）
       └─ DarwinBoot：设备树 → Apple 设备树（ADT），内存图，736 字节 Darwin 22 启动参数，退出 boot services
            └─ XNU 8796.141.3（本项目编译）
                 ├─ 平台层：SweetCPU / GIC / 定时器 / PSCI、看门狗、KeyStore 占位
                 ├─ 驱动：UFS、显示（DPU/DSI/DSC）、GPU（A750）、触摸、按键、USB 串口、
                 │        Wi-Fi（Ath12kWifi 模块）、蓝牙（GENI UART + Skywalk）、ADSP（GLINK/GPR）、
                 │        电池、功放、震动、温控
                 ├─ 根卷：userdata 开头的 MZIOSR01 + APFS
                 └─ 1 号进程 MeizuApfsInit
                      ├─ dyld 共享缓存别名、数据卷 /private/var、网络与 Wi-Fi 配置
                      └─ launchd → backboardd / SpringBoard / … （iOS 16.5 20F66）
                           ├─ libMeizuDesktopCompat.dylib（注入到部分进程的兼容库）
                           ├─ NativeAdrenoMetal.bundle（Metal 前端 → metal2vulkan → Turnip → 内核 GPU）
                           └─ MeizuAudio.driver（CoreAudio HAL 插件 → 内核环形缓冲 → ADSP）
```

## 组件与目录

| 组件 | 仓库目录 | 工作区位置 | 上游 |
| --- | --- | --- | --- |
| XNU 内核 | `kernel/` | `native/xnu-meizu21` | apple-oss-distributions/xnu `1b191cb5`（xnu-8796.141.3） |
| DarwinBoot | `bootloader/` | `native/darwinboot-meizu21` | UniXNU/DarwinBoot `85332b31` |
| metal2vulkan 运行时 | `graphics/runtime/` | `native/graphics-runtime-v2` | UniXNU/metal2vulkan `87a869f7` |
| Mesa Turnip | `graphics/turnip/` | `native/mesa-meizu` | Mesa `85fda3b3` |
| 板级代码 | `board/` | `native/meizu21` | 本项目 |
| Metal 前端 | `board/graphics/metal/` | 同上 | 源自 UniXNU/AdrenoMetal，本地适配 |
| 桥接库 | `board/graphics/bridge-v2/` | 同上 | UniXNU/AdrenoMetal `0b7094b`（见 `UPSTREAM`） |
| Wi-Fi 驱动 | `external/Ath12kWifi.patch` | `sources/Ath12kWifi` | UniXNU/Ath12kWifi `5f7f5a8a` |
| 主机工具、XNU 依赖 | `external/hakios-reference.patch` | `sources/hakios-reference` | oosexgang/hakios-xnu-kernel `63fc2b46` |
| UEFI | `external/uefi-meizu21-native.patch` | `sources/uefi-meizu21-native` | loolooc/uefi-sheng `322f2c44` |

内核目录 `kernel/overlay/iokit/Kernel/meizu21-ufs-root/` 是板级驱动的主体（继承自 UniXNU-houji 的 `houji-ufs-root`，已改名）：

| 文件（节选） | 作用 |
| --- | --- |
| `Meizu21UfsRead.cpp`、`Meizu21FirmwareUfs.inc`、`battery/Meizu21Firmware.cpp` | UFS、GPT、根卷与固件读取 |
| `Adreno740/NativeAdreno*.cpp`、`MeizuGpu*.inc` | GPU：GMU、HFI、提交、VM、IFPC |
| `MeizuGoodixDriver.inc` | 触摸 |
| `Meizu21Usb.inc` | USB CDC-ACM 串口、命令 |
| `battery/Meizu21Gpr.inc`、`MeizuAmp.inc` | ADSP 音频通路、CS35L43 功放 |
| `MeizuHaptic.inc` | 震动 |

其他位置：`kernel/overlay/iokit/Kernel/arm/`（显示 `SweetFramebuffer.cpp`、`MeizuDisplayBeam.inc`，HID `hid/SweetHID.cpp`，蓝牙 `MeizuBt.inc`，Wi-Fi 胶水 `MeizuAth12k*.inc`）、`kernel/overlay/bsd/skywalk/nexus/kpipe/nx_kpipe_uart.c`（蓝牙 Skywalk 通道）、`kernel/overlay/pexpert/arm/`（SMP/GIC、SPI）、`kernel/overlay/osfmk/arm64/`（内存、早期初始化）、`kernel/overlay/bsd/sweet_hfs/`（HFS）、`kernel/overlay/bsd/miscfs/apfs/`（APFS 辅助）。

`board/` 下：

| 目录 | 内容 |
| --- | --- |
| `components/` | 构建时复制进内核或打包的组件：1 号进程 `MeizuApfsInit.c`、兼容库 `MeizuDesktopCompat.c`、按键、诊断页、GPU 电源等 |
| `graphics/` | Metal 插件、桥接库、Turnip 配置、系统资源与插件卷脚本 |
| `audio/` | CoreAudio HAL 插件 |
| `jobs/` | 额外的 launchd 任务（duetexpertd、mobileassetd、syncdefaultsd） |
| `checks/`、`tests/` | 主机测试 |
| `tools/` | `make-private-inputs.py` 等工具 |
| `apply-*.py`、`build-*.sh`、`package-*.py`、`prepare-*.py` | 构建与打包步骤 |

## 兼容库做了什么

`libMeizuDesktopCompat.dylib` 由内核在启动特定进程时注入（名单在 `board/components/MeizuExecUi.inc` 和内核补丁里的 `bsd/kern/kern_exec.c`），在 ObjC `+load` 阶段初始化。它只做开发环境必需的兼容：容器身份和路径、缺失系统服务的替代、少数方法的补丁和诊断记录。它不伪造苹果的账号、设备认证或安全能力。

## 版本号

开发构建按 `Dnnn` 递增。每个版本先确认计划再编译，编译后检查固定的标记字符串并在真机上验证。版本里程碑见 [history.md](history.md)。
