# 构建

> 现状说明：本仓库能从固定版本的上游**逐字节还原**开发时的全部源码（已在构建机上验证，见文末）。但“从干净的克隆一路编译出可启动的 boot 镜像”还没有在第二台机器上完整跑通过，下面的步骤是开发机上的实际做法，遇到缺失请提 issue。

## 1. 主机环境

开发机：Ubuntu 24.04 x86_64，约 60 GB 可用空间。

| 依赖 | 用途 | 说明 |
| --- | --- | --- |
| clang-18 / lld（`/usr/lib/llvm-18`） | 交叉编译 XNU、插件、Mesa | Ubuntu 软件包 |
| python3、git、patch、make、ninja、meson | 组装与构建 | Mesa 用独立的 Python 环境（`toolchains/mesa-python`，需要 meson、mako、pyyaml） |
| mtools、dosfstools | 生成 Wi-Fi 固件 FAT 镜像 | `mcopy`、`mkfs.fat` |
| Rust nightly-2026-11-03 + `aarch64-apple-ios` 目标 | metal2vulkan 运行时与桥接库 | 放在 `toolchains/rustup`、`toolchains/cargo`；桥接库以 `--offline` 构建，需要先 `cargo fetch` 好依赖 |
| theos + `iPhoneOS16.5.sdk` | iOS 头文件与库 | 放在 `toolchains/theos/sdks/iPhoneOS16.5.sdk`。**SDK 需自行从 Xcode 取得，不随仓库分发** |
| hakios-reference 的主机工具 | ld64、mig、codesign、xcrun 等 Linux 版主机工具 | 组装时按固定版本拉取到 `sources/hakios-reference` |
| PowerShell 7（可选） | 在 Linux 上检查 Windows 刷机脚本语法 | |

## 2. 组装工作区

```bash
scripts/assemble.sh work
```

脚本按 `sources.lock.json`：

1. 把 XNU、DarwinBoot、metal2vulkan、Mesa 按固定提交拉到 `work/.upstream/`，导出到 `work/native/<组件>`，打上 `*/patches/meizu21.patch`，再覆盖 `*/overlay/` 的新增文件；
2. 把构建直接使用的第三方仓库（hakios-reference、UniXNU、UniXNU-houji、uefi-sheng、Ath12kWifi、Vulkan-Headers、mu_basecore、AdrenoMetal）按固定提交拉到 `work/sources/`，并应用 `external/*.patch`；
3. 把 `board/` 复制为 `work/native/meizu21/`，把 `scripts/` 里的入口放到工作区根目录和 `work/build/`；
4. 把脚本里的 `@MEIZU21_ROOT@` 换成工作区的绝对路径，`@IOS_ROOT_APFS@` 换成环境变量 `IOS_ROOT_APFS`（iOS 根卷 APFS 镜像的路径）。

重复组装时加 `SKIP_FETCH=1` 可复用已拉取的上游。

## 3. 准备私有输入

这些文件受版权或许可限制，仓库只记录名字和 SHA-256（见 [proprietary-files.txt](../proprietary-files.txt)）。放到工作区的 `inputs/` 下：

| 目录 | 内容 | 来源 |
| --- | --- | --- |
| `inputs/iPhone10,3,iPhone10,6_16.5_20F66_Restore.ipsw` | iOS 16.5 恢复固件 | 苹果公开的 iPhone X 固件 |
| `inputs/stock-flyme-12.6.0.0A/` | 原厂 UEFI/ABL 等分区镜像和 `vendor-firmware/` | **你自己手机**的 Flyme 12.6.0.0A 分区与 `/vendor/firmware` |
| `inputs/vendor-amp/` | CS35L43 功放固件与调校（`m2461-cs35l43-*`） | 手机的 `/vendor/firmware` |
| `inputs/bt-firmware/` | `hmtbtfw20.tlv`、`hmtnv20.bin` | linux-firmware `qca/` |
| `inputs/wifi-fw/ath12k/` | `amss.bin`、`m3.bin`、`board-2.bin`、`bdf_ref.bin`、`bdf255.bin`、`regdb255.bin` 及 Notice/VERSION/SHA256SUMS | linux-firmware `ath12k/WCN7850/hw2.0`（版本 WLAN.HMT.1.1.c7-00108），`bdf255` / `regdb255` 见 proprietary-files.txt |

