# 功能状态

基准版本：**D447 + Stage 4–12af（基于 [Yish1/UniXNU-meizu21](https://github.com/Yish1/UniXNU-meizu21) `311391e` 扩展）**。“真机验证”指在魅族 21（12 GB，Flyme 12.6.0.0A 固件，b 槽）上由串口日志或使用者确认；“主机验证”指在构建机上运行的测试；其余为只有源码实现。详情另见 [docs/stage12-features.md](stage12-features.md)。

路径中的 `kernel/`、`board/` 是本仓库目录；组装后的工作区里它们分别位于 `native/xnu-meizu21/`、`native/meizu21/`。

## 引导与启动

| 项目 | 状态 | 实现与说明 |
| --- | --- | --- |
| 引导链 | ✅ 真机 | 原厂 ABL 加载 boot 分区里的 UEFI 负载，DarwinBoot 准备设备树、内存图和 Darwin 22 的 736 字节启动参数，再进入 XNU。boot 镜像必须保持 96 MiB 并带 AVB 尾部（`board/boot_avb.py`）。 |
| UEFI 内存图 | ✅ 真机 | `scripts/build-menu-firmware.py` 把设备树 `/memory` 里全部可用 DRAM 公布为 Conventional 内存（D229/D230），iOS 可用内存 6.2 GB → 11152 MiB。 |
| 1 号进程 | ✅ 真机 | `board/components/MeizuApfsInit.c`：建立 dyld 共享缓存别名（`/System/Library/Caches`、`dyld` → OS cryptex），挂载数据卷，准备网络配置，转发部分守护进程日志，再交给 launchd。 |
| 开机画面 | ✅ 真机 | 字符画 “MEIZU 21 / COOLAPK Yish_”（`kernel/overlay/osfmk/console/meizu_splash_data.h`），开机滚动日志保留，方便其他机器开不了机时拍照反馈。 |
| 发布模式 | ✅ 真机 | `MEIZU21_RELEASE=1`：串口日志默认关（`log true` 打开），守护进程调试输出关闭，panic 仍显示。 |
| fastboot boot（临时启动） | ❌ | 不可用，只能刷入 boot 分区。 |

## CPU、内存与中断

| 项目 | 状态 | 实现与说明 |
| --- | --- | --- |
| 八核 SMP | ✅ 真机 | GIC 与定时器在 `kernel/overlay/pexpert/arm/Meizu21SmpGic.*`；8/8 在线。 |
| 调频（EPSS） | ✅ 真机 | 4 个频率域，触摸时提到 2.96/3.15 GHz 档，空闲回落；见 [notes/dvfs.md](notes/dvfs.md)。 |
| 空闲延迟与定时器 | ✅ 真机 | `powergate_latency=30000 ns`，短延迟改为自旋（D286/D287），定时器中断从约 31 kHz 降到约 1.4 k/s。 |
| CPU 深度睡眠 | ❌ | 只有 WFI，没有 PSCI CPU_SUSPEND，待机偏温的主要嫌疑（未证实）。 |
| 温控 | ⚠️ | TSENS 读数和限频可用，但传感器分配与门限借自另一机型，见 [notes/thermal.md](notes/thermal.md)。 |

## 存储与文件系统

| 项目 | 状态 | 实现与说明 |
| --- | --- | --- |
| UFS | ✅ 真机 | 原生 UFS 驱动 `kernel/overlay/iokit/Kernel/meizu21-ufs-root/`，按 GPT 分区名找 userdata，不写死 LBA。 |
| 系统卷 | ✅ 真机 | userdata 开头：4096 字节 `MZIOSR01` 头（长度 + SHA-256）+ APFS。长度在 256 MiB–60 GiB 且 4096 对齐即可，换系统镜像不用换内核（D378）。 |
| 数据卷 | ✅ 真机 | userdata + 8 GiB 起 64 GiB 的 HFSX，挂到 `/private/var`（D382），跨重启保留（D383 起“seed kept”）。 |
| 原厂固件读取 | ✅ 真机 | 从 modem 分区的 FAT 只读取本机固件；Wi-Fi 固件以 FAT16 镜像随内核携带（D374）。 |

## 显示

| 项目 | 状态 | 实现与说明 |
| --- | --- | --- |
| DPU / DSI / DSC | ✅ 真机 | 1080×2340，扫描行宽 4320。条纹问题靠从编码器寄存器重发 PPS 修好（D105–D107）。 |
| 帧输出 | ✅ 真机 | 开机 60 s 后默认“直接翻页”（零拷贝）：合成器表面放在 Display Reserved 区的 3 个 10 MiB 槽里由显示直接扫描（D403/D404/D412/D423）。 |
| 亮灭屏 | ✅ 真机 | 背光、OLED 亮灭、点击唤醒（D182–D185）；亮屏等首帧推上屏再亮背光（D393）。 |
| 面板睡眠 | ✅ 真机 | 熄屏 30 s 后发 DCS 0x28/0x10，唤醒 0x11/0x29（D443/D445）；读回电源模式 0x08 / 0x9f 验证。 |
| 帧率 | ⚠️ | 常见滑动约 100 fps（设置 101.7、Safari 94.4），没稳定到 120 fps。 |

## GPU 与图形

| 项目 | 状态 | 实现与说明 |
| --- | --- | --- |
| 内核 GPU 驱动 | ✅ 真机 | `kernel/overlay/iokit/Kernel/meizu21-ufs-root/Adreno740/`（目录名沿用上游，硬件是 A750）：GMU 启动、HFI、环形缓冲提交、VM、栅栏。 |
| GPU 地址空间 | ✅ 真机 | 32 个客户端槽，共享地址窗口由内核放置（D418），合成器独占 0x80000000–0xB0000000。 |
| GPU 断电（IFPC） | ✅ 真机 | 开机 120 s 后启用 HFI feature 9，空闲 50 ms 释放 OOB 投票，GX 掉电（D444/D445）。 |
| Metal | ✅ 部分 | `board/graphics/metal/`（AdrenoMetal 前端）+ `graphics/runtime`（metal2vulkan v2）+ `graphics/turnip`（Mesa Turnip 的 Darwin 后端）。完整 Metal 3 未验证。 |
| 小组件 | ✅ 真机 | 双平面 RGB 表面（`RGB8_444_2P`）用 RGBA8 副本渲染后写回（D415/D416）。久用和大量小组件未测。 |
| 照片编辑 | ✅ 真机 | Core Image 拼接库、AIR 反射、函数常量等补齐（D424–D431），用户确认可用。 |
| GPU 故障恢复 | ❌ | 设备一旦 poison（DeviceLost）就不会恢复，只能重启（D391/D392 见过一次）。 |

## 输入

| 项目 | 状态 | 实现与说明 |
| --- | --- | --- |
| 触摸 | ✅ 真机 | Goodix Berlin-D，GPIO 模拟 SPI（`board/components/MeizuGoodixTouch/`，内核 `MeizuGoodixDriver.inc`），IOHID 事件 `kernel/overlay/iokit/Kernel/arm/hid/SweetHID.cpp`。空闲只读 1 字节状态（D289）。 |
| 锁屏后触摸失效 | ✅ 已修 | D438：熄屏过滤只丢弃熄屏后才开始的触摸。 |
| 按键 | ✅ 真机 | PMIC/TLMM 电源键与音量键（D171 修复观察者通道争用）。 |
| 硬件 mBack 压感按键 | ✅ 真机 | `kernel/overlay/iokit/Kernel/meizu21-ufs-root/MeizuMBack.inc`（CS_PRESS M68，GPIO72/73 I2C `0x72` + IRQ GPIO66）映射为 iOS 物理 Home 键并联动 mEngine 震动反馈（Stage 12q）。 |
| Aicy 灵动光环 | ✅ 真机 | `kernel/overlay/iokit/Kernel/meizu21-ufs-root/MeizuAicyRing.inc`（AW20072，GPIO78/79 I2C `0x3a`）：Flyme 充电光效、120 Hz 低音+全频单色柔和音乐律动、专辑封面主色同步与 mBack 闪光（Stage 12q–12x）。 |

## 网络与无线

| 项目 | 状态 | 实现与说明 |
| --- | --- | --- |
| Wi-Fi（WCN7850） | ✅ 真机 | UniXNU Ath12kWifi 驱动作为内核模块（D192 起），用户态 wpa_supplicant 2.12 认证（D198），en0 + DHCP（D199）+ DNS。5 GHz 在 11d=CN 后保留（D401）。 |
| Wi-Fi 保存与重连 | ✅ 真机 | Stage 12t 新增 root-only `kern.meizu_wifi` 桥接、`gAutoJoinGuard` 与 `MeizuIpaInstaller.m` `0600` 持久化，重启后自动重连已验证 Wi-Fi；系统原生的 `known-networks.plist` 仍未直接写入。 |
| 蓝牙（WCN7850） | ✅ 部分 | GENI UART 3 Mbps（D284），Skywalk UART 通道（D271），系统 bluetoothd 与 BlueTool 运行，A2DP 耳机播放（D283）。厂商命令返回合成成功，多广播、LE 扫描过滤等依赖它们的功能不真实。 |
| 基带 / 通话 / 短信 | ❌ | 未适配。 |
| AirDrop | ❌ | 系统没有 AWDL，需要在 Wi-Fi 驱动里从零实现。 |

## 音频与震动

| 项目 | 状态 | 实现与说明 |
| --- | --- | --- |
| 扬声器 | ⚠️ 能出声 | ADSP GPR/APM 通路 + 两颗 CS35L43 功放固件运行（D430 按 CS35L43 重新初始化）。音质差，原因未查明，见 [未解决问题](open-issues.md#扬声器音质差)。 |
| 蓝牙音频 | ✅ 真机 | 系统 BTAudioHALPlugin 可见后 A2DP 推流（D283）。 |
| 麦克风 | ❌ | 未接通。 |
| 震动（RT6010） | ✅ 真机 | 原厂波形，经 CoreAudio 触觉通路。 |

## 电源

| 项目 | 状态 | 实现与说明 |
| --- | --- | --- |
| 电池 | ✅ 真机 | ADSP battmgr 读电量和电压，接到 IOPMPowerSource。 |
| 充电控制 | ❌ | 没有充电策略、电流和电池温度保护。 |
| 关机 | ⚠️ | 拔掉 USB 后保持关机；插着线时的行为未解决。 |
| 熄屏功耗 | ⚠️ | 熄屏 10 分钟：忙 0.02–0.04 核，GPU 100% 断电，定时器约 1.1–1.4 k/s，结温 42–44 °C（插 USB 供电）。离线耗电与过夜未测。 |

## 用户空间与应用

| 项目 | 状态 | 说明 |
| --- | --- | --- |
| SpringBoard | ✅ | D447 修复开机偶发崩溃（8 次开机 0 次）。 |
| 中文显示 | ✅ | 根镜像带完整 PingFang 与 Emoji（d34）。 |
| 壁纸 | ⚠️ 推进中 | `v27–v31` 已修复设置壁纸闪退、补齐 `SweetSurface` limits 与 Turnip heap/aliasable；`v32` 新增 `PBUIImageEncoder` 返回类型修复与 `420f/420v -> 32BGRA` 转换（已完成主机编译校验，待真机实测照片壁纸是否脱离纯黑）。 |
| 侧载 IPA 与局域网传文件 | ✅ 真机 | `board/components/MeizuIpaInstaller.m`（`:8088`）：DER 重签、持久化 `RegistrationType=System`（消除侧载黑边，Stage 12p）、Files.app 互传与 `Photos.framework` 导入相册（Stage 12y–12z）。 |
| Safari | ✅ 部分 | 能上网；部分 WebGL 扩展不可用；`com.apple.Safari.History` 偶发 SIGABRT。 |
| 天气 / App Store / 播客 | ❌ | 卡在苹果设备认证（推断为 FairPlay/Mescal 签名），本项目不绕过。 |
| 首次打开应用 | ❌ | splashboardd 不生成启动图，首次打开先黑屏。 |
| 相机、传感器、GNSS、指纹 | ❌ | 未适配。 |

## 诊断

| 项目 | 状态 | 说明 |
| --- | --- | --- |
| USB 串口 | ✅ 真机 | 原生 CDC-ACM，Linux `/dev/ttyACM0`、Windows COM 口；发布版默认静默，`log true` 打开。命令见 [刷机与日志](flashing.md#串口命令)。 |
| 崩溃报告 | ✅ 真机 | 内核在用户进程崩溃时打印信号、pc、所在映像和偏移（`CRASH ...` 行），可配合 dyld 共享缓存符号化。 |
| 诊断页 | ✅ 真机 | 音量键组合进入的 6 页内核诊断画面，见 [notes/diagnostics.md](notes/diagnostics.md)。 |
