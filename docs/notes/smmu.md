# SMMU（应用处理器 SMMU，ARM SMMUv2）

> 开发笔记：记录开发过程中的实现、试验和结论，可能有过时内容，当前状态以 [功能状态](../status.md) 为准。文中路径指组装后的工作区（`native/meizu21` = 仓库 `board/`，`native/xnu-meizu21` = `kernel/`）；`build/`、`evidence/`、`inputs/` 是本地生成或私有的目录，不在仓库里。

更新：2026-11-15。

## 作用

SM8650 上 UFS、USB、PCIe（Wi-Fi）的 DMA 都要经过 0x15000000 的 apps SMMU。
引导固件留下的路由各不相同：有的流直接 bypass，有的落在固件自己的上下文里。
我们没有完整的 SMMU 驱动。做法是：每个用到 DMA 的驱动，在开始 DMA 之前，
先为自己的 stream ID 规划并接管一个**空闲的上下文 bank**，配置成 stage-1、4 KB 粒度、32 位输入的翻译。
接管时不改动固件已经在用的其他流。

## 代码

| 文件 | 内容 |
|---|---|
| `native/xnu-meizu21/iokit/Kernel/meizu21-ufs-root/SmmuTakeover.h` | 只读规划：读 IDR0/1/2，找到匹配这个 SID 的 SMR/S2CR 槽，从高往低选空闲 bank，检查地址宽度（ARM IHI 0062D 1.6、3.7）；规划阶段不写寄存器 |
| `native/xnu-meizu21/iokit/Kernel/meizu21-ufs-root/GiuliaSmmuTakeover.h` | 如果某个 SID 已有固件上下文：保留它，另选空闲 bank 重定向（retarget），并记下旧的 SMR/S2CR |
| `native/xnu-meizu21/iokit/Kernel/meizu21-ufs-root/Meizu21UfsRead.cpp` `smmuBypassStream` | UFS：先确认队列已静止（否则 panic），再接管 |
| `native/xnu-meizu21/iokit/Kernel/meizu21-ufs-root/Meizu21Usb.inc`（D141） | USB stream 0x40：16 KB DMA 缓冲逐页映射到 I/O 地址 0x10000000，其他访问一律报 fault |
| `native/xnu-meizu21/iokit/Kernel/arm/MeizuWifi.inc` `mzwStepSmmu` 等 | PCIe SID 0x1400/0x1401：私有三级页表，IOVA 0x10000000–0x80000000，`mzwIovaMap` 按大小取 2 的幂对齐（D155），fault 计数 |

## 参考

ARM SMMUv2 规范（IHI 0062D）；Linux `arm-smmu`、`arm-smmu-qcom` 的 SMR/S2CR 与上下文 bank 写法；
本机设备树里各外设的 `iommus` SID。

## 问题与解决

- **Wi-Fi（D126 之前）和 USB（D140）走 bypass 时，一开始 DMA 手机就断电。** 改为翻译上下文：
  只把自己的缓冲映射进去，越界访问变成可观察的 fault，不会再直接断电。Wi-Fi 在 D126 修好，USB 在 D141 修好。
- **UFS 的 SID 已被固件上下文占用。** 用 GiuliaSmmuTakeover 另开一个 bank 重定向，原上下文保持不动。
- **有多个模糊匹配的 SMR。** 规划直接拒绝（“ambiguous UFS stream”），不去猜。
- 规划和写入分开：先在只读的 lambda 上算出完整方案，有任何错误就不写寄存器。

## 限制

没有通用的 IOMMU 框架（IOMapper），每个驱动各自管理。GPU 用的是 Adreno 自己的 SMMU，见 [gpu.md](gpu.md)。

返回 [文档索引](README.md)。
