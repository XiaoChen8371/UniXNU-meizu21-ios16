# 已修复问题

每条按“现象 → 根因 → 修法 → 版本”整理。版本号 Dnnn 是开发时的构建编号（见 [版本历史](history.md)）。“根因”只写有日志、代码或反汇编依据的结论；依据不足的写明“推断”。

## 引导

### boot 刷入后立刻回到 fastboot（D23/D24）
- 现象：刷入新 boot 后不进系统，直接回 fastboot，槽位被标记不可启动。
- 根因：boot 分区布局。镜像短于分区时，分区尾部残留旧的 AVB 元数据，bootloader 校验失败后把槽位标记坏。反复 `set_active` 没有用。
- 修法：boot 镜像固定填满 96 MiB，并写入对应的 AVB 尾部（`board/boot_avb.py`）。

### 系统卷换版本要换内核（D378）
- 根因：内核只认列表里登记过的系统镜像。
- 修法：`MZIOSR01` 头身份校验改为通用规则：长度在 256 MiB–60 GiB 且 4096 对齐即可。

### 可用内存只有 6.2 GB（D229/D230）
- 根因：UEFI 内存图只公布了部分 DRAM。
- 修法：`scripts/build-menu-firmware.py` 把设备树 `/memory` 里全部可用 DRAM 作为 Conventional 内存公布，iOS 可用内存到 11152 MiB。

## 根文件系统与数据

### launchd 找不到 libSystem（d30/d31 根镜像）
- 现象：卡在跑码，launchd 报找不到 `libSystem.B.dylib`、没有 dyld 缓存。
- 根因：缓存文件本身与能启动的旧根逐字节相同；新根多了一个空目录 `System/Library/Caches`。1 号进程要在这个位置建到 OS cryptex 的别名，空目录存在时别名建不起来，dyld 放弃共享缓存。
- 修法：根镜像里不得出现这个目录（d32 起）。1 号进程用 `kern.apfs_synthetic` 建 `/System/Library/Caches`、`/System/Library/dyld` 别名（重复创建的 errno 17 忽略）。

### CoreAnimation / MPS 因 metallib 缺失 abort（D29）
- 根因：系统提取工具排除了原始 metallib 资源。
- 修法：从同一个 20F66 IPSW 补齐真实资源放进系统卷，不生成假着色器（`board/graphics/rebuild-system-resources.py`、`rebuild-system-shaders.py`）。

### 数据不保存、重启后设置丢失（D380–D383）
- 根因：数据卷根目录在挂载时 `args.mask=0`，按 HFS 代码根目录权限会变成 000，系统服务大量崩溃（tccd 54 次、accountsd 22 次）。
- 修法：挂载 `md3` 时 mask 0755，并 `chmod /private/var`（D382）；1 号进程把“seed 是否来自上次开机”写进日志，D383 起确认跨重启保留。

### 控制台文字斜着显示（D382）
- 根因：D292 把扫描行宽改成 4352，但只改了帧缓冲驱动自己的行宽，内核控制台 `vinfo.v_rowbytes` 还是 4320，每行错开 32 字节。D380/D381 试图重新映射控制台，映射大小不够、属性不一致，开机卡住。
- 修法：撤回 4352，固件、帧缓冲、控制台统一 4320（`m21pitch` 默认 0）。

### 中文变方框（d34 根镜像 + D386）
- 根因：旧根镜像里的 PingFang.ttc 被裁剪到 12 个字面（原版 36），缺 Medium/Light 等字重；Emoji 字体也被裁剪。另外 d32 比原版少约 10 万个文件。
- 修法：d34 根镜像补全 PingFang、AppleColorEmoji 和资源文件（新增 101876 项）。

