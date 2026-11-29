# iOS（UniXNU）与 Android 双系统共存：调研与方案

> 开发笔记：记录开发过程中的实现、试验和结论，可能有过时内容，当前状态以 [功能状态](../status.md) 为准。文中路径指组装后的工作区（`native/meizu21` = 仓库 `board/`，`native/xnu-meizu21` = `kernel/`）；`build/`、`evidence/`、`inputs/` 是本地生成或私有的目录，不在仓库里。

更新：2026-11-22。仅调研，没有对手机做任何写入。

## 1. 现状（决定了能不能共存的事实）

| 项 | 现状 | 依据 |
| --- | --- | --- |
| 启动入口 | 项目自带 UEFI 固件（`sources/uefi-meizu21-native`，Mu-Silicium 的 `meizu21Pkg`）加 BootShim，打包进 **boot_b**，由魅族 ABL 当作内核加载 | docs/boot.md，D23/D24 的 96 MiB 封装与 AVB 尾部 |
| 槽位 | 手机当前活动槽 **b**，iOS 在 B 槽；A 槽的 boot_a、vendor_boot_a、init_boot_a 等应仍是原厂 | docs/project.md；`backups/pre-ios-20261108/`（只备份了启动相关分区） |
| iOS 存储 | **占用 userdata 物理分区**，校验后只写它的前 8 GiB（`root_bytes`），分区共 238 804 348 928 字节；GPT 运行时按名字发现，不写 GPT | native/meizu21/storage-board.json，docs/storage.md |
| Android userdata | f2fs，`latemount,wait,check,formattable`，文件加密加 metadata encryption，**无 `resize` 标志** | 本机 vendor 的 fstab.qcom |
| 结果 | Android 的 f2fs 头部已被 iOS 镜像盖掉。**现在直接切 A 槽启动，Android 会因为 `formattable` 把整个 userdata 重新格式化，iOS 数据会一起消失** | 推断，未实机验证 |

结论：共存的第一道坎不是启动选择，而是**两个系统怎么分 userdata**。

## 2. 上游项目怎么做（可借鉴）

1. **UniXNU 启动管理器**（`sources/UniXNU/docs/zh/guide/boot.md`、`reference/boot-configuration.md`）：UEFI 里有菜单，读 `\EFI\UniXNU\unixnu.toml`；菜单项类型 `xnu`、`efi`、`linux`、`action`（`reset`、`shutdown`、`exit`、`tools`）；支持 `[[block_slice]]`。
2. **`[[block_slice]]`**：把某个 GPT 分区里 `offset` 到 `offset+length` 的一段发布成独立块设备，`writable` 可控。这正好解决"不改 GPT，只划走 userdata 的一段给 iOS"。
3. **UniXNU-e5**（`sources/UniXNU/docs/devices/e5.md`）：用 misc 里的槽位记录做 **B 槽载荷优先级 15、A 槽 Android 优先级 14**，iOS 启动失败靠 300 秒看门狗自动回到 Android A；每次刷写后读回校验，并"返回 Android A"。这是现成的"失败就回 Android"的安全网。
4. **OnePlus 13T**：用 `fastboot boot` 临时启动，不写分区。我们的 ABL 不支持 `fastboot boot`（docs/boot.md），所以不能照搬。
5. **Mu-Silicium** 系列固件本来就是"刷进 boot 分区，换回原厂 boot 即回到 Android"的模型。

## 3. 存储方案

### S2（推荐）：不改 GPT，userdata 分头尾

- 头部给 Android：用一份**小于分区**的 f2fs userdata 镜像刷进去（比如 150 GB），Android 只认文件系统大小；fstab 没有 `resize`，不会把它撑满。
- 尾部给 iOS：用 `[[block_slice]]` 从 `offset = 分区大小 − iOS 大小` 开始划一段，iOS 原生 UFS 驱动改成从这段读写。
- 风险：Android 里"恢复出厂"或 `fastboot erase/format userdata` 会按**整个分区**重做文件系统，把尾部 iOS 区一起抹掉。需要备份，或把尾部放在 f2fs 之外还不够，只能靠操作纪律或之后在 Android 侧加保护。
- 需要写：userdata（整个分区）。要用户明确同意。

### S1：改 GPT，拆成两个分区

- 把 userdata 缩小，在后面新建 `ios_data`（或类似名字）。更干净，恢复出厂不会误伤。
- 需要写 GPT（UFS LUN0 的主备 GPT）。项目约定"不要动 GPT"，必须用户单独授权，并先完整备份 GPT。
- 与 S2 相比多一个写入风险：GPT 写错可能无法启动，要有 EDL 或 QFIL 之类的救砖手段。

