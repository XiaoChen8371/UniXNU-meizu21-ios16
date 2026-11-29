# WCN7850 Wi-Fi 驱动

> 开发笔记：记录开发过程中的实现、试验和结论，可能有过时内容，当前状态以 [功能状态](../status.md) 为准。文中路径指组装后的工作区（`native/meizu21` = 仓库 `board/`，`native/xnu-meizu21` = `kernel/`）；`build/`、`evidence/`、`inputs/` 是本地生成或私有的目录，不在仓库里。

更新：2026-11-15。真机版本 **D178**（原厂固件 + `ceall`）。按版本的完整流水账见
[history/wifi-log-d150-d164.md](history/wifi-log-d150-d164.md)。

## 当前状态（先看这里）

最新会话补充（2026-11-15）：用户已确认硬件正常，要求继续排查软件；按键也已确认正常。
后文“软件层面没有差异”“问题不在QMI/WMI/板级数据”的表述是 Claude 当时的推断，
不能视为已证实排除。两套固件共享同一主机实现和板级启动路径，仍可能共同受其影响。
接手方向是上电时序、原厂 Android 模块/配置、Ath12kWifi 板级接口；无需重复提出硬件
损坏假设或直接恢复 Android。见 [最新会话核对](claude-progress-recovered-2026-11-15.md)。

| 阶段 | 状态 | 证据 |
|---|---|---|
| 1–13 供电、时钟、PHY、PCIe、SMMU、MHI、BHI/BHIe、固件 AMSS | ✅ | 每次 wifi 运行都通过 |
| 14 QRTR/QMI（cap、BDF、regdb、M3、wlan_cfg、mission mode） | ✅ | 同上 |
| 15 CE/HTC（HTC READY、WMI 端点连接） | ✅ | 同上 |
| 16 WMI INIT → **WMI READY** | ✅ D157 | `evidence/wifi/d157-windows-com13.log` |
| HTC credit 返还 | ✅ D158 | `d158-wifi-windows.log` |
| 17 扫描：VDEV_CREATE、START_SCAN、SCAN_STARTED、SCAN_COMPLETED | ✅ D163（仅被动扫描） | `d163-wifi-windows.log` |
| HTT VERSION_REQ/CONF（CE4） | ✅ D164，回复 0x00038000 | `d164-known-test-hotspot.log` |
| SET_HW_MODE(DBS)、TX/RX chain mask=3 | ✅ D165，固件回应 status 0、configured index 0 | `d165-wifi-windows.log` |
| **收到 beacon/管理帧** | ❌ 0 帧 0 网络（`test` 热点开着） | 同上 |
| 主动扫描（发 probe） | ❌ 固件 assert `cmnos_thread_patch.c:1239`，line#3074 | `d159`–`d162` |
| 18 关联、WPA2 四次握手、密钥、数据收发、DHCP、iOS 网络接口 | ❌ 未开始验证 | — |

**当前阻塞：** 扫描能完整跑完，但固件不向主机上报任何管理帧。主要怀疑方向是
数据接收资源还没建立：RXDMA refill ring、HTT SRNG 配置、RX filter、REO 等。
WCN7850 的管理帧走 WMI_MGMT_RX 事件，但固件可能需要这些资源都就绪，才会开始上报。
这一点还没证实。

**参考固件 c7（linux-firmware WLAN.HMT.1.1.c7-00108）：** D172 配套使用 Linux
regdb/BDF、去掉原厂专用 QMI 字段后已到 WMI READY；被动扫描同样 0 帧。
早期 mission mode 的 assert（line#56/1174）已经绕过，不应继续当作当前状态。

## 代码位置

| 文件 | 内容 |
|---|---|
| `native/xnu-meizu21/iokit/Kernel/arm/MeizuWifi.inc`（约 1650 行） | 整个驱动：从上电到扫描、连接，单文件、轮询式实现 |
| `native/xnu-meizu21/iokit/Kernel/arm/MeizuWifiPhy.h` | PCIe0 QMP PHY 初始化表 |
| `native/xnu-meizu21/iokit/Kernel/meizu21-ufs-root/Meizu21FirmwareUfs.inc`、`…/meizu21-ufs-root/battery/Meizu21Firmware*.{cpp,h}` | 从 modem_a FAT 读原厂固件；从 rawdump 分区（LUN0）读参考固件（`raw:` 路径，D153） |
| `native/xnu-meizu21/iokit/Kernel/meizu21-ufs-root/Meizu21Usb.inc` | 串口命令 `wifi`、`wifi <变体>`、`wifi set k=v`、`wifi clear` |
| `native/meizu21/components/MeizuDisplayDiagnostics.inc`（构建时覆盖 `native/xnu-meizu21/iokit/Kernel/arm/` 下的副本，改这一份） | 诊断页 Wi-Fi 页；`meizu_wifi_serial_start(variant)` 和重试 |
| `build/wifi-rawdump.img` | 写进 rawdump 分区的 FAT16 映像，内含 c7 的 amss/m3/bdf（与 boot 包分开刷） |
| `native/meizu21/tools/capture-wifi.sh` | 发一条 wifi 命令并抓串口日志（会触发硬件启动，不是只读工具） |

## 实现流程（函数对应 MeizuWifi.inc）

1. **供电** `mzwStepPower`：通过 cmd-db 查到 RPMh 资源地址，用 TCS 投票打开 WCN7850 的
   各路电源（VDD、AON、RFA 等）；拉高 WLAN_EN GPIO。D155 起在供电前，先把
   PMK8550 GPIO3（SPMI ppid 0x0ba）配置为外部 32 kHz 睡眠时钟输出。寄存器依次写入：
   0x42=5、0x41=0、0x44=2、0x40=1、0x46=0x80。
2. **时钟** `mzwStepClocks`：GCC 中 PCIe0 的 AUX、CFG、MSTR、SLV、PIPE 时钟，以及 TCSR 的 refclk。
3. **PHY** `mzwStepPhy`：写入 MeizuWifiPhy.h 中的 QMP 表，等待 PHY ready。
4. **链路** `mzwStepLink`、`mzwStepId`、`mzwStepBar`：DesignWare 根端口 LTSSM 训练、
   读 VID/DID（17cb:1107），分配 BAR0。
5. **SMMU** `mzwStepSmmu`：给 PCIe stream 建一套私有页表，DMA 一律经 `mzwIovaMap`。
   D155 起 IOVA 按缓冲大小向上取到 2 的幂对齐，与 Linux dma_alloc_coherent 的行为一致。
6. **MHI/BHI/BHIe** `mzwStepMhi`、`mzwStepBhi`、`mzwStepBhie`、`mzwStepAmss`：
   PBL 先用 BHI 下载 SBL，再用 BHIe 向量表下载 AMSS；然后建 MHI 通道和事件环，进入 AMSS EE。
