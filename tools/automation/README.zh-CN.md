# 本机诊断测试

### 旧客户端双开实验

仅适用于历史提交 `ebc525a` 记录的旧版离线客户端。将 `MGMP_LEGACY_EXE` 指向旧版可执行文件，`MEWGENICS_EXE` 留给登记版。已有游戏在运行时会拒绝启动。日常双开优先用下文的 `--home`。仅检查原生窗口时，在仓库根目录用 Python 3.13 运行以下命令。

```powershell
python -B tools/automation/local_menu.py $env:MGMP_LEGACY_EXE
python -B tools/automation/local_menu.py $env:MGMP_LEGACY_EXE --interactive
```

第一条是冒烟测试，检查三次窗口响应后自动请求关闭。第二条保留两个原生窗口，允许分别使用测试槽，手动退出两个窗口后再核对结果。两条都不加载模组。仅适用于本次验证的旧版离线目录及其已有配置，登记版 Steam 安装请用下一节。

**自动跳过开场**　下文的模组测试默认自动跳过。需要完整播放时追加 `--no-skip-intro`。两个原生窗口模式无法确认开场场景，保留原有行为。

脚本只在对应的隔离测试档临时添加 F7 跳过绑定。若已有 F7 绑定或三个跳过绑定，会等待正常播放。脚本按进程号找到测试窗口，等窗口在前台且开场 `Cutscene` 可操作时才长按。场景切换、失去前台或达到四秒时松开。仅因失焦中断时，可在原窗口恢复前台后重试一次。始终在后台时让动画自然播放，不移动鼠标或抢占其他应用的前台。

`intro.host`、`intro.guest` 和退出重播时的 `exit_intro` 分端记录长按次数、时长及首次到达菜单的耗时。`hold=released` 只证明松键。`skip=short_transition` 表示按下后四秒内观察到可操作菜单。`background`、`lost_focus`、`hold_expired`、`late_menu` 等均未确认快速跳过。

游戏关闭后恢复两端原始设置并记录 `intro_settings_restored`。如果脚本被外部终止，原始文件保存在本轮各角色目录的 `settings-before.txt`。脚本能自动运行双开、握手、选档进家和退出流程。可按进程用 `mgmp_ctl --live --json --pid <PID> snapshot` 读取状态，旧版测试构建没有启用通用 `--control` 命令。

首次运行在 `build_local_profiles/{host,guest}` 建立两份完整测试副本，约需 10.2 GB 可用空间。仅在副本中分别设置本地档案编号，原安装不改动。两组战役、日志和设置位于各自的 AppData 子目录。后续固定复用这对编号，启动前核对源文件、配置、档案标记和文件链接，拒绝接管已有的其他档案。两边都能使用一号槽。开场对话期间退出可能仍显示空槽。

每轮先备份战役，结束后检查两个档案是否都更新了日志并有独立的测试数据库。冒烟模式核对所有战役不变，交互模式允许两份专用测试档变化。备份和报告保存在 `build/test-results/local-menu-*/`。若关闭失败，检查窗口并手动退出。脚本不会强杀进程或恢复存档。不要提交副本、编号、日志或存档。

**实机菜单测试**　使用独立的只读诊断构建，禁用选档和游戏叠层。原版目录和模组副本分别校验，若安全软件阻止加载，应保留诊断信息并停止这轮测试。

```powershell
cmake -S . -B build_local_menu -A x64 -DMGMP_BUILD_TESTS=ON -DMGMP_LIVE_INSPECT=ON -DMGMP_LIVE_CONTROL=OFF -DMGMP_LOCAL_MENU_PROBE=ON
cmake --build build_local_menu --config Release --target mgmp mgmp_ctl mgmp_loader
python -B tools/automation/local_menu.py $env:MGMP_LEGACY_EXE --mod
```

两端到达可操作的主菜单后，查看本轮 `report.json` 中的 `checks` 和 `menu_watch`。

- `same_loopback_session` 表示两端角色正确，均已连接且会话编号相同。脚本还会检查房主仅监听 127.0.0.1。
- `stable_menu_session` 要求 11 轮采样期间会话编号不变、两端均在主菜单且帧时间戳递增。首尾两次 TCP 表快照必须显示同一对游戏进程使用相同的回环端口互连。`background_samples` 只统计读取前后均确认处于后台的次数。
- `guest_exited` 和 `host_observed_disconnect` 分别表示客机已退出，房主在后续主菜单帧报告离线。最后关闭房主，核对所有战役和两份档案的写入位置。仅当整轮 `status` 为 `PASS` 才算通过。此流程不覆盖进家、战斗或结算。

**双端选档进家**　使用第三个独立构建目录。将 `MGMP_LEGACY_EXE` 设为旧版可执行文件的完整路径。正式构建保持两个 `MGMP_LOCAL_*` 实验开关关闭。两个实验构建均不启用通用实时控制或新版显示叠层。

```powershell
cmake -S . -B build_local_home -A x64 -DMGMP_BUILD_TESTS=ON -DMGMP_LIVE_INSPECT=ON -DMGMP_LIVE_CONTROL=OFF -DMGMP_LOCAL_MENU_PROBE=ON -DMGMP_LOCAL_HOME_PROBE=ON
cmake --build build_local_home --config Release --target mgmp mgmp_ctl mgmp_loader test_resolve_legacy
ctest --test-dir build_local_home -C Release -R '^test_resolve_legacy$' -V --no-tests=error
python -B tools/automation/local_menu.py $env:MGMP_LEGACY_EXE --home
```

离线地址测试只映射游戏文件，不启动游戏。未设置路径时会跳过。实机测试先备份所有战役，从两份专用档案之外的备份中查找 `on_adventure=0` 且有 `house_state` 的存档。要求恰好两份且内容不同，按备份路径排序，分别给房主和客机。脚本只读备份，核对 SQLite 完整性，给双方各复制一份到本轮目录。若返回 `need_two_distinct_homes`，不会启动游戏。

两端握手并通过菜单持续采样后，脚本才把准备好的目录改名为 `mgmp-lab`。实验版核对档案角色、Play 按钮和本地选档列表，预览一号测试槽，再由原有测试存档流程创建各自的 `mx*.sav` 工作副本。原生选档点击仍受限。此模式自动退出，不提供手动游玩。

查看 `build/test-results/local-home-*/report.json`。通过要求同一会话和端口上的两个小屋连续三轮可操作，帧时间戳递增，实时文件名与工作副本一致，数据库空闲，应用对象字段可读，符合条件的猫全部匹配场景实体，冒险箱四个位置均为空。退出后再次核对原战役和两份测试槽的字节。报告不包含存档内容、账号或猫咪编号。工作副本、备份和本机日志只留在本地。

**双端自动装箱**　需要单独构建本地控制版。沿用上面的实机授权、战役备份、游戏版本和双住宅前提。只读 `--home` 不接受这个构建。

```powershell
cmake -S . -B build_local_control -A x64 -DMGMP_BUILD_TESTS=ON -DMGMP_LIVE_INSPECT=ON -DMGMP_LIVE_CONTROL=ON -DMGMP_LAB_PAIR=OFF -DMGMP_LOCAL_MENU_PROBE=ON -DMGMP_LOCAL_HOME_PROBE=ON
cmake --build build_local_control --config Release --target mgmp mgmp_ctl mgmp_loader test_resolve_legacy
ctest --test-dir build_local_control -C Release -R '^test_resolve_legacy$' -V --no-tests=error
python -B tools/automation/local_menu.py $env:MGMP_LEGACY_EXE --box
```

两端通过进家检查后，用各自 PID 和本轮独立密钥操作本地管道。选择四个不同身份，每方装入两只猫，仅对有明确原房间的猫执行移出再放回。每步要求原版操作回执、双端名单版本、身份和归属一致。查看 `build/test-results/local-box-*/report.json` 的 `box_counts`、`box_roundtrip` 和 `operations`。没有可移出成员的一侧记为 `NOT_RUN`，双方都无法验证移出则整轮为 `INCONCLUSIVE`。结束后检查存档并注销控制配置。该流程止于装箱，未覆盖准备和出发。

**本地双端共同地图**　使用同一隔离控制构建和存档检查。每端直接装入两只猫，移出验证留给 `--box`。执行器核对四猫身份后，启动两个仅通过标准输入输出通信的 `mgmp_ctl --local-pair` 子进程。每端使用自己的 PID、角色和控制密钥，两端共用已核验的会话编号和本轮脱敏标识。该模式仅编译到旧版双开控制构建，不需要 Steam 配对工作站。

```powershell
python -B tools/automation/local_menu.py $env:MGMP_LEGACY_EXE --adventure map
```

两端复用现有准备、路线、选职及出发流程。客机先启动，房主看到客机真实装备后再出发。查看同一输出目录中的 `commands`、`checks` 和 `joint_map`。两端必须在不同帧两次确认同一张可操作地图和四猫归属。仅有第一章时记录 `direct_chapter`，未覆盖路线投票。该目标不选择战斗节点，直接在首张共同地图执行下述暂停和退出检查。

**本地双端自主首战**　先构建上述本地控制版和仅用于离线验证的模拟双端。在实机前运行下列两个测试，确认旧版定位点和无工作站版号的完整首战流程。不要将测试可执行文件部署为游戏控制器。

```powershell
cmake --build build_local_control --config Release --target test_local_peer test_local_ctl
ctest --test-dir build_local_control -C Release -R '^(test_resolve_legacy|test_local_encounter)$' --no-tests=error --output-on-failure
python -B tools/automation/local_menu.py $env:MGMP_LEGACY_EXE --adventure encounter
```

