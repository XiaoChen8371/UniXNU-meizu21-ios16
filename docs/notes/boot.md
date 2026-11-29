# 引导与 UEFI 交接

> 开发笔记：记录开发过程中的实现、试验和结论，可能有过时内容，当前状态以 [功能状态](../status.md) 为准。文中路径指组装后的工作区（`native/meizu21` = 仓库 `board/`，`native/xnu-meizu21` = `kernel/`）；`build/`、`evidence/`、`inputs/` 是本地生成或私有的目录，不在仓库里。

更新：2026-11-14。

## 实现和入口

原厂 ABL/UEFI 装载 boot_b 中项目负载，再由 DarwinBoot 准备设备树、内存和内核入口，进入 Darwin22/XNU。板级输入来自本机原厂固件与 FDT；并非拿其他手机的 boot 原封不动刷入。

入口：`native/meizu21/apply-darwinboot.py`、`build-darwinboot.py`、`build-native-boot.sh`、`boot_avb.py`，以及 `native/darwinboot-meizu21`。GPU/触摸电源交接组件在 `native/meizu21/components/MeizuGpuPower*`、`MeizuTouchHandoff.h`。

参考本地 `sources/unixnu-meizu21`、`sources/UniXNU`、`sources/Mu_Basecore` 及手机提取的 DXE；项目来源地址为 https://github.com/XiaoChen8371/unixnu-meizu21 和 https://github.com/UniXNU/UniXNU 。这里记录既有参考，不代表本轮重新拉取上游。

## 已解决的问题

早期 DXE 缺协议、SCM/Clock/ICB/UFS ASSERT，通过本机驱动依赖与协议桥接、固件电源/时钟保留逐步解决，先进入内核，再进入用户态。

D23/D24 曾立即返回 fastboot。修复重点是 boot 分区布局：必须保留 96 MiB 封装和对应 AVB 尾部/元数据，而非不断 set_active。短镜像可能留下旧分区尾部，使 bootloader 再标记 B 槽不可启动。`boot_avb.py` 负责布局恢复；候选 ZIP 压缩后仍约二十多 MB。

## 状态与限制

原生桌面已真机启动，D155 有完整刷入和串口出现记录。fastboot boot 不可用。QEMU 只验证通用启动及用户空间，不能证明手机 DXE/硬件交接正确。终端 PSCI 与插线再开机见 power.md。

返回 [文档索引](README.md)。
