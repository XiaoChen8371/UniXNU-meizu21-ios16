# APFS 启动进程（process 1 引导）

> 开发笔记：记录开发过程中的实现、试验和结论，可能有过时内容，当前状态以 [功能状态](../status.md) 为准。文中路径指组装后的工作区（`native/meizu21` = 仓库 `board/`，`native/xnu-meizu21` = `kernel/`）；`build/`、`evidence/`、`inputs/` 是本地生成或私有的目录，不在仓库里。

更新：2026-11-15。

## 实现

`native/meizu21/components/MeizuApfsInit.c`（约 90 行），静态链接，作为 1 号进程最先运行（libmini 只提供普通 Darwin 系统调用）：

1. 把 /dev/console 设为标准输入、输出、错误。
2. 用 `kern.apfs_synthetic` 建别名：`/System/Library/Caches` 和 `/System/Library/dyld` 指向
   `/System/Cryptexes/OS/...`。iOS 16 的 dyld 共享缓存放在 OS cryptex 里，我们没有挂载 cryptex 的流程，所以用别名代替。
3. 读取 boot-args，在 RAM 文件系统里准备易失的 /var 数据，并复制必要文件，然后交给 launchd。

系统卷是 UFS 上的 APFS（见 [storage.md](storage.md)），/var 放在 RAMFS 上，所以**数据重启后不保留**。

## 参考

iOS 16.5（20F66）的 cryptex 和 dyld 布局；UniXNU 的 init 流程。

## 问题与解决

- 找不到 dyld 共享缓存：加了 synthetic 别名（重复创建时 errno 17 会被忽略）。
- 系统卷是只读的，而 /var 必须可写：改为 RAMFS 加文件复制。

## 限制

没有持久的数据卷，也没有挂载 cryptex 的正式流程。

返回 [文档索引](README.md)。
