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

## 用脚本刷（Windows）

`tools/windows/Flash.ps1` 是发布包里用的脚本，它期望同目录下有 `boot.img`、`system.img`、`data.img` 和 `platform-tools\fastboot.exe`，并校验三个镜像的 SHA-256（脚本开头的 `$Files` 表；自己构建的镜像要先改这里）。

```powershell
powershell -ExecutionPolicy Bypass -File .\Flash.ps1
```

流程：找到唯一的 fastboot 设备（安卓开着 USB 调试时会先自动重启到 fastboot）→ 读当前槽和 userdata 大小 → 提示确认已备份原厂 boot、输入大写 `YES` → `erase userdata` → 写 `system.img`、`data.img` → 写 `boot_<当前槽>` → 重启。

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
| `reboot` / `fastboot` | 重启 / 重启到 fastboot（之前会 sync 并刷 UFS） |

注意：不要发会让手机出声的调试命令。

## 读崩溃报告

用户进程崩溃时内核打印 `CRASH <进程> ...` 行：信号、pc、所在映像与偏移，以及共享缓存的 slide。用 `ipsw dyld a2s <dyld_shared_cache> <地址>` 可以把地址符号化（`ipsw dyld disass` 在大缓存上会耗尽内存，反汇编建议自己解析缓存映射后用 llvm-mc）。