然后生成内核需要的固件头文件和 Wi-Fi 固件镜像：

```bash
cd work
python3 native/meizu21/tools/make-private-inputs.py
```

它逐个校验输入的 SHA-256，写出 `Meizu21GmuFirmwareImage.h`、`Meizu21CpFirmwareImages.h`、`MeizuZapAssets.h`、`MeizuHapticData.h`、`MeizuAmpFw.h`、`MeizuBtFw.h` 和 `battery/wifi-fw-boot.img`。这些生成物**不要提交**。

已知缺口：`GpuZapAssets.h`（旧的 GPU zap 路径，`Meizu21GpuNativeGfx.inc` 引用）的生成脚本没有保留下来，见 proprietary-files.txt。

## 4. 系统卷与数据卷

- **系统卷（system.img）**：iOS 16.5（20F66）的根文件系统加上本项目的补充（完整字体与资源、启动任务等），外面包一层 4096 字节的 `MZIOSR01` 头。当前发布用的是 d34 根镜像（APFS 5567369216 字节，`ffcf63e1…`，比原 IPSW 根卷保留 208110 项、新增 101876 项）。生成 d34 的完整脚本链没有整理进本仓库，这是目前复现的最大缺口。`board/apply-system-root-images.py`、`board/prepare-apfs-bootstrap.py`、`board/graphics/prepare-desktop-volume.py` 是其中与内核、插件卷相关的部分。
- **数据卷（data.img）**：64 GiB 的 HFSX，首次开机由 1 号进程播种（“first boot, seeded now”），之后跨重启保留。

## 5. 编译发布版 boot

```bash
cd work
bash build/build-release.sh
```

内核侧和图形侧并行，开发机上全量约 130–175 s（换 Rust 编译参数后约 500 s）：

| 步骤 | 入口 | 产物 |
| --- | --- | --- |
| Wi-Fi 模块 | `native/meizu21/build-ath12k-module.sh` | `build/ath12k-kobj/ath12k_all.o` |
| DarwinBoot | `native/meizu21/apply-darwinboot.py`、`build-darwinboot.py` | `build/native-migration/DarwinBoot.efi` |
| XNU | `native/meizu21/build-kernel-linux.sh` | `kernel.development.sweet` |
| 运行时与桥接库 | `build/build-rust-bridge-v2.sh` | Rust 静态库 |
| Metal 插件 | `native/meizu21/graphics/build-plugin.sh` | `NativeAdrenoMetal.bundle` |
| Turnip | `ninja -C build/native-gpu/mesa` | `libvulkan_freedreno.dylib` |
| 音频插件 | `native/meizu21/audio/build-audio-plugin.sh` | MeizuAudio.driver |
| 插件卷、1 号进程 | `native/meizu21/graphics/prepare-desktop-volume.py` | `build/native-gpu/desktop-boot/` |
| boot 镜像 | `native/meizu21/build-native-boot.sh`、`package-gpu.py` | `build/meizu21-native-desktop-gpu-d447-boot.zip`（内含 96 MiB boot 镜像） |

脚本在每一步检查产物里的标记字符串，缺任何一个就停止，避免把没重新编译的旧文件打进包。主机测试也在其中：AIR 反射解析（`checks/air_reflection_test.cpp`，ASan/UBSan）和音频处理（`checks/au_process_test.py`）。

`MEIZU21_RELEASE=1` 是发布模式：串口日志默认关、守护进程输出静默。去掉它就是开发模式。

## 已验证的部分

在构建机上（2026-11-28）：

1. `scripts/assemble.sh` 从网络按固定提交拉取全部上游并打补丁，得到的 `native/xnu-meizu21`、`native/darwinboot-meizu21`、`native/graphics-runtime-v2`、`native/mesa-meizu`、`native/meizu21` 与开发树逐文件比较：除了刻意移除的固件文件、旧版本脚本和机器路径外完全一致；外部仓库的本地修改数量也一致。
2. `make-private-inputs.py` 用原始固件重新生成的 6 个头文件的字节数组、Wi-Fi 镜像里的 9 个文件，与开发树里的逐字节相同。

没有验证：在干净环境里从头编译出 boot 镜像，以及用自己生成的镜像刷机。
