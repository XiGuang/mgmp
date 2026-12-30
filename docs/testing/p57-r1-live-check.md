# P57-R1 命令行观察回归

基线为 `06f271a`，分支为 `test/p57-live-inspect`。Windows x64，Visual Studio 2026，CMake 4.3.1，Python 3.13.12。测试使用 Release 配置。仅诊断 DLL 开启观察端。

## 构建与自动化回归

按 [TESTING.zh-CN.md](../../TESTING.zh-CN.md) 配置常规构建，按[命令行指南](../../tools/MGMP-CTL.zh-CN.md) 配置 `build_inspect`。预期全量测试无失败，实机文件解析另看测试输出。

```powershell
cmake --build build --config Release --parallel 4
ctest --test-dir build -C Release -j 4 --no-tests=error --output-on-failure
cmake --build build_inspect --config Release --target mgmp mgmp_ctl mgmp_preflight mgmp_loader test_ctl_observer
ctest --test-dir build_inspect -C Release -R '^(test_mgmp_ctl_demo|test_mgmp_ctl|test_ctl_live|test_live_check)$' --no-tests=error --output-on-failure
```

- 基线专项 3/3，全量 125/125。默认游戏路径不存在，`test_resolve_live` 自报跳过并返回 0。
- 改动后全量 126/126，诊断专项 4/4。全量回归显式设置了 `MEWGENICS_EXE`。在受支持的 Steam Build 25143593 上，`python tools/verify_sigs.py` 全部匹配，C++ 解析器命中 160 个代码目标和 7 个数据目标，失败和回退扫描均为 0。

## 隔离进程与合成帧

| 场景 | 预期与实测 |
| --- | --- |
| 单客户端模拟 | 同帧读到住宅列表和装箱队伍。离开住宅后列表缺失。默认拒绝模拟来源，旧回调加当前地图等待超时。 |
| 合成选章时序 | 两次采样之间的活动选章页可由回调补证。回调返回后等到活动地图才成功。只见挂起页时保持未观察到。 |
| 临时住宅和回环 TCP | 小巷直接出发和沙漠协商出发都到达四猫地图。沙漠样例的双端报告比对成功，重复角色、错误来源和篡改摘要均被拒绝。 |
| 合成负例 | 拒绝重复猫身份、未核验预览、章节偏离、断线与缺失的出发哈希。变更会话、轮次、难度偏好或出发哈希会改变摘要。 |

## 实机单客户端

经授权在独立目录运行 `mgmp_preflight.exe --quiet`，退出码 0，确认 `VERIFIED` 和 `LAB` 后运行 `mgmp_loader.exe --no-update`。只读观察使用命名管道，未使用 Computer Use。

- `mgmp_ctl.exe --live --json snapshot` 返回 `source=game`、`role=solo`、`stage=off`。主场景为 `PauseMenu`，同时存在未挂起的 `MainMenu`。`python tools/live_check.py menu --timeout 2` 如期成功。
- 在同一菜单执行 `python tools/live_check.py home --timeout 2` 如期超时。住宅和装箱数量均显示为未知。
- 开发期间执行 `python tools/live_check.py map --timeout 360` 并指定单客户端进程。等待超时，未采到新出发回调或活动选章页。随后补充了菜单场景的显示及独立判定，并复查了菜单命令。没有据此推断选章被跳过。
- 实机未覆盖住宅快照刷新、职业与装备预览、直接出发或多章选章、共同地图、战斗及返程。尚需由玩家在测试副本操作并采样。实机双端需要另行安排，两端各自执行 `joint` 后用 `pair` 核对。
