# RT6010 震动

> 开发笔记：记录开发过程中的实现、试验和结论，可能有过时内容，当前状态以 [功能状态](../status.md) 为准。文中路径指组装后的工作区（`native/meizu21` = 仓库 `board/`，`native/xnu-meizu21` = `kernel/`）；`build/`、`evidence/`、`inputs/` 是本地生成或私有的目录，不在仓库里。

更新：2026-11-14。

## 实现

硬件为 ICS RT6010，I2C0x5f，QUP1 SE6 对应 TLMM SDA56/SCL57，enable/reset GPIO6；IRQ14 目前未使用。`meizu21-ufs-root/MeizuHaptic.inc` 通过 GPIO bit-bang I2C 访问寄存器，初始化/trim、RAM/FIFO/RTP 播放，不依赖 Android。寄存器操作序列依据原厂模块分析；不复制厂商驱动代码。

芯片配置/波形来自本机原厂文件，`native/meizu21/gen-haptic-data.py` 生成 MeizuHapticData.h。iOS CoreAudio Actuator 输出交给 `native/meizu21/audio/MeizuAudio.c`，由 `kern.meizu_haptic` 请求内核播放。

## 问题与演进

D58 曾真机确认有震动。原来所有反馈映成固定合成脉冲，用户觉得闷；D66–D72 测波形，测试和固定版本主观效果不一致，未凭相同代码强行认定相同体验。D108 改用原厂 `101_Haptic.bin` 点击，按 iOS 波形峰值映为 1..10 强度；长震用 `100_Haptic.bin`。静音间隔判定从40ms改20ms，让成功/错误等分段触觉各段分别触发。

sysctl 请求 1短、2长、3停、100插件加载，11..20强度。看到计数增长不是主观触感验收，仍需实际比较轻/中/重和连续反馈。接口参考 HackiOS HAL actuator，板级寄存器/波形是本机。

返回 [文档索引](README.md)。