启动前检查旧版地址、12 个战斗定位点、升级依赖、两侧构建、命令、存档隔离和日志目录，缺项汇总到 `preflight_issues`。两端还要在实机进家后确认升级控件已挂接。远程工作站仍按发布序号检查。复用配对执行器的首战策略（种子 57，最多 64 次玩家行动），只从相同检查点选择合法目标，要求双方操作、原版回执、对端应用、升级选择及共同回图均已核对。

本地控制命令 `session suspend` 绑定本轮会话，仅允许房主在稳定地图提出暂停、客机同意当前暂停投票。预检核对隔离配置中的 Esc 暂停绑定。旧版本地控制构建启用原联机面板（F1），从命令行投票时由启动器负责暂停键，收到 `open_pause` 后只向当前前台的测试窗口发送一次 Esc 按下和释放。窗口发起的投票则保留原面板的 Esc 处理，两条路径互斥。返家界面验收见[双开交接](../../docs/testing/local-dual-client-handoff.zh-CN.md#地图接管与续接返家)。

**退出时请让其中一端保持前台**。第一端回到菜单后，本地诊断版核对本轮回环连接的双向端口、进程和唯一游戏窗口，仅由前台游戏请求一次交接。启动器重新核对焦点和会话后才向另一端按键。若其他应用在前台或系统拒绝交接，会停止操作。不会发送全局按键。可在 `checks` 中区分按键投递、各端进入菜单和双方完成退出。

旧版返回标题时会重新播放开场。两种冒险目标都会复用开场跳过逻辑，只有本轮已配置 F7、观察到可操作的标题动画时才会按下。在 `exit_scenes` 和 `exit_intro` 中查看两端的页面变化和按键释放记录。动画页面不计为返回菜单。

返回菜单后正常退出，重算 `policy_audit`，用两份完整日志核验 `verified_encounter`、投票和退出汇总。保留退出失败原因，只有投票回执不能通过。只在本机保留原始报告和 `last-agreed.json`（最后一致的读数及操作链）。可用 `battle_sync.py <report.json> --last-policy` 单独复核策略。此目标验证单场战斗及正常暂停，未覆盖冒险返家结算。

单独验证启动配置与 TCP 握手可运行下列回归。它创建两个独立的测试进程，用同一个配置生成函数指定两端角色。只接受回环监听、双方 Ready、相同非零会话编号及正常关闭。游戏场景、资源索引及存档使用测试数据。

```powershell
cmake --build build --config Release --target test_expedition_link
ctest --test-dir build -C Release -R '^test_configured_pair$' --no-tests=error -V
```

### 登记的 Steam 客户端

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

### Steam 迟启动

加载器的 30 秒启动等待窗不变。默认启动若出现 `No new game ready`，本轮判为 BLOCKED。第一个实例另留最多 75 秒清理迟启动，期间不追加载入 DLL、不操作菜单，不把迟启动转成成功。只有 Steam 新增的唯一启动记录、应用编号、进程号、创建时间、安装路径、无模组、Steam 父进程全部吻合时才请求正常关窗。证据不足时不碰该进程，报告会记录未确认清理或仍有游戏在运行。原始 Steam 记录不会进入报告。

## 离线存档分析

`journal` 复用 v38 任务段解析器，列出到访章节、普通难度的全职业合计通关次数、排队中的职业剧情和允许公开的 NPC 目标。`unlocks` 单独读取 v3 职业与 Boss 名单。任一段缺失或无法无损解析时，只有该段为 `null`。未识别的难度、NPC 或职业不推断为已完成。剧情排队、章节通关和已经授予职业是三份不同证据。`diff` 的 `changes.progress` 给出可比较的两边视图，原始段是否有变化另见 `collections`。

从仓库根目录使用带测试目标的普通 Release 构建。工具不会启动 Steam、加载模组或访问正式存档。它只处理已有预检记录和来源标记的独立副本。以下示例先选择两个本机已有的来源编号，可换成列表中的任意两项。

```powershell
cmake --build build --config Release --target mgmp_save_probe
$copies = (python -B tools/automation/save_lab.py list | ConvertFrom-Json).sources
python -B tools/automation/save_lab.py inspect $copies[0]
python -B tools/automation/save_lab.py diff $copies[0] $copies[1]
```

- 参数为 `lab-日期-时间-随机串/角色`，角色为 `solo`、`host` 或 `guest`。检查 `VERIFIED`、`LAB`、来源标记及文件独立性。拒绝外部路径、链接、未合并的 WAL 和多个账户目录。`matches_origin` 指出副本字节是否仍与预检时相同。已变化的副本可用于分析。
- 使用内存 SQLite 及项目已有的猫咪、装备和路线解析器。住宅视图只包含原版装箱流程可以选择的成年猫。冒险视图只包含当前队伍，单独列出冒险资源，起始路线为未知。不能把离开视图推断为死亡。
- `cat` 为单份快照中的顺序号，`ref` 只在一次调用内按猫的持久身份匹配。`variant` 在同一次比较中按完整装备字节去重，包括次数和磨损。不同调用的序号不能互用。未解出的可选属性为 `null`。
- 差异包含资源、可选路线、允许的进度标记、装备与库存变化，也统计各表增删改的行数。未解码的 NPC 或解锁记录只报告是否变化。输出只在本机使用，不提交原始 JSON、存档或预检日志。退出码 0 表示离线结构检查成功，1 表示验证失败，2 表示来源或格式阻塞。不能据此推断游戏可以成功加载或联机。

### 独立住宅模板

`save_templates.py` 不会部署模板。先用 `save_lab.py inspect` 确认来源为住宅，按该快照的 `cat` 编号选两只合格猫。以下示例只固定组合。编号不适用于其他存档或实机命令。

```powershell
'{"pair":[1,2]}' | python -B tools/automation/save_templates.py create $copies[0]
$templates = (python -B tools/automation/save_templates.py list | ConvertFrom-Json).templates
python -B tools/automation/save_templates.py verify $templates[0]
python -B tools/automation/save_lab.py inspect $templates[0]
```

| 配方字段 | 可选操作 |
| --- | --- |
| `pair` | 必填。两个互不相同的合格猫编号，起始值 1。组合写入配方，不删除其他猫或提前装箱 |
| `gold`、`food` | 整数目标值，从 0 到来源原值。省略保留原值 |
| `pack`、`unpack` | 从原仓库移入背包、从原背包移入仓库的序号数组，均从 1 开始。不得重复或移动任务物品 |
| `swap_worn` | 交换两猫同一已占用槽位。传槽号数组，头、脸、颈、武器、饰品对应 0 至 4 |
| `unequip` | 卸下选中猫的非任务装备并移入仓库，例如 `[{"cat":1,"slot":2}]`。不能重复操作同一槽 |

生成过程检查背包上限和仓库容量、装备字节守恒、还原穿戴后的猫档、未指定数据库行及原有出发检查。新目录 `build/test-results/template-*/` 保留独立来源、候选住宅与配方。原目录不必继续存在。`verify` 使用独立来源重新生成并逐字节核对候选。模板摘要只用于检查本机文件一致性，不可据此信任外来包。禁止上传这些文件或将其覆盖到正式档。离线 PASS 只表示结构和来源检查通过。原版对穿戴、加载、出发的实际判定仍为 `NOT_RUN`。

### 单机模板实测

使用本机刚预检的住宅制作模板，要求 `matches_origin` 为真。先构建 `build/Release/mgmp_save_probe.exe` 以及 `build_control` 单机控制版（关闭 `MGMP_LAB_PAIR`）。选用自己的模板编号，在没有游戏进程时运行。除预检外，以下每条命令都会通过 Steam 单独启动一台隔离客户端，须在场值守。

```powershell
python -B tools/automation/template_run.py $templates[0] --prepare-only
python -B tools/automation/template_run.py $templates[0] --load-only
python -B tools/automation/template_run.py $templates[0]
python -B tools/automation/template_run.py $templates[0] --launch
```

- 每轮先由原生预检从当前账号建立独立 `baseline`，核对来源字节。只接受现有约束配方，从新基线重新生成，复算结果须与模板逐字节一致。正式进度已变化时重新制作模板，禁止用旧模板覆盖正式档。
- 仅在全新的 `build/test-results/template-run-*/solo` 下写候选与它自己的起始摘要，保留原基线。再做一次原生预检，要求两次均有 `VERIFIED` 和 `LAB`。这些目录不会被识别为新的来源。预检模式只验证部署，原版加载与装箱均为 `NOT_RUN`。
- `--load-only` 在原版加载并核对住宅后退出，装箱为 `NOT_RUN`。`initial_placements` 按配方顺序区分已提交存档的室外标记与当前游戏实体是否分配了区域。后者读取不到时标记为 `unobserved`，不推断它在室外。
- 完整实测模式沿用单机控制和退出流程。进入住宅后，以同帧摘要锁定已提交副本，比对天数、资源、库存各栏的物品字节及顺序、可选猫身份与属性和穿戴。按配方顺序加入两猫，移出第一只可核实原室内区域的猫再加入。若两只都是室外猫，只验证入箱，`box_roundtrip` 记为 `NOT_RUN`，另列未覆盖的 `box_removal`。最后核对箱内两猫的身份与所属端以及已提交住宅。遇到正常提交造成的采样错位时至多重读两次，不会重发操作。
- `--launch` 要求两只猫都是无职业成年猫。依配方装箱后按顺序选战士和医师，原版出发，抵达稳定地图后正常关闭。此模式不做移出再加入。退出后从本轮私有检查点复核两猫身份与职业、原版出发记录、装备与背包来源。模板背包中的每件物品都必须在出发背包中有独立匹配，允许原版调整排序位置。缺少检查点或只到章节选择页为 `INCONCLUSIVE`，职业错配和计划物品丢失为 `FAIL`。
- JSON 和本轮的 `report.json` 分列 `native_load`、`native_box` 与 `native_launch`。两次地图读数都有完整直连证据时还会列出 `direct_exits`。本命令不选节点、不进战斗、不做结算。测试副本、原始日志与编号留在本机。

### 离线双端预检

用 `save_templates.py list` 查看模板编号，选择两份不同模板。下列示例中的 `$home` 与 `$start` 是历史住宅、出发后检查点的本机副本编号。

```powershell
python -B tools/automation/save_templates.py pair $templates[0] $templates[1] --act alley --preference normal
python -B tools/automation/save_templates.py launch $home $start
python -B tools/automation/save_templates.py pair $templates[0] $templates[1] --starts $hostStart $guestStart
```

- `pair` 分别重放模板，通过现有的装箱和路线协议，在进程内编码和解码双方消息，检查各端所见的两只本地猫和两只来访猫。四个持久身份必须互不重叠。两份住宅的初始背包合计不超过 32 件。仅一方可选的章节或难度会被拒绝。实际难度仍需原版证据。
- `launch` 只核对一份已有的原版双猫起点和候选住宅，按身份找到猫后使用模组的出发与物品来源检查。它不会发起冒险。
- `pair --starts` 还要求双方各自的出发存档可与模板匹配，在内存中复核共同地图、背包及四猫归属。没有对应的两个起点时只运行 `pair`。输出区分 `offline_box_vote`、`offline_private_launch`、`offline_joint_launch`。所有模式均不能证明网络传输、原版加载、战斗或结算通过。

## 从本机游戏表查询进度条件

`progression.py` 只从受支持安装的 `resources.gpak` 读取七张指定表，按需在内存里建立索引。无需登录 Steam，不启动客户端，不导出源表或剧情文本。没有安装或表结构不符合预期时停止。可从仓库根目录查询。

```powershell
python -B tools/automation/progression.py stats
python -B tools/automation/progression.py explain map desert
python -B tools/automation/progression.py explain class Medic
python -B tools/automation/progression.py explain boss queenhippo
python -B tools/automation/progression.py explain npc beanies
python -B tools/automation/progression.py explain house_boss pyrophina_vs_zaratana
python -B tools/automation/progression.py explain map dimensionx
python -B tools/automation/progression.py destinations
```

- 支持 `map`、`class`、`boss`、`house_boss`、`quest`、`npc`、`scene`、`favor`、`token`、`flag`。目标名称忽略大小写。每条 `alternatives` 代表一条候选触发路径，同一路径内的 `requires` 要一起核对。多个顺序、事件选项、所需穿戴、奖励发放前的标记和次日剧情单独保留。
- `source` 和 `rule` 标注规则出处，`mod` 只表示模组起点逻辑。`reverse_paths` 供路线查询，不视为必须逐个通关。未解出的条件用 `unverified` 标识，不能当作免费解锁。任务物品授予不等于个人任务完成，触发住宅 Boss 也不代表已击败它。
- `destinations` 仅报告任务地点表的数值和前置字段，保留原表语义尚未验证的部分。`favor` 保留任务所属 NPC 和各项数值条件，未推断好感积累、领取顺序或实际可领取状态。输出中的 PASS 仅说明查询成功。

### 从目标选择本机模板

`plan` 接收一个预检副本或模板编号，只处理住宅。`choose` 在本机模板库中查找，使用前必须通过来源校验和配方重放。指定第二个目标时重新执行四猫身份、装箱与路线协商预检。不会把选择结果自动部署到任何游戏目录。

```powershell
python -B tools/automation/progression.py plan $templates[0] map desert
python -B tools/automation/progression.py choose boss queenhippo
python -B tools/automation/progression.py choose class Medic --exact
python -B tools/automation/progression.py choose class Medic --other map alley --act alley --exact
python -B tools/automation/progression.py choose map alley --other map alley --different progress --different gear --guest-food 5 --exact
```

- `recorded` 表示起点、解锁标记或授予名单已提供直接证据，`pending` 表示存在待办剧情或次日目标，`needs_play` 列出建议推进的步骤，`unresolved` 表示还有未读取或不能直接证实的条件。`in_game` 保持 `NOT_RUN`。即使规则显示职业默认授予，也不替缺失的解锁表作证。
- 默认优先直接证据，再按缺口数量、步骤估计和本机编号排序。多个触发顺序保留为候选，步骤数量是启发式估计。未承诺最短路线或必然触发。Boss 次数读取专用计数器，不拿其他通关总数补齐。每个 `confirm` 都需要后续检查。
- `--exact` 要求指定的每个目标都有直接记录。`--gold` 和 `--food` 指定主模板的资源下限，重复 `--carry` 可以要求多份同名物品，只统计已选猫穿戴及背包。双端用 `--other 类型 名称` 指定客机目标，并可选 `--act` 及 `--preference`，默认 `alley normal`。没有可证明的匹配时返回 `INCONCLUSIVE` 和退出码 2。
- 客机可独立使用 `--guest-gold`、`--guest-food` 与重复的 `--guest-carry`。多次 `--different` 表示每项都必须有可核实的差异。比如上例在两端都能选择小巷时，要求进度和所选猫的穿戴均不同，且客机至少有 5 份食物。筛选后再次核对两份镜像与选猫组合。
- `save_templates.py pair` 的 `differences` 与选择结果 `agreement.differences` 使用同一判定。值为 `true` 表示观察到不同，`false` 表示在已解析范围内相同，`null` 表示证据不足。后两者都不能满足差异条件。
- `progress` 要求起始路线 `routes`、解锁职业 `classes`、解锁首领 `bosses`、到访及普通通关 `journal`、已识别的职业待办及 NPC 目标 `tasks`、允许的进度标记及计数 `flags` 中至少一项不同。各项可单独筛选。未解码的任务不推定已经完成。
- `day`、住宅金币及食物 `resources`、所选猫穿戴 `gear`、背包 `backpack`、仓库 `storage` 分别判断，均不单独证明任务进度有别。使用同次双住宅解析的精确物品记录和重数，穿戴还核对各槽组合。忽略选猫顺序和库存排列。物品字节有差异不代表原版战斗效果一定不同。
- 规划的 PASS 表示得到了计划或通过筛选的模板。仍需逐步进行实机验证。切勿以覆盖正式存档的方式试用。

## 两台电脑的 Steam 观察包

```powershell
cmake -S . -B build_inspect -A x64 -DMGMP_BUILD_TESTS=ON -DMGMP_LIVE_INSPECT=ON -DMGMP_LIVE_CONTROL=OFF
cmake --build build_inspect --config Release --target test_station_update
ctest --test-dir build_inspect -C Release -R '^test_station_(guard|update)$' --output-on-failure
python tools/automation/kit.py
```

只在干净的提交上打包。生成器只写本地 `build/test-results`。它校验文件列表、二进制中常见路径、控制端点、只读配置和解压后自检。归档附带对应源码链接、许可证和逐文件摘要，不包含个人资料或正式版更新开关。不能把运行后的目录重新打包。

在两台 Windows x64 电脑上分别解压到新目录，用两个已授权的 Steam 账号。各自关闭游戏，首次核对[下载包](../../tests/kits/README.zh-CN.md)的 SHA-256。旧版没有 `mgmp_test.exe` 的目录需另行保留，首次使用新版请重新解压一次。以后双击 **`mgmp_test.exe`**，它先验证签名、检查并安装新版，然后启动 `mgmp_station.exe`。工作站沿用预检与备份，限定 1.1.21239，要求 VERIFIED 和 LAB。核对两端的 `#` 序号、DLL 与加载器摘要完全相同后选择是。等待第二次提示确认本轮进程、DLL 及只读主菜单，才可以进入游戏选择 1 号测试副本。如超时或出现 STOP，切勿在迟到的游戏中选档。按[双机联机流程](../../STEAM.zh-CN.md)从住宅创建 Steam 房间并批准可信同伴。

观察器不会代替玩家操作或关闭游戏。请在有人值守时运行，90 分钟内正常退出。届时核对正式存档并保存本端摘要，90 分钟观察上限不延长游戏或网络超时。本端摘要只会标记 FAIL 或 INCONCLUSIVE。即使连接已断开，也会在 `diagnostics` 保留首次观察到的中止、HALT 或不一致、之前最后一个已连接采样和最后一个战斗检查点。采样可能漏掉快速经过的回合，不能证明双方已同步。保留两端原始日志在各自机器上，不公开报告中的个人信息。

### 测试版启动更新

- 仅访问 GitHub 固定的 `test/p57-live-inspect` 清单与清单签名指定的提交。优先使用 raw，连接失败可走 GitHub API。无需 Git、Python 或 Codex，不会访问正式更新源。没有后台服务，游戏或监测器运行时拒绝更新。
- 用测试专用公钥验证清单、整包和逐文件摘要。只替换七个固定的发布文件，保留原启动器、`mgmp.json`、测试副本、日志和本机报告。更新前将待替换文件备份在 `station-update-*/previous/`。如替换中发生错误，回滚已替换文件并停止。中途断电后请重新运行启动器，保留备份。
- 连续测试的新版安装在两个游戏轮次之间进行。只接受双方刚刚确认的更高序号，固定测试分支返回其他序号时停止。使用新目录逐一校验九个签名成员，最后写入收据。目录冲突、部分下载、篡改及用户停止均不复用半成品。原启动器及工作站在本轮保持原样，下一次独立启动时走正常更新。
- 已安装的签名清单是 `station-installed.json`。已读到新清单但验签或下载校验失败时不会启动。无法获取清单时，只有完整通过上次签名清单校验的安装才可手动选择离线使用。仍须确认另一端版本一致。
- 自动化使用 `mgmp_test.exe --check`（只检查，相同 0、可更新 3）或 `mgmp_test.exe --update-only`（安装或已是最新 0）。两者都不预检、不启动游戏，失败 1，未知参数 2。PowerShell 可用 `(Start-Process .\mgmp_test.exe -ArgumentList '--check' -PassThru -Wait -WindowStyle Hidden).ExitCode` 取退出码。

维护者在专用分支提交并推送已验证源码，再用上面的命令生成归档。仅提交归档和包说明并推送，让该提交的直接父提交指向对应源码。随后在具有测试签名权限的本机执行下例（序号须比上次大）。脚本只输出到本机结果目录，使用单独的 Windows 当前用户不可导出密钥。测试通道的公钥固定在初始启动器中，变更信任根需另行核验和分发。不要提交私钥或将本机运行目录打包。

```powershell
python tools/automation/station_channel.py --serial 1
build_inspect/tests/Release/test_station_update.exe --verify-channel build/test-results/station-1.json tests/kits/p57-r1-lab.zip
```

确认校验通过后，将清单原样复制为 `tests/kits/p57-r1-lab.json` 并提交到测试分支。清单生效前，既有安装仍指向上一份已签名的归档。发布后在独立目录实测 `--check`、`--update-only` 和二次检查。

### 配对版工作站

两个游戏使用各自有权限的 Steam 账号。两端保留 `mgmp_test.exe` 启动更新。签名包仍采用原来的只读配置。只在本轮明确启用配对时，工作站才在本机用户目录创建独立部署，生成临时控制配置并以它为根目录执行原预检。仍须核对 VERIFIED、LAB、游戏版本、DLL、进程和主菜单。主菜单确认后移除临时配置。正式存档、测试副本、备份、原始日志互不传递。

开发机驱动将本轮本机密钥放入子进程环境并通过管道启动 `mgmp_station.exe --pair-host`。通过预检后选择启动，确认复制一次性邀请。核对码只用于确认双方持有同一份邀请。请勿把邀请存入聊天、脚本或报告。客机运行原有的 `mgmp_test.exe`，默认选项“否”保持只读。选择“是”才会读取配对邀请。确认双方的工作站序号、DLL 摘要和核对码一致后启动。无需在客机部署开发工具。

每次配对有独立的进程、工作站、控制密钥和测试副本。仅限可信同伴。命令通过本轮配对专用的 Steam 消息通道发送，支持范围与停止条件见[配对通道](../MGMP-CTL.zh-CN.md#配对通道与开发机-cli)。游戏完全退出时不能继续收发 Steam 消息，应保留两端已有的诊断。

发布配对版须显式添加 `--pair`。生成 ZIP 和签名索引仍应分为两次提交。不要修改默认配置、稳定启动器或正式更新源。

```powershell
cmake -S . -B build_pair -A x64 -DMGMP_BUILD_TESTS=ON -DMGMP_LIVE_INSPECT=ON -DMGMP_LIVE_CONTROL=ON -DMGMP_LAB_PAIR=ON
cmake --build build_pair --config Release --target test_station_update test_ctl_observer test_pair_link test_station_rpc mgmp_ctl
ctest --test-dir build_pair -C Release -R '^test_(pair_station|pair_link|station_rpc|station_update|station_guard|ctl_live)$' --output-on-failure
python tools/automation/kit.py --pair
# 在推送归档之后，使用新的递增序号生成清单
python tools/automation/station_channel.py --pair --serial $nextSerial
```

### 连续测试与重启

从第 4 版起，双方可以在一次有人值守的测试中多次重启游戏。开发机先编译匹配的配对版工具，`$kit` 仍为本机原有签名安装目录。

```powershell
python -B -u tools/automation/paired.py --kit "$kit" --goal menu --interactive --continuous
```

客机只需打开原有的 `mgmp_test.exe`，接受本次邀请。两端确认 VERIFIED、LAB、包序号、DLL、加载器摘要及同一核对码，阅读并同意连续模式的范围。两边的工作站应始终保持打开。每端从自己的首次启动开始最多 90 分钟，换轮不续期。结束、崩溃或超时后必须重新配对。

| 每行输入一条 | 工作站和游戏的响应 |
|---|---|
| `{"cycle":"status"}` | 重新核对两端，显示当前轮次、签名序号、归档提交、上一轮退出情况及较短的剩余时间 |
| `{"goal":"home"}` | 仅在刚建立的主菜单检查点载入两端的本轮独立副本 |
| `{"cycle":"restart"}` | 双方确认，正常关闭本轮实例。使用同版新目录、新副本及新凭据预检并启动，在两个主菜单暂停 |
| `{"cycle":"update"}` | 使用开发机检出分支的新版清单，要求两边工作站各自从指定通道取得同序号签名包。当前已是最新版时保留本轮 |
| `quit` | 协商结束并正常关闭本轮测试游戏。也可在任一端点击“结束连续测试”中止 |

每轮都先核验签名、Steam 账号、游戏、备份和本轮副本。游戏关闭时没有 Steam 消息通道，工作站在内存中保留首次配对。重新接通后核对同一对端、归档提交、轮次和退出证明。无后台服务、开机启动或局域网控制端口。请等待换轮成功后再发送新操作。回执缺失、进程不明、存档变化、无法关闭或版本不一致时停止并保留现场。不能在上一轮未决时重发命令。主动中止时需核对另一端也已退出。

工作站在连续模式下只读检查本机 Steam 的应用状态，要求已安装、没有更新、启动前未运行，在主菜单确认已运行。换轮时先等 Windows 确认退出及正式档一致，再等 Steam 连续报告空闲两秒。30 秒内不能核实就结束，期间可主动停止。若老版本启动过快出现“游戏已在运行”，关闭错误提示并结束本次测试。所有加载器和之前的进程都退出前不要手动重复启动。

第 6 版起，若换轮后客机先到主菜单，仅当发送给上轮已核实房主的空握手得到 Steam 本地连接超时（返回 3 或 35，状态 5，原因 5003），才允许按 [Steamworks 消息接口](https://partner.steamgames.com/doc/api/ISteamNetworkingMessages) 重新发起该握手。初次配对、正式连接后、远端关闭、身份不匹配、游戏操作均不重试。换轮等待仍受 5 分钟邀请期和本轮总时限约束。连续工作站本机报告的 `pair.transport` 记录握手重试次数及最近一次发送失败的帧类型、返回值、状态和原因码。全零只说明没有记录到发送失败。

在这版 Steam 客户端上观察到，原版游戏在存档目录生成的 `mx*.sav` 工作镜像也可能被 Steam 云同步。本地正式档字节比对仅检查正式档，无法证明没有云端写入。工作站不关闭同步、不删除镜像、不还原正式档。

`round-001.json` 等文件记录每轮的原始结论。`summary.json` 的 `status` 表示当前轮，`session_status` 汇总全程，驱动退出码反映全程最严重的结论。末轮关闭只能通过本机回执与各端本地报告核实，不能用新主菜单或房主单边退出代替客机退出证据。

### 两台电脑一条命令进入整备

两边都应已具备签名启动器。开发机在测试分支构建配对诊断目标后执行下例。`$kit` 指向原有的已签名工作站目录。驱动验证启动器、执行签名更新，并要求安装清单与当前测试分支的归档清单一致。客机只打开 `mgmp_test.exe`，按上节核对并接受邀请。启动时仍需操作确认窗口。

```powershell
python -B tools/automation/paired.py --kit "$kit" --goal prep --interactive
```

`--goal` 还可选 `menu`、`home`、`boxed`、`room`、`classes`、`map`、`battle`、`turn`、`encounter`。从 `home` 开始时，可在交互会话中分别输入 `{"side":"guest","command":"cats list"}` 和 `{"side":"host","command":"cats list"}`，再用 `{"goal":"prep","guest":[1,2],"host":[1,2]}` 选择本轮名单。也可在启动时传 `--guest-cats 1 2 --host-cats 1 2`。省略编号时按名单顺序选择两端不重复的四只猫。每次装箱后和联机后重新核验。用于跨机比对的临时身份标记以本次邀请为密钥，只保留在本轮交互中。

`--goal classes` 从相同的双机流程继续，分别复核本端焦点和名单，保留已有职业。两端共用一份已选职业名单，优先给无职业猫选全队尚未使用的职业。房主先用客机没有的选项，同等条件按战士、医师、猎人、法师等顺序。只有可用职业不足时才允许两端重复，仍逐次检查本端按钮和分配结果。两端都到达仓库并取得稳定读数后才算通过。第 2 版只支持到 `prep`，使用新目标前两端均须升级到含整备命令的版本。

```powershell
python -B tools/automation/paired.py --kit "$kit" --goal map --interactive --close-host
```

`--goal map` 在仓库不额外分配装备。先由客机点击原版继续，核对两端都收到了该端的已验证出发名单，再让房主继续。如果需要选章或出现意外提示，停止发送操作。进入共同冒险后，两端各取得两个独立更新的静止地图样本，核对路线、出发数据、四只猫的身份和归属、节点顺序及当前位置。只在共同地图已核实后写入 `joint_map`。原始编号和地图种子留在本地。

新版配对诊断构建提供两个短场景。两端都需要支持地图选点和玩家回执，旧的第 7 包仅适用于先前的观察范围。

- `--goal battle` 从上述流程继续。要求两端在同一张静止地图上各获得两个新样本，核对直连节点的类型、编号和两次样本的稳定性。新工作站同时报告战斗以外的出口，命令只可选择战斗类节点。按节点类型、编号升序，在房主可用的按钮中选第一项。只允许房主发出一次选点命令。客机按钮可以禁用，但不能缺少相邻关系或显示节点已关闭。两端分别核验入战节点及地图摘要，再核对同一战斗的首个稳定玩家输入点。缺少合法直达节点时报告 `INCONCLUSIVE`。
- `--goal turn` 再执行一次结束回合，核对两端玩家回执与下一处稳定输入。日志中的 `joint_entry` 和 `synchronized` 分别表示共同入战与单次动作同步。短场景到达稳定输入点后即停止。恰好在最后一次结束回合直接回图时，转入下面的战后核验。失败、超时、证据不足后不会重发。

交互会话自行维护每端请求序号。输入 `{"side":"guest","command":"diagnostic summary"}` 读取客机诊断，输入 `quit` 结束驱动。单次配对的游戏窗口仍由测试员正常关闭，若传入 `--close-host`，则在结束前请求已核对的本地房主正常退出。驱动不操作来历不明的窗口。测试员须确认两端的退出和正式存档核对结果。

独立的 `build/test-results/pair-*/summary.json` 在每次写入指令之前与收到回执之后更新。`confirmed_commands` 包含房间操作，`player_actions` 只统计已核实的玩家动作，`dispatched_actions` 另含已经派发但尚未证实结果的动作。`PASS` 只覆盖所选终点和已确认的命令。关闭窗口、战斗和回合比对需要独立证据。工作站报告和原始日志留在各机，不得直接提交。

## 从命令行进入测试住宅

以下实机场景会实际操作游戏。与上面的观察构建分开配置。

```powershell
cmake -S . -B build_control -A x64 -DMGMP_BUILD_TESTS=ON -DMGMP_LIVE_INSPECT=ON -DMGMP_LIVE_CONTROL=ON
cmake --build build_control --config Release --target mgmp mgmp_loader mgmp_ctl mgmp_preflight test_ctl_observer
ctest --test-dir build_control -C Release -R '^(test_ctl_live|test_automation_lab)$' --output-on-failure
python tools/automation/lab.py home
python tools/automation/lab.py listen
python tools/automation/lab.py box
python tools/automation/lab.py prep
python tools/automation/lab.py prep-view
python tools/automation/lab.py classes
python tools/automation/lab.py launch
python tools/automation/lab.py turn
python tools/automation/lab.py preview
python tools/automation/lab.py targets
python tools/automation/lab.py targets-move
python tools/automation/lab.py confirm-move
python tools/automation/lab.py confirm-attack
python tools/automation/lab.py confirm-spell
```

- 每条实机命令独立运行，使用全新预检、独立配置、本轮随机密钥和一份已验证的测试副本。进入选档前检查主菜单自身的暂停和输入限制，启动时可能同时存在 Tutorial、Cutscene 和 PauseMenu。脚本通过原版 Play 按钮进入选档，只允许 1 号测试副本，经游戏已有的镜像重定向进入住宅。确认可读的测试住宅后返回猫咪数量。箱子尚未观察到时 `box_observed=false`，不能据此断言箱子为空。
- `listen` 继续从住宅创建本机 TCP 房主，按进程及端口核对系统监听地址是 `127.0.0.1`，仅在没有客机时断开。它只验证单端监听，不证明联机握手。
- `box` 从可出发的猫中按本地编号升序选择前两只。在邀请前逐只装箱、移回第一只、再次装入。每步独立核对箱内名单和猫卡归属，只有数量依次为 1、2、1、2 且身份完全相符才通过。报告仅记录数量。不能据此判定双方已准备或已经出发。
- `prep` 单端装入两只猫后点击原版出发按钮，若出现可验证的两猫出发确认则处理一次。读到可操作的原版整备页才算成功。报告中的 `dispatched_actions` 记录已发起的玩家操作，`player_actions` 仅计结果已核实的操作。确认按钮单独计数。
- `prep-view` 在单端进入职业页后要求至少两次观察一致，核对实际队伍、本地焦点和每项已分配职业，并至少一个职业按钮显示就绪。只记录数量及已识别按钮的就绪数。该场景不点选职业。
- `classes` 只选择两只可用的无职业猫，在原版职业栏依次选择战士 `Fighter` 和医师 `Medic`。需要切换时使用原版选择器，逐步核验实际职业分配。进入仓库并读到稳定的两猫名单、焦点和非空物品列表后停止。缺少合适的猫或职业时会报告阻塞。
- `launch` 重复上述流程，在仓库不额外分配装备，点击一次原版继续按钮。按观察到的结果将 `launch_checkpoint` 记为 `ActSelection` 或 `Map`。后一种情况要求仅有一次新回调返回和两个不同时间的静止地图样本。仅验证单端，遇到选章页停在该页。
- `turn` 复用 `launch`，在单端地图核实两个不同帧上相同的可点击相邻战斗节点。按类型和节点下标升序取第一项。观察到原版进入同一节点和两次新鲜的本地输入后，点击一次结束回合，核对玩家回执。本场序号和原生应用计数只在本端有效。场景未到、没有可用战斗节点或缺少玩家回执均不能通过。不会自动重复结束回合或进入第二场战斗。
- `confirm-move`、`confirm-attack`、`confirm-spell` 各在一份新的单机隔离副本尝试一次对应操作。使用两个新鲜读数中一致的列表、可用按钮和同一技能。绝对格优先距离最近的候选，方向取原版顺序第一项。成功须有本次请求的 `last_player` 原生应用回执。只验证输入和应用，未测命中、伤害及联机同步。
- `targets` 与 `targets-move` 分别选普通攻击和移动。沿用下述预览检查，在不推进当前请求的前提下要求两次不同时间的原版候选列表完全一致。`target_check` 只记录原版模式和候选数。未取得可靠列表则为 INCONCLUSIVE，真实空列表允许记录数量 0。两者都不提交行动。
- `preview` 复用同一条入战路径。等到本地玩家两个不同时间的输入、技能槽和按钮绑定一致，按普通攻击、移动、法术、额外技能的顺序挑选一个可预览且尚未选中的技能。同类按槽号升序。只点一次。要求新一帧的预览与所选技能吻合，角色、请求、战斗检查点、队列、原生应用和玩家回执保持不变。报告将点击记入 `operations`，预览单独记为 `skill_preview`，不计入玩家行动。不会确认目标或结束回合。技能栏无法验证时不点击。
- 仅对脚本自己创建且仍符合进程、生成时间和模块路径检查的客户端发命令。遇到拒绝或超时立即停止发命令，正常关闭本轮客户端，核对正式档，撤下临时控制配置。只记录白名单场景和结果。完整原始文件保存在忽略目录。详见[控制协议](../MGMP-CTL.zh-CN.md#独立测试操作)。

启动超时后若 Steam 在本轮明确等待用户确认另一会话，且观察窗内未创建进程，`lab.py` 返回 `BLOCKED / steam_other_session_prompt`。工具不确认弹窗、不重试、不关闭其他会话。仅见阶段名称或旧记录时不作该归因。此情形不能按着色器延迟处理。

## 一条命令到职业选择页

先在 `build_control` 编译 Release 的 `mgmp_ctl` 和 `test_ctl_observer`，实机模式还需要同目录的操作版 DLL、加载器和预检工具。以下两条命令各执行一次模拟双端测试，不启动游戏。

```powershell
python tools/automation/duo.py --mode fixture
python tools/automation/duo.py --mode fixture --direct
```

- 默认读取 [prep.json](../../tests/scenarios/prep.json)。`--scenario` 可指定同结构的 JSON。只接受版本 1、终点 `ClassChooser`、章节 `alley/desert/lab` 和偏好 `normal/hard/crazy/impossible`。没有共同解锁的选项会停止测试。`--direct` 只用于模拟双方都仅有第一章的情况。
- 两个模拟进程使用独立的合成存档和密钥，启动只读取端口，后续均经过 `mgmp_ctl --live` 和 `--control`。先按本地编号从两份住宅名单中找出永久身份互异的四只猫，再逐只核对装箱结果。建房后按 PID 验证系统回环监听，再加入并在双方核对会话、四只猫的身份与归属。房主就绪后等待客机观察到，再由客机就绪。有投票时核对新一轮提案后才接受。双方进入可操作职业页且约定路线一致才算 PASS。
- `python tools/automation/duo.py --mode real` 只使用原版启动入口，两份受控配置均先离线启动。只有本轮两个经过验证的真实进程都到主菜单后才会选择测试副本。已知本机同路径二次启动受 LAB-001 限制，失败将保留 BLOCKED，在没有新的启动条件时无需重试。脚本不会混用或改用模拟端。
- 每轮写独立的 `build/test-results/lab-*/report.json` 并输出 JSON。退出码 0、1、2、3、4 分别表示 PASS、FAIL、BLOCKED、INCONCLUSIVE、NOT_RUN。玩家操作按执行侧计数，建房和加入单独记录。报告不含进程号、账号、密钥、猫名、身份值或会话编号。通过仅覆盖至职业页，仍无实战、职业应用、装备或地图证据。

## 混合端版本拒绝

```powershell
python tools/automation/mixed.py reject-build
```

此命令需要实机测试授权和 `build_control`。启动一份经过预检的真实房主和一个使用合成住宅的本机模拟客机。保持原有 HELLO、版本和资源校验。客机尝试加入一次。只有客机明确报告构建不兼容、房主自己也记录对应拒绝、没有接纳或握手完成记录、原监听仍在、正常断开和退出并通过正式存档比对才算通过。CLI 中的加入操作预期为 `failed`。运行模式为 `mixed`，PASS 仅说明这一负向用例通过。单纯断网、无法解释的超时或只收到对端拒绝均不能通过。

## 出发中止排查

`python tools/coop_trace.py <本轮日志> --json` 输出每个会话的 `issues` 和首次出现的日志序号。整备中收到对端取消为 `cancelled_during_departure`，本端出发装备未通过检查为 `departure_gear_rejected`，本端原版出发快照无法解析为 `private_start_rejected`。只有对方取消记录时，需要核对对端诊断。仅有一个方向、没有检查点或问题列表为空，都不足以确认联机通过。

开启诊断的测试副本在出发校验拒绝物品时提供 `gear_rejection`。可从 `game status`、工作站首次异常或 `coop_trace.py --json` 查看。缺少此字段时不能推定具体物品原因。校验规则和错误返回保持不变。

- `cause` 的 `missing` 表示未发现可用同族来源，`spent` 表示匹配副本已分配给先前的槽位，`variant`、`fields`、`condition` 分别表示仅找到变体、字段有差异或磨损不同。
- `dest` 为本端猫的索引 0 或 1，2 表示背包。`slot` 从 0 开始。`sources` 按位表示仓库 1、背包 2、首猫 4、次猫 8。`remaining` 为未分配的同族候选数。
- `diff` 为最接近候选共同的差异位，`also` 表示仅部分候选具有的额外差异。变体 1、前缀 2、剩余次数 4、元数据 8、来源 16、排序 32、任务标志 64、磨损 128。仅排序变化时校验仍可通过。
- `grants`、`used`、`fresh` 记录背包同名赠送额度、已用额度及是否符合原版新赠品特征。无物品名称、角色标识或存档内容。
- 当仅有一个剩余同族候选，差异限于状态末字节及可选排序字段时，诊断同时给出 `wear_from`（住宅）、`wear_to`（私人出发）和 `same_slot`（同一只猫的同一穿戴槽）。数值范围为 0 至 255，背包的 `same_slot` 始终为假。旧日志、歧义来源和其他差异不会补猜数值。仅凭字节大小无法判断磨损程度。

## 双端战斗输入点检查

两端使用第 7 版或更新的签名工作站。在交互驱动里，先用两端 `game status` 确认战斗场景和等待输入。每次只发送一行 JSON。

```jsonl
{"side":"host","command":"game status"}
{"side":"guest","command":"game status"}
{"battle":"sync-check"}
```

同步检查只请求 `battle status`。只在双方战斗编号、回合和累计玩家应用数相同、均处于玩家输入等待、无待处理动作且各端应用数等于两边发送之和时比较。哈希、队列深度、名单、控制方、输入角色、本场原生应用数和最近原生动作均须相符。两次读取须分别看到两端的原版输入轮询向前推进，且各端自身的请求号保持不变。两机本地计数器可以不同。

- 含 `player_base` 的新版工作站还需比较两端本场起始计数和最近玩家回执。任一端缺少同序号的决策与应用对应关系时不通过。跨机比较不包含本地请求号。旧版双端样本仍可复核原字段。
- `PASS` 只覆盖此输入点。报告按战斗编号与回合去重。应用数包含双方动作，发送数只含本端动作，均为整个联机会话累计。原生应用数可能包含 AI。驱动的玩家操作数只记录已确认的命令。
- `INCONCLUSIVE` 包括缺少记录、观察过期、战斗或回合不同和动作尚未结算。不要根据此结果自动操作。先检查原因，必要时只重新读取。
- `FAIL` 时冻结写入，保留 `last_agreed` 和 `first_divergence`，再各取一次诊断。交互驱动仍可正常结束工作站。未核实的整场战斗继续列在未覆盖项中。

### 只选择一次技能

第 8 版开始，完成共同地图检查后，调用 `{"battle":"sync-check"}`。仅当双方均能确认技能槽、只有所属端报告可用按钮并且当前请求尚未使用，才返回 `skills` 和 `select_point`。从列表里选一个未选中的技能，使用刚返回的点号。

```json
{"battle":"select","point":"<select_point>","skill":{"kind":"attack","index":0}}
```

- 执行器再次检查两次双端读数，只向所属端发一次按钮请求。两次新读数都要显示所属端选对技能，另一端没有预览，各自的输入请求、发送和应用数、原生记录及回合边界未变。任何派发后的不确定结果都冻结写入。
- LAB-017 只对已选中技能按钮从 `cooldown` 变为 `available` 的情况补读一次双端状态。必须验证两次均为正确的原版预览，除此按钮和帧号外没有变化。保留冷却样本供离线重验，最后两个新样本仍须严格一致。不得再次点击。若出现另一个差异或没有第三次样本，则停止。
- `skill_preview_confirmed` 仅计入 `confirmed_previews` 和 `confirmed_commands`，不计入玩家行动、新回合或同步行动。选招与结束回合互斥，同一请求再次读取也不能重复点击。保留新的 `action_point` 供后续原版操作单独核验。预览中的坐标和方向不能证明目标合法。
- 本机执行 `python -B tools/automation/battle_sync.py summary.json --last-selection` 从点击前后的双端读数重算最近一次选择。该场战斗离线核验回图时会逐条复核所有选招命令。

### 确认一次已选目标

第 10 版起，预览已确认且两端仍在同一次输入等待，所属端的原版列表和按钮也稳定时，结果增加 `confirm_point`、`confirm_skill`、`targets`。若仅还在冷却，可再做只读 `sync-check`。从新鲜 `targets` 中选一项，不修改其三个整数。

```json
{"battle":"confirm","point":"<confirm_point>","target":{"mode":1,"x":1,"y":0}}
```

- 目标必须匹配上一条成功的原版选招命令。仅有界面预览、合法目标或回放旧点号不会获得授权。驱动再次读取两个稳定样本，工作站核对原点和完整列表，原版输入线程核对本次查询。派发后不重试。
- 工作站返回经过核实的本端目标与方向，两个客户端还要分别确认发送、应用、原生计数和当前玩家回执。下一次稳定输入合格才会记录 `ability_applied_both`。同回合内不增加已比较回合数。直接回图则必须通过终局回执和共同地图验证。
- 用 `python -B tools/automation/battle_sync.py summary.json --last-target` 离线复核最近一次仍有后续输入的确认。若最后一击直接回图，使用 `--last-return`，同时核对本场所有选招与目标确认。

### 读取进行中的配对报告

读取 `summary.json` 后立即关闭文件，再解析内容。Windows 读者可能短暂阻止旧文件被替换。执行器只会对同一份已写完的临时文件重试改名，最多 5 次，绝不重发游戏操作。若持续失败，停止本轮并保留 `evidence_error` 的阶段与错误码。以执行器退出结果和正常关闭后的报告为准。如果输出 `summary_recovered`，应查看同目录的 `summary-recovery.json`，原文件可能只包含更早的检查点。

### 有限步数的测试玩家

#### 一次运行到首战后共同地图

两端使用第 11 版或更新的签名配对工作站。按前文准备隔离副本和 `$kit`，开发机运行下列命令。客机照常打开 `mgmp_test.exe`，更新并同意连续测试。必须有人值守，逐端核对 VERIFIED、LAB、版本、摘要及配对码。任一端都能中止，最多 90 分钟。

```powershell
python -B -u tools/automation/paired.py --kit "$kit" --goal encounter --continuous
```

- 两个主菜单开始，复用四猫整备、共同地图和首战选点。固定策略种子 57，最多 64 次玩家决策。第 2 至 4 次和第 7 次起允许尝试技能，每端至多一次。启用下文的战后升级核验，最多四次。首战回图即停止。
- 自动复核完整战斗记录和双方实际操作。达到步数上限、只有单向操作或缺少证据都不能通过。出错后停止写入并保留诊断。默认在本轮结束后协商正常关闭双方隔离实例。加 `--interactive` 可留在交互界面核查，输入 `quit` 正常结束。
- `summary.json` 和本轮归档的 `policy_audit` 包含策略复算结果。用下文的 `--last-policy` 可以独立复查。成功要求双方回到完成本节点的共同地图，胜负、个人结算和额外配装仍需单独取证。

#### 按段运行

第 10 版及以上的配对工作站，从已确认四猫共同地图和本场战斗输入的 `--goal battle --interactive` 会话开始。建议第一个决策只运行一步，检查 `summary.json` 的 `battle_policy` 后再继续。

```json
{"battle":"auto","limit":1,"seed":57,"spells":false}
```

- `limit` 为 1 至 64，限定本次调用最多确认的战斗行动数。不会自动选下一个战斗节点。达到步数时保留 `INCONCLUSIVE / action_limit`，单步通过不表示整场成功。新输入或工作站停止时不继续下一步。输入 `quit` 可要求正常收尾，已经发出的操作仍须先核对回执。
- 每步从双方同一稳定输入点开始，在所属端按页读取同一回合的名单。只考虑在场、有生命、位置可读且使用普通或模式 AI 控制器的角色。控制器分类不证明阵营。该策略适用于已知的基础遭遇，遇到友军 AI、召唤、阵营转换、复杂范围技能时应单独设计场景。
- 普通攻击要求相邻 AI。没有相邻目标时尝试靠近，无法行动时尝试结束回合。可选 `spells=true` 时，每端在本场首次可用且无相邻普通攻击优先的决策中尝试一次法术。攻击和法术只确认原版候选中与目标格匹配的选项，方向按原版起点计算，排除自身格和已知同伴格。没有匹配候选或回执时停止。旧记录的 `available_attack` 只用于还原当时的选择。策略暂未利用远程普攻射程，AI 身份也不能证明敌对关系。
- 策略自己的随机源只处理同分候选，按 `seed` 加报告中的 `step` 复现。每条记录包括玩家、目标依据、候选数量、提交参数和实际回执。`ranking.boundary` 是回合边界位置，`ranking.basis` 区分原边界和刚确认的同角色移动，`ranking.tile` 仅用于排序。只有读到目标列表时才记录 `origin`，结束回合不声明当前位置。攻击是否命中仍需额外证据。工作站关闭后可用 `--last-return` 检查直接回图。

### 离线复核整场自主战斗

```powershell
python -B tools/automation/battle_sync.py summary.json --last-policy
```

- 使用本轮原始配对报告。只核对最近一次策略所在的战斗，从首条玩家输入逐步检查发起者、原版操作、目标、发送应用计数、AI 回合与最终共同地图。重算目标时用已记录的队友、AI 位置和生命等提示、策略种子及原版候选。无法由控制器类别证明阵营、命中或伤害。
- 输出 `verified_actions`、`coverage`、`compared_turns`。已确认的回执数与每端在本场战斗的实际发送数必须相符。终局必须能通过 `--last-return`。双向均有操作且整场核验通过才返回 0。若发现异常返回 1，缺证据、仍在战斗、从中途开始或只有一个方向返回 2。模拟报告仍标为 `fixture`。
- `--goal battle` 的 PASS 表示双方已到达已核验的首个战斗输入点。判断完整自主战斗请查看本命令的独立结果。返程个人结算和胜负仍须另外取证。

### P6 离线归档报告

在连续测试结束后，传入同一配对目录（含 `summary.json`、`round-001.json` 等）。第二种用法同时复核最后一轮的两份完整日志，房主在前。

```powershell
python -B tools/automation/encounter_report.py $pairedDirectory
python -B tools/automation/encounter_report.py $pairedDirectory $hostLog $guestLog
```

- 逐轮检查索引、版本绑定、关闭、正式档保护及异常，核对末轮和汇总。对每轮 `encounter` 重算策略、回执、回图与统计。前轮失败不能被末轮覆盖。仅输出末轮自主首战或首个未通过轮次的脱敏 JSON。退出码沿用 `strict_trace` 的 0 PASS、1 FAIL、2 BLOCKED、3 INCONCLUSIVE、4 NOT_RUN。
- `PASS` 限于归档能证明的共同回图和本机关闭。全程操作数由去重后的命令重算，战斗行动另需双向回执。模拟数据保留 `fixture`。未提供原始日志时 `two_raw_logs=NOT_RUN`，提供后必须通过严格复核，且战斗编号、回合数和双方逐条操作与归档一致。客机正式档、胜负和个人结算仍需另取证。
- `sampled_turns` 统计操作前后、技能预览和 AI 结算中实际采到的不同回合。`compared_turns` 统计工作站记录的双方确认回合，快速结算可能没有独立采样。同回合的 RNG 哈希、状态哈希和队列深度必须一致。归档内部矛盾报 `conflicting_turn_samples`。两份完整日志相互一致但与采样冲突时报 `archive_turn_hash`，通过 `replay.trace_turn` 和 `replay.trace_fields` 定位首个差异。此时先核对日志和归档来源，不能单凭该错误断定双方不同步。
- 复现时用 `replay.generation` 找到本机分轮文件，重跑报告核对 `canonical_sha256`（键排序、紧凑 ASCII JSON 的 SHA-256）。它用于匹配输入，不证明来源。用 `--last-policy` 复盘该文件。失败时按可用证据查看从 0 开始的首个未验证步骤、最后已验证行动回合、工作站记录的异常回合或日志差异回合。原始命令、身份标签、路径及日志留在本机。

### 玩家行动后的独立回合

两端应用了玩家行动后，下一个可操作角色可能还要等几个 AI 回合。执行器只在双方进入同一新回合、无玩家输入、上一条玩家请求及原生应用匹配、行动队列已清空且回合哈希、角色名单与控制权一致时记录 `action_evidence.resolutions`。两个客户端动画时刻的原生应用总数可以不同。在下一个玩家输入或终局仍需完整核对，不能用中间回合代替玩家回执。

每次等待下一个逻辑检查点仍限 10 秒。只读采样、同回合动画、单端进展以及超过期限的证据都不算新检查点。每条命令最多记录 32 个中间回合。遇到异常时停止操作，保留已有证据。离线 `--last-return` 会重新检查所保存的中间回合。

### 一次结束回合

新版两端工作站与本轮驱动完成 `joint_map_verified` 后，等待战斗输入并执行 `{"battle":"sync-check"}`。只有双方都记录过本场第 0 回合、能够核实玩家回执且唯一所属端的原版按钮可用，才会返回 `end_point`。将其作为字符串原样填入下一条命令。例如下面的占位值无法直接使用。

```json
{"battle":"end-turn","point":"<end_point>"}
```

- 驱动重新读取两个新样本，要求上次请求仍有效，自己选择主机或客机。每个输入点至多发送一次。直接在交互界面输入 `side` 与写命令不能跳过检查。
- 仅当所属端发送数加一、另一端发送数未变、两端应用数各加一，并且两端各自的 `last_player` 正好对应发送前的本地请求号、角色、回合、归属和类别，下一稳定输入点也一致时，返回 `end_turn_synchronized`。最后一次原版应用可能已经是 AI 行动。仅有本端成功回执会计入 `player_actions`，但不会计入 `synchronized_battle_actions`。
- 发送后遇到异常或超时冻结写入，保存 `action_error`、上一次一致输入及两端诊断。缺少最终玩家回执时，即使两端已回地图也只能判证据不足。若这次输入使双方直接回图，沿用原来的等待截止时间，转为检查终局回执。

已有两份本地 `summary.json` 时，可在每次两边均读取过 `battle status` 后先另存，再重算。其他命令可能替换最新样本。两份记录必须来自同轮工作站。只给一个文件时仅比较静态样本，不确认轮询推进。退出码 0 表示该项通过，1 表示发现异常，2 表示证据不足。原始文件只保留在本机。

```powershell
python -B tools/automation/battle_sync.py first.json second.json
```

### 从工作站核实一次已发生的操作

两端需要能报告 `last_player` 的诊断版。先做 `{"battle":"sync-check"}`，保留返回的 `action_point`。所属端通过游戏正常操作一次，等双方重新进入玩家输入点后，在交互驱动里复核。下一条示例的点号需替换为本轮返回值，动作参数取自本次预期。

```json
{"battle":"verify-action","point":"<action_point>","expected":{"kind":"ability","skill":{"kind":"move","index":0},"target":[3,5],"direction":[-1,0]}}
```

- 此命令只发 `battle status` 读取请求。预期操作留在本地用于比对。成功后换发新的 `action_point`，旧点不能重复计数。未观察到动作可重查原点。发生冲突时冻结写入并采集诊断，停止继续操作。
- `observed_abilities` 只计 `verify-action` 复核成功的外部操作。驱动派发按端和请求号去重，双端同步按战斗和玩家应用序号去重。原版回执、AI 或状态效果的应用次数不能叠加到玩家操作数。
- 同端同请求号的完整记录一致时，派发统计只计一次。内容或类型冲突时，该编号全部排除，保留原始记录，冻结操作并报告 `conflicting_request`。离线复核仍检查原始回执顺序及唯一性。
- `last_observation` 保留最近一次能力核验的双端读取，仅限本机。用 `python -B tools/automation/battle_sync.py summary.json --last-observation` 重算。`observation_source` 为 `driver`、`external` 或 `unknown`。旧档的观察数可能包含自动确认，只有能关联唯一命令和回执时才归入驱动派发，缺少来源证据时保留未知。

### 离线复核一次玩家操作

在一次操作的前后分别完成 `{"battle":"sync-check"}`，在下一次操作之前各自另存该轮的 `summary.json`。准备只含期望操作的 JSON 文件，坐标和方向为两个有符号整数。下面用普通攻击举例。

```powershell
'{"kind":"ability","skill":{"kind":"attack","index":0},"target":[5,2],"direction":[1,0]}' | Set-Content -Encoding ascii expected.json
python -B tools/automation/battle_sync.py before.json after.json --expect expected.json
```

- `--expect` 仅复核回执。不会连接工作站、发起攻击或判断目标合法性。支持 `move`、`attack`、`bonus` 的 0 号槽与 `spell` 的 0 到 63 号槽。结束回合使用 `{"kind":"endturn"}`，仍要求先前按钮可用且回合前进。
- 要求同一工作站轮次，每份报告都含两次稳定读取，且两组轮询没有重叠。双方须确认技能槽和实际动作，核对所属端发送数、双方应用数、各自的原始请求号、目标格及方向。行动预览或仅一端发送成功不能代替这些证据。
- `ability_applied_both` 表示两端均应用了这次玩家操作。若新请求仍在同一回合，`next_boundary=not_observed`、`compared_turns=0`。本回合起点哈希不作为新操作之后的状态证明。后续还要比较下一个共同逻辑边界和完整日志。证据不足返回 2，回执冲突返回 1。

### 地图上的上一场玩家回执

从第 0 回合起观察到的联机战斗离开场景后，若锁步战斗编号仍相同、动作已经结清，地图上的本机观察可返回 `battle.previous`。配对工作站在已核实的 `map inspect` 里提供 `map.previous`。保留最后一次玩家决策及应用、最后一次原生动作、回合和计数。AI 反应可以出现在玩家动作之后。

该字段不含对象、当前位置输入或按钮授权。战斗状态仍是 `observed=false`，过期请求不能继续操作。新节点、联机中止、遗漏起始回合或不完整应用均不得沿用。单端的上一场记录不能证明两端已经回到同一地图。

### 双端战后核验

第 8 版及后续配对诊断构建支持在本轮已验证的共同地图输入 `{"battle":"enter"}`。它和 `--goal battle` 使用同一套选点与入战检查，成功才会保存本场的入口。双方已回图时，交互模式可用下列其中一条命令，只读取状态、地图和诊断。若结束回合自动转入战后核验，无须再次执行。

```json
{"battle":"return-check"}
```

如果最后一次是在游戏内正常选择技能，从最近一次一致输入起只操作一次，保留该次 `action_point` 并提交精确预期。没有预期时仅确认整场回图和计数，不声称执行了特定技能。

```json
{"battle":"return-check","point":"<action_point>","expected":{"kind":"ability","skill":{"kind":"attack","index":0},"target":[3,4],"direction":[-1,0]}}
```

1. 两端都要有同一战斗的入场和稳定输入记录。战后分别取得两次新鲜地图帧。出发身份、冒险标签 `journey`、路线、四猫及归属、地图摘要均须与原冒险一致。新位置必须是所选节点，且已实测该节点的原版完成标记。
2. 比对双端日志的入场和回图检查点、连续全量回合确认、归一动作标签及两个方向的收发数。核对 `map.previous` 的本场玩家应用增量、最后原生与玩家回执、无残留动作。指定预期时额外核对每一端对应的原请求号、发起方及唯一一次玩家应用。
3. 结果写入 `battle_returns`。缺一个方向为 `INCONCLUSIVE`，证据冲突时 `FAIL` 并冻结操作。`completed_battles` 统计已证明回图的场次，`bidirectional_battles` 统计其中双向覆盖的场次。`traced_player_actions` 与驱动直接发出的命令分开，已完成战斗的对比回合按日志计数，避免重复累计输入点。回图后旧操作点失效，可在同一地图选择下一处直接相邻的战斗。

在有完整相邻节点证据的构建上，`joint_map.direct_exits` 和最新一条 `battle_returns[].direct_exits` 区分战斗类与其余类型。节点编号和类型须跨端、跨样本一致。房主和客机按钮状态分开记录，`stable` 表示两次样本的按钮状态没有变化。关系错误时证据不足，集合不同时失败并停止操作。字段缺失表示旧记录没有足够数据，空数组才表示没有直连节点。这些字段不证明任务进度、关卡类型名称或可执行的非战斗动作。
4. `scope=battle_return` 的 `PASS` 仅证明本场到共同地图的同步和双向覆盖。人工操作可以没有驱动命令，但声明已同步的策略步骤必须有对应命令与回执。`encounter` 还要求命令和策略步数覆盖双方实发总数。整场自主战斗必须另经 `--last-policy` 从首步重算，不能凭回图成功认定。胜负、返家和私人存档结算仍须额外证据。原始双端读取及本轮标签仅保存在本机。

### 战后升级页

两端 `game status` 的 `scene=LevelUp`、`controllable=true` 表示当前需要处理原版升级选项。当前战斗已经离开且锁步证据仍有效时，`state.previous` 保留最后一场的回执摘要。此时没有可操作地图，不能把它当作 `map.previous` 的回图证明。未启用升级操作时执行器以 `level_choice_required` 停下，旧版本的 `PauseMenu` 不能作为升级依据。

第 11 版及以后，在本轮已进入的战斗中用下列交互命令明确启用升级。

```json
{"battle":"auto","limit":58,"seed":57,"spells":true,"levelups":true}
```

- 默认 `levelups=false`。显式启用后只处理本场战后原版升级。要求两端同一份已确认的战斗记录、原版最终应用、四猫成员与归属、同一升级对象、相同有序选项及两次独立更新。选择双方都可用的第一个按钮，仅向所属端发一次，不重掷。单场最多四次，每只猫一次。
- 每次选择后等双方原版回执，再比较下一次升级或共同地图。拒绝、超时、页面冲突或外部中断后停止。无法核验的额外选择窗口不自动操作。`confirmed_upgrades` 与战斗操作分开统计。运行 `--last-return`、`--last-policy` 会重算每个升级决定和战斗日志标签。

### 在本机重算已保存的回图结果

```powershell
python -B tools/automation/battle_sync.py summary.json --last-return
```

也可传入连续测试中对应的 `round-NNN.json`。只读取文件，不启动游戏或联系工作站。要求同轮标识、选猫归属、选点前两次地图更新、房主入场命令、双端稳定输入、回图后的两次更新和日志诊断齐全。终局结束回合另核对原命令的请求与回执。结果与两个存档位置的记录不符时拒绝通过。输出标明来源模式与 `offline_replay`，不计为新战斗。退出码 0 表示本项通过，1 表示证据冲突或故障，2 表示证据不足。该命令检查记录的内部一致性，无法鉴定外部提供文件的真伪。

连续测试正常交接后 `writes_frozen` 仍为真。仅当关闭前双方状态正常、两份诊断可用、工作站确认正常关闭、正式档校验无变化且本轮通过时，才接受已经结束的观察。早先缺少关闭前状态的冻结报告仍为证据不足。

### 从工作站读取最近一次战斗的回图证据

在原版升级页上，工作站只为有本场最终回执、屏障和归属已核实、无待应用动作且全部回合已确认的战斗提供 `action_receipt`。这个配对标签覆盖入场和战斗动作日志，不含回图检查点。完成回图后仍可核对同一个标签。只有完整的 `receipt` 才包含回图检查点，不能混用。

`diagnostic summary` 的 `diagnostics.trace.combat` 只跟踪本工作站当前部署的日志。先由待进入节点的共同检查点建立记录，检查原版入场、双方控制、屏障、从 0 开始的全量回合哈希与逐回合确认。跟踪每个玩家输入和后续原生应用，区分 AI 及反应。提交下一代无待进入节点的地图后，才具备回图条件。

- `complete` 只描述这一端。日志无故障、无积压、无未写完的行且证据完整时，已配对工作站才附加 `receipt`。标签只在同一轮配对内可比，覆盖两次检查点、入场、各回合实测值、按所有者归一的玩家指令和原生动作次序。角色名、地址、物品名、原始种子和日志行不参与传输。
- `turns` 与 `agreed` 分别为本场边界和完整确认数，`sent`、`received` 为本场发送和接收数，`native_applies` 包含原生反应。`issue` 非空、日志不完整或只有一端时不能认定通过。下一节点单独建档。工作站将每场记录限制在 16384 个回合及 4 MiB 归一数据内，超出后停止签发该场回执。
- 该摘要用于战斗中核对。会话关闭后的完整双端日志仍按下面的严格命令另行核对会话计数、原生回放、初始全员名单与控制权。

## 双端战斗日志严格判定

```powershell
python tools/coop_trace.py $hostLog --json
python tools/coop_trace.py $guestLog --json
python tools/diff_desync.py --strict --json --min-battles 1 $hostLog $guestLog
```

前两条用于单端排查。第三条要求每份文件只有一场完整联机会话，房主在前，覆盖 P57 原生装箱模式。默认至少完成一场战斗。省略选项时显示本机原始日志窗口，与严格 JSON 及 `net_test.ps1 -Summary` 共用判定和退出码。历史摘录只能帮助定位，不能单独证明同步。自动化只消费脱敏 JSON。结果的 `scope` 是 `paired_traces`，由调用方另行证明进程身份和实机、模拟或混合模式。

| 退出码 | 结果 | 典型含义 |
| --- | --- | --- |
| 0 | PASS | 同一版本、双方角色与控制表互补、屏障开放。每个战斗内从第 0 回合起连续，完整哈希和双方确认逐条配对，双向指令均有原生应用记录，结束计数闭合，并有共同地图检查点 |
| 1 | FAIL | 哈希、回合数、角色归属、发送接收或应用序列存在冲突，遗留输入、传输错误、HALT、MISMATCH 或崩溃 |
| 2 | BLOCKED | 文件不可读。参数错误也返回 2，由 argparse 输出用法 |
| 3 | INCONCLUSIVE | 未测量状态、缺确认或检查点、单向操作、会话未结束、无法归因的额外应用或样本不足 |

按战斗出现次序、战斗 ID 和局内回合配对。全局日志序号仅供各端回查。使用 `first_divergence`、`last_agreed`、`preceding_action` 和最多 40 个 `issues` 定位，`issue_count` 为实际总数。最后一次动作取自差异回合之前的房主记录。输出不带原始哈希、种子、名称或路径。

现有日志提供初始槽位、控制阵营和属性摘要，无法单独证明永久猫身份或所有 AI 效果。应用通过指令顺序、类型和目标与原生 APPLY 对照，另核对两端方向和 RNG。动作计数覆盖整个会话，强制行动可能产生额外计数。墙钟、单端退出、只看末回合相同均无法证明通关。返回地图要求双方战后确认同一代非零 RESUME 检查点且 `target=0`。`target=1` 表示待进入节点，不能用来证明回图。若有入场检查点，还要核对双方入场记录相同、回图为下一代且标识已更新。仅凭回图不推断胜负。玩家指令只匹配该端发出或收到指令之后的 APPLY。技能、装备、AI 和长期压力覆盖需要独立场景证据。
