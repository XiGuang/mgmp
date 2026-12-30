# P57-R1 双机观察包

[下载 p57-r1-lab.zip](https://raw.githubusercontent.com/XiGuang/mgmp/test/p57-live-inspect/tests/kits/p57-r1-lab.zip) · [对应源码](https://github.com/XiGuang/mgmp/tree/5e9efd14a0ec746ba62018165a7860dbca3d046c) · [构建与使用说明](../../tools/automation/README.zh-CN.md)

测试分支专用，面向 Windows x64 的 Steam 25143593。两台机器使用同一 ZIP，各自解压到新目录，先退出游戏，登录不同账号，仅运行 `mgmp_station.exe`。确认 VERIFIED、LAB 和两侧一致的 DLL 摘要后启动，等第二次提示后再选择测试副本 1 号位。只读诊断。无控制端点、无自动更新。不含游戏、存档或本机配置。仅与可信同伴使用 Steam 房间。

| 文件 | 字节 | SHA-256 |
| --- | --- | --- |
| p57-r1-lab.zip | 2098695 | `4ce98b7e76d0c376e4096a50e44e7625d59c34aacbe7361ab4a2831fd5e0d474` |

2026-12-30 UTC 本地构建。解压、逐文件比对、启动器自检及错误配置拒绝均通过。只读专项 4/4。完整双机实战结果请查看[进度](../../docs/testing/PROGRESS.md)。
