# P57-R1 双机测试工作站

[下载 p57-r1-lab.zip](https://raw.githubusercontent.com/XiGuang/mgmp/test/p57-live-inspect/tests/kits/p57-r1-lab.zip) · [对应源码](https://github.com/XiGuang/mgmp/tree/6ce620c20d2b70c3b525eac7b21c9494d8d41640) · [构建与使用说明](../../tools/automation/README.zh-CN.md)

本包仅供测试分支使用，适用于 Windows x64 和 Steam 25143593。不含游戏、存档或本机配置。两台电脑分别登录拥有游戏的不同账号。首次解压到新目录，已有工作站直接使用原来的 **`mgmp_test.exe`**。每次启动自动检查测试分支的签名更新。先关闭游戏，再检查两端序号、DLL 摘要和 VERIFIED、LAB 标志。

- **默认只读**。对配对提示选“否”。确认启动后等待主菜单复核，再进入 1 号测试副本。
- **本次配对**。仅与可信测试同伴使用。开发机用 [paired.py](../../tools/automation/paired.py) 启动房主。客机使用原启动器，明确选择接受当次配对。两端核对码一致后确认启动。保持游戏运行，由房主发送固定游戏命令和查询脱敏事件。没有局域网或公网控制端口。请勿转发邀请、原始日志或存档。
- 若出现 STOP、摘要或核对码不一致，请取消。测试结束后正常关闭游戏，核对本端退出结果。战斗同步以双方逻辑检查点为准。

第 3 版功能包括首次装箱前核实空箱、切换整备焦点、选择职业、原版出发和双方共同地图核验。

| 文件 | 字节 | SHA-256 |
| --- | --- | --- |
| p57-r1-lab.zip | 2422252 | `907c80af0c2ceecb7eabc08cdfd67d63cf7f253f7a4593faa0b56c13ac26e491` |

2026-12-30 UTC 构建。解压、逐文件比对、工作站自检及错误配置拒绝通过。配对版离线回归 142/142 通过。真实双机状态见[进度](../../docs/testing/PROGRESS.md)。