7. **QRTR/QMI** `mzwStepQrtr`、`mzwStepQmi`：
   - 对固件提供 QRTR 节点、hello 和服务查询；
   - QMI 依次完成 ind_register、host_cap、respond_mem、cap、BDF/regdb 下载、M3 下载；
   - 最后发 wlan_ini（0x2F）、wlan_cfg 和 wlan_mode（mission）。
   - host_cap 带上 ath12k 的全部字段：MLO TLV 0x21–0x26，以及 D161 的按需内存 TLV 0x33。
     REQUEST_MEM 在 WMI 等待和扫描轮询期间随到随处理（`mzwOnDemandMem`）。
8. **CE/HTC** `mzwStepHtc`：
   - 按 Android 侧 kiwi 的 CE 表配置 CE1/CE2/CE3/CE4/CE7；`ceall` 变体对应 3520 B 接收缓冲、开 CE7 诊断、关 CE5；
   - 收到 HTC READY 后连接 WMI 控制端点；D164 起还连接 HTT 数据端点。
9. **WMI** `mzwStepWmi`：
   - 解析 SERVICE_READY 和 PHY_CAP，按固件请求分配内存块，发 WMI_INIT，等待 READY；
   - 发送时每条命令都设置 HTC NEED_CREDIT_UPDATE 标志（D158）。
10. **HTT** `mzwStepHtt`：从 CE4 发 legacy VERSION_REQ，等待 VERSION_CONF（D164）。
11. **扫描** `mzwStepScan`：
    - 按顺序发三条 WMI 命令：SCAN_CHAN_LIST（0x3003，MODE_11G，功率单位为半 dBm，只列 US 1–11 信道）、
      VDEV_CREATE（0x5001，MAC 用本地地址 02:4d:5a:xx，D160）、START_SCAN（0x3001，scan_id=0xa000、req=1，被动扫描）；
    - `wmiMgmtRx` 解析 WMI_MGMT_RX 中的 beacon 和 probe response；
    - READY 之后没有发任何 PDEV 级命令（0x4xxx），见下一步。
12. **连接** `mzwStepConnect`：开放网络 `test` 的 auth/assoc 帧已经写好，但前面一直没收到帧，从未执行到这里。
13. **出错处理**：
    - 检测 MHI SYS_ERR 后进入 RDDM：用 BHIe RX 向量（bhie+0x60…0x78，15×512 KB）收 dump，
      `mzwRddmScan` 提取 assert 字符串和 SFR；
    - `mzwSwReset`、`mzwChipReset` 照 ath12k 的 sw_reset 做同一次开机内的重试，
      但拒绝跨固件族重试（D156），防止原厂 AMSS 与 c7 的 M3/BDF 混用。

## 串口用法

固件变体（`wifi <名字>`）：`abi` `hwmode` `mlo` `a12` `cal` `ce7` `cesz` `ce5` `ceall` `c7` `c7ref` `msi`，也可以组合。
`wifi set key=value` 改单个参数，`wifi clear` 清空。换固件族（stock ↔ c7）必须**重新开机**再测。
Windows 上手机显示为一个 COM 口（注意不要和蓝牙串口混淆）。

## 参考了哪些项目

| 项目 | 用到什么 |
|---|---|
| Linux 主线 `drivers/net/wireless/ath/ath12k`（qmi.c、htc.c、wmi.c、mac.c、reg.c、pci.c、hal/dp） | QMI 消息与 TLV 编号、HTC credit、WMI 命令布局、扫描参数、sw_reset 顺序；下一步的 RX SRNG/REO 也参考这里 |
| Linux `drivers/bus/mhi` | BHI/BHIe、MHI 上下文、RDDM 流程 |
| Linux `pcie-qcom`、DesignWare、`gcc-sm8650`、`tcsrcc-sm8650`、QMP PHY | PCIe0 链路、时钟和 PHY 表 |
| `sources/Ath12kWifi`（UniXNU 的 ath12k XNU 移植，在 WCN7850 上可联网） | **D157 的突破来源**：提交 5f7f5a8a 去掉了“PHY 不报告 MLO 就不发 MLO 字段”的分支；另有 TLV 0x33（D161）、固件临时 MAC 前缀问题（D160） |
| Android `qca-wifi-host-cmn` 和 cnss2 | kiwi 的 CE 表、OL-CPR PMU 表格式、wlan_ini |
| 本机设备树 `qcom,cnss-kiwi`、pinctrl | 电源、GPIO、睡眠时钟引脚 |
| linux-firmware `ath12k/WCN7850/hw2.0`（c7-00108） | 参考固件对照（目前在 mission mode 断言） |

## 问题与解决

| 版本 | 现象 | 原因与处理 | 结果 |
|---|---|---|---|
| D149–D152 | WMI_INIT 后固件 assert（cmnos_thread_patch.c:1239） | 加事件和 INIT 十六进制转储、RDDM 采集；尝试 INIT 字段与 CE 表变体 | 都无效，说明不是这几个参数 |
| D153–D154 | 怀疑原厂固件本身 | 把 linux-firmware c7 放进 rawdump 分区，加 `raw:` 读取 | c7 在 mission mode 断言（1174），更早失败 |
| D155 | 怀疑平台条件 | 补上 32 kHz 睡眠时钟、DMA 2 的幂对齐、解码 PMU 表 | 没有改善，但保留（与参考实现一致） |
| D156 | 同一开机内重试 c7ref 时，仍在下载原厂 AMSS | 固件在 step8 缓存，重试从 step9 开始，没有真正换固件；改为拒绝跨族重试 | 让对照实验有效 |
| **D157** | PHY_CAP 没有 single_chip_mlo 标志，旧代码因此跳过 MLO 字段 | 照 Ath12kWifi 5f7f5a8a，无条件发送 TLV 0x21–0x26 | **收到 WMI READY** |
| D158 | 发出两条命令后额度用尽 | HTC header 漏了 NEED_CREDIT_UPDATE（ath12k_htc_prepare_tx_skb） | 命令能持续发送 |
| D159 | 扫描 12 秒超时 | scan_id 与 req_id 写反（对照 wmi_start_scan_init）；超时时采集 RDDM | 查明超时实为固件 assert line#3074 |
| D160 | 怀疑固件临时 MAC（00:03:7f 前缀） | 改用本地 MAC 02:4d:5a（Ath12kWifi mac.c） | 无变化 |
| D161 | 固件可能需要按需内存 | 发 TLV 0x33，并处理 REQUEST_MEM | 首次出现 SCAN_STARTED，随后仍 assert |
| D162 | 信道表 phy_mode 错误 | HE20_2G=21 改为 MODE_11G=1（reg.c），功率改用半 dBm | 仍 assert |
| D163 | 怀疑主动探测触发 assert | 改为被动扫描 | **扫描完整完成**，约 1.5 秒，但 0 帧 |
| D164 | 从未发过任何 HTT 请求 | 开 CE4，发 VERSION_REQ | 握手成功，仍 0 帧 |
| D165 | READY 后缺少 Linux 必发的 PDEV 命令 | 照 `ath12k_core_start`/`ath12k_mac_start` 发 SET_HW_MODE(DBS) 和 TX/RX chain mask | 固件接受（status 0、mode 1），**仍 0 帧**；排除这两条命令。回应里的 configured hw mode index=0 是固件自己的 hw mode 列表下标（不是主机枚举值），D166 已改正日志措辞；之前说它是“解析错位”是我的误判 |

