# 电池与充电状态

> 开发笔记：记录开发过程中的实现、试验和结论，可能有过时内容，当前状态以 [功能状态](../status.md) 为准。文中路径指组装后的工作区（`native/meizu21` = 仓库 `board/`，`native/xnu-meizu21` = `kernel/`）；`build/`、`evidence/`、`inputs/` 是本地生成或私有的目录，不在仓库里。

更新：2026-11-14。

## 实现

编译树 `meizu21-ufs-root/battery/Meizu21Battery.cpp` 以 IOPMPowerSource 向 iOS 发布电池；Meizu21Battmgr.c/.h 解析远端电池服务，依赖 ADSP/GLINK/QRTR，固件从本机分区读取。底层与来源见 power.md。它不是读取一个固定百分比伪装电池。

能力包括 present、USB online、status、capacity，以及可用时的电压/温度/循环/电荷容量。源码百分比为原始 capacity/100、电压 /1000 转 mV；必须保留服务单位转换。缺失或失效数据撤销属性，不制造 0% 或 100% 结果，也不猜电流极性、健康度和剩余时间。

## 问题与状态

早期无法读数需先打通 ADSP 及服务发现；历史 D63 真机记录 raw79.5、电压4227mV，说明有真实遥测。错误单位、陈旧值与用户看见的 UI 需分开核对。当前代码注释明确不发送 charger SET 请求；因此能看到充电状态不等于快充/充电限流等控制完成。

参考 Linux Qualcomm pmic-glink/battmgr 的协议语义、本机固件和 XNU IOPMPowerSource；不依赖 Android。底层共享驱动存在继承机型注释，不能只按旧名字认定本机参数已验证。

返回 [文档索引](README.md)。
