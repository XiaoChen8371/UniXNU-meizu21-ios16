# 版本历史

开发构建按 Dnnn 编号（2026 年 11 月）。这里只列里程碑和走过的关键岔路，细节见 [已修复问题](fixes.md) 和 [模块笔记](notes/)。

| 版本 | 时间 | 内容 |
| --- | --- | --- |
| D1–D22 | 早期 | 从原厂 UEFI 进入 DarwinBoot 和 XNU；补齐 DXE 协议、时钟、UFS 交接；QEMU 里验证通用启动 |
| D23–D24 | | boot 立即回 fastboot：改为 96 MiB + AVB 尾部的布局 |
| D29 | | 补齐真实的系统图形资源，原生桌面基线 |
| D43–D75 | | GPU 一致性、调频、帧队列；接入电池和震动 |
| D83–D107 | | GPU 扫描输出、提交调度；D105–D107 重发 PPS 修好屏幕条纹 |
| D108–D143 | | 原厂震动波形；Wi-Fi 板级启动；SMMU 翻译上下文（Wi-Fi D126、USB D141） |
| D144–D147 | | USB PHY 与枚举，串口日志默认开启 |
| D149–D178 | 11-14～15 | 手写 Wi-Fi 驱动：WMI READY（D157）、被动扫描（D163）、HTT 握手（D164），但始终 0 帧；D171 修按键 |
| D182–D185 | 11-15 | 息屏、唤醒不闪旧画面、点击唤醒 |
| **D192** | 11-15 | 改用 Ath12kWifi 模块，**第一次扫到周围网络** |
| D193–D199 | 11-15 | wpa_supplicant，WPA2 连接，en0 与 DHCP |
| D214–D228 | 11-17～18 | 加入热点、DNS、BPF tap；GPU 调优台架 |
| D229–D230 | 11-18 | 公布全部 DRAM，可用内存 11152 MiB |
| D233–D239 | 11-18～19 | 零拷贝显示第一版 |
| D243–D247 | 11-19 | 蓝牙控制器起来（RCG 7.3728 MHz、固件下载）；GPU 逐命令缓冲分析 |
| D258–D262 | 11-20 | 零拷贝闪屏研究：提交闸门、同步提交都是死路 |
| D263–D276 | 11-20～21 | 蓝牙：SystemVersion 重定向、Skywalk UART、HCI 垫片，bluetoothd 稳定运行 |
| D282–D284 | 11-21 | 蓝牙耳机 A2DP，UART 3 Mbps |
| D285–D289 | 11-21 | 定时器中断风暴（powergate_latency）、触摸线程开销 |
| D290–D300 | 11-21～22 | 零拷贝池、行宽、Turnip sysmem/gmem 自动选择；约 102 fps |
| D301–D309 | 11-22 | 音频：ADSP GPR/APM/PRM 打通，功放在 I2C 上应答 |
| D351 | | 功放固件加载 |
| D374 | | Wi-Fi 固件随内核携带（FAT16 镜像） |
| D377–D394 | 11-25 | 串口提前到约 22 s；数据卷持久化（D382/D383）；mediaserverd 崩溃循环；完整字体根镜像 d34；壁纸库 |
| D395–D401 | 11-26 | Wi-Fi 隐藏网络、扫描列表、5 GHz |
| D402–D412 | 11-26 | GPU 全面优化：VM 表、零拷贝防护、换 runtime v2（D405）、黑屏（D410）与闪屏（D412）根因 |
| D413–D418 | 11-26 | Turnip 等待改进、小组件恢复、GPU 共享地址空间 |
| D419–D423 | 11-26 | 相册/地图卡顿（交换掩码）、开机黑屏 |
| D424–D431 | 11-26 | 照片编辑（Core Image 接口、AIR 反射）；扬声器按 CS35L43 初始化 |
| D432–D437 | 11-26～27 | Wi-Fi DNS 保存、触摸与天气诊断、SpringBoard 崩溃定位、syncdefaultsd |
| D438 | 11-27 | 修锁屏后触摸失效 |
| D439–D441 | 11-27 | 发布版：静默日志、开机字符画、刷机包脚本 |
| D442–D445 | 11-27 | 待机功耗：放慢轮询、面板睡眠、GPU IFPC |
| D446 | 11-27 | 开机字符画缩小 |
| **D447** | 2026-11-27 | SpringBoard 兼容库线程推迟到初始化之后（上游 [Yish1/UniXNU-meizu21](https://github.com/Yish1/UniXNU-meizu21) 基线 `311391e`） |
| D448–D449 | 2026-11-27 | 壁纸 SIGBUS 诊断与防护（未发布，已撤回） |
| **Stage 4** | 2026-12-08 | 图形双系统 UEFI 菜单（`MeizuDualBootMenu`）+ 一次性 LUN 0 GPT 拆分器（`MeizuGptSplitter`）+ 静默启动进度条 |
| **Stage 12i–12p (v5–v16)** | 2026-12-08～12 | `meizu-ipa-installer` Web 侧载、DER 临时签名、用户 App `@rpath` 放行、持久化 `RegistrationType=System` 修复侧载 App 上下黑边（`v16` 稳定回退基线） |
| **Stage 12q–12s (v17–v19)** | 2026-12-21～23 | 硬件 mBack（CS_PRESS M68 → Home 键 + mEngine 震动）与 Aicy 灵动光环（AW20072，Flyme 15:10:8 校准充电 + 单色音乐律动） |
| **Stage 12t (v20)** | 2026-12-24 | Wi-Fi 自动保存与开机自动重连（root-only `kern.meizu_wifi` + `gAutoJoinGuard` + `0600` 持久化） |
| **Stage 12u–12x (v21–v24)** | 2026-12-24～25 | 灵动光环 120 Hz 低通低音 + 全频能量柔和单色律动调优、专辑封面主色调实时同步 |
| **Stage 12y–12z (v25–v26)** | 2026-12-25 | 电脑 ↔ 手机局域网文件传输（Files.app `MeizuTransfer`）与 `Photos.framework` 直接导入相册 |
| **Stage 12aa–12af (v27–v32)** | 2026-12-25～27 | `SweetSurface` selector 13 补齐、`libMeizuMetalFix.dylib`（Metal 协议、Turnip heap/aliasable、ATX→PNG、MZPB v2、`420f/420v→32BGRA`）与 CLI 刷机工具收尾（`v32` 主机离线校验，待真机实测） |

## 路线上的几次转向

- **HFSX 根卷 → APFS 根卷。** 早期试过 HFSX 系统卷，遇到非日志卷、launchd、AMFI、dyld 缓存问题，正式路线回到 APFS；数据卷仍用 HFSX。
- **手写 Wi-Fi 驱动 → Ath12kWifi。** 手写驱动做到握手却收不到帧，换成 Linux ath12k 的移植后一次成功。
- **runtime v1 → v2。** D405 把 metal2vulkan 运行时与桥接库换成 UniXNU 上游版本，本地前端按新接口适配，代价是之后几版修黑屏和闪屏。
- **系统分区 A/B。** 研究过把系统移出 userdata，因为要动分区表或毁掉安卓 super，没有实施。
