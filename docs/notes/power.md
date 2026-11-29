# 电源、AOP/ADSP 共享传输与关机

> 开发笔记：记录开发过程中的实现、试验和结论，可能有过时内容，当前状态以 [功能状态](../status.md) 为准。文中路径指组装后的工作区（`native/meizu21` = 仓库 `board/`，`native/xnu-meizu21` = `kernel/`）；`build/`、`evidence/`、`inputs/` 是本地生成或私有的目录，不在仓库里。

更新：2026-11-14。

## 共享基础设施

GPU、Wi-Fi、ADSP 等依赖高通 cmd-db 的资源地址、RSC/RPMh 投票、AOP/QMP 消息。板级代码在 meizu21-ufs-root 及其 battery 子目录：QcomRpmh、QcomQmp、Meizu21CmdDb、QcomSmem、QcomSmp2p、QcomGlink、QcomQrtr、QcomMdt、Meizu21Adsp/AdspTransport。

参考本机 FDT/固件、Linux Qualcomm SMEM/GLINK/remoteproc/MDT、MiCode pineapple 与 UniXNU-sheng 08cde20e。SMEM 共享队列、SMP2P 状态通知、GLINK 通道、QRTR 服务发现用于访问远端服务；ADSP firmware 解析 MDT、认证和资源准备后承载电池通信。它们是共享驱动，不等于扬声器、基带、Wi-Fi 都自动工作。

电源“投票”不是主机任意设置实际电压；也不能未经验证声称 AOP 一定会替所有错误参数兜底。板级电压/时序始终核对本机设备树。

## 系统关机

入口 `native/meizu21/apply-shutdown.py` 修改 XNU 平台终止流程：接收系统关机通知，区分 SYSTEM_OFF 与 SYSTEM_RESET，经 PSCI SMC 交给平台；若调用返回，记录并停住，不能擅自用重启掩盖失败。PM quiesce 曾卡住触发 `Halt/Restart timed out @IOPlatformExpert.cpp:884`，后续对本机原生路径加入有界等待再进入终止操作。

用户已确认拔线后保持关机。插 USB 再次引导属于仍需调查的充电/PMIC 唤醒行为，不能继续把两者都称内核 panic。源码和构建中的关机 SMC/ISB 检查只验证指令，不证明插线策略完整。

## 当前限制

亮屏熄屏不等于整机 suspend、ADSP/无线休眠和所有唤醒源都适配。电源共享接口已被其他驱动使用，但全机功耗/深度睡眠尚无完整验收。

返回 [文档索引](README.md)。
