# 音频 HAL 兼容与尚未接通的声音硬件

> 开发笔记：记录开发过程中的实现、试验和结论，可能有过时内容，当前状态以 [功能状态](../status.md) 为准。文中路径指组装后的工作区（`native/meizu21` = 仓库 `board/`，`native/xnu-meizu21` = `kernel/`）；`build/`、`evidence/`、`inputs/` 是本地生成或私有的目录，不在仓库里。

更新：2026-11-14。

## 实现及参考

`native/meizu21/audio/MeizuAudio.c` 改编自 HackiOS `userland/src/audio_plugin.c`（MIT），作为 AudioServerPlugIn/HAL 插件接入 mediaserverd 与 VirtualAudio 路由。提供 Speaker、Hawking、Actuator、Codec 名称/属性，使 iPhone X 用户空间路由和音量界面可初始化。

**当前文件开头明确：扬声器播放到空处，麦克风录静音；真正接通的是 Actuator 到本机震动 sysctl。**文件继承的大段通用说明提到 /dev/hakios-audio、实际功放，不可拿它们作为魅族扬声器已工作的证据。

## 已解决和限制

HAL 无合适设备会导致路由停在 null port，提供兼容对象让系统有路由、可处理音量与触觉。但音量键/HUD可用不代表物理发声。原生 Qualcomm 音频 DSP 路径、codec/功放、麦克风和端到端延迟尚无已完成证据；电池使用 ADSP 亦不等于音频拓扑加载完成。

后续真正的声音驱动需单独核对本机音频设备树、codec/功放与 DSP 服务，不能把 silent HAL 标成完整音频驱动。此次没有增加音频实现。

返回 [文档索引](README.md)。

## 本机音频硬件图（来自 backups/pre-ios-20261108/running-fdt.dts，2026-11-21）

- 平台 SM8650（pineapple）。DSP 路径是 AudioReach：ADSP（qcom,pineapple-adsp-pas）+ GPR（qcom,gpr）下的 spf_core、audio-pkt、audio_prm 服务；声卡节点 qcom,pineapple-asoc-snd，model "pineapple-mtp-snd-card"。
- 扬声器：两颗 Cirrus CS35L43 智能功放挂在 I2C（地址 0x41 前缀 SPK，复位 GPIO 在 &0xc4 引脚 0xa4；地址 0x40 前缀 RCV，听筒/受话器），DSP 部件名 m2461-cs35l43（需要机型调校固件）。音频数据走次级 MI2S（sec-mi2s，pinctrl fm_i2s1_pinctrl），qcom,mi2s-audio-intf=1。
- WSA884x（4 个 SoundWire 功放节点）在设备树里存在，但声卡里 qcom,wsa-max-devs=0，本机没有使用。
- WCD939x 编解码器：qcom,wcd-disabled=1，耳机孔/模拟耳机路径关闭。
- 麦克风：数字麦克风，经 LPASS 的 VA 宏（lpass-cdc-va-macro，另有 TX 宏）；声卡路由里有 TX DMIC0..，使用 VA MIC BIAS，DMIC2/3 与 DMIC4/5 各有 GPIO（qcom,cdc-dmic23-gpios、qcom,cdc-dmic45-gpios）。
- 蓝牙音频已通（D283/D284），与本表无关。

### 适配所需环节（未开始）
1. ADSP 带音频镜像启动，并提供 GPR/SPF 通道（电池已用 ADSP 的 glink，需确认音频服务是否在同一镜像里）。
2. 内核侧 AudioReach 客户端：把 AudioServerPlugIn 的 PCM 流送到 ADSP 的 MI2S 播放图，麦克风反向（VA 宏 DMIC 采集）。
3. ADSP 音频校准数据（ACDB / 音频图），来自本机 vendor 分区。
4. CS35L43：I2C 上电复位、ASP 配置、DSP 固件和调校（保护算法不加载会有损坏扬声器的风险）。
5. 次级 MI2S 的时钟、GPIO（fm_i2s1_pinctrl）、LPASS 时钟投票。

## D301 实测：ADSP 的 AudioReach 框架可用（2026-11-21）

- ADSP 已启动（阶段 13，GLINK 通道已建立）。内核注册 GLINK 通道 adsp_apps 后，约 28 s 通道起来。
- 发 GPR 命令 APM_CMD_GET_SPF_STATE（0x01001021，目的域 2、源域 3、目的端口 1 即 APM 实例）后，ADSP 立刻回包：opcode 0x02001007（APM_CMD_RSP_GET_SPF_STATE），载荷 1 = SPF 就绪。回包的域与端口互换（目的域 3、源域 2、源端口 1）。
- 结论：GPR 域编号为 ADSP=2、APPS=3；AudioReach 的 APM 在运行；音频图可以打开。下一步是构造最小播放图（共享内存写端点 → MI2S 硬件端点）并驱动 CS35L43 功放。

