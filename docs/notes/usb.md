# 原生 USB 日志与命令串口

> 开发笔记：记录开发过程中的实现、试验和结论，可能有过时内容，当前状态以 [功能状态](../status.md) 为准。文中路径指组装后的工作区（`native/meizu21` = 仓库 `board/`，`native/xnu-meizu21` = `kernel/`）；`build/`、`evidence/`、`inputs/` 是本地生成或私有的目录，不在仓库里。

更新：2026-11-15。

## 实现

`native/xnu-meizu21/iokit/Kernel/meizu21-ufs-root/Meizu21Usb.inc`：SM8650 Synopsys DWC3，基址0xa600000，USB2 high-speed device mode CDC-ACM。**D147 起默认开启**，启动参数 `meizu21_usb=0` 才关闭（`Meizu21Usb.inc:692`）。另一份旧实现 `bsd/dev/meizu21_usb_debug.c` 仍然默认关闭、需要 `meizu21_usb=1`，与当前串口无关，不要混淆。内核线程轮询事件缓冲，处理 EP0 标准/CDC 请求、bulk 端点和 TRB/DMA，导出 kernel msgbuf 与静态诊断页，也接收命令。它不是 ADB，不需先开 Android。

参考 Linux dwc3、phy-snps-eusb2、phy-qcom-eusb2-repeater，以及本机资源。后续补 RPMh rails、GDSC/GCC/TCSR 时钟、复位、eUSB2 PHY、PM8550B repeater、SMMU 和 event trace。VD/PD/OTG/完整 USB3 不因 CDC 成功而完成。

## 调试过程

早期 USB 线程可导致启动中挂住。D139–D143 core soft reset 超时，D144 加板级 PHY/电源流程；D145 在 PC Code43/无完成 SETUP 时增加详细事件记录。D146 校正本机38.4MHz参考时钟，而非先前19.2MHz PLL 配置。D147 处理 bulk transfer 事件。D155 会话已实际出现串口并自动收日志/发送 Wi-Fi 命令，说明可用链路已超越“只有诊断代码”。

## 串口命令

命令以换行结束。发送前先单独发两个换行，清掉命令行里残留的字节。不要对端口执行 stty 或 cat，tty 回显会把数据写回手机。

| 命令 | 作用 |
|---|---|
| `wifi` | 运行 Wi-Fi bring-up，与诊断页第 3 页相同 |
| `wifi <变体…>` | 带变体运行：`c7` `c7ref` `msi` `abi` `hwmode` `mlo` `a12` `cal` `ce7` `cesz` `ce5` `ceall`，见 [wifi.md](wifi.md) |
| `wifi set k=v` / `wifi clear` | 设置或清除单个 Wi-Fi 参数 |
| `pages` | 把诊断页文字输出到串口 |
| `fastboot` / `reboot` | 写 PMIC SDAM2 0x48 的重启原因后重启；SDAM 读不到时拒绝执行 |

主机端：Linux 是 `/dev/ttyACM0`，Windows 是一个 COM 口。

## 主机使用和限制

Linux/Windows 识别 Meizu21 kernel log（1209:0001）。通过串口脚本连接实际 /dev/ttyACM* 或 COM 号，不固定假设端口；诊断命令 `wifi`、`wifi c7ref` 等会改变设备状态，应只在相应试验中执行。读取聊天资料不等于授权立即执行这些命令。

VMware 重启/手机重枚举需重连设备；/tmp 工具可能丢失。fastboot 能枚举但命令无响应曾被误归因 USB1.1、xHCI、bootloader状态，后来2.0也失败；没有确定根因。用户换回旧连接方案后恢复。不能把“强制USB2就必定修复”当结论。串口成功也不证明持续高带宽、休眠重连稳定。

返回 [文档索引](README.md)。