### S3：iOS 不放 userdata

- 唯一够大的候选是 `super`，它是 Android 动态分区，不能占。其他 `_b` 分区都很小。**不可行。**

## 4. 启动选择方案

### B1（推荐）：iOS 菜单常驻，Android 由菜单拉起

- ABL 始终启动 B 槽（我们的 UEFI），UEFI 里显示菜单：iOS、Android、Reboot、Shutdown。
- "Android"项：把 misc 的槽位记录改成 A 优先并只试一次，然后 `reset`；ABL 去启动 A 槽原厂 Android。这是上游 E5 已经验证过的路线。
- 问题：Android 启动成功后会把 A 标成 successful 并保持活动，下一次重启就一直走 A，回不到菜单。需要：
  - 在 Android 侧让一次性标记生效（只在这次试启动里使用 A），启动后我们再把 B 的优先级抬回去；做法是**在 B 槽载荷里每次启动都重新抬高 B 的优先级**，并让 A 的 tries 只给 1 次；或
  - 用 Android 的 `reboot` 之类入口，让 ABL 进 fastboot，再用电脑 `fastboot set_active b`。
- 需要写：misc 分区（槽位记录，带 CRC）。

### B2：Android 为默认，iOS 走 recovery

- 把 iOS 载荷放进 recovery 分区，`adb reboot recovery` 或开机按音量上加电源进入 iOS。
- recovery_a、recovery_b 各 100 MB，与 boot 一样大，容量够。
- 需要写：recovery 分区。优点是**不改槽位，Android 一直是默认**；缺点是占用了 Android 的 recovery，且各厂 ABL 对 recovery 镜像的校验方式要验证。

### B3：UEFI 里直接引导 Android 内核

- UniXNU 菜单的 `linux` 项能启动带 EFI stub 的 Linux 内核；Android 的 boot、vendor_boot、init_boot 需要合并成内核、ramdisk、设备树、命令行再交给内核。
- 优点：不依赖 ABL 和槽位，Android 重启也回到我们的菜单。
- 风险最大：Android 内核需要 ABL 留下的 TrustZone、SMMU、显示、存储状态；我们的 UEFI 已经重新初始化过这些，可能跟 Android 内核预期不一致。需要大量实机试错。**不建议第一步做。**

## 5. 推荐路线

1. **先别启动 A 槽**（会格式化 userdata），除非先完成存储拆分。
2. 备份：完整读回 userdata 当前 8 GiB 头部（iOS 数据）、misc、GPT（只读）。
3. 存储：采用 S2（头 Android、尾 iOS），在内核存储驱动里支持"iOS 区从分区尾部开始"的偏移。
4. 启动：先做 B1，用 misc 槽位记录；失败自动回 A（上游 E5 的看门狗模式）。
5. 验证顺序：只改 iOS 偏移并启动 iOS，确认数据在尾部能读写；再刷 Android 小 userdata，确认 Android 自检通过；最后接通菜单切换。

## 6. 需要用户决定和授权

- 存储用 S2（不改 GPT）还是 S1（改 GPT）。
- Android 现有数据已经被覆盖，**是否接受 Android 重新初始化**。
- 允许写 userdata（整分区）、misc（槽位记录）；是否允许动 A 槽的分区（本方案默认不改 A 槽的 boot、vendor_boot、init_boot）。
- 切换入口偏好：菜单拉起（B1）还是 recovery 入口（B2）。

## 7. 尚未核实的点

- 魅族 ABL 是否按 AOSP 的 `bootloader_control`（misc 偏移 2048，带 CRC32）读槽位；
- userdata 的 metadata encryption 是否会让整个分区被 dm-default-key 映射并检查尾部；
- Android 恢复出厂对分区尾部的实际行为；
- A 槽 Android 当前是否还能正常启动（vbmeta、dtbo 是否被改过；备份里有原厂 vbmeta_a、dtbo_a）。

## 8. 更新（同日）：S2 不可行，改用 S1

调研后发现 S2（userdata 分头尾，不改 GPT）会失败：

- Android 的 userdata 用 **metadata encryption**，文件系统必须由 Android 自己在首次启动时通过加密映射层格式化，不可能离线预先做一个"比分区小"的 f2fs。
- 一旦 Android 发现 userdata 无法挂载，`formattable` 会按**整个分区**格式化，包含我们留在尾部的 iOS 区。
- 不改 Android 侧的 fstab（`length=` 预留）就没有办法让它避开尾部，而改 fstab 要动 super 里的 vendor，不应该碰。

所以必须让 **Android 的 userdata 在 GPT 层面变小**，iOS 另有自己的分区：

