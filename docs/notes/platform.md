# 平台层（PlatformExpert、看门狗、KeyStore、权限）

> 开发笔记：记录开发过程中的实现、试验和结论，可能有过时内容，当前状态以 [功能状态](../status.md) 为准。文中路径指组装后的工作区（`native/meizu21` = 仓库 `board/`，`native/xnu-meizu21` = `kernel/`）；`build/`、`evidence/`、`inputs/` 是本地生成或私有的目录，不在仓库里。

更新：2026-11-15。这些都是内建在内核里的小服务，作用是让 iOS 用户态的守护进程在没有 Apple 硬件的情况下也能启动。
代码在 `native/xnu-meizu21/iokit/Kernel/arm/`；名字里的 Sweet 来自 UniXNU 最初适配的机型，沿用至今。

| 文件 | 作用 | 为什么需要 |
|---|---|---|
| `SweetPlatformExpert.cpp`（约 120 行） | 基于设备树的 IODTPlatformExpert：节点初始化、启动时钟（UTC 基准）；haltRestart 在系统完成关机通知后调用 PSCI SYSTEM_OFF（0x84000008）或 SYSTEM_RESET（0x84000009），失败时不再回退 | XNU 必须有一个 platform expert；关机和重启最终都走这里 |
| `SweetWatchdog.cpp` | 提供 IOWatchdog 服务，所有 selector（1/2/3/4/5/9）都接受但什么也不做；同时带 IOPMUPrimary=1 并接受属性写入 | watchdogd 是 _PanicOnCrash 任务：找不到 IOWatchdog 或 PMU 服务就退出，进而让系统 panic |
| `SweetKeyStore.cpp`（约 240 行） | 提供 AppleKeyStore：系统 keybag 永远已加载、已解锁（无密码设备）；按 iOS 16 的 selector 编号应答，未知 selector 返回 Unsupported 并打印日志 | keybagd --init 和数据保护依赖 SEP 后端的 AppleKeyStore，它是闭源的 |
| `SweetEntitlements.cpp`（约 180 行） | 内建 AMFI 的权限对象：把签名里的 XML entitlements 解析成 OSDictionary，同时保留原始 XML，供 `csops(CS_OPS_ENTITLEMENTS_BLOB)` 返回 | Apple 的 CoreEntitlements 是闭源的 |

## 参考

UniXNU（Sweet 平台层的原始实现）、XNU 开源的 IOPlatformExpert，以及 libaks、watchdogd、keybagd 的调用行为（根据串口日志里打印的 selector 逐个补齐）。

## 问题与解决

- 启动期间 watchdogd 退出导致 panic：补了 IOWatchdog 和 IOPMUPrimary 服务。
- keybagd 找不到 systembag.kb：系统 bag 查询（14）直接返回句柄，走用户态重启路径，不需要 bag 文件。
- 新的 selector 一律先打印日志，再根据需要补应答，不预先编造返回值。

## 限制

没有数据保护加密、密码和 SEP。看门狗不会复位手机，系统卡死时只能手动重启。

返回 [文档索引](README.md)。
