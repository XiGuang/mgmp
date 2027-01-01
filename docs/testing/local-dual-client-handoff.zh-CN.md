# P57 本地双开交接与合并指南

给负责集成和后续联机开发的 agent。把 `experiment/local-dual-client` 集成到原开发分支 `test/p57-live-inspect`，保留新版兼容性。**日常开发先跑离线用例，需要实机时，优先在同一台电脑上用两个隔离的游戏进程。** 两端仍分别扮演房主和客机，无需先启动另一台电脑、部署远程工作站或等待其他玩家。

## 一、核对基线并集成

Git 切换记录确认实验分支从 `test/p57-live-inspect` 的 `25f4c8b` 创建。交接前最后一次功能提交为 `c8ad897`，使用说明为 `0cce3aa`。**合并源分支的最新提交**，也要带上本交接文档和根目录的 agent 指引。

写作时，本地记录的目标分支为 `14277c0`。此前的合并预演没有文本冲突，尚未在合并结果上编译或实测。目标分支可能继续变化，先读目标分支最新的 [AGENTS.md](../../AGENTS.md) 和 [TESTING.zh-CN.md](../../TESTING.zh-CN.md)。现有的 `task/p57-encounter-trace-checkpoints` 是另一项任务，不要在它的工作树里合并或清理文件。

在持有实验分支的本机仓库根目录，用 PowerShell 核对工作树和远端基线。源分支可能只存在于本机。若缺少该引用，先找到原仓库，避免从同名空分支开始。

```powershell
git status --short --branch
git worktree list
git fetch origin test/p57-live-inspect
if ($LASTEXITCODE) { throw '无法刷新开发分支' }
$base = 'origin/test/p57-live-inspect'
$source = 'experiment/local-dual-client'
git merge-base $base $source
git log --left-right --oneline "$base...$source"
git merge-tree --write-tree --name-only $base $source
```

确认工作树干净，检查分叉和预演结果。以下示例从最新开发分支新建集成任务分支。若任务分支已存在，先检查已有工作再续做。不要覆盖未提交的修改。

```powershell
git switch --no-track -c task/p57-local-dual-client $base
if ($LASTEXITCODE) { throw '未切到集成任务分支' }
git merge --no-ff --no-commit $source
git status --short
git diff --cached --stat
git diff --cached --check
```

遇到冲突逐文件核对，保留两边的工作。按需暂存已解决的文件，检查 `git diff --name-only --diff-filter=U` 为空后再提交。核对以下合并结果。

| 位置 | 必须保留的行为 |
| --- | --- |
| `AGENTS.md`、`TESTING.zh-CN.md` | 保留目标分支的任务分支、PR 和质量检查要求，以及本地双开优先的指引。 |
| `lab/mgmp_inspect.cpp`、`tools/verify_sigs.py` | 目标分支已把诊断源码迁到 `lab/`。将源分支 `src/session/mgmp_inspect.cpp` 中的旧版字段检查保留在新位置，签名校验应读取 `lab/mgmp_lab_sigs.h`。避免在 `src/` 重建旧文件。 |
| 两份 `CMakeLists.txt`、`tools/quality.py` | 保留目标分支的发布依赖检查、工作站测试和本分支独立的菜单、进家开关及测试。复核发布检查中的 `LAB_FLAGS` 是否覆盖两个 `MGMP_LOCAL_*` 宏，原先的列表未包含它们。 |
| `loader/mgmp_loader.cpp`、`src/core/mgmp_resolve.cpp`、`src/core/mgmp_hooks.cpp` | 旧版入口和签名仅供实验构建。正式构建的两个本地实验开关默认关闭。保留新版地址表与生成签名，禁止用旧版全局覆盖。 |
| `src/session/mgmp_savefile.cpp`、`tools/automation/` | 保留回环限制、档案归属和文件独立性校验、只选一号测试槽、工作副本重定向、自动跳过及退出检查。保留登记版和远端工作站已有入口。 |

## 二、后续日常测试顺序

1. 先运行与改动相关的单测或双进程回环用例。涉及连接、存档、场景或整备时，优先用本地双开复现，再改代码，用同一场景复测。
2. **常用入口为 `--home`**，它已包含菜单握手。只查菜单和退出断线时用 `--mod`。只查原生窗口和档案隔离时省略这两个参数。旧的 `tools/net_test.ps1` 共用存档目录，不作为日常入口。
3. 优先使用命令行。可通过 `mgmp_ctl --live --json --pid <PID> snapshot` 分别读取两端状态。固定脚本支持启动、跳过、握手、选档、进家和退出。旧版没有开放通用 `--control`。不要把读取状态或进入小屋报告为已经完成拖猫、出发、锁步战斗或结算。
4. 只有需要两个真实平台身份、Steam 邀请、跨机网络、不同设备环境或对应发布验收时，才安排独立客机。先说明本地验证缺口。新版兼容性仍需用登记版单独验证。普通功能缺少本地指令时，优先补本地可验证的测试步骤。

