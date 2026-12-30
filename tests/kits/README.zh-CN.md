# P57-R1 双机观察包

[下载 p57-r1-lab.zip](https://raw.githubusercontent.com/XiGuang/mgmp/test/p57-live-inspect/tests/kits/p57-r1-lab.zip) · [对应源码](https://github.com/XiGuang/mgmp/tree/c05fba21b78d0c1cf2352408dd262a4a9e2509c8) · [构建与使用说明](../../tools/automation/README.zh-CN.md)

测试分支专用，面向 Windows x64 的 Steam 25143593。两台机器使用同一 ZIP，各自解压到新目录，先退出游戏，登录不同账号，只打开 **`mgmp_test.exe`**。初次使用需下载这一份完整包，之后每次启动自动检查已签名的测试版。确认 VERIFIED、LAB 和两侧一致的序号及 DLL 摘要后启动，等第二次提示后再选择测试副本 1 号位。只读诊断。无控制端点。不含游戏、存档或本机配置。仅与可信同伴使用 Steam 房间。

| 文件 | 字节 | SHA-256 |
| --- | --- | --- |
| p57-r1-lab.zip | 2327036 | `f1f957b18503a8076e6259c961a38ff835d372629a74dbc87f2b9a41d9b2b76d` |

2026-12-30 UTC 本地构建。解压、逐文件比对、启动器自检及错误配置拒绝均通过。工作站、严格比对和 LAB-006 两项复现共 5/5。自动更新只认测试分支的专用签名清单。完整双机实战结果请查看[进度](../../docs/testing/PROGRESS.md)。