### mediaserverd 崩溃循环（D383–D386）
- 根因：日志 + 符号化：`NBLibrary newFunctionWithName:constantValues:pipelineLibrary:error:` 插件没有实现，抛异常（109 次）；d34 补全文件后又暴露 `-[NBTexture makeAliasable]`、`staticThreadgroupMemoryLength` 缺失，触发者是 `/System/Library/VideoProcessors`。
- 修法：补上这些方法；1 号进程用 ramfs 盖住 VideoProcessors（相机/视频特效因此暂不可用）。

## CPU 与功耗

### 定时器中断风暴、CPU2 忙 83%（D285–D287）
- 根因：注册处理器时没填 `powergate_latency`，`cpu_idle_latency=0`，`ml_delay_should_spin()` 恒为假，所有 `IODelay`（包括触摸 GPIO-SPI 每半个时钟的 `IODelay(1)`）都变成“设定时器 + 阻塞”，CPU2 每 5 s 约 157000 次定时器中断。
- 修法：`powergate_latency=30000 ns`（D286）。D286 的短延迟走 WFE，而 CPU1–7 没开定时事件流（CNTKCTL=0），WFE 不返回，卡 logo；D287 改为 yield + 读计数器自旋。结果：中断降到约 9500 / 5 s，开机温度 58–60 → 44 °C。

### 一个内核线程常年占半个核（D288/D289、D400）
- 根因：定时器中断里采样 pc/lr，线程是 Goodix 触摸驱动：GPIO 模拟 SPI，空闲时每 6 ms 读 98 字节整帧，熄屏也一样。
- 修法：先读 1 字节状态，为 0 就返回（D289）；空闲轮询 24 ms（D400）；熄屏 25 ms、状态 100 ms（D442）。

### 熄屏仍耗电（D442–D445）
- 根因：熄屏只把亮度置 0，面板、扫描输出、GPU 照常工作，各驱动轮询不看屏幕状态。
- 修法：
  - D442：熄屏后放慢轮询（触摸、USB 串口、蓝牙、Wi-Fi、按键、GPU 调频）；Wi-Fi 熄屏时最多每分钟扫描一次；10 分钟功耗记录环（串口 `power`）。
  - D443：面板睡眠，熄屏发 DCS 0x28 + 0x10，唤醒 0x11 + 120 ms + 0x29，读回电源模式验证（0x9f 亮 / 0x08 睡）。
  - D444：GPU IFPC。原 GMU 启动只发 HFI 4,3,14,10,12，没有 FEATURE_CTRL；开机时的 OOB 投票一直没释放。现在发 feature 9（滞后 0x1680），空闲 50 ms 释放投票，访问 GX 寄存器前重新获取；`GFX_PWR_CLK_STATUS` 确认 GX 掉电。
  - D445：以上默认开启（面板 30 s，IFPC 开机 120 s 后）。熄屏 600 s：GPU 断电 100%，忙 0.04 核。

## 显示

### 屏幕条纹（D105–D107）
- 排除：不是 FIFO underflow，也不是 CPU 频率不足。
- 根因：DSC 的 PPS 参数与编码器实际配置不同步。
- 修法：从编码器寄存器重建并重发 PPS；D239 起只发一次。

### 亮屏时底部闪一下（D393）
- 根因：背光在 300 ms 超时时亮起，那时还没有新帧推上屏。
- 修法：背光等待 500 ms，等首帧推屏。

### 直接翻页（零拷贝）闪屏（D258–D262、D290–D291、D402–D404、D412）
- 现象：零拷贝模式下画面偶尔闪，`zc sum` 检测器统计到屏上表面被改写 5–16%。
- 根因（逐步排除）：
  1. 交换被提前报告完成（eq 2）时，合成器会把下一帧画进仍在屏上的表面；只有两个表面轮转时必然发生。用提交闸门（`zc fence 2`）、同步提交都挡不住（D258–D262）。
  2. 零拷贝池原来谁都能占（开机默认表面、相册等应用），合成器拿不到 3 块，建不起三缓冲（D290/D291：只给默认表面 + backboardd）。
  3. D403：合成器渲染进屏上缓冲前先等它退出扫描（`kern.meizu_zc_guard`），抽查 0/3940 改写，用户确认不闪。
  4. D404：锁存等待从忙等改为 200 µs 睡眠，显示线程 CPU 1500–1800 → 200–350 ms / 5 s。
  5. D412：runtime v2 下关掉了 `nmb_command_buffer_native_presentation`，运行时在 `vkQueueSubmit` 之前就回调 scheduled，换帧早于提交（1130/1472 帧）；打开后改写 0。

