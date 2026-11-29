# 未解决问题

每项写明：现象、目前知道的事实、已经尝试过的方案（以及为什么不行），和建议的下一步。标“推断”的地方没有直接证据。

## 壁纸进程开机时 SIGBUS

- 现象：部分开机里 PosterBoard 崩溃一次（SIGBUS），随后自动重启正常。D447 连续 8 次开机里出现 2 次。
- 事实（D448 诊断版）：崩溃发生在读取 `.../com.apple.PhotosUIPrivate.PhotosPosterProvider/staticdescriptors/<uuid>/versions/0/SNAPSHOT_GALLERY_HERO-noHeader-PROPERTIES<hash>.atx` 时；映射 0x14000 字节，出错时文件大小为 0，访问偏移 4。调用链 UIKitCore → ImageIO（`CGImageSourceGetCount` / `CreateImageAtIndex`）。PhotosPosterProvider 在崩溃前约 10 s 启动。
- 推断：PosterBoard 映射这个快照后，文件被别的进程截断或原地重写。写入者没有观察到。
- 尝试过：
  - D448：内核崩溃报告加上出错地址所在的文件、文件当前大小和访问偏移（确认了上面的事实）。
  - 改为把快照读进内存而不是映射：调用点是共享缓存里的直接分支桩（adrp/add/br），没有可安全挂钩的指针或 ObjC 方法，没做。
  - D449（编译过，未刷，已撤回）：只在 PosterBoard 里装 SIGBUS 处理，若出错页完全在 `.atx` 文件末尾之外就映射一个零页让解码失败而不是进程崩溃；同时内核记录谁以写方式打开、截断、关闭 `.atx` 文件。
  - 上游：没有仓库修过它。hakios 的 `inject_sb.c` 把 App 切换器快照格式从 ATX 改成 JPEG/PNG（`+[XBApplicationSnapshotManifestImpl _outputFormatForSnapshot:]`），但那只涉及 App 快照，不是壁纸库快照，没有移植。
- 下一步：先用 D449 的内核记录找出截断者，再决定是改写入方还是在读取方兜底。

## “当前墙纸”预览不显示

- 事实：PosterBoard 的 `_imageForView:` 返回的图片尺寸为 0，于是 `PBUICreateIOSurfaceForImage` 以 0×0 申请表面，被 `kIOReturnNoMemory` 拒绝。视图 bounds 120×260、比例 3.0 都正常（D390–D392）。
- 尝试过：D390 在视图尺寸为 0 时设为屏幕尺寸（假设不成立）；D391 在 `contentsScale<=0` 时设为屏幕比例（也不是这个原因）。
- 下一步：查 `_imageForView:` 内部的渲染路径为什么得到空图（可能与上面的快照问题有关，未证实）。

## 应用首次打开先黑屏

- 事实：iOS 16 的启动图由 splashboardd 生成并缓存为 KTX，只在迁移后、安装或更新应用、屏幕尺寸变化时生成。日志里 splashboardd 只打印 “Warming up”，首次打开 25 个应用都没有生成启动图（D424–D426）。
- 尝试过：
  - D425 审计：手机上 44 个快照都是离开应用时拍的 JPEG，内容正常，不存在 KTX 启动图，所以不是“缓存了坏的启动图”。
  - D428 观察 SplashBoard 请求路径：SpringBoard 只调了 preheat，从没调 capture / generate。
  - D429：开机 45 s 后设置 `XBCaptureLaunchImagesPostMigration` 并调用 `performPostMigrationLaunchImageGeneration`，第一次生成了 30 个 KTX，但只覆盖 8 个隐藏系统应用，内容纯黑/纯白。该钩子之后因怀疑与 SpringBoard 崩溃有关被移除（D436）。
- 下一步：对全部应用调用 `captureOrUpdateLaunchImagesForApplications`，并转发 splashboardd 的 os_log 看生成失败的原因。

## 扬声器音质差

- 现象：能出声，D430 后声音变大，但“缺少音色、像低位数”。
- 事实：功放固件在运行（HALO 2、心跳递增、clock-ok、PM 3、增益 17.5 dB）；DSP 32 位 Q31，功放 32 位槽、RX 字长 24；开机系统音峰值很低但用满 32 位、零跳变。
- 尝试过：
  - D428 重写回退路径的高通和限幅器：无效，因为本机根本不走回退路径。
  - D429 `tune audio 64` 完全绕过功放固件（16 位直通）：音质同样差，所以问题在两条路径共用的前段（HAL 插件 → 内核环形缓冲 → DSP）或功放/喇叭配置（推断）。
  - D430 按 CS35L43 重新初始化：变大，没变好。
  - D431 输入统计：采样里没有明显的截断或跳变；波形打印与测试音没执行到。
- 下一步：在不发声的前提下抓 HAL 输入和送 DSP 的样本做频谱对比；核对原厂 AudioReach 图里的 EQ / 保护参数和喇叭校准值（`cirrus_cali`）。注意：测试音命令会让手机出声，已从代码删除。

## Wi-Fi 重启后要重新输入密码