### 本机复现

Windows x64、Visual Studio C++、CMake、Python 3.13。关闭已有游戏。本机验证过的旧版文件为 `E:\Game\Mewgenics\Mewgenics.exe`（SHA-256 前缀 `c3a41e`），完整校验见 [local_menu.py](../../tools/automation/local_menu.py)。在其他机器上按实际位置设置变量。给旧版单独设置 `MGMP_LEGACY_EXE`，保留 `MEWGENICS_EXE` 给登记版。

```powershell
$env:MGMP_LEGACY_EXE = 'E:\Game\Mewgenics\Mewgenics.exe'
python -B tests/test_automation_lab.py
cmake -S . -B build_local_home -A x64 -DMGMP_BUILD_TESTS=ON -DMGMP_LIVE_INSPECT=ON -DMGMP_LIVE_CONTROL=OFF -DMGMP_LAB_PAIR=OFF -DMGMP_LOCAL_MENU_PROBE=ON -DMGMP_LOCAL_HOME_PROBE=ON
cmake --build build_local_home --config Release --target mgmp mgmp_ctl mgmp_loader test_resolve_legacy --parallel 4
ctest --test-dir build_local_home -C Release -R '^test_resolve_legacy$' -V --no-tests=error
```

逐条确认成功。旧版地址测试必须实际运行，未设置路径可能会跳过。实机前按 [存档快照脚本](../../tools/save_snapshot.ps1) 用 `-Save` 指明各战役并分别 `-Snapshot`。随后运行以下命令。

```powershell
python -B tools/automation/local_menu.py $env:MGMP_LEGACY_EXE --home
```