## D302 实测：两颗功放在 I2C 上应答（2026-11-21）

- 总线 i2c@888000 = SDA GPIO8、SCL GPIO9（位敲）。上电后复位线 GPIO164 为低，此时 0x40、0x41 都不应答；脉冲一次复位后两者都应答。
- DEVID 0x00035a42，REVID 0x000000a1（两颗相同），32 位寄存器地址、32 位大端数据。总线上只有这两个地址应答。
- 下一步：功放初始化（ASP、增益、不加载 DSP 固件时的保护限制），以及 ADSP 共享内存映射试验（GRAPH_OPEN 载荷超过 512 字节 GLINK 消息，必须走共享内存）。

## D303-D309：ADSP 音频图的进展与阻塞（2026-11-21）

已确认能做的：
- ADSP 的 GPR 通道 adsp_apps 可用；APM 回 SPF 状态 1（就绪）；PRM 的 LPASS 硬件核心请求和次级 MI2S 位时钟（0x102，3.072 MHz）请求都返回成功（状态 0）。
- 次级 MI2S 的四根引脚（GPIO121 SCK、122 SD0、123 WS、124 SD1）为 TLMM 功能 1；已能切换。
- 两颗 CS35L4x（DEVID 0x35a42）在 GPIO8/9 位敲 I2C 上可读写；GPIO164 是复位（保持高电平才能应答）。PLL 配置写入生效（0x2C04 = 0x430），目前因为没有位时钟而不锁定。
- CLOSE_ALL 从任何源端口都返回 0，说明 APM 接受命令，不是权限问题。

阻塞点：
1. 内联的 GRAPH_OPEN 无论内容如何都返回状态 1：12 个常见模块 × 容器能力 × 位置 × 端口数组合、192 组参数、8 个源端口，共几百次，没有一次成功。发出的字节与 Linux audioreach.c 的布局逐字节核对一致。
2. 改用共享内存（载荷放在物理缓冲区里，命令只带地址和句柄）的 D307 使整机卡死。D309 的 SMMU 读数解释了原因：SMMU 有 107 个流匹配组，只有 5 个有效且都是翻译类型；没有任何一组匹配音频 DSP 的 SID 0x1001/0x1061；CR0 的 USFCFG 位为 1，即未匹配的流会报 fault。ADSP 一读我们的缓冲区就触发全局 fault，中断没有处理程序而卡死。

下一步（风险较高，需要一次只做一件事）：
- 为 SID 0x1001（掩码 0x80）和 0x1061 接管一个空闲上下文 bank（参照 MeizuWifi.inc 的 mzwStepSmmu 和 SmmuTakeover.h），建页表把 IOVA 0x10000000 起的一小段映射到我们的物理缓冲区，并给全局 fault 配处理（至少清除并计数，避免中断风暴）。
- 之后再试共享内存方式的 GRAPH_OPEN，成功后再配置 I2S 输出、启动、检查功放 PLL 锁定，最后才是 CS35L4x 的增益/ASP 配置、数据缓冲和 CoreAudio 插件的对接，麦克风走 VA 宏的数字麦克风（CODEC_DMA_SOURCE）。
- D307 的卡死不要再重复：任何让 ADSP 访问未映射内存的实验必须先做 SMMU 接管。

## D310-D312：共享内存方式的图打开两次卡死（2026-11-21）

- D310：为音频 DSP 流 0x1001/0x1081/0x1061 各接管一个匹配组和翻译上下文（bank 66/65/64），64 KB 缓冲区映射到 I/O 地址 0x10000000，监视 10 s 零错误，手机正常。
- D311：向 ADSP 做 SHARED_MEM_MAP_REGIONS 成功（状态 0，句柄 b0b03d38）；随后发载荷在共享内存里的 GRAPH_OPEN，整机卡死（跑码卡住，无法开机，需手动进 fastboot）。
- D312：把三个精确流换成一个宽匹配组（流 0x1000-0x10ff，SMR 掩码 0x00ff），同样卡死。结论：卡死不是因为流 ID 没覆盖。ADSP 去读共享内存缓冲区（或之后的处理）本身会让 AP 卡住，原因未明（可能是 ADSP 访问触发 XPU/总线错误，或 ADSP 崩溃后的恢复路径阻塞内核）。
- 状态：音频实验在 D308 起默认关闭（meizu21_gpr_experiment=0）；停在这里，没有用完版本额度。
- 若以后继续：要先能在串口无法使用时看到卡死点（例如先在 ADSP 崩溃/ SMMU 全局错误中断处加最小处理并记日志到 UFS），或者换思路：把功放/麦克风交给另一条路径，例如在 ADSP 之外找一个 AP 可控的 I2S 主控，目前没有。