### 相册、地图扫描状卡顿（D419–D423）
- 根因：交换掩码 0x80000007 里层 1、2 没有 surface，驱动要求 mask==1，于是退回 CPU 复制到正在显示的缓冲。
- 修法：只数有 surface 的层（D421）。D421 让开机帧走 GPU 路径后 `fConsolePaused` 不置位，vsync 不推帧、PPS 不发，开机黑屏；D422 修法有本地代码错误导致内核崩溃；D423 用 `layers = (fConsolePaused && gPpsSent) ? carried : mask` 选路径。

## GPU 与 Metal

### 换 runtime v2 后黑屏（D405–D410）
- 根因：runtime v2 把 linear/IOSurface 纹理对齐报成 512，屏幕行宽 4352 不满足，Core Animation 不渲染（`supportsTileShaders=0` 那条线索不是原因）。
- 修法：前端把对齐改回 16（`NativeDevicePolicy.h` 与能力查询）。

### 只读缓冲区纹理被拒（D411）
- 根因：D409 给所有纹理加了 RenderTarget。
- 修法：只给自带存储的纹理加。

### 小组件不显示 / 久用后坏（D414–D418）
- 根因 1：chronod 画进双平面 8 位 RGB 表面（`RGB8_444_2P`，平面 0 是 G，平面 1 是 B,R 对），运行时把管线做成 RGBA32Float 且不渲染进双平面纹理。
- 修法 1：管线改 RGBA8Unorm，用 RGBA8 副本渲染，pass 结束后 blit 到缓冲区，GPU 完成后 CPU 写回两个平面（D415/D416）。
- 根因 2：每个客户端固定 256 MiB 地址窗口，chronod 用久撑满（`vkAllocateMemory` OOM）；客户端槽也会用完（Maps 被拒）。
- 修法 2：GPU VM 对象表 4096 → 16384（D402）；所有客户端共享地址窗口，BoMap 地址由内核放置（`NativeAdrenoVm::findShared`），合成器独占 0x80000000–0xB0000000，32 个槽（D418）。

### 照片编辑闪退（D424–D431）
依次修掉 Core Image 用到、插件缺失的接口：
- `-[NBLibrary externFunctionNames]`（D424/D425）。
- 拼接库 `newLibraryWithDescriptorSPI:` 返回 nil：改走系统 MTLCompiler 生成 metallib（D426）。
- `-[NBFunction returnType]` / `arguments`：从 metallib 的 RLST/RFLT 反射记录（FlatBuffer “AIRR”）解析，`board/graphics/metal/AirReflection.h`，主机测试 `board/checks/air_reflection_test.cpp`（ASan/UBSan、含损坏输入）。D426 回答“无返回类型”是错的，这些内核返回 float4（D427）。
- TYPE 5 内核按上游 `ciKernelFunction` 回答，`bitCodeHash`、`newSpecializedFunctionWithName:constants:`（D428）。
- `newSpecializedFunctionWithName:constants:` 传进来的是空字典单例而不是 `MTLFunctionConstantValues`，前端静默返回 nil，Core Image 读 nil 的 `bitCodeHash` 崩溃：空集合按普通查找处理（D430）。
- 移植上游的兜底：`methodSignatureForSelector` + `forwardInvocation`，未知接口回 nil 并记录（D431）。用户确认照片编辑可用。

