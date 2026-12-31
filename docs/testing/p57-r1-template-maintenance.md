# P57-R1 单机模板链维护审计

2026-12-31 UTC，测试分支基线 `6d47543`。本轮只覆盖本机模板准备、读档、装箱、出发和离线复核。目标游戏为 Steam 25143593 / 1.1.21239。未启动游戏，未更新工作站。

## 实际调用链

- [单机入口](../../tools/automation/template_run.py) 以 `MGMP_LAB_PAIR=OFF` 运行。`TemplateRun.prepare_copy` 从当前预检副本复算模板，独立部署后再预检。[Lab](../../tools/automation/lab.py) 经 `home → box → classes → depart` 推进，按模式提前结束。`act → dispatch → check_control` 通过后才调用 `mgmp_ctl --control --pid`，另用 `--live snapshot` 取证。
- [本机命令](../../tools/mgmp_ctl_control.cpp) 通过按 PID 核对的本地管道进入诊断 DLL 的 [mgmp_control](../../src/session/mgmp_control.cpp)，装箱与整备分别使用 `mgmp_control_box.cpp`、`mgmp_control_prep.cpp`。[mgmp_inspect](../../src/session/mgmp_inspect.cpp) 从同一份已提交住宅镜像返回名单和摘要。装箱每步验证成员，最后重新读取并核对持久身份与归属。
- [双机驱动](../../tools/automation/paired.py) 通过工作站和 [固定 RPC](../../tools/mgmp_lab_rpc.cpp) 复用本地观察与控制。已核对第 11 版清单 `4400ed3` 及对应 ZIP 的 9 个条目，未打包 Python 脚本或存档探针。[双机首战](p57-r1-station-11-encounter.json)独立使用这些游戏操作。单机模板不经 RPC 传输，配对端没有住宅摘要或单机位置字段。
- 关停后与历史回放均由 [save_templates.launch](../../tools/automation/save_templates.py) 调用 [save_lab.project](../../tools/automation/save_lab.py) 和 [mgmp_save_probe](../../tools/mgmp_save_probe.cpp)。`--compare` 在同一调用内关联两份存档的身份，`--launch` 经 [Peer.departure](../../tools/mgmp_save_pair.h) 复核原版出发与装备来源。双端 `pair --starts` 另用 `--pair` 复核共同地图和归属。

## 逐项决策

| 候选与原问题 | 当前使用者与解决状态 | 替代、删除影响与回归处置 |
| --- | --- | --- |
| `7238b9c` 读档前标记正在等待回执的 `TemplateRun.act` | 只有 `Lab.home` 经过该重写。已有派发前检查 | 移到同一命令的 `check_control` 入口，删除转发。保留加载前篡改被阻止、状态为 FAIL 且零派发的回归 |
| `7238b9c` 再读基线生成金币和食物变化标记 | 单机报告消费这两个布尔值。`b72407d` 的 `derive` 已返回验证过的差异 | 直接读差异字段，删除额外的基线解析。保留资源变化与原始副本核对 |
| `09380b8` 的 `self.to_map` 和 `verify_departure`，用于职业门槛与严格出发复核 | 仅本机执行器和对应测试引用。基类已有场景标记，旧函数和离线入口比较同一对字节两次 | 删除重复标记与函数。改用 `self.scenario` 及 `launch(..., expected_jobs=...)`，按住宅序号关联职业，去掉 Python 的 `carry` 形参。原生逐件匹配保留。原断言全部迁移，空映射与重复选择不能降级通过 |
| `994f116`、`7238b9c` 的 `--prepare-only`、双预检和 `committed_home` | 第九十九轮实际预检。部署、读档前、读档后三个时间点都可能发生变化 | 保留。不启动游戏的部署检查、阻断换档和镜像绑定不可互换。只有新的隔离流程可独立证明三处一致时再审 |
| `e09cae9` 的 `--load-only`、位置字段和 `initial_placements` | [LAB-022](p57-r1-template-home.json) 已由 `61b5f46` 修复。只读检查仍能区分存档位置与实际分配，装箱用室外标记选择可安全移出的猫 | 保留。不放猫即可定位原版载入差异。其他入口能在零放置下提供同等脱敏证据，且移出安全条件另有来源时再审 |
| `d8a7574` 的移出再装回与出发前只入箱 | 单机装箱回归验证返回区域，模板出发需保留配方顺序。两种流程共用 `Lab.box` | 保留。直接出发不覆盖移出。等原版其他往返场景覆盖室内、室外和未知原区域拒绝后再审 |
| `b56abc8` 历史 `launch` 与 `pair --starts` | 第六十轮已用于单份历史档复盘，第 106 轮用双端检查点复核归属。本轮再次验证历史 CLI | 保留。无配方的单端档不能要求携带整包，双端还要求四个独立身份。历史档可可靠恢复原配方和双方对应关系后再审 |
| `09380b8` 的 `arrived` 与独立关停核验 | `Lab.depart` 写入 Map 后仍可能在出口验证时失败。只到章节页或只看到地图不能证明关停后存档正确 | 保留。仅在地图标记本身代表所有现场检查完成后复查该标记。关停核验仍须独立执行 |
| 工作站的同名读档、装箱和出发 RPC | 第 11 版及已分发客户端依赖固定指令、归属和脱敏规则 | 保留。单机命令不覆盖两台机器。工作站退役或协议迁移完成并复测双机后再审 |