## D315–D320：ADSP 播放图第一次打开并运行（2026-11-21）

- 上游 Linux（q6apm/audioreach）的 GRAPH_OPEN 是内联发送，不用共享内存；D307、D310–D314 的共享内存和 SMMU 接管是偏离上游的弯路（D312–D314 的宽 SMR 接管让内核在 72 s 崩溃），已移除。
- D315：未知参数 ID 返回 3，说明 APM 真的解析载荷；只有子图的打开会成功，但留下关不掉的子图（之后同 ID 返回 24 = 重复）。
- D317：每个探测用独立 ID。旧能力值 1–4 的容器全部返回 1。
- 原因（AudioReach 引擎 apm_container_api.h）：0x08001011 在当前 SPF 里是 CONTAINER_TYPE {version 1, type}，类型 GC 0x0B001001 / SC 0x0B001000 / OLC 0x0B001002 / PTC 0x0B00100D；旧能力 ID 已废弃。
- 注意：SPF 先创建容器线程再校验其余属性，失败时线程不销毁；容器只有在模块列表里才绑定到子图，没有模块的容器自身 GRAPH_OPEN 失败。D318 大量失败探测后 ADSP 崩溃（ADSP failure step=13，之后该次开机电池读数也没了）。每次开机的失败探测要少。
- D320：完整 I2S sink 图（子图 + GC 容器只带类型 + I2S sink 0x0700100A + 端口 1/0 + 无连接）GRAPH_OPEN 0；SET_CFG（lpaif type 0 index 1 data line 1/2）0；PREPARE 0；START 用 data line 1 返回 1，data line 2 返回 0；STOP 0；CLOSE 0。
- 功放 PLL 在图运行时仍未锁定（pll-ctl 0x430，status3 0x00190000）。下一步：确认 GPIO121/123 上真的有 BCLK/WS，以及功放 ASP/PLL 配置。
- D321：MI2S 引脚采样（TLMM GPIO_IN，20000 次读）：PRM 请求次级 MI2S 位时钟后、开图前，GPIO121（SCK）就在翻转（约 17000 次翻转，一半时间为高）；图运行中 GPIO123（WS）始终为低，SD0/SD1 始终为低。所以位时钟由 PRM 时钟请求直接打开，但帧同步没有出来。第一次 GRAPH_START 总是返回 1，第二次返回 0，与数据线编号无关（D320 的 data line 结论作废）。功放 PLL 仍未锁定。
- D322：LPAIF 类型 0–5 × 接口号 0–3 × 数据线 1–4 的扫描（每组新图）。START 返回 0 的组合：接口号 0（类型 0/2/3/5 的数据线 1、2；类型 1 的四条线）和（类型 5、接口号 1）的数据线 1、2；接口号 1 在类型 0–4 一律返回 1，数据线 3、4 一律被拒。所有组合 WS（GPIO123）都没有翻转。结论：次级 I2S（接口号 1）只有类型 5（LPAIF_AUD）被接受，且只有数据线 1、2 有效（与 GPIO122/124 两条数据脚吻合）；但 START 成功后 WS 仍为低。

## 上游与安卓方案对照研究（2026-11-21，未编译，未刷安卓）

- Android（audioreach-graphmgr 的 AGM，device_hw_ep.c / graph_module.c）：后端设备名按 MI2S-<LPAIF类型>-RX-<接口> 解析，如 MI2S-LPAIF_AUD-RX-SECONDARY → lpaif_type=LPAIF_AUD(5)、intf_idx=SECONDARY(1)。与 D322 扫描结果（只有类型 5、接口号 1、数据线 1/2 被接受）吻合。sd_line_idx 和 ws_src 在 configure_i2s_ep() 里不赋值，来自 ACDB 的 tagged 数据。
- Android 把前端（共享内存写端点）与后端（硬件端点）合并成同一个 AGM/GSL 图：graph_open（合并元数据）→ SET_CFG（含 hw_ep 的 MF 配置和 I2S 接口配置）→ GRAPH_PREPARE → GRAPH_START，同时内核侧打开 ALSA PCM 后端设备。
- Linux 主线（q6apm-lpass-dais.c）：后端图单独打开；prepare 里依次做 graph_open、media_format_pcm（SET_CFG）、graph_prepare，trigger START 时才 graph_start；注释写明“先加载源图再加载汇图”。前端图（共享内存→…）在自己的 prepare 里 start。GRAPH_START 按子图列表发送、引用计数。
- 时钟：Linux 走 q6prm 的 PRM_CMD_REQUEST_HW_RSC（PARAM_ID_RSC_AUDIO_HW_CLK，{clock_id, freq, attri, root}），DT 里 attri=COUPLE_NO；我们的请求格式一致。
- 公开资料里查不到“I2S 汇在没有上游数据时是否产生 WS”，I2S 硬件端点源码是私有的。

