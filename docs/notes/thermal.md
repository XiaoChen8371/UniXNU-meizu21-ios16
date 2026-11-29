# 温度监测与限频

> 开发笔记：记录开发过程中的实现、试验和结论，可能有过时内容，当前状态以 [功能状态](../status.md) 为准。文中路径指组装后的工作区（`native/meizu21` = 仓库 `board/`，`native/xnu-meizu21` = `kernel/`）；`build/`、`evidence/`、`inputs/` 是本地生成或私有的目录，不在仓库里。

更新：2026-11-15。

## 实现和参考

`native/xnu-meizu21/iokit/Kernel/arm/Meizu21Thermal.inc`、`Meizu21ThermalPolicy.h` 映射 TSENS v2 三组 TM 窗口，对 CPU 四域和 GPU 汇总最高有效温度，提供 CPU/GPU 调频上限及回差。读取无效时保留异常计数而不是编造低温；不同采样可能短暂重试。

参考 Qualcomm/Linux TSENS。**源码仍明确写着传感器分配和 GPU 95°C/5°C 回差来自 houji FDT，CPU95°C 是低于参考 CPU trip 的软件上限。**因此只能说有软件监测/限频，不应写成本机原厂完整热模型。与其他模块已清理的日志字符串不同，这里是真实需要复核的参考来源。

## 状态及坑点

历史 governor 诊断有 thermal cap 数字，证明路径存在，不证明温度校准、皮肤温度和电池传感器映射都正确。CPU/GPU boost 过强会增加热量，D135 政策降低触摸底限和目标负载，不靠开放最高频率承诺性能。

不包含 PMIC skin/battery sensing、硬件紧急关机或全机热策略。后续应优先核对本机 sensor assignment，禁止通过禁用温控换取帧数。该项已列入 [总进度](progress.md) 的待修清单。

返回 [文档索引](README.md)。