- **隔离**　首次创建 `build_local_profiles/{host,guest}` 两份私有副本，约需 10.2 GB。优先在现有本机工作区复用已校验的档案。换工作树时不要复制 CMake 缓存，也不要随意重建档案编号。已有档案可能影响可选战役数量。
- **选档**　脚本先备份所有战役，再从本轮专用档案之外选取恰好两份内容不同、已在家的战役备份。两边各自使用一号测试槽和独立的 `mx*.sav` 工作副本。若出现 `need_two_distinct_homes`，检查备份来源及在家条件，不覆盖原档、不强制结束冒险。安全软件拦截或目录归属异常时保留诊断，停止本轮。
- **跳过**　菜单和进家测试默认自动长按跳过开场。临时绑定只写入隔离测试档，已有快捷键冲突则等待正常播放。需要完整开场时加 `--no-skip-intro`。异常中断后先确认游戏已退出，再核对各自的 `settings-before.txt`。
- **验收**　查看本轮 `build/test-results/local-home-*/report.json` 的 `status`、`checks`、`intro`、`homes` 和 `home_samples`。要求同一非零会话、两端回环连接匹配、11 轮菜单采样、连续三轮可操作小屋、两边工作副本正确、猫咪全匹配、空箱及数据库状态通过、退出后战役与测试槽字节不变。临时改过设置时确认 `intro_settings_restored`。菜单专用构建及断线检查见[双开操作说明](../../tools/automation/README.zh-CN.md#旧客户端双开实验)。

### 值守接管战斗

已有隔离档案且预检通过时，运行 `python -B -u tools/automation/local_menu.py $env:MGMP_LEGACY_EXE --adventure run --agent`。仅限本机终端，继续使用原有双端控制器、同步检查和退出清理。未加 `--agent` 时仍按原策略执行。

测试双方进度差异时，新开 `--adventure` 可加 `--reverse-homes`，交换两份已核验住宅的分配顺序。事先从离线读数确认哪份进度较高。续接时不可交换。住宅报告 `homes` 中的 `npc_unlocked` 仅记录本机隔离版当前住宅里 Frank、Tracy 的解锁位。字段缺失表示未知。另查个人批准档的 `npc_goals`、`pending_intros`、`seen_intros`，不能用共同冒险档或次日之前的在家状态代替次日到访验证。

- 输入每行一个 JSON 对象，以下 `A` 和 `B` 分别换成本次提示的 `at`。每次确认后重新读取提示。列表下标从 0 开始。
- 行动提示给出双方已核对的回合、操作者、哈希、队列及可选技能。`current` 各列为槽位、归属、控制器、x、y、当前 HP。`{"at":"A","inspect":true}` 显示此检查点全部分页角色，含不可读和死亡槽位。边界位置可能已过时，当前站位看 `current`。控制器类型不证明敌我关系。
- `{"at":"A","use":0}` 选择 `skills[0]`，按列表中的 move、attack 或 spell 操作。原版预览会消耗选择机会。收到目标提示后用 `{"at":"B","target":0}` 确认 `targets[0]`。三列为模式、x、y，模式 0 是格子，方向模式按 `origin` 加偏移。预览中不能换技能或切自动。仅当 `end` 为真可用 `{"at":"A","use":"end"}` 结束回合。
- `{"at":"A","auto":8}` 交给现有策略执行 1–128 次决策，可跨战斗，仍受每战上限约束。自动期间单行输入 `takeover` 在下一行动点接管。单行 `quit`、输入关闭、等待单次输入满 120 秒或双端状态异常会停止派发并清理。不要预送下一步命令。
- 只把两端确认后的 `receipt` 计为同步行动。混合流程按路线复核，不能作为全自动成功证据。仅在本地控制器未直接提供这套值守流程期间保留此入口。

### 地图接管与续接返家

`--adventure run` 遇到不支持的出口时停止派发，保留两个窗口并输出 `route_frontier`，自动模式同样生效。由当前唯一操作方使用提示的 `at`。发送 `{"at":"A","action":"inspect"}` 复核双方当前位置、可达出口并重置 120 秒值守计时。发送 `{"at":"A","action":"suspend"}` 才主动共同暂停。失去值守满 120 秒后复核同一地图，安全暂停并记录 `unattended_timeout`。状态异常仍中止派发。未知节点不会计为路线通过。

使用[本机控制构建](../../tools/automation/README.zh-CN.md#旧客户端双开实验)，额外生成只读复核工具。实机前确认本轮授权。以保全的第 26 代为例。

```powershell
cmake --build build_local_control --config Release --target test_journal
python -B -u tools/automation/local_menu.py $env:MGMP_LEGACY_EXE --resume build/test-results/protected-suspend-p57-alley-26 --generation 26
```

只接受 `build/test-results` 下同一轮的 `host/mgmp-lab` 和 `guest/mgmp-lab`。保留各自 1 号隔离槽、`mgmp_runs` 与 `mgmp_returns`。程序先复制到本轮新目录，核对原版续接角色、会话、代数和地图。仅处理无待进入节点且能直接返家的地图。没有唯一可用的返家出口时，可用 `inspect` 检查，用 `stop` 结束本轮，原检查点仍在。

本地控制版预检旧版 SDL 的交换、窗口尺寸和像素尺寸三个跳转目标。控制构建启用原联机面板，仅菜单及进家探针保持原行为。默认以 `settlement pick`、`approve`、`apply`、`reopen` 驱动游戏现有分配、双确认、分别保存和重载流程。每次选择首件未分配物品。检查 `local-resume-*/report.json` 中的 `picks`、`rewards`、`homes` 及 `both_journals_closed`。仅验证续接后的返家段，不把上一段战斗重复计入。本机测试人员使用这些入口验证跨会话结算，统一控制器能提供同等隔离和证据后再退役。

下水道实测，若跨区已关闭且只剩返家，原版可直接入场。没有二次确认时必须核对两端的节点、代次、入口 RNG、检查点和节点哈希。若见 `return_unlock_observed`，检查房主窗口的洞穴解锁卡，出现后点卡片一次，等两端进入合作返程。此时即使 `settlement_control=cli`，也只能认定结算命令自动完成。45 秒内没等到双端分配会报 `after_unlock_timeout`，不自动连点，不覆盖原断点。

验收界面时，在上面的续接命令末尾加 `--review-ui`。CLI 负责续接和进入返家节点。出现「合作返程」后，值守人员在两个游戏窗口交替选装，各自确认方案，核对独立测试副本与溢出提示，再分别备份写入、返回住宅。每次选装、双端确认、双端保存、双端重载各限 120 秒。期间脚本拒绝所有结算派发，按两端实际归属变化和收发日志逐件复核，核对备份及批准镜像。报告的 `settlement_control` 为 `windows` 或 `cli`，窗口观测不计入 CLI 操作。界面是否可读、按钮是否正确启用仍需看实际画面。

### 从地图跨区与战斗重连

本地双端测试人员可在上述续接命令后加 `--interactive`。控制器不代点地图。房主在窗口从两端共同可用的跨区出口中选一个，两端加载新地图后打开「队伍」，一端点「保存并退出联机冒险」，另一端同意。两端轮流置前，按游戏提示退出到菜单。脚本核对原节点、入场 RNG、四猫、新地图、共同投票及双端断点。新副本可用报告中的 `next_checkpoint` 继续。

若唯一可用的非战斗节点是问号事件，`--interactive` 会提示房主点击节点。等 `Window event choice` 出现后，由指定端在窗口点对应选项（序号从 0 开始）。看到 `Both windows: close the event result` 后，对照两端显示，各自点继续。直接显示结果的事件需要两端均只有继续按钮，不计作玩家选择。事件中断后可从双方记录一致的入场断点重进原事件，须核对原节点和地图大小。若唯一出口是宝箱，等待 `Both windows: open the treasure` 后分别检查原版按钮并开箱。若唯一出口是普通商店，等 `Host window: leave the shop without buying`，只在房主窗口点离店，不购物。核对房主退出回执和客机跟随。两端必须回到原地图的所选节点，再共同暂停。验收复用原有事件归属、可选项、节点哈希和选择回执。自动流程能同时验收按钮禁用和两端显示后可合并此路径。

两端投票后保持值守。若一端仍在地图，脚本会提示检查对应窗口。仅当游戏明确提示手动退出时，才在该窗口按一次 Esc。不得点击放弃冒险。两端提交了暂停断点也不能代替回菜单证明。

**从地图接管新战斗**　战斗 Subagent 在地图续接命令上同时使用 `--interactive --agent`。有且只有一条可前进的直接战斗路线时，等 `Host window: enter combat`，由主 Agent 点击房主窗口对应的新节点。已关闭的旧节点不计。确认双方同一场的入战提交、四猫、开局哈希和输入归属后，战斗 Subagent 在同一会话接管。出现 `Common map verified` 时将操作权交回主 Agent 暂停。不要在这个组合下关闭客机。若路线不唯一，在接管提示处查看路径或停止。

**专门验收中断**　只使用 `--interactive`，选择只有一个直接战斗出口的地图。房主点击新战斗，等待 `Ready for guest window close`。两端已落盘相同的非零开局哈希后，仅关闭本轮隔离客机，在房主「联机已中断」页返回主菜单。该段记录为 `INCONCLUSIVE / intentional_guest_close`，不计入完整战斗。保留原始目录，另存一份包含 `report.json` 和双方完整 `mgmp-lab` 的独立副本。

使用 `--resume <中断副本> --generation <战斗代数> --agent`，交由唯一的战斗 Subagent 持有标准输入。两个窗口分别点击「继续联机冒险」，房主点「重新创建主机」，客机确认本机回环后点「加入原房主」。仅本机隔离控制版有 `session resume-battle`，只在主菜单打开本轮私有 1 号战斗断点面板，不接受路径、地址或槽号。原版开局核验、节点一致、双端角色归属和稳定输入检查通过才交给战斗操作方。重新连接改变网络战斗编号，必须分别验证本次两端同号、与中断前同一开局。重连按本场开头恢复，不能作为中途回合恢复证据。回图后两端再共同暂停。

本地 `--resume` 配合 `--agent` 时，长战斗完成同一场的 64 次已同步操作后，清除剩余自动操作，只接受新提示下的逐步手动决策，最多再操作 64 次。旧提示及 `auto` 不生效。等待超时、异常、缺失回执仍停止，达到上限仍为 `INCONCLUSIVE`。普通自动场景和独立策略回放保持原上限。

战斗续接中出现 `Read-only inspection after` 时，操作或战后升级采样未确认，控制通道已关闭。沿用 `route_frontier` 的当前 `at`，只用 `inspect` 核对两端场景、`stop` 结束观察。无人回应 120 秒后清理。此阶段不得继续发送游戏操作，观察到后续界面也不补判原回执。

当原生槽位选择可在隔离构建内提供同等的路径、身份和授权保护时，退役专用开面板命令。统一地图驱动能覆盖同等窗口交互与双日志验证时再合并此入口。

## 三、合并验收与回传

以下命令在已引入目标分支质量工具的集成分支运行。确认 `MEWGENICS_EXE` 指向登记版。质量构建与旧版双开使用不同目录，互不替代。

```powershell
python -B tools/quality.py --base $base
python -B tools/quality.py --base $base --release
python -B tools/quality.py --base $base --lab
python -B tools/verify_sigs.py $env:MEWGENICS_EXE
```

全量 Release 回归可用 `--full`。按[开发进度](PROGRESS.md)分别记录离线用例、实际双开、新版验证、跳过项和未覆盖项。交接前旧版与登记版分别通过 167 项地址检查，旧版实机房主 4/4、客机 2/2 只猫匹配，开启跳过后进家整轮约 62 秒。这些数量和时间仅供对照，合并后以本轮报告为准。

完成检查，复核暂存区和工作树，提交合并结果。PR 描述说明测试入口的使用者、用途、复测证据与淘汰条件。若以后登记版支持隔离双开，先用相同用例核对同号槽隔离、双端进家及原档保护，再评估退役旧版路径。不要提交游戏文件、账号、私有配置、存档、构建物或原始日志。

按授权只推送集成任务分支并向 `test/p57-live-inspect` 提 PR，等待 **Windows x64 Release** 通过后按仓库流程合并。不得直接推送开发分支或强推。验收回报附上提交号、PR、检查状态和本地双开结果。若只完成本地集成，明确说明远端仍未合并。