- D324：数据源加 I2S 的双模块图（WR_SHARED_MEM_EP 0x07001000 在一个 GC 容器，I2S sink 在另一个 GC 容器，一条连接源输出口 1 到 sink 输入口 2）：GRAPH_OPEN 0，源的媒体格式（PCM 48 kHz/16 位/立体声，发给模块实例端口）0，I2S 配置（类型 5、接口号 1、数据线 1）0，PREPARE 0，START 0。但 SCK 仍翻转（约 17000/20000），WS、SD0、SD1 始终为 0；GPIO121–124 的 TLMM 配置都是 0xc4（功能 1、驱动 8 mA），所以引脚复用没有问题；功放 PLL 仍未锁定。结论：不是缺数据源图结构，也不是引脚复用。
- 公开 AudioReach 引擎里没有不用共享内存的信号发生模块（无 tone、sine、噪声或静音源），要出声必须走共享内存。
- 设备树线索（sound 节点）：qcom,mi2s-tdm-is-hw-vote-needed = <1 1 1 1 1 1 1>（每个 MI2S 都需要 LPASS 硬件投票）、clock-names = "lpass_audio_hw_vote"；lpi_pinctrl 里有 clock-names "lpass_core_hw_vote" 和 "lpass_audio_hw_vote"；qcom,msm-mi2s-master 全为 1；qcom,mi2s-clk-attribute 全为 1。我们只发了一次 PRM 硬件核心请求（block 1，LPASS），Linux 的 q6prm 里对应的还有 DCODEC（audio hw）投票，MI2S 路径需要它；这是下一个要验证的线索。
- D325：在块号 1 之后再请求 PRM 硬件核心块号 2（音频硬件投票），PRM 返回状态 0（接受）；随后重跑 D324 的图：SCK 翻转、WS 和数据线仍为 0。结论：缺少 DCODEC 投票不是 WS 不出来的原因（至少不是唯一原因）。
- 还没排除：I2S 硬件端点要等第一块数据才启动 DMA 和帧同步（只有走共享内存才能验证）；ADSP 镜像里 I2S 模块的私有行为。可行的无风险研究：在内核里扫描已读入的 ADSP 镜像（modem_a 的 adsp.b*，约 21 MB），把与 i2s/lpaif/hw_ep 相关的字符串（诊断消息）打到日志，从消息里读出启动条件。

### D326：ADSP 镜像字符串扫描（只读，2026-11-22）

- 镜像 21448808 字节，共 49655 条长度不少于 12 的可打印字符串，含 i2s/lpaif/hw_ep 等关键字的 86 条，去重后打印 67 条。
- 能看到的：I2S 硬件抽象层 `hal_i2s_v4.c`（偏移 0x13095aa）；`capi_i2s_sink_island.c`、`capi_i2s_island.c`、`capi_cmn_hw_intf_sink_island.c`（偏移约 0x13e1340–0x13e156c），消息有 "dropping data. actual data len %d, needed ..."、"Failed to interleave data"、"Invalid ... buffer size"；`conn_proxy_trans_slimbus.cpp` 里有 "i2s_sink::enable ... scratch buffer"、"I2S driver stop failed"、"Driver set ep mf failed"；`hw_intf_cmn.c` 里 "Added LPASS_AUIDIO to list of hw cores"；同一区域还有 PARAM_ID_HW_EP_MF_CFG 和 frame_size_factor 的设置消息。
- 没有直接说明“没有输入数据时 WS 是否发出”的字符串。hal_i2s_v4.c 周围的格式串（偏移 0x1309000 附近）因为不含我的关键字没被打印，下一步可以按偏移区间把附近所有字符串打出来。

### D327：按区间打印 ADSP 镜像字符串（只读，2026-11-22）