- 事实：网络配置文件、钥匙串（`keychain-2.db`）都在写、都跨重启保留；但 `known-networks.plist` 从未出现，开机 wifid 报 “No known network SSIDs”，不会自动加入。加入成功瞬间 wifid 报 `property lists cannot contain objects of type 'WiFiNetwork'`（像统计模块的深拷贝，未必是保存已知网络）。隐藏网络加入后约 6 s 会被 wifid 主动断开一次（D399）。
- 尝试过：D432 修了 DNS 保存与重启前 sync，并记录各文件大小和修改时间；D433 完整打印 wifid 的 PropertyList 错误；D398 加了串口 `rejoin`（用本次开机内存里的凭据重连）。
- 下一步：wifid 字符串里有 “setup not completed, filtering out non-managed known networks”，怀疑系统认为“设置未完成”而过滤已知网络（未证实），可以从设置助手完成状态入手。

## 天气、App Store、播客等没有数据

- 事实：天气只请求了统计和雷达图，从不请求预报或 `weather-data.apple.com` 的 JWT 令牌；令牌签名器是 `WDSJWTMescalSigner`（AppleMediaServices / FairPlay）；weatherd、authservice、fairplayd 从未运行。hakios 上游记录 fairplayd 启动即退出，可能缺内核驱动 `com_apple_driver_FairPlayIOKitUserClient`，App Store 卡在 `_AMSFairPlayGetDeviceType`。
- 尝试过：D433–D437 在天气进程里记录网络请求和 XPC 服务请求；补 syncdefaultsd 任务（修好了它的 abort，但不影响天气）；手动添加城市（东京）也没有数据。
- 结论：推断卡在苹果设备认证。这类认证不能也不应在本项目里绕过，列为范围之外。

## 待机发热

- 事实：熄屏 10 分钟忙 0.02–0.04 核、GPU 断电、定时器约 1.1–1.4 k/s，结温仍有 42–44 °C（插 USB）；使用时最高约 70 °C，触摸提频到 2.96/3.15 GHz。CPU 空闲只有 WFI，没找到 PSCI CPU_SUSPEND 的使用。
- 推断：没有 CPU 电源折叠是待机偏温的主要原因（未证实）。
- 已提出未实施：限制触摸提频上限；实现 CPU power collapse（PSCI CPU_SUSPEND）。
- 未测：不插 USB 的耗电、过夜。

## Safari WebGL 扩展

- 现象：部分网页提示 WebGL 扩展不可用。D428 记录了 WebKit 进程带参数的能力查询，但还没有抓到复现时的日志。
- 下一步：需要能复现的网页，比对 WebKit 查询的能力与前端回答。

## 其他已知崩溃

| 进程 | 现象 | 状态 |
| --- | --- | --- |
| `com.apple.Safari.History` | 偶发 SIGABRT | D416 起一直有，原因未查 |
| AegirPoster（天文壁纸） | SIGABRT / Vulkan 初始化失败 | D424 重新提供 XR10 后一次抓取里没崩，未完全确认 |
| PridePoster | SIGSEGV（MPSAutoCache，命令缓冲为空） | 未修 |
| iconservicesagent | D431 一次开机 SIGSEGV 6 次（Core Image OpenGL 路径空函数指针） | 之后未再见，原因未定 |
| GPU DeviceLost | 唤醒瞬间 chronod DeviceLost，之后渲染全停 | 见过一次（D391/D392），poison 后无恢复路径 |

## 能力缺口

| 项目 | 缺什么 |
| --- | --- |
| 相机 | 传感器、ISP、传输与苹果媒体栈；VideoProcessors 目前被盖住 |
| 基带 / 通话 / 短信 | 通信控制面、数据面、SIM、通话音频 |
| GNSS、加速度、陀螺仪、光感、距离 | 传感器中枢（ADSP sensor）与 iOS 接入；抬起唤醒也依赖它 |
| 麦克风 | 采集通路 |
| 指纹、安全元件 | 不伪造苹果的安全能力 |
| AirDrop | AWDL 需要在 Wi-Fi 驱动里从零实现 |
| 充电 | 充电策略、电流与电池温度保护；插线关机行为 |
| 蓝牙厂商命令 | 目前是合成应答，多广播、LE 扫描过滤、音频 VSC 不真实 |
| 帧率 | 复制路径约 100 fps；零拷贝不能在开机时启用（D394 开机即开导致反复重启） |
| 温控数据 | 传感器分配与门限需换成本机原厂数据 |

## 研究过、未实施的方案

### 系统移出 userdata（A/B 槽）
- 目标：像安卓那样把系统放进独立分区、按槽切换。
- 不动分区表的做法：把 super（9216 MiB）对半当系统 A/B（各 4608 MiB），userdata 只放数据。问题：当前根镜像 5.2 GiB 放不下，要精简；会毁掉原厂安卓系统；切启动槽会同时切整套引导固件，a 槽能否启动本项目的 UEFI 未验证。
- 改分区表的做法：从 userdata 尾部切出 ios_a/ios_b，需要写 GPT，超出“只刷 boot 和 userdata”的约定。
- 状态：未实施。

### 双系统共存（iOS + 安卓）
- 调研见 [notes/dualboot.md](notes/dualboot.md)，未实施。

### 字体单独成卷
- 设想把完整 PingFang 做成小 APFS 卷挂到字体目录；后来直接用完整的 d34 根镜像解决了方框问题，方案放弃。