几条结论：

- 主动扫描的 assert 和 0 帧可能是同一个原因：数据通路没建立，固件发不出 probe，也上报不了帧。这还没证实。
- “扫描完成”和“HTT 握手成功”都不等于能联网。没收到真实 beacon 之前，不能说接收链路正常。
- 每个对照实验都要重新开机。同一开机内的重试走 BHIe 重新加载，曾经超时，屏幕上残留的结果会误导判断。

## D166 结果：CHAN_INFO 全解码

`evidence/wifi/d166-wifi-windows.log`。11 个信道（2412–2462）的 CHAN_INFO 完全一致的特征：

| 字段 | 值 |
|---|---|
| rx_frame_count、tx_frame_cnt、bss_rx_cycles、rx11b | 全部 0 |
| noise_floor | 每个信道都是 -96 |
| rx_clear_count 与 cycle_count | 每个信道都相等（约 15 万，差几个计数以内） |
| 尾部 8 个字（偏移 56 起） | 全 0 |

这意味着：MAC 层自己数到的收帧数也是 0，所以问题**不在**主机 RX ring 一侧（至少帧没有进到 MAC）。
另外，rx_clear 与 cycle 相等表示信道“全程忙”，在 11 个信道上同时如此，不像真实射频环境；固定的 -96 噪声底也像默认值。
这两点提示射频前端没有真正工作（校准或板级数据异常），但**还不是证明**：这个固件是否真会填 rx_frame_count 没有验证过。

## D166 之后的只读调查（没有编译）

**已核实的事实**

- 设备树 `qcom,cnss-kiwi`：`use-xjmz-bdf`（model-id 0/1/3 → `m2461`，2 → `m2461_intl`）、`use-nv-mac`、`qcom,wlan-cbc-enabled`（安卓端开冷启动校准）。
  我们发的 `bdwlan_m2461.elf` 和 `regdb_m2461.bin` 与设备树一致；固件回报的 board id 是 0，而 modem 分区里没有 `bdwlan.e00`，所以安卓端也只能靠 m2461 这份。
- 八路供电（dig 916、aon 976、vdd-wlan 940、rfa1 1864、rfa2 1316、io12 1200、io 1800、ant-share 1800 mV）与驱动里开启的电压逐项对得上，没有发现漏掉的电源。
- 固件向主机要的两块内存：类型 1（HOST_DDR，7360 KB）和类型 4（CALDB，8256 KB）。驱动在同一次开机内复用这些内存段时会清零（`mzwQmiSeg`）。
- `wifi cal ceall`（现有变体，请求 wlan_mode=7 冷启动校准，全新开机后运行）：固件回应 result=1、error=0x5a(90)，即拒绝。
  我凭记忆认为 0x5a 是 QMI 的 INCOMPATIBLE_STATE，但没有查证。证据：`evidence/wifi/d166-cal-windows.log`。
- Linux ath12k 对 WCN7850 不做冷启动校准（源码注释写明 “Cold boot calibration is not enabled in Ath12k”），CALDB 以全 0 内存交给固件，直接进 mission mode，并且在真实硬件上能收到 beacon。
- 固件日志（CE7 上的 WMI DIAG 记录）每次运行都有，但是 Qualcomm 的哈希格式，没有字典解不出来。

**四个假设**

| 假设 | 支持 | 反对 | 判断 |
|---|---|---|---|
| A 射频没有真正工作（校准或板级问题） | CHAN_INFO：11 个信道上 rx_clear 恰好等于 cycle、噪声底固定 -96、收帧数 0；c7 固件在我们平台上也断言；主动扫描触发断言（发射路径也可能有问题） | Linux 不做 CBC 也能工作；固件拒绝校准模式；BDF 与设备树一致 | 证据最多，但没有任何一项是决定性的 |
| B 固件根本不统计这些计数器 | mac_clk 只报 1 MHz，像合成值 | 没有 | 需要用别的来源交叉验证 |
| C 缺少主机侧 RX 数据路径（RXDMA/REO/HTT SRNG） | Linux 一定会建；最终联网必须有 | 管理帧理论上走 WMI，不依赖这些环 | 不管是不是根因，最终都必须做 |
| D 环境：热点没在发 beacon、周围也没有 AP | 只有一个已知热点，且安卓热点会在无人连接时休眠 | 同时 0 个邻居网络，家里通常能收到 | 可能性较低，但应该用常开的路由器再确认一次 |

## D167/D168：pdev 统计（诊断版）

`evidence/wifi/d167-wifi-windows.log`、`d168-wifi-windows.log`、`d168-phyerr-windows.log`。

- **D167 的错误**：我把 UPDATE_STATS 事件号写成了 0x16018，实际在 MISC 组：ECHO 0x1d001、UTF 0x1d002、DEBUG_MESG 0x1d003、**UPDATE_STATS 0x1d004**。
  所以请求虽然发出、固件也回了（`WMI event 1d004 len 344`），主机却没认出来，白等了 1 秒。
  另外这版在扫描前也发了一次统计请求，之后扫描进了固件断言（`cmnos_thread_patch.c:1239 … line#660`，与以前的 #3074 不同）。
  这次断言是否由统计请求引起没有查清（只出现了一次）。D168 去掉了扫描前的那次请求，扫描恢复正常。
- **D168 结果**（原厂固件 + `ceall`，全新开机，两次一致；`phyerr` 变体——置 `WMI_SCAN_CAPTURE_PHY_ERROR`——也一样，没有任何 PHY 错误事件）：

| 字段 | 值 |
|---|---|
| noise floor | -113（CHAN_INFO 里是 -96，两个来源不一致） |
| tx_frames / rx_frames / phy_err | 全 0 |
| rx_clear | 153907 与 154206（两次开机几乎相同，约等于一个 150 ms 驻留的微秒数） |
| cycle | 约 2.6 M |
| rx 统计（status_rcvd、htt_mpdus、phy_errs、mpdu_errs 等） | 全 0 |

**怎么解读（和不能解读的）**

- rx_clear 在两次开机里几乎一样，而且接近单个驻留的时长，所以更像“信道一直被判定为忙”，而不是真实的空中活动。这与 CHAN_INFO 里 rx_clear 恒等于 cycle 一致。
  “一直忙”常见于接收前端没有正常工作，但我没有办法在这里证明。
- rx_frame_count（统计里写的是“接收帧占用的周期数”）是 PHY/MAC 层的计数，不依赖主机的 RXDMA 环。它为 0，说明**主机缺 RX 环不太可能是 0 帧的原因**，这让“RX 数据路径”这个假设下降（它最终仍然要做，但不是当前的阻塞点）。
- 两个来源的噪声底不一致，说明单个计数器不能孤立地相信。
- 仍然无法区分“PHY 真的收不到”和“固件把这些计数器置零”。