### 壁纸设置页为空（D386–D389）
- 根因 1：PosterBoard 被排除在 GPU 客户端名单外（D369 加的 `!PosterBoard`），新建命令队列得到 nil，插入字典抛异常。修法：移出排除名单（D387）。
- 根因 2：壁纸建议依赖 duetexpertd，它又要 mobileassetd，两者都没有启动任务；duetexpertd 每约 10 s 崩一次。修法：增加按需启动的 `com.apple.duetexpertd`、`com.apple.mobileassetd` 任务（`board/jobs/`，D388/D389）。用户确认壁纸库有内容。

## 输入

### 进系统后电源键 / 音量键失灵（D171）
- 根因：按键观察者通道争用，加上线程退出。
- 修法：重写按键线程的通道与退出处理。

### 锁屏后触摸完全不响应（D438）
- 现象：画面在刷新，但触摸毫无反应，几根手指一起按再抬起才恢复。
- 根因：`SweetHID.cpp` 的熄屏过滤（D184）：熄屏时只要有 down 就加入掩码，于是熄屏前已经按下并上报给 iOS 的手指，其熄屏后的抬起被丢掉；iOS 一直认为有一根手指按着，backboardd 持续 “ignoring touch event … prevHadTouches:YES”。
- 修法：记录已上报给 iOS 的手指（`gSentTouchMask`），熄屏过滤只吞熄屏后开始的触摸，熄屏时的抬起照常上报。

## Wi-Fi

### 手写驱动扫描 0 帧（D149–D178 → D192）
- 过程：手写驱动做到了 WMI READY（D157，照 Ath12kWifi 补 MLO host_cap）、被动扫描完成（D163）、HTT 握手（D164），但 MAC 收帧数始终 0；试过 DBS、chain mask、冷启动校准、sw_reset 供电、换固件，都无效。
- 修法：改用 UniXNU Ath12kWifi（Linux ath12k 的移植）作为内核模块（`board/build-ath12k-module.sh`，D192），第一次就扫到 27–35 个网络。射频与供电本来正常，0 帧是手写驱动的问题。

### 连接与上网（D193–D225）
- wpa_supplicant 2.12 为 iOS 16.5 编译，由 1 号进程启动，经内核控制套接字与模块通信（D193–D198，WPA2 四次握手成功）。
- en0 接口、收发包、DHCP（D199）；加入时按名字找 BSS（D214）；设备树 MAC；BPF tap 让 DHCP/ARP 秒级完成（D223）；DNS。

### 只能扫到 2.4 GHz（D401）
- 根因：11d 得到 CN 后，`ath12k_regd_update` 对支持 6 GHz 的芯片只用 6 GHz 规则计算高频段范围，CN 没有 6 GHz 规则 → 频率范围 2402–2482 MHz。
- 修法：对这类芯片也计入 5 GHz 规则（`external/Ath12kWifi.patch`），之后范围 2402–5835 MHz。

### 手动 DNS 重启丢失（D432）
- 根因：1 号进程每次开机以 `O_TRUNC` 重写 `preferences.plist`（D222 写入固定 DHCP 服务）。
- 修法：只在文件不存在时写（`O_EXCL`）；1 号进程每 10 s sync，串口 reboot/fastboot 前 sync + UFS flush。

## 蓝牙

### 控制器起不来（D243/D244）
- 根因：QUP2 SE6 的 RCG 没开 DFS，跑在 19.2 MHz，凑不出 115200 波特。
- 修法：RCG 设为 7.3728 MHz（GPLL0_EVEN × 384 / 15625），HCI Reset、版本读取正常，rampatch 与 NVM 下载完成。

### BlueTool 不执行覆盖脚本（D263/D264）
- 根因：BlueTool 只在 ReleaseType 为 Vendor/Internal 时用覆盖脚本。
- 失败的尝试：在 `/System/Library/CoreServices` 上挂只读 union 放修改过的 SystemVersion.plist，开机卡 logo（D263）。
- 修法：内核在 `openat` 里把 BlueTool、bluetoothd 打开的 SystemVersion.plist 重定向到 `/etc/meizu-sysver.plist`（D264）。