- 缩小 `userdata` 的最后 LBA，在其后新建 `ios` 分区（建议 16 GiB，iOS 根只有约 2.5 GiB，多留给持久 Data）。
- 写入方式用高通 fastboot 的标准 `flash partition`（写 gpt_both0.bin）；先把原 GPT 的主备两份完整备份。
- 读当前 GPT：fastboot 不支持 `fetch`，用我们 iOS 内核已有的 UFS 读取路径，新增一个只读的串口命令把主 GPT 和备 GPT 的原始字节输出，主机端重组并校验 CRC。

回滚：同一条 `flash partition` 命令写回备份。若 ABL 解析不了 GPT 才需要 EDL，这是该方案的最大风险。

## 9. 上游实际做法（`sources/UniXNU/docs/zh/porting/dual-system-partition.md`、`scripts/dual_sys/`）

**分区（实验性工具，保留 Android 数据）**
1. 进 TWRP recovery（要 adb root、能解密 /data、内核有 `F2FS_IOC_RESIZE_FS`）。
2. `partition.py inspect`，再 `plan --size-gib N`：检查主备 GPT 一致、userdata 是最后一个已占用分区、有空闲 GPT 项；生成 `plan.json`、`gpt-*.before/after`、`twrp.sh`、`f2fs-shrink`、`SHA256SUMS`。
3. `apply`：在线缩小 F2FS（按整个 section 对齐）→ 卸载 /data → **先写备份 GPT，读回比对，再写主 GPT**，读回比对（`dd` 到整盘设备）。
4. 重启 recovery 刷新分区映射，`verify`。新分区名 `unixnu`，类型 Linux data，从 userdata 尾部切出，1 MiB 对齐，userdata 的起点、GUID、属性不变。
5. 中断不自动重试、不自动回滚，按阶段标记人工判断；恢复 GPT 不能恢复被缩容迁移的数据。

**iOS 安装**：`./unixnu build userdata` 生成 `userdata-root.img`（1 MiB manifest 头加 OS、SystemOS 镜像窗口）；双系统布局下刷写目标要改成 `unixnu`，默认构建命令仍指向 `userdata`。内核靠 `board.toml` 的 `first_lba/last_lba` 和 ADT 的 `root_match_volume_uuid` 找根卷。Data 来自载荷里的 Data ramdisk 种子。

**启动与回退**：B 槽放载荷，misc 槽位记录 B 优先级 15、A（Android）14；看门狗 300 秒，iOS 启动失败自动回 Android A；每次刷写读回校验。启动菜单读 `\EFI\UniXNU\unixnu.toml`。

**与我们的差异**：我们的 Android userdata 已被覆盖，不需要缩 F2FS；只需把同样的 GPT 切分（`gpt.py` 的 `split()`）算出来，用同样的"先备份表、后主表、逐段读回"顺序写入。没有 TWRP，写入由我们自己的内核 UFS 路径完成。

## 10. 上游怎么放系统、硬件固件、Data（`porting/ufs.md`、`guide/userdata.md`、`devices/sheng.md`、`porting/network.md`、`porting/gpu.md`）

| 类别 | 上游放在哪 | 怎么读写 |
| --- | --- | --- |
| 系统（OS、SystemOS） | userdata 分区里的"窗口"：1 MiB manifest 头加各磁盘镜像，窗口按 1 MiB 对齐 | 内核按 `board.toml` 的 `first_lba/last_lba` 发布根设备，按 `root_match_volume_uuid` 匹配根卷；只读，带签名策略头 |
| 系统 Data | 载荷（boot.img 的 ramdisk FAT）里的 Data ramdisk 种子；持久化时是 userdata 里窗口之后的 Data 区 | 种子大小 3 到 1024 GiB 可调（`seed-data-grow.py`），改大小会换持久身份并新建 Data；日志保留区默认 1024 MiB；驱动只在分配范围内写 |
| 硬件固件（手机上本来就有的：modem、DSP 等） | 不拷贝，留在安卓原来的分区 | 运行时用 `native_ufs_part_*` 只读读出 |
| 硬件固件（手机上没有、要另配的，如 GPU 的 a740 固件） | 构建时按 `proprietary-files.txt` 提取，进内核或载荷里的 kit | 随 boot.img 一起刷 |
| UEFI 固件卷 | boot.img 的内核部分（BootShim 加固件卷） | 随 boot.img 刷 |

结论：上游**没有**把硬件固件放进系统分区，也没有借用 rawdump 之类的分区；额外固件都进载荷。

我们据此调整：Wi-Fi 参考固件进 boot_b 载荷，不再占用分区；`unixnu` 只放系统窗口、持久 Data 和日志区。