**一个新线索（未验证）**：设备树有 `vdd-wlan-ant-share`，说明这块板子的天线可能与别的无线电共用。
cnss2 的老代码里有 WLFW 的 ANTENNA_SWITCH / ANTENNA_GRANT 请求（还有一个 coex 服务 0x22）：主机请求并授予天线之后，固件才能用天线。
那份代码只在冷启动校准路径里使用，而且 QMI 号（0x47、0x48）是旧树的；kiwi 上是否同样存在并没有核实。

## D169–D171：对照 Qualcomm 官方 cnss2 与 Linux 的启动流程

**取得的上游源码**（均已下载到 `sources/_upstream/wlan-platform`，分支 `wlan-platform.lnx.2.0.r53-rel`，含 `pineapple`=SM8650 配置）：
Qualcomm 官方 cnss2（`cnss2/main.c`、`qmi.c`、`pci.c`、`power.c`）和 `cnss_utils/wlan_firmware_service_v01.c`（WLFW 的 QMI 字段表）。另外对照了 Linux v7.0.14 ath12k 和 Lenovo SM8650 平板（TB321FU）的 Linux 移植（该机的 WCN7850 在 Linux 上可联网）。

**逐项核对后确认和我们一致的**

- 固件文件选择：amss20.bin、phy_ucode20.elf 作为 M3、regdb 先于 BDF、BDF 为 ELF 类型。
- QMI 顺序：ind_register → host_cap → 内存请求 → tgt_cap → regdb/BDF → M3 → wlan_cfg → wlan_mode。
- host_cap 里的字段（cal_done=0、MLO 字段、0x33 按需内存）。
- 八路电源及电压；RF_CLK1 已投票；睡眠时钟已配置；设备树里的 BT_EN/SW_CTRL 在 cnss2 里只用来排队和读状态。
- cnss2 并不引用 `Data.msc`；它由固件自己通过别的通道去读，我们这边看不到相关流量。

**D169 的改动**（来自官方 cnss2）

- 在校准前发 `QMI_WLFW_CAL_REPORT_REQ`（0x26，`meta_data` 为空、`cal_file_download_size`=0）。固件接受，返回成功。
- `wlan_mode` 带上 `do_coldboot_cal`（TLV 0x13）。固件接受，但 15 秒内没有 COLD_BOOT_CAL_DONE（0x3e）。
- 单独请求校准模式（`wifi cal`）：加上 cal_report 之后固件仍然拒绝（0x5a）。
- 结果：Wi-Fi 的扫描仍是 0 帧。c7 参考固件不认识 `do_coldboot_cal`，没有回应并断言，所以 D170 起对 c7 变体不再发这个字段。

**D170 的改动**（来自 Linux ath12k_pci_power_up）

- 发现：`ath12k_pci_power_up` 在启动 MHI 前一定执行 `sw_reset(power_on=true)`：使能 LTSSM、清中断、`WLAON_QFPROM_PWR_CTRL_REG` 清 VDD4BLOW（熔丝块供电）、清 Q6 调试寄存器、SOC 全局复位、MHI 复位。
  我们的首次运行路径**从来没有执行过这一步**，只有同一次开机里的重跑路径有，而重跑又总是卡在 BHIe。
- D170/D171 在首次运行里，SMMU 之后、BHI 之前执行它（变体 `nosw` 可关闭）。
- 实测（`d171-wifi-windows.log`）：这一步成功，BHI/BHIe/QMI/WMI READY 全部通过，但扫描仍然 0 帧，pdev 统计与之前一致（noise -113，rx/tx/phy_err 全 0）。**所以熔丝供电不是原因。**

**到目前为止排除的**

缺 PDEV 命令（D165）、固件不统计计数器的一部分（D167/D168）、缺主机 RX 环（rx_frame 为 PHY 层计数，不依赖它）、冷启动校准流程（D169）、熔丝供电/首次运行缺少 sw_reset（D170）。

**还没有排除的**

- 天线共享/授权（设备树有 `vdd-wlan-ant-share`，cnss2 的 `cnss_request_antenna_sharing` 只在冷启动校准路径里调用，且依赖 coex 服务 0x22；kiwi 是否需要没有核实）。
- `Data.msc` 的用途；`wlan_mode` 之后固件是否还会通过 QRTR 向主机要文件（D169 起会打印所有非 WLFW 的 QRTR 控制包，目前没有看到）。
- 睡眠时钟：D171 的一次运行里 `src` 读回 00（其余 22 次都是 02），写命令返回成功但没有生效，原因不明（可能与 SPMI 读写争用有关）；该次的扫描结果与其他次一样。
- 板级数据：`bdwlan_m2461.elf` 的内容是否匹配本机（没有办法在 Linux 侧解析 Qualcomm 的 ELF 板级数据）。

## D172：Linux 的 c7 固件也到了 WMI READY——结论转向硬件

**c7 之前为什么断言**：喂给它的 regdb 是 Meizu 的 `regdb_m2461.bin`（HMT.2.0 的格式），板级数据也不是 Linux 的那一份，
外加 ath12k 不会发的字段（host_cap 0x33、cal_report、do_coldboot_cal）。D172 照 ath12k 的做法给它：

- regdb：linux-firmware `board-2.bin` 里 `bus=pci` 的 regdb 条目（24310 B，写成 rawdump 里的 `ath12k/regdb255.bin`）；
- 板级数据：同一个 `board-2.bin` 里 `bus=pci,vendor=17cb,device=1107,subsystem-vendor=17cb,subsystem-device=1107,qmi-chip-id=2,qmi-board-id=255` 条目（88760 B，`bdf255.bin`，ELF 类型）；
- host_cap 不发 0x33，不发 cal_report，不发 do_coldboot_cal。

rawdump 分区这次重新写了一次（`fastboot flash rawdump`，只新增了这两个文件），证据在 `evidence/wifi/d172-c7ref-windows.log`。

**结果**：c7 固件一路通过 QMI DONE、WMI READY，没有断言。**但扫描的现象与原厂固件完全相同**：

| | 原厂 HMT.2.0（D168） | Linux c7（D172） |
|---|---|---|
| CHAN_INFO 噪声底 / rx_clear / cycle | -96 / 等于 cycle / | -96 / 等于 cycle |
| 收帧数、PHY 错误 | 0 / 0 | 0 / 0 |
| pdev 统计噪声底 | -113 | -112 |
| 加 `a12`（按 Linux 选内部睡眠时钟） | | 结果相同 |

两套固件在同一主机实现上表现相同，只能说明问题可能在它们共用的启动/接收路径；
不能据此排除 QMI、WMI、扫描参数或板级初始化遗漏。用户已确认硬件正常。

**已经对照源码、但端到端有效性仍未全部验证的**：

