# 电源键和音量键

> 开发笔记：记录开发过程中的实现、试验和结论，可能有过时内容，当前状态以 [功能状态](../status.md) 为准。文中路径指组装后的工作区（`native/meizu21` = 仓库 `board/`，`native/xnu-meizu21` = `kernel/`）；`build/`、`evidence/`、`inputs/` 是本地生成或私有的目录，不在仓库里。

更新：2026-11-15。

## 实现与参考

`native/meizu21/components/MeizuKeys.inc` 是集成输入，对应编译树 `native/xnu-meizu21/iokit/Kernel/arm/hid/MeizuKeys.inc`。按本机 PMIC/SPMI observer 与 TLMM 状态识别物理键，工作线程去抖后只在变化时发送 sweet_hid_key，形成 IOHID consumer/power 事件；寄存器依据本机原厂数据与 Linux-key 参考。

VOL+、VOL- 同按切换诊断；单键翻页/测试，D136 起诊断中 POWER 可用作测试步进。诊断页消费按键时不等于系统锁屏动作失效。SPMI read/owner/write 辅助接口后续也供 USB repeater 和 Wi-Fi sleep clock 使用，写路径检查 AP 所属 EE，不能把观察通道当通用可写通道。

## 问题和状态

早期电源键两次才锁屏、音量键无效，必须区分物理 DOWN/UP、HID 分发与显示真正关屏。后续用户确认 OLED 息屏亮屏正常，诊断组合键也可用，说明原生链路工作。音量 HUD/路由兼容不表示扬声器硬件已驱动，见 audio.md。自动锁屏曾讨论注视感知，但没有证据证明这个猜测就是根因。

## D171：进系统后按键没有反应（修复后用户已确认）

**现象**：用户发现进系统后电源键和音量键都不响应。

**原因（日志证实）**：`MeizuKeys` 的工作线程每 10 ms 通过 PMIC 仲裁器的“观察者通道”读 PON 和 GPIO6 两个外设。
`meizu21_spmi_read()`（供电池、Wi-Fi 睡眠时钟、USB 诊断等使用）读的是**同一个**通道里同一批 APID 的命令/状态/数据寄存器，而且没有任何互斥。
两边同时读时，一次读失败；而线程里 `if(!sample(&current)){…;break;}` 在**第一次失败**就退出并终止线程，之后到下次开机前按键永远没有反应。
证据：`MEIZU KEYS: observer read failed; releasing held keys` 出现在 D155、D161、D162、D165、D169 的 Wi-Fi 运行里，都紧跟在睡眠时钟读写之后；其中 D169 那次还伴随睡眠时钟写失败（-25）。

**修复**：

- 所有通过观察者通道的读取（`byte()`）加一把自旋锁，按键线程和 `meizu21_spmi_read` 互斥。
- 工作线程不再因一次失败退出：先重试 8 次，仍失败则释放已按下的键、打印一次日志、每 50 ms 继续轮询，恢复后重新同步状态（日志 `observer read recovered`）。

改的是 `native/meizu21/components/MeizuKeys.inc`，并同步到编译树的同名文件。D171 里 Wi-Fi 运行期间没有再出现读失败日志。最新恢复的 Claude 对话中，用户已明确回复“按键正常，继续修wifi”，实际按键状态不再是待确认。

返回 [文档索引](README.md)。
