# 显示、DSC、背光和 OLED 亮灭

> 开发笔记：记录开发过程中的实现、试验和结论，可能有过时内容，当前状态以 [功能状态](../status.md) 为准。文中路径指组装后的工作区（`native/meizu21` = 仓库 `board/`，`native/xnu-meizu21` = `kernel/`）；`build/`、`evidence/`、`inputs/` 是本地生成或私有的目录，不在仓库里。

更新：2026-11-14。

## 硬件与实现

本机 1080×2340、三星 AMB655CY02 面板，DSI command mode，设备树含 DSC 1.1、8 bpp、540×117 slice 等参数。启动沿用 ABL continuous splash 的扫描输出，在此基础上接管渲染/刷新、帧同步、背光与亮灭；不是完整支持所有 Android 显示功能的新驱动。

核心：`native/xnu-meizu21/iokit/Kernel/arm/SweetFramebuffer.cpp`、`SweetSurface.cpp`、`MeizuDisplayBeam.inc`、`Meizu21DisplayTiming.inc`、`MeizuGopHandoff.inc`、`MeizuBacklight.inc`、`MeizuDisplayDiagnostics.inc`。GPU handoff 用 GpuScanoutPresenter/Client 将 IOSurface 渲染结果交给扫描缓冲，生命周期由帧队列保持。

参考原厂 FDT/PPS/UEFI、Linux Qualcomm DPU/DSI 寄存器资料、UniXNU framebuffer，参数以本机为准。

## 条纹已修复：不要重复旧误判

D105 诊断 K=7 后，用户明确反馈“条纹完全消失”。有效操作是读实际 DSC 编码器寄存器，生成一致的 PPS 并发送给面板。编码器与面板解码端的参数不同会导致复杂内容解码分岔；同步后条纹消失。D106/D107 把该流程改为启动、亮屏后自动发送，当前用户再次确认修复。

源码可检索 `gPpsWant`、`gPpsSent`、`MEIZU21 PPS`：亮屏设置待发送，定时路径等待桌面接管后发送，成功清除请求并计数。旧 FIFO underflow/双编码器/频率假设不是最终结论。早期 SSPP/CTL 探针偏移基址曾错 0x1000，导致复位；不得照旧地址重试。

## 其他修复

背光逻辑 0..4095 不等于面板普通亮度范围；原厂 HBM-off DCS 值 0x07ff，后将普通上限收至 2047，避免滑块顶端意外进入高亮。`MeizuBacklightProtocol.h` 与相近的旧副本需辨别实际 include。

OLED 息屏/亮屏用户已确认。帧完成太早会使 compositor 重用仍在复制的 drawable，GPU 交接后延迟退还可避免这一生命周期错误。selector72 和通知每帧打印曾产生额外开销，已改首次记录。顶部红条属 UIKit status-provider 兼容，见 userland.md。

## 状态

条纹已解决，亮灭可用；刷新率统计不等于每帧呈现延迟，性能仍应结合 GPU/CPU/等待计时。QEMU 无此 DSI/DSC，不能替代 PPS 真机验证。

返回 [文档索引](README.md)。

2026-11-15 自动锁屏问题：用户设置 30 秒后屏幕仍不自动熄灭；手动电源键亮灭屏已确认可用。当前 framebuffer selector 12 接到系统显示电源请求后调用 panel power，背光服务也接受亮度请求。已采集约 48 秒空闲串口 `evidence/idle-screen-capture.log`，未见 `MEIZU PANEL: display request`；这不能证明上层未发出请求（现有日志可能未覆盖全部路径），需进一步核实系统空闲计时、HID 活动及 backboardd 的电源请求。尚未定位根因或修复，不应在驱动里硬编码 30 秒代替系统设置。

### 2026-11-15 离线续查：自动锁屏尚未修复

手机未连接，不能执行真机 30 秒验收。空闲采集的触摸 `fr=141 ev=81` 保持不变，暂不支持触摸事件持续重置计时的假设。生成的 SpringBoard 偏好及继承的 `sources/hakios-reference/userland/root/var/mobile/Library/Preferences/com.apple.springboard.plist` 均无三个禁止息屏的调试键；尚未读取手机运行时偏好。

上游 `sources/UniXNU/scripts/seed-data-skip-setup.py --no-auto-dim` 会启用 `SBDisableAutoDim`、`SBDontDimOrLockOnAC`、`SBDisableIdleSleep`。兼容库增加条件清理：仅现有键被读为真时设为假并同步，保留用户的 Auto-Lock 时长。这只是对上游调试设置的修正，尚无证据证明它是本机根因。

直接检查本项目 20F66 dyld cache 的 Objective-C 元数据，确认 `SBIdleTimerGlobalCoordinator` 存在 `_updateIdleTimerForReason:` 和 `_stateCaptureDescription`，后者提供有效策略状态。兼容库调用原方法后输出最多 16 次状态，便于从串口获取实际 timeout/disable assertions；不替换或重置计时器。元数据保存在 `evidence/display-idle/springboard-20F66-objc.txt`。相关类还有 `SBIdleTimerGlobalStateMonitor`，属性包括 `autoLockTimeout`、`dontLockEver`、`dontDimOrLockOnAC`、`isAutoDimDisabled`。

