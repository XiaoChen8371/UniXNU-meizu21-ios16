# CPU、多核、内存与调频

> 开发笔记：记录开发过程中的实现、试验和结论，可能有过时内容，当前状态以 [功能状态](../status.md) 为准。文中路径指组装后的工作区（`native/meizu21` = 仓库 `board/`，`native/xnu-meizu21` = `kernel/`）；`build/`、`evidence/`、`inputs/` 是本地生成或私有的目录，不在仓库里。

更新：2026-11-14。

## 实现

通过 PSCI CPU_ON 启动次级核，配置每核 GIC、定时器和事件流，并接入 XNU 调度。`AppleARMSMP.cpp`、`SweetCPU.cpp`、`Meizu21SmpGic.h` 位于 `native/xnu-meizu21/iokit/Kernel/arm`。早期八核启动后冻结与次级核初始化/事件交接有关；8/8 online 和可用桌面构成后续真机证据，单独打印 CPU0 发布的快照不构成次核执行证明。

EPSS 调频由 `Meizu21CpuDvfs.inc`、`Meizu21DvfsPolicy.h` 控制。读取本机频率表、四个硬件域，以每核空闲计数估计负载，叠加触摸/帧活动与温控上限后请求硬件档位；不直接乱写 PLL/电压。当前源码 caps 为 2265600/2956800/3302400/3148800 kHz，来自设备树和 recovery inventory，不等于每核同时长期跑到该值。

RAM 从 UEFI 内存图取本机可用区域，避让固件、ZAP/GPU/设备保留内存。入口包括 components/MeizuRam*、`patches/meizu-owned-ram.patch` 及编译树 `MeizuMemoryProbe.inc`。不能把标称 12 GB 全部直接划给 XNU。

## 参考、问题及状态

多核参考 UniXNU 通用 ARM 启动；EPSS 寄存器参考 MiCode qcom-cpufreq-hw，策略参考 UniXNU-sheng CpuFreqProbe（源码注释标记 08cde20e）。后者是参考而非直接照搬全部机型地址。

历史用户拒绝用固定高 CPU floor 掩盖图形瓶颈。后续 D135 降低触摸/唤醒 boost 和 GPU 目标，偏向减少发热；这些策略仍需比较性能与功耗。真机已见八核；完整 12 GB 可分配容量、内存压力、各域长期稳定尚无本次新增验收。温控参考来源不完全等同本机，见 thermal.md。

返回 [文档索引](README.md)。

## D230 (2026-11-18) 内存：10.9 GiB
静态 UEFI 内存图只列出 XNU 窗口，DarwinBoot 最多拿到约 6.2 GiB。`build-menu-firmware.py` 现在把设备树 `/memory` 里所有未被占用/保留的 DRAM（>=8 MiB）作为 Conventional 公布，DarwinBoot 全部收为 bank：共 15 个 bank，11152 MiB（其中 BS 内存已回收）。串口命令 `mem` 打印 UEFI 内存图与 bank。开机 free pages 704222（16 KB）≈10.75 GB，无 panic；同机空闲滑动 12 s 实测 87.1 fps、0 失败。
