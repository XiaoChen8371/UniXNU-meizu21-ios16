# iOS 桌面、系统资源与兼容层

> 开发笔记：记录开发过程中的实现、试验和结论，可能有过时内容，当前状态以 [功能状态](../status.md) 为准。文中路径指组装后的工作区（`native/meizu21` = 仓库 `board/`，`native/xnu-meizu21` = `kernel/`）；`build/`、`evidence/`、`inputs/` 是本地生成或私有的目录，不在仓库里。

更新：2026-11-14。

## 实现

APFS系统卷上的 iOS16.5/20F66 → `MeizuApfsInit.c` → launchd.darwin → backboardd/SpringBoard/chronod/PosterBoard。`native/meizu21/components/MeizuDesktopCompat.c` 和 `apply-desktop-compat.py` 提供开发环境的容器身份、路径和所需行为兼容；AMFI/签名策略属于开发端口配置，不是安全等价的苹果设备。

参考 HackiOS 用户空间/容器与CoreAnimation经验、UniXNU和本机原生驱动。修改兼容库不代表换回 HackiOS kernel。

## 已定位的问题

早期 HFSX 启动遇 SIGKILL、dyld找不到 libSystem；正式回APFS。Metal 路径曾因被系统提取器排除的原始 metallib 缺失而abort：CoreAnimation `ogl-metal.mm:3308`、MPSImage `MPSDeviceComputePipelineState.mm:156`、RenderBox。按同一20F66 IPSW补齐真实资源，D29把资源放系统卷；不生成假shader，也不以资源存在宣称着色器正确。

顶部红条曾调整真实 Split1080 status provider，而非改物理屏幕分辨率。ARE U OK 留在可显示触摸日志的内核阶段。CoreAnimation失败时有软件恢复，不以回退掩盖GPU真正错误。

## 壁纸和小组件尚无新验收

旧 HackiOS 路线壁纸曾正常、小组件仍异常。原生路径黑壁纸/白块不能都简单归为触摸或GPU电源。PosterBoard、chronod、liveactivitiesd需要正确缓存路径/容器、真实系统资源与可用渲染；WidgetKit还需LaunchServices/PlugInKit注册和扩展快照。

D30 QEMU实验对 Calendar/Weather `registerApplicationDictionary` 返回成功（3/4插件），但未证明Widget扩展启动或快照可见；helper非容器化注册只是试验。1125×2436画布对照仍黑壁纸，已撤回，不要重新当修复发出。HEIC资源大小写 `.HEIC` 曾被检索遗漏，不能据此误称所有壁纸图片缺失。

当前未找到后续明确用户确认恢复，仍列未验收；不应伪造静态小组件或壁纸截图宣称系统服务修好。源资源入口 `graphics/rebuild-system-resources.py`、`rebuild-system-shaders.py`、`prepare-desktop-volume.py`，init/bootstrap由 `prepare-apfs-bootstrap.py` 生成。

## 调试坑点

QEMU IOSurface全画布抓取与ramfb裁剪截图不同。大dyld cache曾被ipsw反汇编的元数据解析异常分配内存拖垮，避免重复全cache解析。msgbuf环绕应按写指针旋转；短进程名lsd/pkd会被只找长字符串的脚本漏掉。多实例GDB不可同时占用同一端口。

返回 [文档索引](README.md)。