没有发现可仅凭自身测试引用安全删除的外部命令。仓库内未发现其他 Python 调用者，仓库外直接导入旧函数的脚本无法核实。此类脚本可将原配方的两只猫按顺序与选职回执对应，传入 `expected_jobs`。不传该参数只适用于历史来源核验。CLI、原生探针协议、诊断字段、RPC 和工作站包均未变。

## 前后核验

两次均用 Python 3.13.12 和 Release，在 `build` 构建 `mgmp_save_probe`、`test_save_images`，在 `build_control` 构建上述目标以及 `mgmp`、`mgmp_ctl`、`test_ctl_observer`、`test_station_rpc`。用同一命令执行以下专项。

```powershell
ctest --test-dir build_control -C Release --no-tests=error --output-on-failure -R '^test_(save_lab|automation_lab|progression|ctl_live|ctl_prep|station_rpc|paired_driver|automation_duo)$'
```

| 离线验证 | 修改前 | 修改后 |
| --- | --- | --- |
| 构建及专项 UTC | 08:25:49–08:27:56 | 08:31:29–08:33:24 |
| CTest / 组内用例 | 8/8、178/178 | 8/8、180/180 |
| 其中存档组 | 35/35 | 37/37 |
| 普通模板准备的探针调用，分别减少金币、减少食物、保持资源 | 每份 5 次 | 每份 4 次，少一次 `--inspect` |
| 单份严格出发复核 | 3 次 | 2 次，少一次 `--compare` |
| 历史出发来源核验 | 2 次 | 2 次 |
| [第 106 轮两份原版检查点](p57-r1-template-launch.json) | 单端 2/2，互换席位 2/2，错配拒绝 4/4 | 相同，单端证据与原报告一致 |

08:32:17–08:32:21 用基线与本轮实现对照 105 组输入。三种来源（住宅、客方住宅、冒险）分别组合七种检查点（前三种、室外住宅、两种客方出发、额外物品），每组测试无计划、正确职业、逆序等价、职业对调和错误成员。状态、原因和返回值全部一致。7 次 PASS、34 次 BLOCKED、36 次 INCONCLUSIVE、28 次 FAIL 均为预期。两条 CLI 帮助和互斥模式检查通过。08:32:33–08:32:37 对同一已预检住宅与 13 份历史冒险档运行 `save_templates.py launch`，13/13 通过。住宅充当检查点时返回 `private_start_required` 和退出码 2。

08:35:02–08:35:14 在原用例和新增用例中分别确认来源字节不变，重跑存档组 37/37 通过。

生产代码 +0/−0，测试代码 +54/−16，工具代码 +38/−45。新增回归检查读档前换档被拒且不派发，以及重复选择不能在转成职业映射时被折叠。新增断言覆盖调用次数、错误分类和返回字段。无新用户命令或兼容开关。计数用例在底层探针执行方式变化时复审，两类拒绝行为在对应入口存在期间持续保留。

本次仅验证存档、模拟命令和归档重放。真实客户端、联机、战斗、个人结算均为 **NOT_RUN**。实机操作、战斗、比较回合均为 0，首次不同步不适用。未覆盖新版本的实际读档时序、非空穿戴和不同进度双机，留待对应实测时复核。