- 第一次刷入 D327 时开机卡在滚动文字阶段，串口 没有出现（没有日志）；用同一个镜像重刷一次后正常开机，扫描跑完（199 条字符串）。第一次卡死的原因不明，可能是偶发；D327 与 D326 的差别只是一个开机 60 秒后才运行的只读函数。
- 区间内容：0x1308000–0x130b000（hal_i2s_v4.c 附近）只有文件名一条，没有日志消息；0x13d5800–0x13d8000 是 conn_proxy 的 slimbus/ce_drv 传输（"i2s_sink::enable ... scratch buffer"、"Cannot start, Intf cfg or media format not received"、"invalid intf cfg"）；0x13df800–0x13e0800 是 hw_intf_cmn.c（"Added LPASS_AUIDIO to list of hw cores to power vote for LPAIF_VA"）和 TDM 验证；0x13e0800–0x13e2000 是 capi_i2s_island.c / capi_i2s_sink_island.c 的数据处理错误（buffer 大小、"num_samples_per_intr"、interleave）和通用拓扑（"dropping ... bytes ... because real time data reached a port which is not started"）。
- 结论：hal_i2s_v4.c 里没有带自己文件名前缀的日志，镜像里没有任何关于 I2S 启动、WS 或帧同步条件的诊断字符串；字符串路线已走到头。I2S 汇是按 DMA 中断（num_samples_per_intr）处理数据的，是否需要数据才启动 WS 仍无法从字符串判断。

### D328：共享内存数据通路测试（2026-11-22）

- 内容：恢复 D310 的精确 SID 接管（0x1001、0x1081、0x1061）；把 SMMU 的 CR0.GFIE（全局故障中断，固件设的 CR0 为 002d0406）清掉；映射 64 KB 缓冲区，向 ADSP 发 SHARED_MEM_MAP_REGIONS，向源模块发两个 4096 字节的 DATA_CMD_WR_SH_MEM_EP_DATA_BUFFER_V2（1 kHz 三角波），再 START。
- 结果：连续几次刷入后开机，串口 出现一下就没了，没有任何日志；手机停在 fastboot 或无响应。刷回 D327 后能正常开机，但 Wi-Fi 又读不到固件（rawdump 分区再次被崩溃转储覆盖，stat 79）。说明 D328 的这一步让内核崩溃（会触发高通转储），不只是卡死。GFIE 假设没有得到验证，也没有否定。
- 观察手段缺失：串口日志在崩溃前来不及发出。可行的新手段：崩溃转储（Raw_Dmp!）进了 rawdump 分区，其中可能包含内核日志缓冲区，可以在下一个版本里只读扫描 rawdump 分区找 "MEIZU GPR D328" 等字符串，看测试走到哪一步；扫描完之前不要重刷 rawdump。
- D329：只读扫描 rawdump 分区（256 MiB，读取无错误，头部为 "Raw_Dmp!"，其后字 0x100001000、0x22df4800000000 等）：11294 条可打印字符串，只有 1 条命中关键字（偏移 0x2be2f8d："Invalid LTR threshold programmed by PCIe RC - PANIC"，是调制解调器镜像里的固定字符串）。没有任何 MEIZU 日志行：转储的 256 MiB 里没有内核日志缓冲区，这条观察路线走不通。D329 里共享内存测试用开关 meizu21_audio_shm_test（默认 0）关掉了。

### D330：分步测试，定位到崩溃点（2026-11-22）

- 新增串口命令 "tune audio N"（meizu21_audio_stage），逐步执行共享内存测试，串口一直连着。
- 阶段 1（打开数据源加 I2S 的图、格式、I2S 配置、PREPARE）、阶段 2（SMMU 精确 SID 接管：流 0x1001/0x1081/0x1061 → 组 103/102/101、上下文 66/65/64，缓冲区 I/O 地址 0x10000000）、阶段 3（CR0 002d0406 → 002d0402，GFIE 关闭，全局故障状态 0）、阶段 4（SHARED_MEM_MAP_REGIONS 成功，句柄 b0ae2668）、阶段 5 和 6（各发一个 4096 字节的 WR_SH_MEM_EP 写数据命令，命令发出成功，没有 SMMU 故障）全部通过，手机无异常。
- 阶段 7（GRAPH_START，此时 ADSP 开始真正读缓冲区）：手机整机复位后重新开机（日志里的开机时间回到 31 s），高通崩溃转储再次覆盖 rawdump，Wi-Fi 固件又读不到（stat 79）。
- 结论：崩溃只发生在 ADSP 第一次通过 SMMU 读取 AP 内存时；GFIE 关闭没有避免它，所以 D311 之前"全局故障中断风暴"的假设不成立（至少不是唯一原因）。复位是整机级别的（SoC 级致命错误：NoC/XPU/管理程序违规的可能性最大），不是 ADSP 单独崩溃（D318 的 ADSP 崩溃 AP 没复位）。
- 设备树线索：系统跑在 Gunyah 管理程序下（gh-secure-vm-loader 节点，qcom,mem-buf 的 qcom,vmid = 3），ADSP 专用堆是 reserved-memory 的 adsp_heap_region（shared-dma-pool，12 MiB）。普通 HLOS 内存可能不允许 LPASS 访问（需要管理程序分配给 LPASS 的虚拟机），这会让 DSP 的读取触发致命的访问违规。尚未验证。

