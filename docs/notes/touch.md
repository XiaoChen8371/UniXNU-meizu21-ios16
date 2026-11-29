# Goodix 触摸驱动

> 开发笔记：记录开发过程中的实现、试验和结论，可能有过时内容，当前状态以 [功能状态](../status.md) 为准。文中路径指组装后的工作区（`native/meizu21` = 仓库 `board/`，`native/xnu-meizu21` = `kernel/`）；`build/`、`evidence/`、`inputs/` 是本地生成或私有的目录，不在仓库里。

更新：2026-11-14。

## 实现

Goodix Berlin-D，DT compatible `goodix,brl-d-m2461`。组件 `native/meizu21/components/MeizuGoodixTouch/MeizuGoodix.cpp`、`MeizuGoodixDriver.inc`，板级 `touch-board.json`；IOHID 位于编译树 `arm/hid/SweetHID.cpp`。

按本机 SPI 基址 0xA90000、GPIO48/49/50/51、reset161、IRQ162 读取控制器报文，解析触点后交给 sweet_hid_touch，再形成原生 digitizer/child events。触摸供电在 UEFI 交接中按 ldob12 1800 mV、ldob9 2960 mV 保留，不依赖 Android 服务，不刷控制器固件。

参考本机设备树、`sources/goodix-berlin-reference` 与 UniXNU HID。需用本机报文布局，不能沿另一台屏幕的坐标范围。

## 问题和状态

早期 stopped=206、reject=6、只有左上角有坐标，靠报文 header/point 布局、触点状态和完整坐标范围修正解决；用户后续确认触摸恢复。跑码有日志不等于锁屏 UI 一定响应，多核/渲染冻结也曾表现为触摸不动。

HID 层有多指状态结构，但完整多指手势不因结构存在就算全部验证。用户后来明确“立即响应但动画卡”，此时优先分析图形链路，不再盲改触摸延迟。后续验证需覆盖四角、按下/抬起、连续拖动和多指，避免把静态打印坐标当唯一验收。

返回 [文档索引](README.md)。