- 八路供电的资源名、电压与设备树一致；`ldok6`=`pmr_nalojr_l6`（天线共享 LDO，1.8 V）确实在开启列表里。
- RF_CLK1：Linux sm8650 的 `RPMH_RF_CLK1` 就是 `clka1`，vote 地址偏移 +4、值 1，与我们一致。
- AOP 的 PDC 表（10 条）已经发送且被接受。
- 睡眠时钟 GPIO3 配置读回正常（外部时钟与内部时钟两种模式都试过）。
- PCIe 链路、MHI、BHI/BHIe、QMI、HTC、WMI、HTT 全部通过，固件自己也都认为正常。

## D173/D174：发射测试与电源读回

**D173（`active` 变体，c7 固件）**：改成 ath12k 风格的主动扫描（带一个通配 SSID，探测请求会发出去）。
固件在第一个信道就断言（`cmnos_thread_patch.c:1174 … line#3021`），**Linux 上能工作的固件只要一发射就崩**，与原厂固件主动扫描时断言（#3074、#660）一致。
证据 `evidence/wifi/d173-c7-active-windows.log`。

**D174（电源读回）**：想通过 SPMI 观察者通道读 10 路 Wi-Fi 电源的状态寄存器，全部 `READ FAILED`。
这些电源由 AOP 经 RPMh 管理，观察者通道对它们没有读权限（状态位报拒绝）。证据 `evidence/wifi/d174-wifi-windows.log`。
**这条路走不通**，不能再靠软件读回电源。

**两个固件 + 发射必崩 + 接收全 0 的综合判断**

| 现象 | 说明 |
|---|---|
| 两个不同固件（原厂 HMT.2.0、Linux c7）行为一致 | 共用主机流程仍可能存在软件遗漏，不能据此排除 QMI/WMI/板级数据 |
| 被动扫描 0 帧、CCA 计数异常恒定 | 接收通路没有工作 |
| 主动扫描（发射）固件断言 | 发射通路也没有工作 |

固件能起来、通过各步握手，但射频模拟部分没有进入正常状态。能影响这一层、而我们没法从软件验证的因素：

1. 射频参考时钟（RF_CLK1）是否真的在 WCN7850 的时钟脚上输出（我们能确认的只是 RPMh 投票被接受）。
2. 各路射频电源的实际电压（RPMh 投票被接受 ≠ 电压到位；读不到）。
3. 天线/射频开关或前端模块（`ant-share`）的供电或控制，是 Meizu 板特有的，Linux 平板上没有。

以上是已做过的源码对照；D175/D177 又发现 pinctrl/时序差异，说明此前
“所有软件都与官方一致”的判断不成立。仍需继续核对主机接收资源和板级初始化。

## 下一步（2026-11-15 重新梳理后的计划，尚未执行）

**当前事实**：手机运行 D178；flash.txt 回退到 D177；源码里 `MeizuWifi.inc` 有 D178 之后的失败路径记录改动，尚未编译。
原厂固件和 Linux 的 c7 固件（喂 Linux 的 regdb/板级数据）都能到 WMI READY、完成被动扫描，但都是 0 帧；主动扫描（发射）两套固件都断言。
用户已确认硬件正常；此前“软件全部与官方一致”的结论已撤回（D175 的 pinctrl、D177 的 100 ms 上电稳定时间都是之后才发现的差异）。

**判断**：我们手写的驱动仍缺两类东西，且无法靠继续零散对照补齐：
1. 主机侧数据通路（WBM 空闲链接描述符、REO、TCL、RXDMA 各环、cookie 转换），Linux 在 WMI_INIT 之前建立；D178 只补了其中的 HTT 接收环，扫描随即没能启动。
2. sheng 板级代码（`WifiProbe.cpp`，1772 行，已在同类 Qualcomm 平台上用同一芯片和 c7-00108 固件联网）里我们没有逐行对照过的板级动作。

**计划**

阶段 0（只读，不编译、不刷机）
- 逐段对照 `WifiProbe.cpp` 与 `MeizuWifi.inc`：电源（RPMh 模式/电压/使能）、时钟、PCIe 初始化、DMA 内存属性（是否可缓存/写合并）、MSI 接收方式、固件加载、线程与轮询。列出所有差异。
- 读 `Ath12kWifi/tools/prepare.sh` 和 `tools/patches`：看它给 ath12k 打了哪些让 WCN7850 在非 Linux 上可用的补丁，与我们已知的发现对照。
- 在服务器上用 `tools/fetch-sources.sh` 取回它锁定的 Linux 7.0.14 源码，做一次主机侧编译检查，确认能在我们的工具链下编过。

阶段 1（方案选择，推荐 B）
- A：继续手写数据通路。要自己补 WBM/REO/TCL/RXDMA 与 cookie 转换，每一步都靠猜固件需要什么，周期长且没有现成的正确答案。
- **B：把 Ath12kWifi 整体接进我们的内核**，用现有的上电、PCIe、SMMU/DMA、固件读取（modem_a 与 rawdump）实现它的 `lx_platform` / `nw_board` 回调，让真正的 ath12k 跑数据通路、扫描、WPA2 和 DHCP。它是目前唯一在相似平台上联网成功的实现。
- B 的风险：Linux 衍生代码的许可证要与我们的发布方式核对；内核体积增加；它假设中断可用，我们目前是轮询，需要沿用 sheng 的做法把 MSI 接到 PCIe0 自带的接收器。

阶段 2（里程碑与验收）
- M1：Ath12kWifi 在服务器上随内核一起编过。
- M2：上机，扫描结果里出现 `test`（有网络即视为突破）。
- M3：加入 WPA2 的 `test` 并拿到 DHCP 地址（密码只在测试时由你临时提供，不写入仓库或文档）。
- M4：接到 iOS 用户态：设备树里补 `/arm-io/wlan` 节点（sheng 文档说明缺它时设置里的 Wi-Fi 页是空的），并提供网络接口。

**同时收尾**：D178 的失败路径记录是否保留，取决于阶段 0 的结论；D83 以后的大量改动仍未提交 git。

## 还没做的

WPA2（四次握手和装密钥）、数据面收发、ifnet/IOEthernetInterface、DHCP，以及 iOS 设置界面接入。
`native/xnu-meizu21/iokit/Kernel/arm/Meizu21NetworkStack.cpp` 只是让 configd 的 InterfaceNamer 不再卡住的兼容注册，
不会创建 MAC、接口，也不代表能联网。Wi-Fi 7、MLO 关联和 WPA3 都不在当前范围内。

返回 [文档索引](README.md)。

## D175：按本机设备树修正 WLAN_EN 引脚和启动初始状态

