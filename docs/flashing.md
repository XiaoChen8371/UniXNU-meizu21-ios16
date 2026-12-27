# 刷机、还原与日志

> **刷机会清空 userdata，也就是安卓的全部数据，无法恢复。** 只在 12 GB、Flyme 12.6.0.0A、b 槽、Bootloader 已解锁的魅族 21 上测试过。

## 刷机前

1. **备份原厂 boot.img。** 从与手机当前系统版本一致的官方固件包里取出 boot.img 保存好。手机里的 boot 不能用 fastboot 读出来（原厂 fastbootd 是 user 版本，禁止 fetch），本系统也进不了 fastbootd。
2. 确认 Bootloader 已解锁，电脑装好 fastboot 和手机 USB 驱动。
3. 用 `fastboot getvar current-slot` 记下当前活动槽。刷机只写当前槽，不切槽。

## 分区布局

只写两个分区，不动分区表、super 和其他固件分区：

| 分区 | 内容 |
| --- | --- |
| `boot_<当前槽>` | 96 MiB：UEFI + DarwinBoot + 内核负载，带 AVB 尾部 |
| `userdata` 开头 | 系统卷：`MZIOSR01` 头（4096 字节，含长度和 SHA-256）+ APFS |
| `userdata` + 8 GiB | 数据卷：64 GiB HFSX，挂到 `/private/var` |

userdata 至少要 90 GB。

## 用交互式刷机向导（推荐）

如果不熟悉 Fastboot 手动命令，可以直接运行**交互式命令行引导向导**，打开后按 6 步界面提示操作：

```bash
# 跨平台 Python 3（Windows / Linux / macOS）
python3 tools/meizu21-wizard.py
python3 tools/meizu21-wizard.py --demo     # 不连手机预览全部 6 步界面

# Windows 原生 PowerShell（无需安装 Python）
.\tools\windows\meizu21-wizard.ps1
.\tools\windows\meizu21-wizard.ps1 -Demo
```

向导完整覆盖：
1. **刷前风险提示**：数据清空警告、原厂 `boot.img` 备份提醒、开发版已知限制确认；
2. **进入 Fastboot 引导**：按键方式（关机后音量下 + 电源）或安卓 USB 调试自动 `adb reboot bootloader`，自动体检机型/解锁/分区；
3. **自定义苹果 / 安卓容量（多少 G）**：基于实测 `userdata` 大小设置 `unixnu`（80–350 GiB，推荐 ≥ 90 GiB，安卓至少保留 64 GiB），实时显示容量分配条，支持 UEFI 原地分盘（`MZSPCFG1` 配置块）或离线 `plan-dualboot-gpt.py`；
4. **镜像强校验与刷写**：96 MiB + `ANDROID!` + `AVBf` + `SHA-256` 校验，分步刷入并检查 `slot-unbootable`；
5. **安卓端双系统切换模块**：自动从 `board/android/meizu21-dualboot-return/` 打包 `meizu21-dualboot-return-magisk-v2.zip`（支持一键 `adb push` 到 `/sdcard/Download/`），引导在安卓的 Magisk / KernelSU / SukiSU / APatch 中刷入，使每次从安卓重启后自动回到 B 槽双系统图形菜单。

## 用无交互命令行工具刷机（适合老手 / 脚本）

本仓库提供两套**纯命令行**刷机与回滚工具（均支持离线校验、`--dry-run` 演练、只读设备探测、仅更新 `boot` 保留数据、完整首刷以及安全回滚）：

- **跨平台 Python 3 CLI**：`tools/flash-meizu21.py`（Windows / Linux / macOS 通用，零第三方依赖）
- **Windows 原生 PowerShell CLI**：`tools/windows/flash-meizu21.ps1`（无需安装 Python，自动查找 `platform-tools\fastboot.exe` 或 `PATH`）

### 常用命令（Python CLI）

```bash
# 1. 离线校验 96 MiB boot 镜像（自动核对同目录 .sha256，--deep 解析 XNUP 载荷列表）
python3 tools/flash-meizu21.py verify ./boot.img --deep

# 2. 只读查看 fastboot 设备信息（序列号、product、解锁状态、当前槽、userdata / unixnu 大小）
python3 tools/flash-meizu21.py info

# 3. 仅更新 boot_b（不触碰 userdata / unixnu，保留全部系统与数据；建议先加 --dry-run）
python3 tools/flash-meizu21.py boot ./boot.img --slot b --set-active --dry-run
python3 tools/flash-meizu21.py boot ./boot.img --slot b --set-active

# 4. 首次完整刷机（会清空目标分区！双系统用户可传 --target-partition unixnu）
python3 tools/flash-meizu21.py full --boot ./boot.img --system ./system.img --data ./data.img --slot b

# 5. 安全回滚：刷回已验证的旧版 iOS boot（如 v16）或原厂 Flyme boot
python3 tools/flash-meizu21.py rollback ./D447-Stage4-DualBootUI-Stage12p-v16-boot.img --slot b
python3 tools/flash-meizu21.py rollback ./stock/boot.img --stock --slot b
```

### 常用命令（Windows PowerShell CLI）

