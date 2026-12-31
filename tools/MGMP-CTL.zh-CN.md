# mgmp_ctl 游戏只读观察与双端模拟

在 Windows x64 上打开 PowerShell，进入解压后的工具目录。加 `--live` 可查询已经启动的诊断版游戏。不加该参数时使用双端模拟。两种模式都不会由命令行工具启动游戏。

## 用一个游戏客户端记录原版选章

1. 退出游戏，将 P57-R1 inspect-lab 包解压到新的可写目录，保留旧目录。若要沿用测试进度，在首次预检前把自己的整个 `mgmp-lab` 复制到新目录，已有同名文件夹时请勿合并或覆盖。新建副本会使用本机 1 号档。详见包内的 `STEAM.zh-CN.md`。
2. 使用支持的 Steam 版 1.1.21239，登录 Steam，运行 `mgmp_preflight.exe`。确认同时出现 **VERIFIED** 和 **LAB** 后再运行 `mgmp_loader.exe`。在游戏里选 1 号位进入测试住宅。可以先不建房。
3. 在同一 Windows 登录会话的终端查询。先用 `cats list` 找到本地编号，再把示例的 1 换成实际编号。手动放猫进冒险箱后查看队伍。

```powershell
.\mgmp_ctl.exe --live status
.\mgmp_ctl.exe --live --json cats list
.\mgmp_ctl.exe --live cat inspect 1
.\mgmp_ctl.exe --live party inspect
```

单机诊断版进入可操作的独立住宅时，`state.committed_home` 提供最近一次已提交测试副本的 `gold`、`food` 和 `sha256`。它与同帧猫咪名单来自同一份内存快照，可用于本机复核指定模板。读取不会触发写档。未经提交的界面变动不在本字段内。同一限制下，猫咪列表的 `saved_outdoor` 表示存档中房间名是否为空，`live_location` 独立标明活跃实体当前有区域 `assigned`、无区域 `unassigned` 或未能确认 `unobserved`。不提供具体房间名。配对工作站不提供这些数据。请勿分享原始存档摘要。

4. 在点击出发前开始采样，然后手动完成职业、装备和选章。下面的命令记录 120 条结果，每次读取结束后等待 250 毫秒，通常持续半分钟以上。记录可能含有猫咪编号，分享前请检查内容。

```powershell
.\mgmp_ctl.exe --live --json --watch 120 route status | Set-Content -Encoding utf8 .\route.jsonl
Get-Content .\route.jsonl | ForEach-Object { ($_ | ConvertFrom-Json).state } |
    Select-Object tick_ms, scene, act_active, stage, actual
```

### 怎样看结果

- `state.source` 为 `game` 表示游戏诊断版，为 `fixture` 表示测试进程。单机时 `stage=off` 只表示合作会话未开启。用 `scene` 看当前优先显示的场景，用 `scenes` 看各场景及其挂起状态。`act_active` 表示采样时有未挂起的原版选章页，采样间隔内的短暂页面可能漏掉。
- `last_start` 保留本进程最近一次出发回调前后的场景，`sequence` 随回调增加。时间以系统启动后的毫秒数计。回调返回时地图可能尚未载入。合作模式还提供 `act_seen`、`start_callbacks` 和双方约定的 `route`。难度 `preference` 仅代表约定。合作出发包验证后，`actual` 与 `peer_chapter` 才能分别用于核对两端章节。
- 住宅猫卡在 `data` 中。单机取最近保存的测试副本快照，合作取会话住宅快照。未保存的变化可能尚未反映。最多显示 128 只符合条件的猫，超出时有 `cats_truncated`。属性包括基础、成长、伤病，战斗中的临时效果未计入。单机尚未观察到箱子时没有 `local.ids`，此时空列表无法证明箱子为空。
- `state.local.ids=[]` 表示已确认空箱。首次放猫前，观察器遍历当前住宅的原始组件列表，核对只存在一个活动箱子、四个位置且均为空。缺少箱子、关联错误或有未确认的占用时不提供 `state.local`。没有字段不能据此开始自动装箱。
- `party inspect` 返回装箱或出发时的猫卡。合作整备期间可查看 `preview_job` 和 `preview_equipment` 等预览字段。每张卡的 `source` 区分住宅存档、装箱、预览和已核验的出发数据。进入战斗后这些字段不会跟踪战场变化。

### 自动化查询

单个观察端可自动发现。多个观察端用 `--live --pid 1234 status` 指定游戏进程。连续采样和交互会话锁定第一次成功读取的进程。`--watch` 支持 1 到 2400 次，省略查询时使用 `status`。`--live --json` 可从标准输入持续读命令，每行返回一条 JSON。指定单条命令或使用 `--batch` 时，查询失败返回 1。

游戏端仅通过本地单向管道发出快照，同一登录会话的其他进程也能读取。诊断版仅在测试副本、原生冒险箱和观察开关同时启用时开放接口。命令行工具在外部筛选数据，无法操作游戏或要求游戏存档。游戏和加载器仍按测试副本的正常流程读写。找不到观察端时会报错，不会切到模拟数据。

### 整备观察

```powershell
.\mgmp_ctl.exe --live --json --pid 1234 prep inspect
```

- 在可操作的 `ClassChooser` 或 `StorageItems` 页面，`state.prep` 提供本地队伍编号 `ids`、当前猫 `cat`、选择器猫 `selector_cat`、原版轮播索引 `selector_index` 和队伍数量 `count`。轮播索引可能为负。只有页面、选择器和按队伍长度折算的索引都指向同一只猫时 `focus_matches=true`。
- `prep inspect` 将 `entries` 和 `buttons` 放在 `data` 下。`snapshot` 放在 `data.prep` 下。职业项是 `job` 和 `assigned_to`，未分配时为 null。物品项是十进制字符串 `item`，不推断是否可装备。按钮给出已识别的绑定、同帧从零开始的条目序号和已读的状态与冷却条件 `ready`。原版仍可能拒绝操作。
- `trigger` 为 `press` 时按下即触发，为 `release` 时走普通点击流程。职业格与物品格在 1.1.21239 使用按下触发。另有按下回调时 `on_press=true`。无法识别触发方式时返回 `unknown` 且 `ready=false`。禁用状态、阻止输入、模式限制和冷却独立判断。
- 外部页面、不可读列表及切换中暂时缺失的队伍均不能当作空背包。用 `status` 或 `snapshot` 查看 `state.prep.observed` 和 `reason`。读取直接遍历实际组件列表，不刷新游戏缓存，不调用装备、切换、点击或存档函数。原始名单和物品编号只供本地使用。

