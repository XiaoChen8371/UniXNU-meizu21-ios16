# 参与贡献

本仓库遵循 [UniXNU 贡献指南](https://github.com/UniXNU/UniXNU/blob/main/CONTRIBUTING.md)，下面是本设备的补充约定。

## 提交前

1. 阅读 [AGENTS.md](AGENTS.md) 和 [踩坑记录](docs/pitfalls.md)。
2. 修改上游组件时，改对应目录的 `patches/` 或 `overlay/`，用 `scripts/assemble.sh` 重新组装并确认补丁能干净应用。
3. 不提交任何私有输入或由它们生成的文件（见 [proprietary-files.txt](proprietary-files.txt)）。
4. 更新 [porting.toml](porting.toml) 中受影响区域的 findings 或 evidence，并运行：
   ```bash
   python3 ../UniXNU/scripts/porting-record.py check --device .
   ```
5. 主机结果和真机结果分开写；真机结论要有串口日志依据，并注明版本、固件和测试条件。

## 提交信息

| 前缀 | 用途 |
| --- | --- |
| `feat(<area>)` | 新功能 |
| `fix(<area>)` | 修复 |
| `docs` | 文档 |
| `build(<area>)` | 构建系统 |
| `chore` | 维护 |

代码和文档分开提交，放在同一个 PR 里。

## 问题反馈

请附上：机型与存储版本、原厂固件版本、启动槽、刷入的版本，以及开机屏幕最后一屏照片或串口日志（`log true` 之后的输出）。日志里如有 Wi-Fi 名称等个人信息请先遮盖。

安全相关问题（信任缓存、代码签名、启动策略）请私下联系维护者，不要开公开 issue。
