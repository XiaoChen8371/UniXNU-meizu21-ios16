# A750 GPU 与 Metal 图形栈

> 开发笔记：记录开发过程中的实现、试验和结论，可能有过时内容，当前状态以 [功能状态](../status.md) 为准。文中路径指组装后的工作区（`native/meizu21` = 仓库 `board/`，`native/xnu-meizu21` = `kernel/`）；`build/`、`evidence/`、`inputs/` 是本地生成或私有的目录，不在仓库里。

更新：2026-11-14。

## 当前结构

链路：Apple Metal Objective-C 接口 → NativeAdrenoMetalPlugin/NativeBridgeMetalFrontend → Rust metal2vulkan → Mesa Turnip Vulkan → NativeAdrenoUserClient → 每进程 VM/SMMU → GMU/CP/A750。

内核：`native/xnu-meizu21/iokit/Kernel/meizu21-ufs-root/Adreno740/NativeAdreno*.cpp`，外层 `MeizuGpuProvider.inc`、`MeizuGpuVm.inc`。目录 Adreno740 是继承命名，本机 GPU 是 A750。用户态：`native/meizu21/graphics/metal`、`native/graphics-runtime`、`native/mesa-meizu`。修改 runtime 前读其 AGENTS.md。

电源/时钟由 DarwinBoot 与板级固件交接，AOP/RPMh 资源和 cmd-db 来自本机；保留 GMU/ZAP 内存，通过 OEM ZAP/PAS、固件启动、HFI 配置、CP ring 和 writeback 验证执行。VM 管理用户 BO、IOSurface 导入和 SMMU，CPU/GPU 的 publish/acquire 保持一致性。

## 参考与移植边界

参考本地 UniXNU、AdrenoMetal-upstream、Adreno740 内核及 Mesa/Turnip，部分平台资料来自 MiCode/Linux。D73 前的上游迁移研究发现 ABI v2、SMMU 分配、pager-close 和用户态 runtime 版本不匹配，不能只替换一个 GPU 文件。旧固定 a0f0287 并非最新全部参考，历史后续曾研究 UniXNU c34f018、AdrenoMetal 51b7003 等，实际本地改动需看 diff，不能称完整同步上游。

## 已解决与优化过程

- 早期 power handoff 不完整：校正本机时钟、电源与复位，D13 起 ready；D14/D15 实机 2D 图像、CP 回写/动态映射通过。这只是 bring-up，不是桌面或 Metal3 验收。
- Metal device 创建失败、客户端槽不足：完善发现/接口及多进程窗口。缺少原始 metallib 导致 CoreAnimation/MPS/RenderBox abort，资源修复见 userland.md。
- CPU/GPU 缓存一致性和 WC 页属性恢复影响速度；D73 把昂贵 IB audit 改为显式开关，后续按 map/unmap 事件延迟重查 WC，保留异常计数，不能直接去掉所有 cache maintenance。
- D74/D75 起研究询问线程编译、编码线程与流水线；D88 增加提交线程 inline scheduler pass，减少唤醒开销。
- GPU scanout 交接、三帧 ring：过早 retire 导致 drawable 重用风险，D89 等收紧至 GPU copy 完成；必须同时核对 producer fence、引用和失败回退。
- governor 已有真机档位/时序记录，后续降低 boost 以减热。D26 GMEM autotune 曾变慢，不能无依据重复开启。

## 真实状态

已有实际 GPU 提交和桌面时序，不应再说“完全没有驱动”。但提交数/fence/device-ready 不等于完整加速、画面正确或 Metal3 支持。旧显示条纹已通过 DSC PPS 修复，不能再归因 shader。GPU 性能仍优化；壁纸/小组件是否恢复需单独证据。最新包 JSON 保留的 desktop_gpu_verified=false 属保守验收标记，不抹去中间硬件工作。

返回 [文档索引](README.md)。

## D231 (2026-11-18) 应用切换基准（设置→桌面→Safari 等 1 s→桌面，20 s）
串口 `open settings|safari`、`home`、`tune mode 1`、`bench 20 <label>`，SpringBoard 经 sysctl kern.meizu_ui_cmd 启动应用（`MEIZU OPEN`）。内存 11152 MiB。
| 设置 | moving fps | 备注 |
|---|---|---|
| 基线 (early=1, gpu 调速器, cpuf50) | 84.5 / 83.8 | 失败 0 |
| early=0 | 84.4 | 与基线相同 |
| early=2 | 89.3 | 唯一有效杠杆，+5.7%，失败 0 |
| gpufix 4/7/9/12 | 56.1/70.2/76.4/84.1 | 调速器已稳定在最高档，固定档位无增益 |
| gpuload 550/400 | 84.8/83.7 | 无差别 |
| cpuf 100 | 84.9 | 无差别 |
结温 84.9 °C，温控 cap 17/29。GPU/CPU 频率不是瓶颈；瓶颈是渲染→合成→GPU 拷贝串行链。