### 战斗观察

```powershell
Get-Content -Encoding UTF8 .\queries.jsonl | .\mgmp_ctl.exe --live --json --pid 1234
.\mgmp_ctl.exe --live --json --pid 1234 battle status
.\mgmp_ctl.exe --live --json --pid 1234 battle actors
.\mgmp_ctl.exe --live --json --pid 1234 battle actions
.\mgmp_ctl.exe --live --json --pid 1234 level inspect
```

输入文件可写一行 `{"id":1,"command":"game status"}`，也可直接传入 `snapshot`。只有显式构建并开启观察的测试副本才会提供战斗信息。命令行仅筛选本地快照。

| 查询 | 返回 | 有效时机 |
| --- | --- | --- |
| `game status`、`battle status` | `state.battle` 摘要。观察不到战斗时为 `observed=false` 并说明原因 | 任意场景 |
| `battle actors` | `data` 为开战槽位、控制方、存活状态、血量、护盾、位置、朝向及可读时的被动摘要 | 当前战斗已观测到回合边界 |
| `level inspect` | `data.offer` 列出本机升级对象、选项类型、资源名及原版按钮可用性，`data.frame` 表示原版升级更新次数 | 双人独立副本，战后存在有效 `battle.previous`，升级页在最近 250 毫秒内更新 |
| `battle actions` | `data` 为最近的玩家输入等待、角色槽位、归属、本机是否走原版轮询、技能槽和请求编号 | 前台场景是 Battle，原版玩家输入等待在最近 750 毫秒内有更新 |
| `snapshot` | 同帧读取 `state.battle`、`data.actors` 和可用时的 `state.battle.input` | 自动化应优先读取此项 |

- 角色表记录的是第 `turn` 次边界（从 0 开始），包括场景物件。移除的角色保留槽位，召唤物未纳入起始表。时间与输入轮询的 `poll_ms` 分开。仅在 `membership_read`、`present` 和 `readable` 均为真时使用角色属性。缺少位置或被动时不要填零。
- 联机 `battle_id`、`rng_hash`、`state_hash` 和 `queue_depth` 直接复用该回合的锁步记录。只比较相同战斗、相同回合的有效测量。单端 `ordinal` 仅在本进程内计数，单机没有共同战斗 ID 或同步哈希。联机 `actions` 与 `agreements` 覆盖整个会话，`native_applies` 记录本场进到原生应用入口的动作，可能包含 AI 和被动，不能当作玩家操作数。
- `input` 只描述游戏最近一次请求。切换节点、暂停、停止轮询或出现 HALT 时不得据此操作。技能槽来自最近一次新输入请求，`slots_read=false` 表示列表可能不全。`legal_targets=null` 表示尚未取得合法性证据，不能当作没有目标或允许任意目标。初始槽位不代表永久猫身份，`cat_id` 只在当前角色可读时提供。
- `input.button_status=observed` 时，`buttons` 按槽位顺序列出本轮菜单中已更新且已核实回调的移动、攻击、额外技能和法术。每项包含 `skill.kind`、`skill.index`、`ready`、`reason`。例如 `{"skill":{"kind":"spell","index":1},"ready":false,"reason":"cooldown"}`。同名按钮按回调里的角色与技能对象区分，不按位置推断。未更新的按钮不列出，未列出不代表永久禁用。仅本端提供，超过 750 毫秒、角色不符或出现重复绑定时丢弃。可能直接提交行动的技能标为 `unsupported_target_mode`。按钮可用只说明当前可尝试选择，不能用于确认目标合法或技能已执行。
- `input.preview_status=observed` 时，`preview` 给出当前本端原版输入的 `skill` 槽、`target` 和 `direction`。同一 `request` 内悬停位置可以变化。切换到对方轮询、取消选择、归属指针不匹配或无法识别槽位时清空预览。预览不提供目标合法性、命中结果或玩家行动回执。工作站仅保留槽位和整数坐标，不传送名称或身份。
- 在已核验的 Steam 25143593 诊断版中，`input.legal_targets` 可给出当前预览槽的原版候选列表。例如 `{"skill":{"kind":"attack","index":0},"mode":1,"origin":[4,0],"values":[[1,0],[-1,0],[0,1],[0,-1]]}`。`mode=0` 的值为绝对格坐标，`mode=1/2` 为从当前角色格 `origin` 出发的原版方向。方向朝向空格或棋盘外也可能在列表中。列表不能证明目标存在、一定命中或行动已经应用。
- 只复制游戏正常生成的数据，不调用范围计算。本人轮询、同一技能、位置与下一次等待输入匹配后才可见。未收到新查询、非本端、切换技能、重复或异常条目、超过 256 项时返回 `null`。有效空数组表示本次原版列表确实为空。配对端只传回核验过的数字、技能类别与槽号。
- `last_apply` 的 `ability` 同时保留原始 `target` 和 `direction`。近战可使用自身格加方向，不能仅凭目标格推断实际命中对象。结束回合不附坐标。
- `player_base` 记录首回合边界的累计玩家应用数，未亲历首回合时缺失。`last_player` 只在本端观察到玩家决策、网络计数和原生应用三者对应时提供。它包含本端输入请求号、归属、回合、角色和应用序号。技能还包含槽位、格子和方向。连锁或 AI 可能覆盖 `last_apply`，不会覆盖已核实的玩家回执。缺失时不要按猫的归属反推。
- 双人战斗等待输入时，`input.end_turn` 给出原版按钮是否可用及原因。非本端轮询、未看到本轮按钮更新、角色不符、菜单歧义、按钮禁用或冷却均不可用。即使快照可用，实际操作仍须现场复核。只读查询不会点击按钮。
- 原始快照仅供本机排查。需归档时使用[脱敏严格判定](automation/README.zh-CN.md)并另记客户端来源。

### 从命令行等待场景并核对两端

在源码目录使用 Python 3.13。先按上文预检并进入游戏。以下命令相互独立，默认调用 `build_inspect/Release/mgmp_ctl.exe`，用 `--ctl` 可改路径。工具通过 `--live --json snapshot` 一次读取同一帧的 `state`、`data.party` 和可用时的 `data.cats`。原始快照含私有信息，脚本只输出筛选后的 JSON。

```powershell
python tools/live_check.py menu --timeout 15
python tools/live_check.py home
python tools/live_check.py boxed
python tools/live_check.py act
python tools/live_check.py map --timeout 300
```

