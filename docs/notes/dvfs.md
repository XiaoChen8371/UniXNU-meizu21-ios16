# CPU 调频（EPSS）

> 开发笔记：记录开发过程中的实现、试验和结论，可能有过时内容，当前状态以 [功能状态](../status.md) 为准。文中路径指组装后的工作区（`native/meizu21` = 仓库 `board/`，`native/xnu-meizu21` = `kernel/`）；`build/`、`evidence/`、`inputs/` 是本地生成或私有的目录，不在仓库里。

更新：2026-11-15。GPU 调频见 [gpu.md](gpu.md)，温控上限见 [thermal.md](thermal.md)。

## 实现

`native/xnu-meizu21/iokit/Kernel/arm/Meizu21CpuDvfs.inc`（约 240 行）、`Meizu21DvfsPolicy.h`：

- 四个性能域，寄存器窗口在 0x17d91000 + 域号×0x1000（qcom-cpufreq-hw / EPSS）。
  只写频率索引（perf state），电压和 PLL 仍由 EPSS 硬件控制，不直接写。
- 启动时先读出出厂 LUT，与本机设备树和 recovery 下的 cpufreq 清单核对，任何一个域不一致就不写频率（“factory validation refused”）。
- 每次投票后读回校验；不一致时，这个域标记为 bad，之后不再写。
- 策略：按每个核的空闲时间算负载，选出满足负载的最低档。
  - 触摸（`meizu21_dvfs_touch`）或 GPU 提交活跃时，最近忙过的域有一个下限（默认 `m21cf`=60%；D135 把性能域的触摸下限从 75% 降到 50%）；
  - 连续 12 个空闲采样（240 ms）后，下限释放。
- 息屏时记录各核的 off 统计；串口周期打印 `MEIZU21 CPU DVFS` 和 `CPU WINDOW` 行。

## 参考

Linux / MiCode `qcom-cpufreq-hw`（寄存器）、UniXNU-sheng 的 CpuFreqProbe（08cde20e，策略框架）、本机 FDT 的 OPP/域划分；
原厂 perf profile 区分启动/恢复和滚动两类提示，这里沿用同样的区分。
**不是** Android WALT/EAS 的移植。

## 问题与解决

| 问题 | 处理 |
|---|---|
| 早期无条件给性能域 50% 下限，UI 提示结束后后台仍跑高频 | 改为只有交互时才设下限，否则按实测负载 |
| r242：全局触摸和渲染流把所有域顶到出厂上限，触发 CPU 温控 | 下限只给最近忙过的域，并加 240 ms 释放 |
| D135 手机发热 | 触摸下限从 75% 降到 50%，并降低目标负载 |
| D81F 用户否决“提高 CPU 频率治条纹” | 条纹最终由 DSC PPS 解决（见 [display.md](display.md)），CPU 频率不是原因 |

## 限制

没有用周期计数器测真实频率（日志写明 “not cycle measurement”）；能效模型和大核迁移策略都没有做。

返回 [文档索引](README.md)。
