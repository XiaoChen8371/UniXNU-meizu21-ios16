<div align="center">

# UniXNU · meizu21

**魅族 21 的原生 iOS 16.5 移植**

Snapdragon 8 Gen 3 (SM8650) · Adreno 750 · Darwin 22 / XNU 8796.141.3

[功能状态](docs/status.md) · [已修复问题](docs/fixes.md) · [未解决问题](docs/open-issues.md) · [踩坑记录](docs/pitfalls.md) · [构建](docs/building.md) · [刷机与日志](docs/flashing.md) · [架构](docs/architecture.md) · [版本历史](docs/history.md) · [English](README.en.md)

</div>

基于 [UniXNU](https://github.com/UniXNU/UniXNU) 生态，为魅族 21 适配引导、XNU 内核、板级驱动、Adreno 图形栈和 iOS 16.5（20F66）用户空间。手机能开机进入锁屏和桌面，八核、原生分辨率显示、触摸、按键、Wi-Fi、蓝牙、震动、扬声器、电量读数和 GPU 加速渲染都已在真机上工作。

> **开发阶段项目，不适合作为日常系统。** 刷机会清空手机的 userdata（安卓全部数据）。仓库不包含、也不提供 iOS 系统镜像、SDK、厂商固件或分区备份，这些都需要你自己从合法来源取得。本项目不绕过、也不伪造苹果的任何账号或设备认证，依赖这些认证的在线服务（App Store、天气等）不可用。

## 目标设备

| 项目 | 配置 |
| --- | --- |
| 机型 | 魅族 21（meizu21，面板 M2461） |
| 已测试 | 12 GB 内存版，原厂 Flyme 12.6.0.0A，b 槽启动，Bootloader 已解锁 |
| SoC / GPU | Qualcomm SM8650 / Adreno 750 |
| 显示 | 1080 × 2340 OLED，DSC 压缩，120 Hz |
| iOS 用户空间 | iOS 16.5（20F66），iPhone X（iPhone10,3 / iPhone10,6）固件 |
| 内核 | 自行编译的 XNU 8796.141.3（Darwin 22） |
| 引导链 | 原厂 ABL → boot 分区里的 UEFI + DarwinBoot → XNU |
| 存储布局 | userdata 开头放 APFS 系统卷，userdata + 8 GiB 起放 64 GiB 的 HFSX 数据卷 |

其他内存/存储版本（16 GB、512 GB）和 a 槽都没有测试过。

## 功能状态（D447）

| 功能 | 状态 | 说明 |
| --- | --- | --- |
| 开机、锁屏、桌面、设置 | ✅ 可用 | 开机约 50–70 s 进入桌面 |
| 数据保存 | ✅ 可用 | 数据卷跨重启保留；系统时间每次开机从构建时刻起算，联网后校时 |
| CPU | ✅ 可用 | 8 核在线，EPSS 调频，触摸时提频 |
| 内存 | ✅ 可用 | iOS 可用 11152 MiB（12 GB 机型） |
| 显示 | ✅ 可用 | 原生分辨率，直接翻页（零拷贝）输出，亮灭屏和熄屏面板睡眠 |
| GPU 加速 | ✅ 部分 | 真实硬件提交，Metal 经 metal2vulkan + Turnip；常见滑动约 100 fps |
| 触摸 / 按键 | ✅ 可用 | Goodix Berlin-D；电源键、音量键、点击唤醒 |
| Wi-Fi | ✅ 可用 | 扫描（2.4/5 GHz）、WPA2、DHCP、DNS、上网；⚠️ 重启后可能要重新输入密码 |
| 蓝牙 | ✅ 部分 | 系统 bluetoothd 运行，耳机连接、A2DP 播放可用；厂商命令为合成应答 |
| 扬声器 | ⚠️ 能出声 | CS35L43 功放固件运行，但音质差，原因未查明 |
| 震动 | ✅ 可用 | 原厂波形 |
| 电池 | ✅ 读数 | 电量、电压可信；没有充电控制策略 |
| 照片编辑、小组件、壁纸库 | ✅ 可用 | 壁纸进程开机时偶尔崩溃一次后自动恢复 |
| Safari | ✅ 可用 | 部分 WebGL 扩展不可用 |
| 待机 | ⚠️ 偏温 | 熄屏后面板睡眠、GPU 断电；CPU 只有 WFI，没有深度睡眠 |
| 天气、App Store 等在线服务 | ❌ | 需要苹果设备认证（FairPlay），不在本项目范围 |
| 应用首次打开的启动画面 | ❌ | 首次打开先黑屏，直到应用自己画出第一帧 |
| 相机、基带/通话、GNSS、传感器、指纹、AirDrop | ❌ | 未适配 |

逐项的实现、验证方式和限制见 [功能状态](docs/status.md)。

## 文档

| 文档 | 内容 |
| --- | --- |
| [功能状态](docs/status.md) | 每个模块的现状、实现位置、验证情况 |
| [已修复问题](docs/fixes.md) | 每个问题的现象、根因和修法，按模块整理 |
| [未解决问题](docs/open-issues.md) | 尚未解决的问题、已经尝试过的方案和下一步 |
| [踩坑记录](docs/pitfalls.md) | 开发中走过的弯路和总结出的规则 |
| [架构](docs/architecture.md) | 启动链、目录结构、各组件之间的关系 |
| [构建](docs/building.md) | 环境、私有输入、组装工作区、编译 |
| [刷机与日志](docs/flashing.md) | 分区布局、刷机、还原、USB 串口日志和命令 |
| [版本历史](docs/history.md) | D1 到 D447 的主要里程碑 |
| [模块笔记](docs/notes/) | 开发过程中的模块笔记（Wi-Fi、GPU、音频、显示等），比上面的文档更细，但可能有过时内容 |
| [porting.toml](porting.toml) | UniXNU 设备记录（英文） |

## 仓库结构

```text
kernel/       XNU：对 apple-oss-distributions/xnu 固定版本的补丁 + 新增文件
bootloader/   DarwinBoot：对 UniXNU/DarwinBoot 的补丁 + 新增文件
graphics/     metal2vulkan 运行时与 Mesa Turnip 的补丁
board/        板级代码：驱动组件、1 号进程、兼容库、Metal 插件、音频插件、构建与打包脚本
external/     构建直接使用的第三方仓库（Ath12kWifi、UEFI 等）上的本地修改
scripts/      assemble.sh（组装工作区）、build-release.sh（编译发布版 boot）等入口
tools/        Windows 刷机 / 还原脚本
docs/         文档
sources.lock.json      每个上游组件的仓库地址和固定提交
proprietary-files.txt  需要自己准备的私有输入及其哈希
```

## 快速开始

```bash
git clone https://github.com/<你的账号>/UniXNU-meizu21.git
cd UniXNU-meizu21
scripts/assemble.sh work           # 拉取固定版本的上游并打补丁，生成 work/ 工作区
```

之后按 [构建](docs/building.md) 准备私有输入（iOS 16.5 固件、SDK、手机自己的厂商固件）并编译，按 [刷机与日志](docs/flashing.md) 刷入。

## 致谢与来源

本项目建立在许多开源项目之上，主要包括：

- [UniXNU](https://github.com/UniXNU/UniXNU)：构建框架、组件目录与移植文档；[DarwinBoot](https://github.com/UniXNU/DarwinBoot)、[AdrenoMetal](https://github.com/UniXNU/AdrenoMetal)、[metal2vulkan（UniXNU 分支）](https://github.com/UniXNU/metal2vulkan)、[Ath12kWifi](https://github.com/UniXNU/Ath12kWifi)、Adreno740、AdrenoFirmware 等组件。
- [UniXNU-houji](https://github.com/lonzzi/UniXNU-houji)（小米 14，同为 SM8650）：本项目内核的组装基础（UFS 根卷、HFS、libpthread、BearSSL、GPU 驱动等），沿用其文件与许可证声明。
- [unixnu-meizu21](https://github.com/XiaoChen8371/unixnu-meizu21)：更早的魅族 21 适配，启动链与原厂固件交接的参考。
- [hakios-xnu-kernel](https://github.com/oosexgang/hakios-xnu-kernel)：iOS 用户空间兼容经验、主机工具链（ld64 等）。
- [uefi-sheng](https://github.com/loolooc/uefi-sheng)、[UniXNU-sm8650-common](https://github.com/loolooc/UniXNU-sm8650-common)、[mu_basecore](https://github.com/microsoft/mu_basecore)：UEFI 与 SoC 参考。
- [Mesa](https://gitlab.freedesktop.org/mesa/mesa)（Turnip）、[Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers)、[Apple XNU](https://github.com/apple-oss-distributions/xnu)。
- Linux 内核的 ath12k、hci_qca、cs35l41/cs35l43 等驱动，以及 OnePlus / Qualcomm 公开的 SM8650 内核源码，作为硬件行为参考。

## 许可证

混合许可证，各文件保留原有版权声明，详见 [COPYING.md](COPYING.md)。本项目新增的代码以文件头 SPDX 标识为准。

## 免责声明

iOS、iPhone、Metal 等是 Apple Inc. 的商标，魅族是珠海市魅族科技有限公司的商标，Snapdragon 和 Adreno 是 Qualcomm 的商标。本项目与上述公司无关，也未获其认可。请只在你自己拥有的设备上、使用你合法取得的软件进行研究和学习。刷机可能导致数据丢失或设备无法启动，风险自负。