- `menu` 等待未挂起的主菜单，`home` 等待住宅及可读的猫卡列表，`boxed` 等待住宅中至少一只本地猫入箱，`act` 等待当前选章页未挂起。检查完整场景列表，允许同时存在多个活动场景。
- 若要采集全程，在装箱前直接启动 `map`，然后手动装箱、选职业和装备、选章并出发。它要求首帧之后有新出发回调返回，且采到未挂起的地图。单机地图不证明已合队。超时、断开观察端、会话中止或回调序号跳跃都不会被判为成功。
- `events` 用首帧起算的毫秒记录变化，`active` 只列出检查范围内的活动场景。住宅列表或装箱数不可见时为 `null`。同样数量下猫卡变化也会标注 `changed`。合作预览阶段见 `preview`。这些时间表示首次采到变化的时间，无法据此确定游戏内部写入时间。
- `act=observed` 表示本轮采样或新回调前后捕获到活动选章页，单独挂起会标为 `act_suspended`。未观察到时为 `unobserved`，不能据此判定跳过选章。命令每次读取后等约 250 毫秒，超时默认 120 秒。多个实例用 `--pid` 指定，首次读取后锁定进程。默认要求 P57-R1 的 `game`，仅隔离测试使用 `--fixture`。成功返回 0，失败返回 1，参数错误返回 2。

两台机器都使用本次编译的诊断 DLL。双方各自在自己的机器运行一次 `joint`，在新出发的共同地图上停留至采样结束。用不同文件名保存，再将两份结果放到同一台机器离线核对。

```powershell
# 房主
python tools/live_check.py joint --timeout 300 | Set-Content -Encoding utf8 build/host.json
# 加入方
python tools/live_check.py joint --timeout 300 | Set-Content -Encoding utf8 build/guest.json
# 汇总端
python tools/live_check.py pair build/host.json build/guest.json
```

`joint` 要求本端已连接、进入冒险、地图活动、章节与约定一致，且双方各有两只已核验、身份互异的猫。输出的 `receipt` 用于比较会话、出发哈希、约定轮次、章节、难度偏好和四猫归属。它无法认证报告真伪，也不证明原版实际难度、后续战斗同步或当前地图文件内容。`pair` 只接受来源一致、角色互补、摘要相同的成功报告。报告和摘要留在本地，提交时只写脱敏结论。

### 核对当前地图

在两端各运行 `python tools/live_check.py shared-map --pid 1234`，把实际 PID 和输出文件分别替换成各自的值。按上文使用 `pair` 比较两份结果。两端都要使用同一种目标。新目标包含 `joint` 的条件，还要求地图位置已知、没有待行走或选中节点，连续两次地图更新的节点位置、节点类型与四个种子分量生成的摘要一致。两份相同的旧快照不能证明地图处于活动状态。单机和混合来源不参与这项双端判定。

`mgmp_ctl --live --pid 1234 --json map inspect` 返回 `state.map` 和节点列表 `data`。`snapshot` 将列表放在 `data.nodes`。标记的所在位置 `at`、移动目标 `next` 和选择 `selected` 采用从零开始的索引，`marker_read=false` 时都不可用。超过 512 个节点、地图暂停或连续 250 毫秒没有更新时拒绝提供节点列表。`combat` 只标识战斗类节点，`reachable=null` 表示可达性未知。节点内的 `last_entry_request` 只证明观察到原版入口，进入成功需要另看场景和战斗证据。

第 11 版起，诊断快照的地图和 `last_entry_request` 都提供 `entry_sequence`。它是进程内观察到的原版入场请求累计次数，选点前后应恰好增加一次。即使系统时钟的两次读数相同，也可以判断请求顺序。工作站还要核验时间范围、节点、地图和共同战斗输入。该计数仅供本地核对，不能跨进程直接比较。

地图静止、起点完成且出边可枚举时，`state.map.direct_count` 为直接相邻节点总数，最多 16 个。`direct_combat` 保留战斗类节点（类型 5 至 8），`direct_other` 列出其余类型。只读取原生出边、回指和按钮，不发起寻路。只有 `direct_status=observed` 且 `direct_count=0` 才能说当前没有直连节点。仅有旧版战斗列表时，其他出口未知。

每项包括 `index`、`type`、`ready` 和受限的 `reason`。回指无效、节点关闭、按钮未绑定、禁用或冷却等都有独立原因。`ready` 表示本机按钮状态。其他类型即使显示可用也只能观察，`map select` 仍限定战斗类节点。

## 独立测试操作