### D331：崩溃的根因找到并修复（2026-11-22）

- 根因：给 ADSP 的共享内存地址必须把音频数据流编号的低 4 位放进地址的第 32–35 位（设备树 qcom,smmu-sid-mask = <0x0f>；安卓 msm_audio_ion.c；HackiOS drivers/audio/hakios.sound.c 的说明）。数据流 0x1001 的低 4 位是 1，所以地址是 0x110000000；之前一直给 0x10000000，ADSP 用没有匹配组的数据流 0x1000 去读，整机复位（D307/D311/D328）。
- D331：SHARED_MEM_MAP_REGIONS 和 WR_SH_MEM_EP 数据命令里的地址都改成 iova | (1<<32)。分步测试：阶段 4 映射成功（DSP 地址 110000000，句柄 b0ae25d8）；阶段 5、6 写两块数据；阶段 7 GRAPH_START 返回 0，不再复位，ADSP 返回两个 DATA_EVENT_WR_SH_MEM_EP_DATA_BUFFER_DONE_V2（opcode 0x05001004，token 0x10000000 和 0x10000001），说明它真的读走了两块缓冲区。
- 注意：CLOSE_ALL 会解除所有共享内存映射（映射要放在开图之后）；"tune audio N" 在刚开机时的第一条命令有时会丢，需要重发。
- 阶段 7 里 SCK/WS/SD 的翻转为 0：因为开机自动流程结束时已经把 MI2S 引脚复用还原，阶段测试里没有重新打开引脚和时钟请求。下一步在阶段 1 里加上引脚复用、PRM 硬件投票和时钟请求，再看 WS 是否翻转、功放 PLL 是否锁定。

### D332：引脚和时钟打开后的结果（2026-11-22）

- 分步测试（引脚复用、PRM 投票 1 和 2、时钟 0x102 在阶段 1 里重新打开）：开图、映射、写两块数据、START 全部成功，手机不复位。
- 阶段 7：SCK 翻转（约 16000/20000），WS（GPIO123）、SD0（122）、SD1（124）仍然全是 0；四个引脚配置寄存器都是 0xc4（功能 1、8 mA）；功放 PLL 仍未锁定（pll-ctl 0x430，status3 0x00190000）。
- 关键观察：ADSP 回的两个缓冲区完成事件相隔约 21 ms（START 后 17 ms 和 38 ms），正好是 4096 字节（1024 帧）在 48 kHz 下的时长，说明 I2S 接口的 DMA 在按实时速度消耗数据，接口其实在运行；只是 WS 和数据没有出现在 GPIO121–124 上。因此不是“缺数据”，更可能是接口的信号走了别的引脚（例如 LPI 区域的 quat_mi2s_*，设备树 lpi_pinctrl@6E80000），或者功能号、接口号对应关系与我们设想的不同。
- 下一步（D333）：持续喂数据（16 个缓冲区，约 340 ms），期间扫描 TLMM 上一批 GPIO 的翻转次数，找出 I2S 信号实际出现在哪些引脚。

### D333：持续喂数据，扫描两组 I2S 引脚（2026-11-22）

- 阶段 5、6 各排 8 个 4096 字节缓冲区（共 16 个，约 340 ms），阶段 7 START 后在 25/70/120 ms 扫描 GPIO121–124（i2s1）和 126–129（i2s0，已切到功能 1）。
- 结果：ADSP 每 21 ms 回一个缓冲区完成事件（token 0x10000000…0x10000009，w0 为缓冲区偏移），确认接口按 48 kHz 实时速度消耗数据；但只有 GPIO121（SCK）翻转（约 5400–5700/8000，高电平约 4000），其余 7 个引脚（i2s1 的数据、WS，i2s0 的 SCK、数据、WS）全部为 0。
- 推断：SCK 是 PRM 时钟请求直接输出到 GPIO121 的；LPAIF 的 WS 和数据没有出现在 TLMM 的这两组引脚上，LPAIF 控制器可能根本没有使能（数据由定时器类机制消耗），或者信号走了 LPI 引脚区域（设备树 lpi_pinctrl@6E80000，quat_mi2s_* 在 LPI gpio0–3）。
- 下一步（D334）：扫描 D322 里 START 被接受的全部接口配置（类型 0/1/2/3/5 × 接口号 0/1 × 数据线 1/2），每个配置都带数据运行，看哪个配置让哪些引脚翻转。

