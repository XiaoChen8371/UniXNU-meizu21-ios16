<div align="center">

# UniXNU · meizu21 (iOS 16.5 Extended)

**魅族 21 原生 iOS 16.5（20F66）移植与硬件扩展版**

Snapdragon 8 Gen 3 (SM8650) · Adreno 750 · Darwin 22 / XNU 8796.141.3

> 本仓库基于 **[Yish1/UniXNU-meizu21](https://github.com/Yish1/UniXNU-meizu21)**（基准版本 D447，上游提交 `311391e`）继续开发维护，保留完整上游历史与许可声明。

[扩展特性（Stage 4–12af）](docs/stage12-features.md) · [功能状态](docs/status.md) · [命令行刷机工具](docs/flashing.md) · [已修复问题](docs/fixes.md) · [未解决问题](docs/open-issues.md) · [构建](docs/building.md) · [版本历史](docs/history.md) · [English](README.en.md)

</div>

基于 [Yish1/UniXNU-meizu21](https://github.com/Yish1/UniXNU-meizu21) 与 [UniXNU](https://github.com/UniXNU/UniXNU) 生态，在 D447 原生桌面与驱动基线之上，进一步为魅族 21（SM8650）补齐了**双系统图形引导菜单与 GPT 分区拆分器、硬件 mBack 压感按键、Aicy 灵动光环（原版充电逻辑 + 音乐律动 + 封面取色）、Wi-Fi 自动保存与开机自动重连、侧载 IPA 安装与局域网传文件/存相册 Web 服务、Metal/壁纸渲染修复（v32）以及命令行刷机与回滚工具**。

> **开发阶段项目，不适合作为日常系统。** 完整首刷会清空目标数据分区（`userdata` 或双系统 `unixnu`）；仅更新 `boot` 时数据保留。仓库**不包含、也不提供** iOS 系统镜像（IPSW）、Xcode SDK、96 MiB `boot.img`、手机厂商固件或分区备份，这些均需从合法来源自行取得。本项目不绕过、也不伪造苹果账号或设备认证。

## 相对上游 [Yish1/UniXNU-meizu21](https://github.com/Yish1/UniXNU-meizu21)（D447）的新增与改进

| 模块 | 版本阶段 | 验证状态 | 主要改动 |
| --- | --- | --- | --- |
| **双系统 UEFI 菜单 & GPT 拆分** | Stage 4 | ✅ 真机 | `board/components/MeizuDualBootMenu.c`（iOS 16.5 / Flyme 12.6 图形双系统菜单，安全切换 LUN0/LUN4 A/B 属性）与 `MeizuGptSplitter.c` / `board/tools/plan-dualboot-gpt.py`（从 `userdata` 划出 1 MiB 对齐的 `unixnu` 分区）；`osfmk/console/video_console.c` 静默启动进度条。 |
| **硬件 mBack 压感按键** | Stage 12q–12t | ✅ 真机 | `kernel/overlay/iokit/Kernel/meizu21-ufs-root/MeizuMBack.inc`（CS_PRESS M68，GPIO72/73 I2C `0x72` + IRQ GPIO66 + PM8550VS GPIO4 1.8V / RPMh BOB1），映射为 iOS 物理 Home 键（单按返回桌面、双击多任务、长按 Siri、息屏唤醒）并联动 mEngine 震动反馈，支持 `kern.meizu_mback` 与串口 `mback` 命令。 |
| **Aicy 灵动光环（AW20072）** | Stage 12q–12x | ✅ 真机 | `kernel/overlay/iokit/Kernel/meizu21-ufs-root/MeizuAicyRing.inc`（GPIO78/79 I2C `0x3a`、RST GPIO100，16 颗 RGB LED）：支持 Flyme 15:10:8 校准充电光效、120 Hz 低通低音 + 全频能量单色柔和音乐律动、Now Playing 专辑封面主色平滑同步、mBack 按压闪光与手动灯效（`kern.meizu_ring` / 串口 `ring`）。 |
| **Wi-Fi 自动保存与开机自动重连** | Stage 12t | ✅ 真机 | `MeizuAth12k.inc` / `MeizuAth12kA80211.inc` + root-only `kern.meizu_wifi` sysctl + `MeizuIpaInstaller.m`（`0600` 持久化保存已验证成功的网络，开机自动重连并屏蔽未请求的 `wifid` 断开事件），解决上游重启后需重新输密码的痛点。 |
| **IPA 侧载与局域网 Web 控制台（`:8088`）** | Stage 12i–12aa | ✅ 真机 | `board/components/MeizuIpaInstaller.m`：IPA 上传与 DER 临时签名、持久化 `ApplicationType=System`（修复侧载 App 上下黑边）、灵动光环 / mBack / Wi-Fi 配置卡片、电脑 ↔ 手机大文件传输（直存“文件” App `MeizuTransfer`）与 `Photos.framework` 一键存相册、只读隐私过滤 `/api/diag/oslog`。 |
| **桌面/控制中心/灵动岛适配** | Stage 12 | ✅ 真机 | `board/components/MeizuDesktopCompat.c`：控制中心竖屏居中、右侧音量条位置与灵动岛参数（`com.meizu.compat.plist` 热加载）、标准 iPhone X 桌面布局修正；`sweet_amfi.c` 放行用户侧载 App `@rpath`。 |
| **Metal 与壁纸管线修复** | Stage 12aa–12af (`v27–v32`) | ⚠️ `v27–v31` 真机 / `v32` 离线编译校验 | `SweetSurface.cpp` 补齐 selector 13 `maxWidth/maxHeight/maxBytesPerRow`；`board/graphics/MeizuMetalFix.m`（v32）补齐 `<MTL*>` 协议声明、Turnip heap/aliasable 函数接入、PaperBoardUI ATX→PNG 回退、MZPB v2 色彩元数据保留与 `420f/420v -> 32BGRA` IOSurface 转换（`v32` 已在主机完成离线编译与回环校验，待真机实测）。 |
| **音频调试扩展** | Exp 1–4 | ⚠️ 部分真机 | `Meizu21Gpr.inc` 24-bit Q27 与 3 模块 `PCM_CNV` 图路径、`MeizuAmpCalibration.h` 只读出厂校准对比诊断（`meizu21_amp_cal_diag=1`）；扬声器音质仍属未彻底解决项。 |
| **交互式双系统刷机向导 & 安卓切换模块** | 本次收尾 | ✅ 主机测试 | `tools/meizu21-wizard.py`（跨平台）与 `tools/windows/meizu21-wizard.ps1`（Windows 原生）：打开即分步提示操作流程与风险、手把手引导进 Fastboot、自定义设置苹果/安卓各自空间（多少 G，带可视化容量条）、校验并刷入镜像，最后自动打包 `board/android/meizu21-dualboot-return/` 安卓返回切换模块（Magisk/KernelSU/SukiSU/APatch）并支持一键 `adb push`；同时保留非交互 CLI `tools/flash-meizu21.py` / `tools/windows/flash-meizu21.ps1`。 |

详见 [docs/stage12-features.md](docs/stage12-features.md) 与 [docs/status.md](docs/status.md)。

## 命令行刷机快速上手

> 刷机前请**务必自行备份原厂 `boot.img`**（fastboot 无法从手机回读 `boot` 分区）。仓库不包含构建产出的 `boot.img` / `system.img` / `data.img`。

### 方式一：交互式引导刷机向导（推荐新手 / 双系统全流程）

打开后即展示分步菜单与引导界面：**刷前风险提示 → 引导进入 Fastboot 模式 → 自定义苹果/安卓各分多少 G（带可视化容量条）→ 校验并刷入镜像 → 自动打包并引导在安卓刷入「双系统返回切换模块」**（支持 `--demo` / `-Demo` 不连手机完整预览全部步骤）：

```bash
# 跨平台 Python 交互式向导（Windows / Linux / macOS）
python3 tools/meizu21-wizard.py
python3 tools/meizu21-wizard.py --demo       # 离线演示模式，不连手机可预览全流程
python3 tools/meizu21-wizard.py --dry-run    # 只做校验并打印指令，绝不写入
```

```powershell
# Windows 原生 PowerShell 交互式向导（无需安装 Python）
.\tools\windows\meizu21-wizard.ps1
.\tools\windows\meizu21-wizard.ps1 -Demo
```

### 方式二：无交互命令行工具（适合老手 / 自动化脚本）

### 跨平台 Python 命令行（Windows / Linux / macOS）

```bash
# 1. 离线校验 96 MiB boot 镜像（自动匹配同目录 .sha256，--deep 解析 XNUP 载荷）
python3 tools/flash-meizu21.py verify ./boot.img --deep

# 2. 只读查看 fastboot 设备状态、当前槽位与分区大小
python3 tools/flash-meizu21.py info

# 3. 仅更新 boot_b（保留 userdata / unixnu 数据；建议先加 --dry-run 演练）
python3 tools/flash-meizu21.py boot ./boot.img --slot b --set-active --dry-run
python3 tools/flash-meizu21.py boot ./boot.img --slot b --set-active

# 4. 首次完整刷机（会清空目标 userdata 或双系统 unixnu 分区！）
python3 tools/flash-meizu21.py full --boot ./boot.img --system ./system.img --data ./data.img --slot b

# 5. 安全回滚到已验证的旧版 iOS boot（如 v16）或原厂 Flyme boot（--stock 会拒绝误刷 iOS 镜像）
python3 tools/flash-meizu21.py rollback ./v16-boot.img --slot b
python3 tools/flash-meizu21.py rollback ./stock/boot.img --stock --slot b
```

### Windows 原生 PowerShell 命令行（无需安装 Python）

```powershell
# 1. 离线校验镜像
.\tools\windows\flash-meizu21.ps1 -Action verify -Image .\boot.img

# 2. 只读查看 fastboot 设备信息
.\tools\windows\flash-meizu21.ps1 -Action info

# 3. 仅更新 boot_b（保留数据，先演练再刷入）
.\tools\windows\flash-meizu21.ps1 -Action boot -Image .\boot.img -Slot b -SetActive -DryRun
.\tools\windows\flash-meizu21.ps1 -Action boot -Image .\boot.img -Slot b -SetActive

# 4. 首次完整刷机（清空目标分区）
.\tools\windows\flash-meizu21.ps1 -Action full -Image .\boot.img -SystemImage .\system.img -DataImage .\data.img -Slot b

# 5. 回滚到原厂 Flyme boot（自动拦截 iOS XNUP 镜像防止误刷）
.\tools\windows\flash-meizu21.ps1 -Action rollback -Image .\stock\boot.img -Stock -Slot b
```

更多分区布局、USB 串口命令（含新增的 `ring` / `mback` / `wifiauto`）与排错见 [docs/flashing.md](docs/flashing.md)。

## 目标设备

| 项目 | 配置 |
| --- | --- |
| 机型 | 魅族 21（meizu21，面板 M2461） |
| 已测试 | 12 GB / 512 GB 机型，原厂 Flyme 12.6.0.0A，b 槽启动，Bootloader 已解锁 |
| SoC / GPU | Qualcomm SM8650 / Adreno 750 |
| 显示 | 1080 × 2340 OLED，DSC 压缩，120 Hz |
| iOS 用户空间 | iOS 16.5（20F66），iPhone X（iPhone10,3 / iPhone10,6）固件 |
| 内核 | 自行编译的 XNU 8796.141.3（Darwin 22） |

## 仓库结构

```text
kernel/       XNU：对 apple-oss-distributions/xnu 固定版本的补丁 + 新增/修改文件（含 mBack、Aicy Ring、Wi-Fi 持久化、SweetSurface 修复）
bootloader/   DarwinBoot：对 UniXNU/DarwinBoot 的补丁 + 新增文件
graphics/     metal2vulkan 运行时与 Mesa Turnip 的补丁
board/        板级代码：双系统菜单、GPT 拆分器、IPA 安装器、DesktopCompat、MeizuMetalFix、音频插件、构建与打包脚本
external/     构建直接使用的第三方仓库（Ath12kWifi、UEFI 等）上的本地修改
scripts/      assemble.sh（组装工作区）、build-release.sh（编译发布版 boot）等入口
tools/        跨平台 Python CLI（flash-meizu21.py）与 Windows PowerShell CLI（windows/flash-meizu21.ps1）及离线单测
docs/         文档（含 Stage 4–12af 扩展特性说明与刷机指南）
sources.lock.json      每个上游组件的仓库地址和固定提交
proprietary-files.txt  需要自己准备的私有输入及其哈希
```

## 致谢与上游来源

本仓库**直接基于并感谢以下上游项目**：

- **[Yish1/UniXNU-meizu21](https://github.com/Yish1/UniXNU-meizu21)**（D447，`311391e`）：本仓库的直接上游与核心基础，完成了魅族 21 iOS 16.5 的完整引导链、八核 SMP、DPU/DSC 零拷贝显示、Adreno 750 Metal/Turnip 图形栈、WCN7850 Wi-Fi/蓝牙、CS35L43 扬声器与 RT6010 震动等核心移植工作。
- [UniXNU](https://github.com/UniXNU/UniXNU) 及其组件：[DarwinBoot](https://github.com/UniXNU/DarwinBoot)、[AdrenoMetal](https://github.com/UniXNU/AdrenoMetal)、[metal2vulkan](https://github.com/UniXNU/metal2vulkan)、[Ath12kWifi](https://github.com/UniXNU/Ath12kWifi)、Adreno740、AdrenoFirmware。
- [UniXNU-houji](https://github.com/lonzzi/UniXNU-houji)（小米 14，SM8650）、[unixnu-meizu21](https://github.com/XiaoChen8371/unixnu-meizu21)、[hakios-xnu-kernel](https://github.com/oosexgang/hakios-xnu-kernel)、[uefi-sheng](https://github.com/loolooc/uefi-sheng)、[UniXNU-sm8650-common](https://github.com/loolooc/UniXNU-sm8650-common)、[mu_basecore](https://github.com/microsoft/mu_basecore)。
- [Mesa](https://gitlab.freedesktop.org/mesa/mesa)（Turnip）、[Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers)、[Apple XNU](https://github.com/apple-oss-distributions/xnu)，以及 Linux 内核与公开的魅族 21 / SM8650 硬件参考实现。

## 许可证与免责声明

混合许可证，各文件保留原有版权声明与 SPDX 标识，详见 [COPYING.md](COPYING.md) 与 [LICENSE](LICENSE)（BSD-2-Clause-Patent）。

iOS、iPhone、Metal 等是 Apple Inc. 的商标，魅族、Flyme、mBack、Aicy 是珠海市魅族科技有限公司的商标，Snapdragon 和 Adreno 是 Qualcomm 的商标。本项目与上述公司无关，仅用于个人拥有的设备上的学习与研究；刷机可能导致数据丢失或设备无法启动，风险自负。