本机 `running-fdt.dts:6600` 的 cnss_wlan_en_active 要求 GPIO16/gpio、pull-up、
16mA/output-high；sleep 是 pull-down、2mA/output-low。此前 mzwGpioOut 通用函数
把它设为4mA/no-pull，并且首次启动没有明确拉低WLAN_EN后再开启供电。
D175新增专用 mzwWlanEnable：供电前进入sleep并保持5ms，供电和RF时钟就绪后切到
active；每次打印旧/新cfg和io读回。驱动强度编码依照TLMM 2mA档位，16mA=7。
这是本机源码/设备树之间的明确差异，但是否造成0帧仍待实测。内核已编译通过；
没有沿用“硬件损坏”“所有软件差异已排除”的结论。

D175已刷boot_b。引脚读回sleep cfg=0x201、active cfg=0x3c3（符合2mA/pull-down与
16mA/pull-up），SW_CTRL=1。原厂+ceall仍扫描0帧、pdev rx=0，不能说修好了Wi-Fi。
证据 `evidence/wifi/d175-{flash,wifi}-windows.log`；包SHA256
9454a57a519af6af8f3a2ea0939bdf2329d376da872dd45fa4e1f1db4766965b。

D176加入可选USB参数antenna（bit32768）。已核对本次Qualcomm cnss2/main.c、qmi.c、
cnss_utils/wlan_firmware_service_v01.c：先0x47空请求，读取response TLV0x10 u64；
无COEX客户端时0x48发送TLV0x10 grant=0（cnss2默认行为），不凭空编造grant mask。
调用位置在wlan_mode之前，用于检查本机天线共享/校准链路缺失。内核编译中；未实测。

D176 真机结果：`wifi ceall antenna` 的 0x47 请求返回错误 94，未发送后续 grant；
WMI READY、扫描完成，但仍 0 管理帧 / 0 网络 / pdev rx=0。
证据 `evidence/wifi/d176-antenna-windows.log`。这项没有修复接收。

## D177：WCN7850 的上电稳定时间

对照 Linux `drivers/power/sequencing/pwrseq-qcom-wcn.c` 中
`pwrseq_wcn7850_of_data.pwup_delay_ms=100`，在 WLAN_EN 拉高后等待 100 ms，
再初始化 PCIe、释放 PERST#。此前虽然加载固件前已经过去超过 100 ms，但
PCIe 初始化本身启动过早，不能视作同一时序。参考快照位于
`evidence/wifi/reference/linux-pwrseq-qcom-wcn.c`。

D177 编译、打包及 Windows 原生 fastboot 刷 boot_b 已通过；不写 userdata/rawdump。
包 SHA256 `e6e8db18342f9e9e12f8ac907af62c81adb4e802df9b88657e97295504f9b2cc`。
真机原厂固件 + ceall 仍完成扫描但未发现 test，pdev rx_frame/phy_err 仍为 0。
证据 `evidence/wifi/d177-flash-windows.log`、`d177-wifi-windows.log`。

注意：旧文中“两个固件相同，所以不是 QMI/WMI/板级数据问题”“所有软件一致”
均为过强推断，应撤回。两个固件仍共用我们自己的主机实现，无法排除共同的软件遗漏。
同样，固件计数为 0 也不足以证明缺失 RXDMA/HTT SRNG 与扫描失败无关。
当前代码只有 CE、HTT 版本握手，没有完整 RXDMA refill/REO 接收资源；后续必须
核对固件启动和接收资源配置顺序。用户已确认硬件正常，不以硬件损坏解释当前失败。

## D178：补上固件管理的 HTT 接收环（可选 rxrings）

新增 `arm/MeizuWifiRx.inc`，串口命令 `wifi ceall rxrings`。对照 Linux v6.16
ath12k 的 dp_rx/dp_tx/hal/hw/rx_desc 实现 WCN7850 六个 LMAC 接收环：host refill、
两路 MAC buffer、一路 RXDMA error、两路 monitor status；使用 HTT 0x0b SRING_SETUP，
然后 0x0c 配置两个 MAC filter。软件指针位于 DMA 共享内存，不能误写成 BAR 地址。
WCN7850 buffer 描述符 8 字节、error 描述符 32 字节，SW1 return manager=6。

接收描述符布局通过对上游原结构做一次 C sizeof/offsetof 核对：总长400、header272、
MPDU144、MSDU0。没有猜测 offsets。分配256槽环，host/monitor共预置765个2KiB缓冲。
暂不复用缓冲、不送 ifnet；扫描后记录各环 HP/TP 和收到设备写入的缓冲数。
**这是有限接收捕获，不是完整 RXDMA/REO 数据路径，也不等于 Wi-Fi 能联网。**
内核编译通过，准备打包实测。参考代码在 `evidence/wifi/reference/ath12k-v616/`。

D178 已刷入并实测 `wifi ceall rxrings`：六条 HTT 环配置消息均被 CE4 接收，
但随后 WMI 信道列表未能发送，扫描没有开始；不能据此判断固件接受了环配置。
首次尝试被屏幕诊断页自动启动的 variant 0 抢占，重新启动后确认 variant 65760。
证据 `evidence/wifi/d178-rxrings-fresh-windows.log`。失败后原代码提前返回，
没有记录环指针和固件执行环境；现已补充失败路径记录和 RDDM 收集（若固件进入
RDDM），用于区分固件崩溃、WMI credit 未返回和接收环 DMA 问题。修复仍待真机验证。

### 2026-11-15 晚：只读对照结果与 Ath12kWifi 源码取回

- sheng WifiProbe 对照：供电顺序（模式7→电压→使能）、QMI MLO 字段、按需内存 TLV 0x33、DMA 地址按大小取2的幂对齐、sleep clock、power-up 复位我们都已一致；供电轨名称是板级差异（设备树）。没有可直接改的差异。
- Ath12kWifi 依赖已取回到 sources/Ath12kWifi/deps（Linux v7.0.14 commit 458c6079、FreeBSD releng/15.1、wpa_supplicant 2.12），tools/fetch-sources.sh 在 git 2.43 上需把 sparse-checkout 改为 no-cone（已手工处理）。
- tools/build-ath12k.sh 硬编码 macOS Xcode 的 clang 头路径，Linux 上不能直接做主机编译检查，需要改路径。
- 接入方案 B 尚未开始；D183 起 Wi-Fi 代码无行为改动。

### 2026-11-15 晚：方案 B（Ath12kWifi 模块）进内核，D186–D191