### D335：接口配置扫描，找到会输出 WS 的配置（2026-11-22）

- 阶段 10 把 D322 里 START 被接受的 20 种配置（LPAIF 类型 0/1/2/3/5 × 接口号 0/1 × 数据线 1/2）各带数据运行一遍，START 后扫描 GPIO121–124 和 126–129：
  - **类型 0、接口号 0（PRIMARY MI2S）、数据线 1 或 2：START 0，GPIO126（i2s0_sck）和 GPIO129（i2s0_ws）翻转**（掩码 0x90）。这是第一次看到 WS。GPIO127、128（数据线）仍不翻转。
  - 其余配置：接口号 0 的类型 1/2/3/5 START 0 但无引脚翻转；接口号 1 的类型 0 START 返回 1（被拒）；类型 1/2/3 的接口号 1 SET_CFG 被拒；类型 5 接口号 1 START 0 但无引脚翻转（D320–D333 一直用的就是这一个，所以一直没有 WS）。
- 结论：功放接在主 MI2S（i2s0，GPIO126–129）而不是次级（i2s1，121–124）。之前的接口号判断是错的。
- 注意：START 前要等发送队列排空（D334 里连续发 8 个写命令后立刻 START 返回 -2，D335 加了 60 ms 等待）。
- 下一步：默认配置改成（类型 0、接口号 0、数据线 1），读功放 PLL 是否锁定；查数据线为什么不翻转（数据线索引、方向、功放 ASP 配置）。

### D336：主 MI2S 配置与时钟冲突（2026-11-22）

- D336 的阶段 1 在开图前多请求了主 MI2S 位时钟（PRM 时钟 0x100，3.072 MHz）。结果阶段 7 的 START 返回 1（被拒），GPIO126 只有请求出来的时钟在翻转，WS（GPIO129）不翻转；再跑一遍阶段 10 扫描，（类型 0、接口号 0）的 START 也变成 1，而其他配置 START 仍为 0。D335 没有这个请求时同一配置 START 为 0 且 GPIO126/129 都翻转。
- 结论：这个配置由 DSP 自己请求主 MI2S 位时钟（0x100），我们提前占用时钟会让它的 START 失败；只在开机自动流程里请求次级时钟 0x102 不影响。
- 下一步（D337）：阶段 1 去掉 0x100 请求，重启后再读功放 PLL 和数据线。

### D337：主 MI2S 的 SCK、WS、数据都在输出（2026-11-22）

- 去掉 0x100 时钟请求后，分步测试阶段 7：START 0；GPIO126（i2s0_sck）、127（i2s0_data0）、129（i2s0_ws）都在翻转（每 8000 次读取约 2700、2740、415 次），GPIO128（data1）不翻转，因为数据线选的是 1（SD0 = GPIO127）。i2s1 那组（122–124）仍为 0，121 只有请求出来的次级时钟。完整的 I2S 总线（时钟、帧同步、数据）已经在主 MI2S 引脚上跑起来了。
- 功放 PLL 仍然没锁定（pll-ctl 0x430，status3 0x00190000）：位时钟的实际频率还不确定。DSP 的媒体格式是 16 位立体声，若按 16 位槽，位时钟是 48000×16×2 = 1.536 MHz（PLL 参考频率码 0x1B），而我们的 PLL 探测一直写 3.072 MHz 的码 0x21。下一步让 ampLook 对 0x1B 和 0x21 都试一遍。

### D338：功放 PLL 对两个参考频率码都不锁定（2026-11-22）

- 阶段 7 里读功放：参考码 0x21（3.072 MHz，pll-ctl 0x430）和 0x1B（1.536 MHz，pll-ctl 0x370）两个码，两颗功放（0x40、0x41）的 IRQ1_STATUS3 都是 0x00190000，PLL 锁定位（bit 1，Linux cs35l41.h 的 CS35L41_PLL_LOCK）从未置位。此时主 MI2S 的 SCK、WS、SD0 都在 GPIO126/129/127 上翻转（D337）。
- PLL 配置序列与 Linux cs35l41.c 一致（打开环路、写参考频率、关使能、选 SCLK、关环路、使能）。
- 结论：要么功放的 SCLK 脚没有接到主 MI2S 的这组引脚上（设备树的 qcom,sec-mi2s-gpios 指向次级 i2s1，GPIO121–124，和 DSP 里让引脚翻转的配置类型 0/接口号 0 对不上），要么功放还缺别的上电条件。没有原理图，无法直接判断。
- 可行的探测：用功放 PLL 是否锁定做"检测器"，对各个接口配置逐个看，哪一种让 PLL 锁定，功放就接在那一组上。