`python3 native/meizu21/build-desktop-compat.py` 已成功编译 ARM64 dylib，产物 `build/native-apfs/bootstrap/lib/libMeizuDesktopCompat.dylib`。尚未集成发布 boot、刷机或验证运行；不能把编译成功表述为自动息屏修复。下一步应读取 `MEIZU IDLE` 的真实策略状态，再修其阻断来源。现有 D178 发布包未修改。

### 2026-11-15 晚：自动息屏、唤醒、点击唤醒（D179–D185）

- 根因（D181 串口调用栈）：SpringBoard 的电话模块 -[SBTelephonyManager updateSpringBoard] 约每秒调用一次 -[SBIdleTimerGlobalCoordinator resetIdleTimerForReason:]，30 秒自动锁定计时器永远到不了。D182 在 libMeizuDesktopCompat 里只拦截 updateSpringBoard 内部发出的那次重置（触摸、按键、应用的重置照常），实机 30 秒后熄屏已验证。
- 兼容库日志：launchd 任务的 stderr 不到串口。D180 起新增内核 sysctl kern.meizu_ui_log（sweet_amfi.c），兼容库经它写入内核日志，串口可读 "MEIZU UI LOG" 行；息屏策略每 10 秒采样（MEIZU IDLE）。
- 唤醒不闪旧画面（D183，SweetFramebuffer.cpp）：命令模式面板自带显存，息屏时停推送，亮屏时背光先亮就会露出旧帧。唤醒时背光推迟到唤醒后第一次推送完成且系统已重画（或 120 ms，上限 300 ms）。日志行 "backlight held N ms"。实机已验证不再闪。
- 点击唤醒（D184/D185）：SweetHID.cpp 的 sweet_hid_touch 在息屏时丢弃触摸（防止手指落到随后出现的锁屏上），息屏满 700 ms 后的第一次触摸在 Tap to Wake 开启时按电源键同样的方式唤醒。设置值由兼容库每 2 秒读 com.apple.Accessibility 中名称含 taptowake 的布尔项，经 sysctl kern.meizu_tap_wake 告诉内核；找不到该项时按“开”处理。系统把本机认作 iPhone10,3（iPhone X），该机型“触控”里没有“轻点唤醒”开关，行为是常开。实机已验证。
- 抬起唤醒：原厂设备树没有 AP 可见的加速度计，传感器在 ADSP 的 SEE 框架里，需要 FastRPC/传感器保护域，暂不做。

## 零拷贝显示（D233–D239）
- 显示流只能读 0xe3940000 起 45 MB 的 Display Reserved；表面放进该区后 VIG0 地址直接翻转，不碰 SMMU（D136 关机的做法已弃用）。
- 槽位：0xe4440000 起每槽 0xA00000，共 3 个（SweetSurface.cpp meizu_zc_pool_take，SpringBoard/PosterBoard 不占）。
- 翻转后须等 flush 生效再退还帧，否则合成器复用仍在显示的表面，底部闪烁（D235）。同步等待：约 80 fps，无闪烁；立即退还约 104 fps，闪烁。
- 串口：zc 0|1、zc wait|delay|refl|async|rdelay|sum N。亮屏后 1.5 s 内走复制路径（渐亮正常）。

## D243 三缓冲与 GPU 时间实验（2026-11-19）
- QuartzCore 逆向：取帧缓冲函数（0x18836fd4c）在列表里没有空闲缓冲时直接新分配一块，无上限；"CA Framebuffer (Default)" 是 IOMFB 默认表面（池槽 0）。只用 2 块是因为内核 SwapWait 等到上一帧退役才放行。
- 运行时开关 `tune eq 2`（SwapWait 在本帧排队且上一帧退役时返回）后，backboardd 立即占用池槽 2，三缓冲生效，无闪烁、无 notpool。但同一滑动脚本的直接翻转数 eq0=554、eq2=532，帧率无提升：瓶颈是每帧 GPU 时间（渲染服务每帧等 GPU 完成，render_wait 6–9 ms），不是缓冲数量。
- GPU 频率对比（zc 等待模式）：调速器 680 MHz 约 77 fps，固定 903 MHz 约 96 fps，但 8 秒内结温到 77 °C。
- `tune tu 2`（强制 gmem）+ `tune respring 1`：每秒仅几次交换、GPU 高频、77 °C，远差于 sysmem，已恢复 `tune tu 0`。
- 新串口命令：tune eq 0..2、tune tu 0..3、tune respring 1、tune gov 0/1（帧期限调速，默认关，未测）、tune dltemp N；bench 输出增加 zc-flips、平均 GPU MHz、各档停留、温度。