- 构建：native/meizu21/build-ath12k-module.sh 把模块 125 个对象编成内核目标，符号加前缀 nwk_ 并 ld -r 成 build/ath12k-kobj/ath12k_all.o；xnu-clang 对占位文件 iokit/Kernel/arm/Ath12kModule.c 直接换成该对象。板级接入 iokit/Kernel/arm/MeizuAth12k.inc，串口命令 "wifi ath12k"（变体位 131072）在步骤 1-8 后接管，固件放在 rawdump 的 ath12k/（含完整 board-2.bin）。
- D189 起模块在手机上完整跑通：芯片上电、MHI、固件(c7-00108)、QMI、board-2.bin 选板、m3、WMI、接口 up(stage 4)。
- 重要：模块的 nw_wifi_scan 只是向控制接口发事件，真正的扫描由用户态 wpa_supplicant 通过控制接口(org.unixnu.wifi.control)发给 cfg80211。D190 之前的“扫描完成 0 个网络”是 12 秒超时，固件根本没扫描，不能当作射频无信号的证据。
- D191：板级代码在内核里扮演守护进程（attach 会话、INFO、SCAN、GET_BSS）。INFO 成功；SCAN 返回 STALE(10)：除 INFO 外所有请求的 header.generation 必须等于 INFO 回复里的 generation（nw_cfg80211_control.c:351）。下一版只需在请求里带上该 generation（源码已改，未编译）。
- 服务器时钟在 2026-11-15 14:25 重启后回拨约 5 小时：BUILD/obj 与 uefi Build 下 313+2316 个文件时间戳在“未来”，需 touch -d 修正否则 make 永远等待/不重编。
- 不要用 pkill -f / kill -9 按名字杀构建（会杀到自己所在的 ssh shell）。

### D192（2026-11-15）：扫描成功，M2 达成

- 改动：控制请求带上 INFO 回复里的 generation（D191 的 SCAN 因此被拒为 STALE）。
- 结果：定向扫描 "test" 的 SCAN 返回 OK，固件收到并执行全信道扫描（2.4G/5G/6G 信道表），收到大量信标和探测响应（管理帧），SCAN_DONE 后 GET_BSS 列出 27~35 个网络，含热点 "test"（2462 MHz，-33 dBm）和 家中路由器、Tenda、Xiaomi、TP-LINK 等。这证明射频接收、天线、供电在完整 Linux 驱动下是正常的；此前手写驱动的 0 帧是驱动问题，不是硬件或板级配置问题。
- 已知小问题：零 SSID 的“通配”SCAN 请求稳定返回 INVALID(1)，因为守护进程应发一条长度为 0 的 SSID 记录而不是零条记录；定向扫描首次耗时约 16 秒（包含 6 GHz 信道），之后约 1.3 秒。
- 下一步：M3 加入 WPA2 网络并拿到 DHCP 地址。WPA2 握手由用户态 wpa_supplicant(2.12) 完成，经内核控制套接字 org.unixnu.wifi.control 与模块通信；需要把 sheng 的 controlStart(ctl_register) 搬进来、为 iOS 编译 wpa_supplicant（tools/build-supplicant.py --target ios）、签名并写 launchd job。网络接口 en0（WifiNet.cpp）和 iOS 设置里的 Wi-Fi 页是 M4。
- 手写驱动 MeizuWifi.inc 的步骤 9-18 不再需要，保留作参考。

### D193–D197（2026-11-15）：让真正的 wpa_supplicant 连上内核控制套接字

- D193：MeizuAth12k.inc 增加内核控制套接字 org.unixnu.wifi.control（移植 sheng WifiProbe.cpp 的 controlStart）、串口命令 "join <ssid> <密码>"（密码只在内存，不回显、不记日志、用完清零）、通配扫描改发一条长度为 0 的 SSID 记录；wpa_supplicant 2.12 为 iOS 16.5 编译成功（native/meizu21/build-supplicant-ios16.py，输出 build/wpa-ios16/bin/wpa_supplicant，仅依赖 libSystem）。串口 "wifi ath12kdbg" 让板级代码自己扮演守护进程（旧行为）。结果：套接字注册成功，但没有 supplicant 连上。
- D194：想用兼容库注入把 supplicant 的输出转进内核日志。结果：整个观察窗口没有任何 wpa_supplicant 启动事件。原因（D195 查明）：/redwood/LaunchDaemons 里自定义的 launchd 任务不会被苹果 launchd 读取（launchd 读的是用户数据盘系统卷上的那套，bootstrap 目录里的 com.apple.* 仅是改写副本，实际靠 kern_exec.c 按进程名注入）。
- D195：改为由 1 号进程(MeizuApfsInit.c)在 exec launchd 之前 fork 一个守护循环启动 supplicant。
- D196：守护循环用管道接住 supplicant 输出，按行经 kern.meizu_ui_log 写进内核日志（丢弃含 psk/passphrase 的行），并记录启动 pid 和退出状态。结果：supplicant 每次以退出码 13 退出，即 execve 返回 EACCES：prepare-desktop-volume.py 把非白名单文件统一 chmod 0644，wpa_supplicant 被改成不可执行。DMA 块在系统运行较久后连续 16 MiB 分配失败，改为 16/8/4/2 MiB 逐级降级（总量至少 48 MiB）。
- D197：wpa_supplicant 和兼容库加入可执行白名单；兼容库对 wpa_supplicant 只做 stdout/stderr 行缓冲；守护循环重新带 DYLD_INSERT_LIBRARIES。结果：supplicant 已能运行并打印日志（v2.12，"Successfully initialized"），但 "Failed to read or parse configuration /redwood/etc/wpa_supplicant.conf"，退出码 255，每 5 秒重试。配置文件内容为 update_config=0 / ap_scan=1，字段合法；wpa_config_read 的第一次读取 show_details=false，真正原因没有打印。
- 下一步（需要新版本）：守护循环自己把配置写到 RAM（/private/var/tmp），并在启动前记录 open()/read() 的 errno 与前几个字节；配置内容尽量精简（只留 ap_scan=1 或空文件）。之后才会看到 driver sheng 连接内核控制套接字。
- 额度：D192–D197 共 6 个版本用完。

### D198（2026-11-15）：真正的 wpa_supplicant 已连上并能扫描

- 改动：守护循环（MeizuApfsInit.c）自己把配置写到 RAM（/private/var/tmp/wpa.conf，内容为注释加 ap_scan=1）并用 -c 指向它。之前读 /redwood/etc/wpa_supplicant.conf 失败的真正原因未打印出来，换成 RAM 文件后即解决。
- 结果：开机后 supplicant 每 5 秒启动一次，因控制套接字尚未注册而退出（"native control open failed"，正常）；运行 "wifi ath12k" 之后它连上（"supplicant connected (session 1)"），依次发 INFO、SET_KEY(删除旧密钥，回复 NOT_FOUND 属正常)、SET_OPERSTATE、SET_PORT、SCAN；Own MAC 66:11:c6:e9:19:c8（由 unique-chip-id 生成）。扫描耗时 15.7 秒（含 6 GHz 信道），SCAN_DONE 后 supplicant 用 GET_BSS 取回 37 个网络。
- 下一步：M3，用串口命令 "join <ssid> <密码>" 加入 WPA2 的 test，看 AUTHENTICATE/ASSOCIATE/SET_KEY/TX_EAPOL 的往返和 link state 到 UP（NW_STA_UP=6）。密码仅由用户在测试时临时提供，不写入任何文件。

### D198 续（2026-11-15）：WPA2 连接成功（M3 的关联与握手部分）