## D341-D346: 功放出声（2026-11-21）
- 功放接在次级 MI2S：LPAIF 类型 0、接口 1（设备树只启用 fm_i2s1_pinctrl = qcom,sec-mi2s-gpios；GPIO121 sck、122 data0、123 ws、124 data1）。不要持有 PRM 时钟 0x102/0x100，DSP 自己申请。
- 位时钟 1.536 MHz（48k x 2 x 16）；功放按上游 cs35l41 配置：errata(A0 补丁)+OTP map1 解包、TST_FS_MON0(0x2D10)=0x00054034、GLOBAL_FS=3、SP_FORMAT I2S/RX 宽 16、SP_RX_WL=16、PLL ref 0x1B/SCLK、升压(0x3810/0x3814/0x3808)、SP_ENABLES RX1+RX2、DAC_PCM1_SRC=ASPRX1、AMP_GAIN PCM=0、PWR_CTRL2=0x21、pup 补丁(0x2084=0x002F1AA0) 后 GLOBAL_EN。
- D346 阶段 1-7 + 14 播放测试音，用户确认听到声音。PUP_DONE/PLL_LOCK 标志始终不置位，但不影响出声。
- 下一步：iOS 音频插件把 PCM 写入共享内存（8 缓冲，不超过 8 个未完成写），音量、起停；麦克风未做。

## D341-D362（2026-11-21/22）：音频出声、iOS 接入、功放固件
- 出声：功放在次级 MI2S（LPAIF 类型 0、接口 1，GPIO121-124），详见上一节。内核设备 /dev/meizu-audio-0（环形缓冲、泵线程、有声音自动起停、音量、日志通道 ioctl 0x6d02）；插件 MeizuAudio.driver 写入它。
- Safari 无声根因：空闲时环形缓冲被开头的小声音塞满，之后写入全被拒收（D350 日志 271360/279360 帧）；改为满了丢最旧数据，门槛降到任意非零样本（D351）。
- MediaRemoteUI 崩溃根因：MediaCoreUI 的 MetalContext.shared 为 nil（强制解包 brk #1），GPU 客户端 8 个槽被占满；NativeAdrenoMetal.clients 改为 "* !FitnessWidget !CollectionsPoster"（D352，未在手机上验证）。
- 安卓固件来源：用户提取的 vendor.img（EROFS）/firmware：m2461-cs35l43-dsp1-spk-prot.wmfw 与 SPK-/RCV- 的 dsp1 和 delta(music/video/game/voice) bin，已放 inputs/vendor-amp/，嵌入内核 MeizuAmpFw.h。wmfw v3 HALO（核 4）；加载器（MeizuAmp.inc）按 cs_dsp 流程写 55 个区共 23924 字节，读回 27 个算法（结束标记 0xbedead 正确），322+29/33 块调校全部对上算法。
- 固件不运行：HALO_STATE=2（RUN，固件自己写的，说明核心执行过），但 AUDIO_STATE/心跳/CLOCK_OK 始终 0，状态寄存器 0x13004=0x2000002（RDY_FOR_REINIT），REINIT/RESUME/操作码命令都不被取走；0x11000 一带也像邮箱（命令寄存器读回 0）但状态永远 0。已排除：位时钟（1.536 MHz/0x1B 与 3.072 MHz/0x21 都试）、功放硬复位后默认时钟、流中位时钟已跑时重载、队列确认(QUEUE_RD=WT)、ASP 设为消费者。
- 安卓配置：喇叭后端 MI2S-LPAIF-RX-SECONDARY，2 声道 48 kHz 24 位（32 位槽，3.072 MHz）；vendor 里还有 lib/rfsa/adsp/capi_cirrus_sp.so、capi_cirrus_tx.so（ADSP 侧的 Cirrus 扬声器保护模块），安卓的真实路径可能经过它。设备树无任何音频 MCLK 引脚（19.2 MHz audio-ref-clk 是 LPASS 宏内部时钟）。
- 功放状态位：IRQ1_STATUS2 在 1.536 MHz+参考码 0x1B 时为 0x...37，参考码错/频率不符为 0x...3f（第 3 位）；PLL_LOCK(STATUS3 bit1) 始终不置位，可能该芯片不用此位。
- 现状：固件路径默认不启用，声音走回退（250 Hz 高通 + 软限幅），固件不活时自动回退。串口变量：tune audio 30+v（变体）、62/63（重载变体）、60/61（链路 16/32 位）、15/16（功放开/关）、50+n（原始命令）。
