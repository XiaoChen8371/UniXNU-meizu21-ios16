# UFS、APFS 和固件读取

> 开发笔记：记录开发过程中的实现、试验和结论，可能有过时内容，当前状态以 [功能状态](../status.md) 为准。文中路径指组装后的工作区（`native/meizu21` = 仓库 `board/`，`native/xnu-meizu21` = `kernel/`）；`build/`、`evidence/`、`inputs/` 是本地生成或私有的目录，不在仓库里。

更新：2026-11-14。

## 实现

实际存储集成位于 `native/xnu-meizu21/iokit/Kernel/meizu21-ufs-root`；固件路径 `Meizu21FirmwareUfs.inc`、`battery/Meizu21Firmware.cpp`、`FatVolume.c`、GPT 检查头。板级脚本 `native/meizu21/apply-storage.py`、`apply-apfs-root.py`、`apply-system-root-images.py`。

原生 UFS 从 GPT 按分区名及 CRC/长度发现 userdata，不能硬套其他手机 LBA。系统采用 MZIOSR01 的 4096 字节包装头加 APFS，头含长度与 SHA256，系统镜像身份列表在 components/MeizuSystemImages.h。bootstrap 也用 APFS，包含 init/插件等；系统 framework 资源放 userdata 系统卷。

参考 UniXNU 存储框架、本机原厂 UFS 数据；APFS 工具/用户空间适配参考 HackiOS。APFS 与 HFSX 是文件系统选择，不决定 XNU 是否原生。

## 调试历史

原厂 DXE/UFS 初始化曾 ASSERT/黑屏，固件依赖与唤醒顺序修正后能读系统。HFSX 试验遇非日志卷、launchd/AMFI/dyld cache 问题，正式路线恢复 APFS。QEMU 曾用内存 journaled HFSX /var 做对照，不代表手机正式迁移；RAMFS 已有 VFS 本地文件锁，不能再误称没有锁。

`MeizuApfsInit.c` 准备 /redwood 和可写数据层；早期是重建 RAMFS /private/var。完整持久数据层应以实际镜像脚本和串口为准，目前没有本次确认其已全面解决的证据。数据库/快照状态需与壁纸小组件一同考虑。

## 固件来源和边界变化

modem_a FAT 只读用于本机 MDT/固件；D112 起支持任意文件字节范围读取。D153 又支持 rawdump FAT 内另一套 Wi-Fi amss/m3/board 数据，用于参考固件实验，不能再写“项目完全不涉及 rawdump”。读取辅助代码不等于允许未来任意刷写分区。大 userdata 的 sparse 分块部署与 boot 布局见 project.md、boot.md。

返回 [文档索引](README.md)。