- 在运行 "wifi ath12k" 之后，串口发 "join test <密码>"（热点 test，2.4 GHz，WPA2-PSK，2462 MHz，-28 dBm）。加入请求打断正在进行的扫描，接口重建，随后 wpa_supplicant 用 SME 依次：SELECT_NETWORK → 扫描 → Authenticate → Associate → 4-Way Handshake（消息 1/2/3/4，MIC 用 HMAC-SHA1 校验通过，密码正确）→ GTK → COMPLETED，输出 CTRL-EVENT-CONNECTED，模块状态到 NW_STA_UP(6)。第一次认证 0.2 秒超时后自动重试，第二次成功。
- 密码只经串口命令进入手机内存，不回显、不记日志、用完清零；supplicant 日志中的 SET_NETWORK 参数显示为 [REMOVED]。
- 还没做：主机侧网络接口（XNU ifnet，收发包经 nw_wifi_events.rx / nw_wifi_tx）、DHCP/IP、iOS 设置里的 Wi-Fi 页（需要 /arm-io/wlan 节点和 Apple80211 层）。下一步是 M4。

### D199（2026-11-15）：网络接口 en0 与 DHCP 成功（M4 的数据面）

- 新增 MeizuAth12kNet.inc（移植自 sheng WifiNet.cpp 的非 Apple80211 部分）：XNU 接口 en0（以太网语义，MTU 1500，ifnet_allocate_extended，bpf_attach）；模块 events.rx → ifnet_input，ifnet 输出 → nw_wifi_tx_packet；连接成功后 kev_post_msg 发 KEV_DL_LINK_ON（断开发 LINK_OFF）；IOKit 注册表项 IONetworkStack(含空 user client)/MeizuWLANController/MeizuWLAN（属性 BSD Name=en0、IOInterfaceType=IFT_ETHER、IOPrimaryInterface 等），让网络配置能发现接口；内核 DHCP 探测（链路 UP 后每 4 秒发 DISCOVER，只记录 OFFER/ACK，不占用地址）。
- 1 号进程(MeizuApfsInit.c)写 /private/var/preferences/SystemConfiguration/preferences.plist：一个以 en0 为接口的 DHCP 服务，让 configd 的 IP 配置代理自己跑 DHCP。
- 实测：join 后 COMPLETED → en0 link up；内核探测收到 DHCP OFFER（<局域网地址>，掩码 255.255.255.0，路由和 DNS <局域网地址>，租期 604800 秒；热点是 Windows 移动热点）；约 10 秒后 en0 得到 configd 自己 DHCP 的地址 <局域网地址>，协议栈收发包计数持续增长（in 126 / out 71，无丢弃、无拒绝）。
- 还没做：iOS 设置里的 Wi-Fi 页（需要 /arm-io/wlan 节点和 Apple80211 层）；开机自动连接（现在需要串口 "wifi ath12k" 和 "join <ssid> <密码>"）；断线重连；Safari 等应用的实际联网需要用户测试。

### D200–D203（2026-11-15）：设置里的 Wi-Fi 页、网络接口语义、默认路由与 DNS

- D200：设备树加 /arm-io/wlan 节点（wifid 的 _LimitLoadToDeviceTree 条件），移植 Apple80211 层(MeizuAth12kA80211.inc，来自 sheng WifiNet.cpp)，注册表类 IO80211Interface/IO80211Controller，接口子类型 Wi-Fi，媒体 IFM_IEEE80211。结果：wifid 启动并发 Apple80211 ioctl，设置里出现 Wi-Fi 页，可扫出网络。
- D201：1 号进程写给 wpa_supplicant 的配置加 freq_list（2.4G 全部 + 5G 含 DFS，不含 6G）；Wi-Fi 模块开机 6 秒后自动启动（meizu_wifi_autostart，改在 components/MeizuDisplayDiagnostics.inc，构建脚本会用它覆盖内核树里的同名文件）；新增 netprobe 小程序（用户态报告 en0 地址、路由、直连 IP 的 TCP、DNS 解析，经 kern.meizu_ui_log 进内核日志）。
- D202：接口改回以太网语义（媒体 IFM_ETHER、子类型 0、服务 Ethernet）以拿到默认路由。结果：设置里的 Wi-Fi 页打不开、状态栏无图标、串口里看不到任何 wifid 请求。结论：设置页依赖 Wi-Fi 类型的接口，必须 IFM_IEEE80211 + 子类型 Wi-Fi。
- D203：接口回到 Wi-Fi 语义；netprobe 缺默认路由时补一条；新增 scdump（SCDynamicStore 导出，未见输出，原因待查）。结果（连接 家中路由器，5180 MHz，<局域网地址>）：configd 已装默认路由（全局和 ifscope 各一条），直连 Apple 地址 17.253.144.10:80 返回 HTTP/1.0 200 OK（0.03 秒），说明链路、地址、路由、TCP 都通；只有 DNS 失败：getaddrinfo("captive.apple.com") 立即返回 nodename nor servname provided（DHCP 给的 DNS 是 223.5.5.5）。所以 Safari 说没有网络的原因是 DNS，不是路由。
- D201/D203 的一个偶发问题：开机后第一次 join 有时连上却收不到任何数据帧（日志里 dp_tx: failed to find the peer with peer_id 0），再连一次就正常。
- 速度：wpa_supplicant 每轮扫描 10.9 秒（38 个信道，约 0.29 秒/信道；监管域是 world(00)，5G 全部被动扫描，DFS 更慢）；连接本身只要 0.37 秒（认证到握手 COMPLETED）。慢在等扫描。
- 下一步（需要新版本）：1) 查 DNS：报告 configd/mDNSResponder 等守护进程是否在运行，修好 scdump 的输出，看 State:/Network/Global/DNS；2) 扫描提速：去掉 DFS 信道、设监管域为 CN 使 5G 非 DFS 信道主动扫描；3) 首次 join 收不到包的竞态。

### D323 诊断（2026-11-22）：Wi-Fi 固件读不到的原因

- 现象：ath12k 模块读 raw:ath12k/amss.bin 失败（stat 79 = EFTYPE），Wi-Fi 驱动启动失败（-110）。
- 诊断：rawdump 分区在 GPT 里能找到（65536 块 × 4096 = 256 MiB），但第一个块以 "Raw_Dmp!" 开头（高通崩溃转储头），不是 FAT 引导扇区（应为 EB 3C 90 ... 55 AA）；第一块有 1885 个非零字节。分区开头被崩溃转储覆盖了，FAT 引导扇区没了，所以挂载失败。
- 推断（未证实）：D312–D314 的内核崩溃（72 s 处 Unclassified kernel abort）触发了高通崩溃转储，写进了 rawdump。以后任何内核崩溃都会再次覆盖。
- 修复需要重刷 rawdump（需要用户明确同意）：build/wifi-rawdump.img，32 MiB，SHA256 18d2e3612738a317f57f60063f1b181b8cedab11dd3d0fcdb40affb31b4d807f 一致，含 amss.bin、m3.bin、board-2.bin、regdb255.bin、bdf255.bin。