```powershell
# 离线校验
.\tools\windows\flash-meizu21.ps1 -Action verify -Image .\boot.img

# 只读探测设备
.\tools\windows\flash-meizu21.ps1 -Action info

# 仅更新 boot_b（保留数据）
.\tools\windows\flash-meizu21.ps1 -Action boot -Image .\boot.img -Slot b -SetActive -DryRun
.\tools\windows\flash-meizu21.ps1 -Action boot -Image .\boot.img -Slot b -SetActive

# 首次完整刷机
.\tools\windows\flash-meizu21.ps1 -Action full -Image .\boot.img -SystemImage .\system.img -DataImage .\data.img -Slot b

# 安全回滚到原厂 Flyme boot（-Stock 自动拦截含 XNUP 的 iOS 镜像，防止误刷）
.\tools\windows\flash-meizu21.ps1 -Action rollback -Image .\stock\boot.img -Stock -Slot b
```

### 安全保护机制

1. **镜像强校验**：iOS `boot.img` 必须精确为 `96 MiB`（`100,663,296` 字节）、头为 `ANDROID!`、末尾偏移 `0x5ffffc0` 含 `AVBf` AVB footer；若存在同名 `.sha256` 或传入 `--sha256`，不匹配直接中止。
2. **设备强校验**：刷写前必须检查 `product == pineapple`、`unlocked == yes`、单设备连接以及 `partition-size:boot_<slot> == 0x6000000`；写入 `boot_a` 时明确警告（仅 `boot_b` 经过验证）。
3. **防误刷回滚**：`rollback --stock` / `-Stock` 会解压检查是否包含 `XNUP` 载荷，直接拒绝把 iOS 镜像误当原厂 `boot.img` 刷入。

> 上游原有的交互式全量脚本 `tools/windows/Flash.ps1` 与 `tools/windows/还原boot.ps1` 亦保留作兼容参考。

## 手动刷

```bash
fastboot getvar current-slot
fastboot erase userdata
fastboot flash userdata system.img
fastboot flash userdata data.img
fastboot flash boot_b boot.img
fastboot reboot
```

`system.img`、`data.img` 是带偏移的 sparse 镜像（数据卷从 userdata + 8 GiB 开始），所以两次写入 userdata 不会互相覆盖。`boot_b` 换成你的当前槽。

之后只更新内核或插件时，只刷 boot 即可，数据卷保留。

## 还原安卓

把原厂 boot.img 放到 `stock\boot.img`，手机进 fastboot，运行 `tools/windows/还原boot.ps1`（写回当前槽）。或者手动 `fastboot flash boot_<槽> boot.img`。安卓需要清空数据才能开机，原来的数据找不回来。还原脚本没有在手机上实测过。

## 开机过程

- 屏幕显示滚动日志，中间显示一次 “MEIZU 21” 字符画；开不了机时拍下最后一屏。
- 约 45–70 s 接管屏幕进入锁屏。开机时可能有系统提示音。
- 首次开机数据卷播种（日志 “first boot, seeded now”），之后显示 “seed kept from an earlier boot”。

## USB 串口日志

手机开机约 20 s 后出现一个 USB CDC-ACM 串口：Linux 上是 `/dev/ttyACM0`，Windows 上是一个 COM 口。发布版默认不输出日志，发送 `log true` 打开（会从最早的缓存数据开始回放）。

Linux：

```bash
cat /dev/ttyACM0 > boot.log &
printf 'log true\r' > /dev/ttyACM0
```

Windows 可以用任意串口工具打开对应 COM 口；端口刚出现时打开的句柄有时一直没有输出，重新打开即可。

`scripts/decode-meizu-log.py` 可以解码诊断页导出的日志数据。

### 串口命令

| 命令 | 作用 |
| --- | --- |
| `log true` / `log off` | 打开（并回放）/ 关闭内核日志 |
| `join "ssid" password` | 加入 Wi-Fi；整行不回显、不记录，缓冲区用后清零 |
| `rejoin` / `wifileave` | 用本次开机内存里的凭据重连 / 断开 |
| `wifi` | Wi-Fi 状态 |
| `pages` / `mem` | 诊断页内容 / 内存图 |
| `power` | 10 分钟功耗记录环（电量、熄屏时间、忙核数、定时器、温度、崩溃、最忙进程） |
| `screen off` / `screen on`、`panelsleep N`、`ifpc on\|off` | 熄屏亮屏、面板睡眠延迟、GPU IFPC |
| `swipe up\|down\|left\|right\|home`、`tap x y`、`open settings\|safari` | 模拟操作 |
| `bench secs label` | 短时帧率测试（会发热，每次开机至多一次） |
| `tune what N`、`zc ...` | GPU、显示、音频调试开关 |
| `ring [cmd]` | Aicy 灵动光环状态与模式控制（`off/auto/solid/breath/rainbow/music/charge` 等） |
| `mback [cmd]` | 硬件 mBack 压感按键状态与参数控制 |
| `wifiauto [status\|scan\|leave]` | Wi-Fi 自动重连桥接状态与扫描（串口侧禁止导出凭据） |
| `reboot` / `fastboot` | 重启 / 重启到 fastboot（之前会 sync 并刷 UFS） |

注意：不要发会让手机出声的调试命令。

## 读崩溃报告

用户进程崩溃时内核打印 `CRASH <进程> ...` 行：信号、pc、所在映像与偏移，以及共享缓存的 slide。用 `ipsw dyld a2s <dyld_shared_cache> <地址>` 可以把地址符号化（`ipsw dyld disass` 在大缓存上会耗尽内存，反汇编建议自己解析缓存映射后用 llvm-mc）。
