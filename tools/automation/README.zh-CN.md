# 本机诊断测试

从仓库根目录使用 Python 3.13。按 [命令行指南](../MGMP-CTL.zh-CN.md) 构建 `build_inspect`，确保 Steam 登录、没有游戏进程且已获准进行实机测试。使用登记的 Steam Build 25143593，无需传账号、存档或安装路径。

```powershell
python tools/automation/lab.py prepare
python tools/automation/lab.py solo
python tools/automation/lab.py pair
```

每条命令独立运行。只选需要的场景，每次都会产生新备份和测试副本。

- `prepare` 为房主和加入方各创建一份配置及独立的 1 号测试副本，不启动客户端。原始来源相同，两个副本不共享文件。
- `solo` 通过加载器启动一个客户端，检查诊断 DLL、真实观察端、主菜单、独立日志和连续帧，再正常关闭。
- `pair` 依次启动两个真实客户端。自动配置仅监听回环地址的 TCP，保留同步保护。要求两端角色互补且会话编号相同，加载器拒绝时返回 BLOCKED。本机已遇到 [LAB-001](../../docs/testing/PROGRESS.md)。仅需重查显式路径入口时使用 `pair --guest-path`，这条路径曾发生首帧前异常，不作为自动重试。
- 三种场景都不选档和操作游戏。退出只请求关闭本轮启动、进程创建时间和 DLL 路径均匹配的窗口。若退出失败，保留现场，不强杀。预检使用原有备份机制，结束后核对正式档内容，不恢复或覆盖正式档。
- 可用 `--build` 指向另一份诊断构建目录。成功退出码 0，阻塞或失败为 1。标准输出和本地 `report.json` 汇总结果。仅当窗口在三次采样前后均失焦时才记录 `background_frames`，此项不能证明后台战斗正常。
- 详细记录在 `build/test-results/lab-*/`。原始日志、配置、存档、签名摘要和个人路径不得提交。每次预检还会在本机备份目录产生一份副本。