### bluetoothd 退出（D265–D276）
- 根因与修法（都来自日志或回溯，没有修改苹果二进制）：
  - `com.apple.uart.sk.bluetooth` 单客户端，connect 返回 EBUSY（D268）→ 控制套接字支持多客户端（D269）。
  - bluetoothd 的 H4 传输是 Skywalk：内核实现 kpipe 通道 `bsd/skywalk/nexus/kpipe/nx_kpipe_uart.c`（仿 `nx_kpipe_loopback.c`），tx 槽送 UART，控制器包拷进 rx 槽（D271）。
  - HCI 垫片（`MeizuBt.inc`）：Default Erroneous Data Reporting 标为支持；被拒的厂商命令（OGF 0x3f）改为成功，返回 8 字节参数且首字节等于命令首个参数字节，否则 `bcm_vsc.c` 的 15 s 看门狗让守护进程 exit(1)（D272–D276）。
  - 守护进程日志转发在重启后丢失：文件变短时重置位置和配额（D265/D273）。

### 耳机连上但没有声音（D282/D283）
- 根因：音频插件目录是只读 union 挂载，内核 `getattrlistbulk` 不下探被覆盖的目录，mediaserverd 只看到 MeizuAudio.driver，系统的 BTAudioHALPlugin.driver 从未加载。
- 修法：把 BTAudioHALPlugin.driver 复制进插件卷（`board/graphics/prepare-desktop-volume.py`），A2DP 开始推流。

### 蓝牙音频卡顿（D284）
- 根因：UART 只有 115200 波特，放不下 AAC 224–256 kbit/s。
- 修法：按 hci_qca 顺序在固件下载前发 QCA 0xfc48 切 3 Mbps，主机 RCG 改 48 MHz，NVM tag 写同一速率码，失败回退 115200；rampatch 下载 25 s → 1.2 s。

## 音频

### 扬声器失真 / 声音小（D428–D430，部分修复）
- 走错的路：D428 以为声音走“功放固件不运行”的回退处理并重写了限幅器，但所有日志都显示功放固件在运行，这条修改对本机无效（教训见 [踩坑记录](pitfalls.md)）。
- 根因（部分）：功放是 CS35L43（原厂 dtbo `cs35l43@40/@41`），代码却按 Linux cs35l41 配置：写了 cs35l41 的 errata 和 OTP 解包、错误的 `TST_FS_MON0`、上下电钥匙和升压系数。
- 修法（D430）：删掉 cs35l41 的 OTP 解包与 errata，errata 改为原厂的 `{0x7404, 0x3850}`，`0x2D10`、`0x2084` 改为原厂值，不写 `0x3810/0x3814`。结果声音变大，音质仍差，见 [未解决问题](open-issues.md#扬声器音质差)。

## 用户空间

### SpringBoard 开机偶发崩溃（D429–D447）
- 现象：约三分之一的开机，SpringBoard 在 40 s 左右 SIGABRT 或栈溢出，自动重启后正常。
- 根因定位：抛错的是 `-[NSString initWithFormat:locale:arguments:]` 的抽象实现，即 `[NSString alloc]` 拿到的不是占位对象；D436 记录器抓到调用链 Vision 初始化 → `NSStringFromClass` → 抽象 NSString。发生在兼容库线程启动后约 20 ms。
- 推断：兼容库在 ObjC `+load` 里启动的线程（包括 dlopen ImageIO/CoreGraphics）和映像初始化同时运行。
- 修法（D447）：这两个线程改为 `dispatch_async_f` 到主队列，等初始化结束再跑。之后 8 次开机 0 次崩溃（此前 6 次里 2 次），是支持性证据，不是证明。

### syncdefaultsd abort（D437）
- 根因：`NSURL initFileURLWithPath:` 收到 nil 目录。
- 修法：按需启动任务 + 兼容库把 nil 替换为不存在的占位路径。注意它没有解决天气问题。
