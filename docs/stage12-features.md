# Stage 4 – Stage 12af 扩展特性与改动说明

本仓库基于 **[Yish1/UniXNU-meizu21](https://github.com/Yish1/UniXNU-meizu21)**（D447，`311391e`），在其已验证的原生 iOS 16.5（20F66）基线之上新增了以下功能与修复。主机验证结果与真机验证结果严格分开标注。

## 1. 双系统 UEFI 菜单与 LUN 0 GPT 拆分（Stage 4）

- **代码位置**：
  - `board/components/MeizuDualBootMenu.c`、`board/components/meizu_dualboot_assets.h`、`board/components/meizu_ab_gpt.h`
  - `board/components/MeizuGptSplitter.c`、`board/components/meizu_gpt_split.h`
  - `board/tools/plan-dualboot-gpt.py`（离线规划与 CRC 校验）
  - `kernel/patches/meizu21.patch` 中的 `osfmk/console/video_console.c`（静默启动进度条）
- **实现**：`Meizu21XnuLoader.efi` 在完成 UFSDxe 与 GOP 初始化后链入 `native.loader`（`MeizuDualBootMenu`），提供 Flyme 12.6 / iOS 16.5 图形选择界面；选择 iOS 时链入 `native.dboot`（DarwinBoot），选择 Flyme 时安全切换 LUN 0 / LUN 4 A/B GPT 属性并重启。`MeizuGptSplitter` 支持在设备端一次性将 `userdata` 拆分为 `userdata` + 1 MiB 对齐的 `unixnu`，带写入回读与主/备 GPT CRC 双重校验。
- **状态**：✅ 真机验证（b 槽双系统日常切换正常）。

## 2. 硬件 mBack 压感按键（Stage 12q–12t）

- **代码位置**：
  - `kernel/overlay/iokit/Kernel/meizu21-ufs-root/MeizuMBack.inc`
  - `kernel/overlay/iokit/Kernel/arm/hid/SweetHID.cpp`（导出底部触摸坐标/时间戳供可选防误触门控）
  - `kernel/overlay/iokit/Kernel/arm/MeizuWifi.inc`（`meizu21_rpmh_enable_only` 安全开启 BOB1）
  - `kernel/overlay/bsd/kern/sweet_amfi.c`（`kern.meizu_mback` sysctl）与 `Meizu21Usb.inc`（`mback` 串口命令）
- **实现**：驱动 Chipsea CS_PRESS M68（TLMM GPIO72/73 I2C `0x72`，IRQ GPIO66，PM8550VS GPIO4 1.8V + BOB1 2.8V），按压事件映射为 iOS 物理 Home 键（`sweet_hid_key(3, down)`），单按回桌面、双击多任务、长按 Siri、息屏唤醒，并触发 RT6010 mEngine 震动反馈。
- **状态**：✅ 真机验证（按压响应与震动反馈均正常）。

## 3. Aicy 灵动光环（Stage 12q–12x）

- **代码位置**：
  - `kernel/overlay/iokit/Kernel/meizu21-ufs-root/MeizuAicyRing.inc`
  - `kernel/overlay/iokit/Kernel/meizu21-ufs-root/battery/Meizu21Gpr.inc`（导出 120 Hz 低通低音 + 全频能量 `meizu21_audio_live_peak` / `meizu21_audio_live_ms`）
  - `board/components/MeizuIpaInstaller.m`（MediaRemote + ImageIO/CoreGraphics 实时专辑封面主色提取线程）
  - `kernel/overlay/bsd/kern/sweet_amfi.c`（`kern.meizu_ring` sysctl）与 `Meizu21Usb.inc`（`ring` 串口命令）
- **实现**：驱动 Awinic AW20072（GPIO78/79 I2C `0x3a`，RST GPIO100，16 颗顺时针 RGB LED）：
  - 原版 Flyme 充电逻辑（15:10:8 色温校准、电量弧与淡出策略，支持常亮开关）；
  - 音乐播放时自动切入柔和单色亮暗律动（120 Hz 低音加权能量 + 平滑起落包络 + 硬件 DIM/FADE 双级调光）；
  - 实时跟随当前播放专辑封面主色调平滑渐变，并支持 mBack 按压光效与手动模式（`off/auto/solid/breath/rainbow/music/charge`）。
- **状态**：✅ 真机验证（充电、单色柔和音乐律动与封面主色同步均已实测通过）。

## 4. Wi-Fi 自动保存与开机自动重连（Stage 12t）

- **代码位置**：
  - `kernel/overlay/iokit/Kernel/arm/MeizuAth12kA80211.inc`（记录已通过 `NW_RES_OK` 验证的连接 `gVerifiedJoin`/`gVerifiedSeq`，并对自动重连链路启用 `gAutoJoinGuard` 屏蔽未请求的 `wifid` 断开事件）
  - `kernel/overlay/iokit/Kernel/arm/MeizuAth12k.inc`（hex-safe `meizu21_wifi_status` / `meizu21_wifi_cmd` 桥接）
  - `kernel/overlay/bsd/kern/sweet_amfi.c`（**仅 root 可写**的 `kern.meizu_wifi` sysctl，写后 `bzero` 清零缓冲区）
  - `board/components/MeizuIpaInstaller.m`（后台监听已验证连接并写入 `0600` 权限的 `com.meizu.wifi.plist`，开机扫描匹配后自动重连）
- **状态**：✅ 真机验证（重启后自动连回已保存 Wi-Fi，不回显、不记录明文密码）。

## 5. 侧载 IPA 安装器与局域网控制台（Stage 12i–12aa）

- **代码位置**：
  - `board/components/MeizuIpaInstaller.m`、`board/components/meizu-installer-entitlements.plist`
  - `board/jobs/local.meizu.ipa-installer.plist`、`board/tools/build-ipa-installer.py`
  - `kernel/overlay/bsd/kern/sweet_amfi.c`（`meizu21_user_app_path` 放行侧载用户 App 的 `@rpath`）
- **核心能力**（HTTP `:8088`）：
  - 上传/本地安装 IPA，自动执行 DER ad-hoc 重签；
  - 持久化 `RegistrationType=System`（`com.meizu.registration.plist`），解决侧载 App 在 SpringBoard 下被判定为 `User` 导致 320×568 上下黑边的问题；
  - 硬件控制面板（Aicy 灵动光环、mBack、Wi-Fi 已存网络管理）；
  - 电脑 ↔ 手机大文件流式传输（≤ 512 MiB，直存“文件” App `On My iPhone/MeizuTransfer`）与 `Photos.framework` 直接导入系统相册（`POST /api/file-to-photos`）；
  - 只读隐私过滤日志接口 `GET /api/diag/oslog`（屏蔽包含密码/密钥字样的行）。
- **状态**：✅ 真机验证（`v16` 满屏侧载、`v20` Wi-Fi 自动重连、`v25–v26` 文件互传与存相册、`v30` oslog 查询均已实测）。

## 6. 桌面布局、Metal 协议与壁纸渲染修复（Stage 12aa–12af / `v27–v32`）

- **代码位置**：
  - `board/components/MeizuDesktopCompat.c`（控制中心竖屏居中、右侧音量 HUD、灵动岛参数热配置 `com.meizu.compat.plist`）
  - `kernel/overlay/iokit/Kernel/arm/SweetSurface.cpp`（selector 13 `kSweetSurfaceLimits` 补齐 `maxBytesPerRow`/`maxWidth`/`maxHeight`，修复 `IOSurfaceGetPropertyMaximum()` 返回 0）
  - `board/graphics/MeizuMetalFix.m`、`board/graphics/build-metal-fix.py`、`board/graphics/NativeAdrenoMetal.clients`、`board/graphics/MeizuGPU.manifest`
- **关键修复**：
  - `v27–v28`：为 `NB*` Metal 类声明 `<MTL*>` 协议（修 `MPSAutoCache` SIGSEGV）并接入 Turnip 导出的 heap size/align 与 `makeAliasable`/`isAliasable`；
  - `v29`：`SweetSurface` selector 13 补全 + 移除 `!CollectionsPoster` 限制；
  - `v30–v31`：PhotosFormats / PhotoImaging 软件 HEIC 回退与无损 zlib `MZPB v2` 编解码、PaperBoardUI ATX→PNG 回退；
  - `v32`：修复 `-[PBUIImageEncoder saveUIImage:error:]` 返回类型为 `id`（避免 64 位指针截断），并在 `+[PFParallaxLayerStackArchiver loadLayerStackFromURL:options:error:]` 将 2-plane `420f/420v` 转为 1-plane `32BGRA` IOSurface（附准确 BT.601/BT.709 与 Display P3/sRGB 色彩空间）。
- **状态**：`v27–v31` 已真机验证（设置壁纸不再闪退，系统默认壁纸可用，照片壁纸曾仍显纯黑）；**`v32` 已完成离线编译与回环打包校验，尚未刷入真机验证**。

## 7. 音频诊断、交互式刷机向导与安卓切换模块

- **音频**：`Meizu21Gpr.inc` 增加 24-bit Q27 与 3 模块 `PCM_CNV` 路径，`MeizuAmp.inc` / `MeizuAmpCalibration.h` / `Meizu21FirmwareUfs.inc` 增加只读出厂 `CAL_R_SEL` 校准对比诊断（`meizu21_amp_cal_diag=1`）；扬声器音质仍需继续排查。
- **可配置分盘与安卓返回切换模块**：`MeizuGptSplitter.c` 新增 `MZSPCFG1` 可补丁容量配置块（`80..350 GiB`，默认 `100 GiB`）；新增 `board/android/meizu21-dualboot-return/` 模块源码（通过 Android 16 AIDL `IBootControl/default` 在 Flyme 启动后自动将下次启动槽设回 B 槽双系统菜单）。
- **交互式刷机向导 & CLI 工具**：新增 `tools/meizu21-wizard.py`、`tools/windows/meizu21-wizard.ps1`、`tools/flash-meizu21.py`、`tools/windows/flash-meizu21.ps1` 及离线单元测试 `tools/tests/`（12/12 通过）。