建议直接使用[有限时的实机流程](automation/README.zh-CN.md#从命令行进入测试住宅)。`--live` 仍然只读。额外的 `--control --pid N --json` 按行读取 JSON，要求显式的 PID 和正整数请求号。仅限启用 `MGMP_LIVE_CONTROL` 与 `MGMP_LIVE_INSPECT` 的本机测试版。默认 DLL 与只读诊断 DLL 都没有控制端点。

```jsonl
{"id":1,"command":"game play"}
{"id":2,"command":"game load-lab","timeout_ms":20000}
{"id":3,"command":"session host"}
{"id":4,"command":"session disconnect"}
```

| 操作 | 要求 | 成功依据 |
| --- | --- | --- |
| `game play` | 未连接的主菜单、原版 Play 可用 | 原版选档页可操作 |
| `game load-lab` | 原版选档页，镜像重定向钩子有效 | 住宅已加载，实际打开了对应测试镜像 |
| `box add` | 联机前的测试住宅，`cat` 为本地可出发的猫，在普通区域或已确认是未分配区域的成年室外猫，箱中不足两只，没有拖拽 | 原版接受放置，下一帧箱内精确包含请求的猫和原有成员 |
| `box remove` | 同一住宅中通过此接口装入的猫，原放置区仍在 | 原版接受回原区域，下一帧箱中其余猫不变 |
| `adventure prepare` | 测试住宅尚未联机，箱中两只已核实的猫 | 原版职业、物品或选章页已可操作 |
| `box ready` | 两端已联机，双方名单组成有效四猫指纹，当前一侧还未准备 | 同一会话、同一名单的本端准备标志生效 |
| `route propose` | 房主在编辑或改选，双方共有的章节和难度 | 出现下一轮提案且选择一致 |
| `route accept` | 客机逐项回传当前提案 | 当前轮达成一致，旧提案或参数变化会拒绝 |
| `prep focus` | 本轮命令出发的两只本地猫，`cat` 指向当前未选中的一只 | 原版选择器前进一次，页面和选择器均指向目标，原职业分配保持不变 |
| `class select` | 焦点为指定的本地无职业猫，指定的 `job` 在原版标签中唯一、未分配且可用 | 重新读取职业栏，目标职业归属正确且其余分配未变 |
| `class confirm` | 两只本地猫都已有职业，职业页的继续按钮可用 | 游戏已进入仓库且两只猫和当前焦点均可核对 |
| `adventure launch` | 本轮 `class confirm` 核实了仓库，本端两猫未变，原版继续按钮可用 | 可操作的选章页出现，或仅一次新的原版出发回调已返回 |
| `session host` | 允许联机的独立测试住宅 | 回环房主已启动，脚本另查系统监听表 |
| `session join` | 同上，使用本端预配置端口 | 回环握手完成，会话就绪 |
| `session disconnect` | 仅有房主的空闲监听 | 本端网络关闭 |

室外猫入箱要求已提交住宅中该猫的房间为空、当前活动实体未分配区域，而且来源组件与点击时的对象一致。无法证明原放置区时，`box remove` 拒绝并返回 `unknown_origin`。室内猫位置不明、管道与失效组件均不能作为室外猫入箱。

使用本机 `--live --json --pid N cats list` 返回的 `id` 作为正整数参数，例如 `{"id":3,"command":"box add","cat":1}`。猫编号只在本端有效。操作在原版住宅点击管理器更新后执行，使用原生 `CatPlacementArea::place_cat`，不直接写位置或名单。执行后可用 `snapshot` 核对 `state.local.ids` 和 `data.party`。出发或准备时通过 `Depart_Sign` 请求原版操作。游戏可能提示队伍不足四只。只处理本次点击后出现的原生 `YesNoPrompt`，并核对按钮所属场景、出发回调类型和捕获的两只猫。没有通用确认命令。回执的 `confirmation_dispatched` 表明是否实际尝试过额外确认，最终成功仍需原版场景或会话状态证明。

两端 `box ready` 后，分别读取 `--live --json --pid N snapshot`。自动达成一致的单章流程不需要发送路线请求。出现 `state.route.phase=editing` 时使用房主当前 `state.run` 的十进制字符串和 `state.route.round` 的整数值。客机在 `proposed` 时从自己的快照读取新轮次。以下为两端各自的请求示例。

```jsonl
{"id":8,"command":"route propose","run":"100","round":0,"act":"alley","preference":"normal"}
{"id":8,"command":"route accept","run":"100","round":1,"act":"alley","preference":"normal"}
```

`act` 只能取当前 `available` 中的 `alley`、`desert` 或 `lab`。`preference` 可取 `normal`、`hard`、`crazy` 或 `impossible`，`normal_only=true` 时仅可选 `normal`。难度是路线协议的偏好，不能证明原版实际应用该难度。请求走面板使用的同一条路线意图队列。接受后需要分别核对两端的会话、轮次、章节、偏好和 `agreed`，不能只看单端回执。

示例假设本地编号为 1 和 2，两只猫原来都是 `Colorless`，第一只已获得焦点。每步都可用 `prep inspect` 检查实际焦点、标签和按钮。已有职业保持原样。职业参数用游戏内名，例如医师为 `Medic`。若焦点已在下一只猫上，跳过切换命令。

```jsonl
{"id":9,"command":"class select","cat":1,"job":"Fighter"}
{"id":10,"command":"prep focus","cat":2}
{"id":11,"command":"class select","cat":2,"job":"Medic"}
{"id":12,"command":"class confirm"}
```

整备命令只认本轮 `adventure prepare` 或 `box ready` 时记录的本端两猫，联机还核验出发会话、名单指纹和已同意的路线。只在原版按钮更新时复核归属链、触发时机和可用性，按游戏的按下或普通点击路径调用。若标签另有按下回调、原版弹出意外提示、焦点切换中或职业选择不唯一，停止操作。按钮派发本身不能证明成功。

仓库的 `{"id":13,"command":"adventure launch"}` 只能发送一次，不接受章节或难度参数。若返回 `chapter_page_observed`，仍须完成章节选择。若返回 `native_start_returned`，仅表明原版出发回调已返回。还须核实地图、联机阶段、出发数据、队伍和两端地图摘要。意外弹窗不自动确认。已点击后即使超时也不再点击。

正常派发的 `session join` 遇到会话拒绝时返回 `failed`。固定的 `reason` 区分 `build_incompatible`、`resources_incompatible`、`handshake_refused` 和普通的 `connection_unavailable`。对端消息、名称和版本哈希不会出现在控制回执中。单条拒绝回执不能证明由哪一端发起，定位时另查双方握手记录。

操作管道已经升级到 v3，请同时构建 DLL 与命令行工具。只读协议仍为 v1。

控制脚本在独立配置中开启 `debug.test_copy`、`debug.live_inspect`、`debug.live_control` 和 `net.loopback_only`。每次使用新生成的 32 位十六进制 `debug.control_key`，只向命令行子进程传递同值的 `MGMP_LAB_KEY`。不打印密钥、配置或原始快照。服务端使用另一条仅限本机当前登录会话的命名管道，核对 PID 和密钥。管道没有通用按钮、路径、内存或脚本接口。网络地址和端口不可通过命令改变。

每个进程的请求号严格递增。重复最近一条相同请求会返回缓存结果，`replayed=true`。更旧的编号或相同编号的不同命令或不同参数都会被拒绝。`result` 为 `success`、`failed`、`timeout` 或 `refused`，`dispatched` 表示是否已向游戏发起动作。超时默认 10000 毫秒，允许 250 至 20000 毫秒。通信超时无法证明未执行，先只读检查实际结果，禁止换新编号盲目重试。加入 `--batch` 会在首个非成功响应后停止。

## 双端模拟示范

以下命令使用模拟模式。每次运行会创建两个独立的模拟进程，用 127.0.0.1 上的临时端口进行 TCP 联机。工具自行准备两份临时 SQLite 住宅，在正常退出和重置时清理。无需安装游戏或登录 Steam，也无需运行加载器或预检程序。

```powershell
.\mgmp_ctl.exe --demo
```

示范会自动装箱、准备、提议、建议、撤回、改选、确认、模拟出发和检查两端地图。看到最后两边都是 `adventure`，`map` 的值相同，且最后一条 `sync check` 返回 `OK`，表示四猫地图已通过核对。

## 手动逐条操作

运行 `.\mgmp_ctl.exe`，看到 `mgmp>` 后逐行输入。所有命令都在同一次会话中执行。

```text
status
host cats list
guest cat inspect 1
both box add 1 2
both ready
host route propose desert hard
guest route accept 1
guest launch
host launch
both sync check
host party inspect
quit
```

| 输入 | 用途 |
| --- | --- |
| `help`、`status` | 查看命令、查看两端的场景和同步情况 |
| `reset` | 丢弃当前临时会话，开启新的默认双端会话 |
| `reset mixed` | 仅房主解锁沙漠，双方只能约定小巷普通 |
| `reset direct` | 双方都只解锁小巷，准备后自动约定小巷普通 |
| `reset all` | 双方都解锁三个章节。默认配置下仅房主解锁实验室，双方均可选小巷和沙漠 |
| `host box add 1`、`guest box clear` | 添加本地猫、清空本端冒险箱。两个住宅的本地编号相同，持久身份不同 |
| `host ready`、`host unready` | 单边准备，在双方都准备好前可撤回 |
| `host route propose desert hard` | 房主提议。章节有 alley、desert、lab，难度有 normal、hard、crazy、impossible |
| `guest route suggest alley normal` | 加入方建议其他方案。房主可以重新提议 |
| `host route withdraw` | 撤回提议，下一次提议会产生新的轮次 |
| `guest route accept 2` | 只接受第 2 轮提议。自动化脚本建议总是传轮次，省略轮次表示接受当前提议 |
| `guest route cancel` | 取消本次出发，双方中止。使用 reset 开始新会话 |
| `both launch` | 生成约定章节的双猫临时地图。也可分两次分别出发 |
| `both launch alley` | 强制模拟原版实际进入小巷，用于验证章节偏离时的保护 |
| `guest disconnect` | 模拟加入方断线 |
| `both sync check` | 检查网络、名单、轮次和装箱状态。合队完成后还会核对四猫身份、实际文件哈希与出发哈希 |
| `both party inspect` | 从双方视角查询已入箱或带出的猫及其装备 |
| `quit` | 结束当前会话。标准输入结束也会退出 |

## 自动化回放

```powershell
Get-Content .\scenarios\route.txt | .\mgmp_ctl.exe --json --batch
$LASTEXITCODE
Get-Content .\scenarios\wrong-chapter.txt | .\mgmp_ctl.exe --json --batch
$LASTEXITCODE
```

第一组应返回 0。第二组故意让双方进入相同的错误章节，应返回 1，末条结果的两端都应为 `aborted` 且 `original_unchanged` 为 true。这一项比较的是模拟住宅与启动时的原始字节。

- `--json` 每个有效输入行输出一行 JSON，支持普通命令行或 `{"id":"case-7","command":"status"}`。忽略空行和以 # 开头的注释。一次发送一条并读取回复，避免写满管道。
- `--batch` 在第一条失败命令处停止并返回 1。交互模式允许出错后继续，需检查每条的 `ok`。正常取消和主动断开可以返回 `ok=true` 且 `synced=false`。
- `host` 和 `guest` 分别报告 `stage`、`local`、`remote`、`route`、`actual`。通过 `data` 读取猫卡。身份相同的猫才可比较，跨端优先使用 `identity`。属性数组依次为力量、敏捷、体质、智力、速度、魅力、幸运。装备数组依次为头部、脸部、颈部、武器、饰品。
- `synced=true` 表示双方对当前进度的记录相符。先出发的一端处于 `launching`，另一端仍为 `prep` 时可以同步。判定合队成功还须检查双方均为 `adventure`。
- 联机握手、TCP 传输、选路协商、出发包验证、SQLite 合队和载入回执使用项目逻辑。游戏选档、职业、装备和地图生成由测试数据模拟。职业与装备使用固定样本，难度只检查双方约定。工具在四猫地图停止，无法操作实际游戏、Steam、战斗或返程。

## 从源码构建

在仓库根目录执行下列命令。示例场景位于 `tools/scenarios`。正式游戏 DLL 不包含命令控制接口。

```powershell
cmake -S . -B build -DMGMP_BUILD_TESTS=ON
cmake --build build --config Release --target mgmp_ctl
.\build\Release\mgmp_ctl.exe --demo
ctest --test-dir build -C Release -R test_mgmp_ctl --output-on-failure
```

诊断 DLL 使用单独的构建目录。测试包的 `mgmp.json` 中 `debug.test_copy`、`debug.live_inspect`、`net.own_cats`、`net.native_box` 和 `ui.enabled` 均设为 true。默认构建关闭观察端。

```powershell
cmake -S . -B build_inspect -A x64 -DMGMP_LIVE_INSPECT=ON -DMGMP_BUILD_TESTS=ON
cmake --build build_inspect --config Release --target mgmp mgmp_ctl mgmp_preflight mgmp_loader test_ctl_observer
ctest --test-dir build_inspect -C Release -R test_ctl_live --output-on-failure
```

## 配对工作站的命令适配器

`test_station_rpc` 在两个模拟进程上验证工作站请求。每个工作站只绑定一个 PID，复用 `--live` 和 `--control` 的客户端实现。只允许固定的 JSON 字段，外层编号为 1 到 2⁵³−1 的整数。每端只缓存最近一条请求，相同编号和参数返回原回执，更旧或冲突的编号被拒绝。超时、控制失败、失去观察端、已连接后断线或检测到异常会锁定写操作。读取 `diagnostic summary` 可取回最后连接帧、战斗边界、首次异常和最近一次操作。观察端不可用时返回失败并附上缓存，不能将缓存当作现场状态。

测试中先执行 `game play` 和 `game load-lab`，再用 `cats list` 获取本机临时编号。请求 `box add` 和 `box remove` 使用该编号，每次都重新核对名单与身份。`route propose` 和 `route accept` 使用本机最近一次 `route status` 观察到的冒险，调用方还必须提供准确的 round、act 和 preference。诊断数据不包含猫名、账号、存档键、原始日志或本机密钥。

配对工作站的整备命令要求两端都包含对应实现。先用 `prep inspect` 获取 `prep.observed`。读数可靠时，`handles` 是本端两只猫的临时编号，`focus` 为当前焦点，`jobs` 列出职业、分配编号及按钮是否可供选择，`items` 为物品格数量。房主和客机可能使用相同的临时编号，必须同时指定目标端。工作站会在本地比对该端的队伍、身份和所属玩家。缺少任一证据时返回 `observed=false`，不允许据此选职业。原始物品编号和存档键不会传出。

```jsonl
{"id":30,"command":"prep inspect"}
{"id":31,"command":"prep focus","cat":2}
{"id":32,"command":"class select","cat":2,"job":"Medic"}
{"id":33,"command":"class confirm"}
```

仅在需要切换焦点时执行第二条，只有两猫均有职业才执行最后一条。确认后重新读取两端的 `StorageItems` 和名单。

`adventure launch` 在两端独立调用。先检查客机原版出发是否返回，并用 `party inspect` 确认两端看到的客机成员来源均为 `verified_launch`。原版回调返回不代表装备验证通过。两端进入共同冒险后，调用 `map inspect`。只有当前帧具备本轮出发和有效静止地图证据时，`map.observed` 才为 true。每端的 `frame` 在读到新地图更新时增加，跨端无需比较帧号。对比本轮专用的 `receipt`、`fingerprint`、`count`、`at`、路线和四猫记录。

```powershell
cmake --build build --config Release --target test_station_rpc test_ctl_observer mgmp_ctl
ctest --test-dir build -C Release -R '^test_(station_rpc|ctl_live)$' --output-on-failure
```

### 工作站的战斗读取

第 7 版起，配对工作站在一次本机快照中提取以下只读证据。交互驱动自动给每端分配编号。直接使用配对 CLI 时须自行提供递增的 `id`。

```jsonl
{"side":"host","command":"battle status"}
{"side":"guest","command":"battle actors","page":0}
{"side":"guest","command":"battle actions"}
```

- 三者均返回 `state` 的回合哈希、队列、发送和应用数，另有 `state.battle` 的名单完整性、确认数、控制权检查、本场原生计数、最近原生动作和当前输入。读不到当前边界时拒绝。技能仅保留槽位类别与序号，移除名称、猫 ID 和本机时间。请求号只在本端有效。`input.frame` 按工作站观察到的原版轮询更新递增。重复读取同一轮询不会推进，跨端不可直接比较编号。参见[输入点检查](automation/README.zh-CN.md#双端战斗输入点检查)。合法目标未知时保持 `null`。
- `battle actors` 额外返回 `actors`，页号 0 至 10，默认 0，每页至多 24 项。根据 `state.battle.more` 决定是否继续。合并页面前应核对同一轮、战斗、回合与 `roster_tag`，不得拼接缺失或过期的页。
- `roster_tag` 只在本轮配对且角色表完整时生成，覆盖全部起始槽位、归属、在场标记与可读战斗属性。原版动画也会改变朝向，故按锁步实现保留朝向供排查，排除在跨机比较外。位置来自回合边界，不能据此断言刚执行的移动已经生效。
- 第 10 版起，可读角色的 `controller` 限定为 `player`、`generic`、`pattern`、`inert`、`unknown`。仅在回合边界复核对象代际后读取，配对中计入名单摘要。场景物件也可标为 `owner=ai`。不按 AI 归属推断敌对关系。
- 战后可从两端的 `game status` 读取 `state.level`。仅在可操作的升级页报告 `observed=true`。核对 `offer.owner`、`offer.subject`、`offer.offer_tag` 和 `offer.choices`。对象与有序选项的标签仅在本次配对内可比，原始身份和资源名不经配对通道。请求号及帧号只在本端有效。原版选择函数返回后 `last` 记录对应请求、从 0 开始的选项下标和从 1 开始的本场选择序号。该回执单独不能证明双方已完成升级或回图。
- `battle actions` 在没有新鲜输入请求时拒绝。三个查询均不会执行战斗动作、计算攻击范围或消耗游戏 RNG。

### 选择升级选项

只有明确开启的配对操作版可写。先检查两端 `game status` 的战斗回执、升级对象、归属及选项是否相同。确认两次独立更新后，只向所属端发送一次。下例字段取自该端最后一次读取，不能跨客户端套用。

```json
{"id":91,"command":"level select","index":1,"sequence":0,"request":2,"frame":35}
```

- `index` 从 0 开始，限本页最多 8 个选项。`sequence` 为本场已经选择的次数，第一次为 0，最多选择四次。`request` 来自该端的 `level.offer.request`，`frame` 来自同次读取的 `level.frame`。
- 任意客户端编号、战斗编号、选项字符串、按键或额外字段都会被拒绝。工作站再次观察后，游戏线程核对归属、原版按钮、配对、场景与上一场锁步状态。每次待选机会最多派发一次。只有原版选择回调返回且请求和下标吻合才会报告 `level_choice_observed`。该结果只代表本端，继续操作前须核对双端 `level.last`。禁止把另一个客户端的选择投票当作提交。

### 诊断地图选点

本机 `--control` 示例，所有参数都须取自当前可操作地图。先确认两次不同的静止更新结果相同。

```json
{"id":11,"command":"map select","at":0,"node":1,"type":5,"fingerprint":"000000000000000b"}
```

Steam 25143593 在正常地图和战斗中也保留 Tutorial、PauseMenu 等常驻层。诊断控制要求唯一的目标场景未暂停、未挂起、未销毁且允许输入。地图还要通过原有的背包与切换安全检查。未知活动场景、弹窗、暂停界面切换或物品面板会阻止点击。实际按钮更新时再核对一次。

目标必须是当下相邻且可用的战斗节点。游戏线程在对应按钮的原生更新回调中核对场景、地图摘要、当前节点、相邻关系、绑定对象、禁用状态和冷却，仅向原版按钮发起一次点击。没有传送、手工赋值或直接调用进入节点。若同一次出发的同一位置已派发，不因请求编号变化重试。原版进入回调须是新发生的事件并匹配节点和地图，否则失败或超时。`node_entry_observed` 仍需配合后续战斗场景核验。

配对模式下，先用两端 `map inspect` 检查 `map.direct_status`、`map.direct_count`、`map.direct_combat` 和 `map.direct_other`。仅房主可选点。参数使用刚刚读取的房主 `map.frame`，不能传入自选摘要、路径或种子。工作站取本机的原始观察，复核地图、出发信息和队伍后生成本地命令。尝试后必须重新观察。下例仅展示 `--pair --side host --batch` 的字段。

```json
{"id":31,"command":"map select","at":0,"node":1,"type":5,"frame":9}
```

两端均须在各自最后一次确认地图之后观察到匹配的原生进入回调。`game status` 与 `battle status` 的 `state.entry` 仅返回节点编号、类型、总数与地图摘要。未验证入战，或需要选择非相邻节点时停止。推荐使用配对驱动的 `--goal battle`。

### 仅限诊断构建的结束回合

`battle end-turn` 是独立的写命令，`--live` 不接受它。双端命令仅支持由本轮测试工具完成装箱就绪且进入共同冒险的战斗。优先通过双机驱动核对两边同一输入点，再交给角色所属端。下列数字只表示字段格式，不能从历史记录复用。

```json
{"id":41,"command":"battle end-turn","actor":0,"turn":5,"request":12,"applied":8}
```

- 配对模式先在所属端读 `battle status`，取当前 `actor`、`turn`、`battle.input.request`、`actions.applied`。工作站将本端读到的战斗编号和这些值绑定，写前再次观察。该授权只能消费一次，传入战斗编号、角色 ID、按键或按钮名都会被拒绝。另一端的请求号不同，不能混用。单机管道 `--control` 针对本地回环测试，还要提供当前 `battle_id` 的 16 位小写十六进制值。
- 游戏线程只在原版战斗菜单更新当前角色的结束按钮时调用一次原版点击。必须观察过本场第 0 回合，当前名单、归属、协议确认、无待处理输入、按钮及其触发方式均需通过检查。原版尚未确认、输入过期或已消费，不会重新点击。相同命令编号只能取最近回执。
- `end_turn_observed` 只说明所属端对本请求产生了结束回合的玩家回执，发送、应用数各增加 1。仍要观察另一端对应的玩家回执和下一处稳定检查点。直接回到地图时，配对驱动会用本轮入口、`map.journey`、`map.previous` 和两端日志的战后检查点完成[双端战后核验](automation/README.zh-CN.md#双端战后核验)。超时或失联时保留最后一次操作与诊断信息，禁止重发。

#### 单端隔离验证

仅本机 `--control` 接受单端字段。先由同一进程完成隔离住宅、双猫准备与一次原版出发。对应的 `--live` 快照必须显示当前为可操作的单人战斗。使用该快照的 `ordinal`、`turn`、`native_applies` 与 `input` 中的 `actor` 和 `request`。

```json
{"id":12,"command":"battle end-turn","ordinal":1,"turn":0,"actor":3,"request":1,"native_applies":0}
```

单端使用当前进程的场次序号和原版应用计数。成功时，`last_player.native_index` 等于操作前的原版应用数加一，且请求号、角色、归属和实际应用一致。后续 AI 操作不会覆盖此回执。单端不提供联机战斗编号、网络动作计数或同步哈希。配对通道拒绝该格式。

### 只选择技能

隔离构建的 `--control` 在同一批战斗输入字段上增加 `skill` 和 `index`。下例单端选择法术 1。回环联机与结束回合同样用 `battle_id`、`applied` 替代 `ordinal`、`native_applies`。

```json
{"id":13,"command":"battle select","ordinal":1,"turn":0,"actor":3,"request":1,"native_applies":0,"skill":"spell","index":1}
```

配对版先在双方各读取两次 `battle status`，检查同一稳定输入点。只向角色所属端发送以下格式。站点从所属端最后一次观察绑定战斗编号，发出前再次读取新鲜轮询，对照原有按钮、选中槽和行动计数。任一战斗写请求会同时消耗选择与结束回合的观察授权。禁止把上轮编号、`battle_id` 或单人字段放入配对命令。

```json
{"id":42,"command":"battle select","actor":0,"turn":5,"request":12,"applied":8,"skill":"attack","index":0}
```

- `move`、`attack`、`bonus` 仅接受索引 0。`spell` 只接受当前角色已观测到的原始索引 0–63。要求 `can_select=true`、目标槽有可用按钮、没有待提交的决策，且该槽尚未选中。不能指定目标格或方向。拒绝可能直接施放的目标模式。
- 原版菜单仍会更新未装技能的法术格。仅当法术按钮处于禁用状态，且点击与按下回调均为空时跳过该格。可交互按钮缺失回调、移动或攻击按钮缺失绑定，以及技能归属不符时均拒绝选招。诊断日志每类异常只记录一次按钮类型与失败检查项。
- 游戏线程在按钮更新时现场复核绑定，按原版按下或释放方式点击一次。只有下一次新鲜轮询仍属于同一角色和请求、选中的技能吻合且原生动作和网络计数没变，才会返回 `skill_preview_observed`。这次点击与结束回合共用防重放限制。一个输入请求最多派发一次按钮操作，即使超时也不能换编号重试。
- 成功仅说明原版已经选择技能，玩家操作数保持不变。实际移动、攻击或施法须另外取得合法目标和原生应用回执。

### 一次性确认目标

`battle confirm` 只在控制构建的隔离副本启用。先等待 `battle select` 返回预览成功，再读取 `battle actions`。必须仍是同一角色、请求、回合、槽位和操作计数，按钮冷却已经结束，且所属端的 `legal_targets` 包含请求的点。单端示例使用攻击槽 0，确认单位方向。每次运行从本次输入取值。

```json
{"id":14,"command":"battle confirm","ordinal":1,"turn":0,"actor":3,"request":1,"native_applies":0,"skill":"attack","index":0,"mode":1,"x":1,"y":0}
```

- 现有 JSON 命令只接受平铺字段。`mode=0` 时 `x` 和 `y` 是 0 至 255 的绝对格子。模式 1 或 2 使用原版列表中的单位方向，每个分量取 -1、0 或 1，不能同时为 0。禁止按预览坐标猜测候选或发送屏幕坐标。
- 原版输入更新线程复查当前角色、技能、原点和本次范围查询，提供一次光标样本及一次确认输入。仍由原版计算朝向、判断是否接受并创建行动。仅当玩家请求、角色、回合、技能槽、目标和方向与实际应用回执一致时返回 `ability_applied`。不保证命中或伤害。需要额外确认的动作可能超时，此时停止，不重试。
- 第 10 版配对工作站使用相同的三个目标字段，在配对 `battle select` 的参数上增加 `mode`、`x` 和 `y`，战斗编号由站点绑定。两次授权检查必须看到相同技能、原点、候选数与完整列表。封装为固定的 32 字节消息。只有本端原版应用完全匹配后才返回 `ability`。双机同步结论还须通过[配对执行器](automation/README.zh-CN.md)检查。
- 只允许消费已经成功确认的选招一次。并发手动点击、状态变化、超时和回执缺失都不能判定命令成功。测试期间请勿操作战斗界面。

## 配对通道与开发机 CLI

`MGMP_LAB_PAIR` 默认为 OFF，须显式同时启用测试、观察和控制。只有启动了本轮配对工作站、私有副本和停机校验的诊断进程才会建立通道。测试用的 Steam 消息使用单独的通道。普通游戏房间、局域网和公网均无测试命令入口。主机以外的站点不能发起操作。两端的本机密钥都不经网络传输。

```powershell
cmake -S . -B build_pair -A x64 -DMGMP_BUILD_TESTS=ON -DMGMP_LIVE_INSPECT=ON -DMGMP_LIVE_CONTROL=ON -DMGMP_LAB_PAIR=ON
cmake --build build_pair --config Release --target mgmp mgmp_ctl test_ctl_observer test_station_rpc test_pair_link
ctest --test-dir build_pair -C Release -R '^test_(pair_station|pair_link|station_rpc)$' --output-on-failure
```

在已配对的开发机进程环境中，`$gamePid` 为房主本机的测试游戏 PID。`--status` 只显示配对是否成立和操作是否已被锁定。每端独立编号，`--batch` 在首条失败处退出。外层进程使用本机的 `MGMP_LAB_KEY`，不得把它写入命令行参数、脚本或测试报告。

```powershell
$cli = '.\build_pair\Release\mgmp_ctl.exe'
& $cli --pair --pid $gamePid --json --status
'{"id":1,"command":"game status"}' | & $cli --pair --pid $gamePid --side host --json
'{"id":1,"command":"game status"}' | & $cli --pair --pid $gamePid --side guest --json
'{"id":2,"command":"diagnostic summary"}' | & $cli --pair --pid $gamePid --side guest --json
```

配对邀请限五分钟内使用。检查发送方、本轮两端随机值、消息类型和长度、命令顺序及截止时间。只有本机工作站进程可以领取配对请求。工作站退出、Steam 掉线或会话到期会关闭通道。到达截止时间后，迟到的回执无法将超时改为成功。被拒绝的命令无权重新激活会话。收到超时或回执丢失时，不要换新编号重发操作，先取诊断并核实实际结果。Steam 和游戏仍在运行时，游戏房间中止后可继续诊断。游戏进程退出后保留已收到的证据。

### 连续测试的工作站协议

第 3 版及以前的单次工作站使用本地配对管道 v1。第 4 版起使用[连续测试驱动](automation/README.zh-CN.md#连续测试与重启)。配对工作站须使用同版构建的 `mgmp_ctl` 和管道 v2。游戏联机协议保持 P57。以下三条命令仅供启用连续测试的工作站使用，单次配对不具备续接权限。它们不调用游戏输入，`dispatched` 始终为假。

- `station status` 可附带本轮 Steam 数字诊断 `transport`，包括重试次数和最近一次发送错误的类型、结果、连接状态与原因码。不会传送对端标识或原始错误描述。该命令返回当前轮次 `generation`、已签名序号 `serial`、签名归档提交 `kit_commit`、剩余毫秒数、上轮干净退出标记及切换状态。
- `station prepare` 和 `station commit` 都要求当前轮次及相同的目标 `serial`。当前版本表示重新预检并启动同版，更高版本表示检查固定测试通道，0 表示结束。无路径、地址、程序或脚本参数。
- 驱动先检查两端，再准备两端，依次提交客机和房主。准备后锁定当前游戏输入。30 秒内未完成提交、目标不一致、少一方或未读回执，均不能确认切换。超时或失败禁止重放命令。只有两端在原配对上交换确认后，才可安排正常关窗。回执只代表该端已经接受，不能证明下一轮就绪。
- 单调时钟的会话截止时间不因换轮而重置。受信工作站通过本地管道核对配对方，CLI 不输出账号。新轮次必须使用新票据、原配对账号和新的 PID 核验。受控切换期间没有游戏进程时无法使用游戏内的 Steam 通道。

### 在游戏异常时读取诊断

对任一端发送 `{"id":3,"command":"diagnostic summary"}`。实际使用递增序号。配对工作站在已验证主菜单后独立跟踪新部署根目录中唯一的本轮日志。固定事件代码可跨配对通道返回。命令不能指定文件名、路径、偏移量、行号或搜索表达式。路径、原文、账号、房间码、存档和堆栈留在各自电脑上。

- `diagnostics.trace.recent` 最多包含 20 个事件，每项有 `event`、本端日志序号 `seq` 和回合 `turn`。检查点及确认事件采用消息中明确的逻辑回合。两端不可按日志序号对齐。
- `trace.first_fault` 独立保留首次确定故障。`trace.gear_rejection` 是[出发装备诊断](automation/README.zh-CN.md)的脱敏数值。首个异常帧另见 `diagnostics.first_fault`。一次性捕获的异常只记次数和首次位置，不能据此断言崩溃。
- `source` 可取 `open`、`missing`、`unavailable`。`backlog`、`partial`、`oversized` 和 `evicted` 表示未读完、未成行、过长被丢弃的行数和超出窗口的事件数。工作站每次最多读取 64 KiB，拒绝多候选、链接、重解析点和截断文件。无事件不足以证明同步。
- 工作站捕获确定故障或失去本地通信后锁定写入。仍可在原配对有效期内轮询诊断。观察失败回复的 `ok` 为假，仍可能带有本地缓存和新到达的日志事件。`paired.py` 将无法取得当前观察的诊断标为 `unavailable`，保留断线前的最后一份证据。若游戏崩溃或停止泵送 Steam 消息，远端无法再发送新数据，退出后在该端核对工作站报告。

### 只连接本轮配对的 Steam 房间

两端在独立住宅各装入两只不同的猫后，依次执行以下命令。配对通道只传递本轮房主提供的邀请。CLI 不接受外部房间码、地址、端口、Steam ID 或第三方申请。

| 目标 | 命令 | 成功依据 |
|---|---|---|
| 房主 | `session steam-host` | `room_created`，房间已创建且有效 |
| 客机 | `game status` | `state.pair.offer` 为 true |
| 客机 | `session steam-join` | `request_delivered`，申请送达，尚未获准 |
| 房主 | `game status` | `state.pair.applicant` 为 true，只有已配对端申请 |
| 房主 | `session steam-approve` | `paired_connected`，当前尝试、已配对身份和联机状态均已核对 |
| 两端 | `party inspect` | 均已连接，`party.four` 为 true，分别有两个房主和客机成员 |

随后双方各自执行 `box ready`，查询路线。若已自动约定，无须再次提案。首次同意不能代替共同地图和战斗同步的核验。
