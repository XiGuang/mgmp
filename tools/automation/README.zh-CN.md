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

### Steam 迟启动

加载器的 30 秒启动等待窗不变。默认启动若出现 `No new game ready`，本轮判为 BLOCKED。第一个实例另留最多 75 秒清理迟启动，期间不追加载入 DLL、不操作菜单，不把迟启动转成成功。只有 Steam 新增的唯一启动记录、应用编号、进程号、创建时间、安装路径、无模组、Steam 父进程全部吻合时才请求正常关窗。证据不足时不碰该进程，报告会记录未确认清理或仍有游戏在运行。原始 Steam 记录不会进入报告。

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
ctest --test-dir build_pair -C Release -R '^test_(pair_station|pair_link|station_rpc|station_update|station_guard|ctl_live)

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
```

- 每条实机命令独立运行，使用全新预检、独立配置、本轮随机密钥和一份已验证的测试副本。进入选档前检查主菜单自身的暂停和输入限制，启动时可能同时存在 Tutorial、Cutscene 和 PauseMenu。脚本通过原版 Play 按钮进入选档，只允许 1 号测试副本，经游戏已有的镜像重定向进入住宅。确认可读的测试住宅后返回猫咪数量。箱子尚未观察到时 `box_observed=false`，不能据此断言箱子为空。
- `listen` 继续从住宅创建本机 TCP 房主，按进程及端口核对系统监听地址是 `127.0.0.1`，仅在没有客机时断开。它只验证单端监听，不证明联机握手。
- `box` 从可出发的猫中按本地编号升序选择前两只。在邀请前逐只装箱、移回第一只、再次装入。每步独立核对箱内名单和猫卡归属，只有数量依次为 1、2、1、2 且身份完全相符才通过。报告仅记录数量。不能据此判定双方已准备或已经出发。
- `prep` 单端装入两只猫后点击原版出发按钮，若出现可验证的两猫出发确认则处理一次。读到可操作的原版整备页才算成功。报告中的 `dispatched_actions` 记录已发起的玩家操作，`player_actions` 仅计结果已核实的操作。确认按钮单独计数。
- `prep-view` 在单端进入职业页后要求至少两次观察一致，核对实际队伍、本地焦点和每项已分配职业，并至少一个职业按钮显示就绪。只记录数量及已识别按钮的就绪数。该场景不点选职业。
- 仅对脚本自己创建且仍符合进程、生成时间和模块路径检查的客户端发命令。遇到拒绝或超时立即停止发命令，正常关闭本轮客户端，核对正式档，撤下临时控制配置。只记录白名单场景和结果。完整原始文件保存在忽略目录。详见[控制协议](../MGMP-CTL.zh-CN.md#独立测试操作)。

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

## 双端战斗日志严格判定

```powershell
python tools/coop_trace.py $hostLog --json
python tools/coop_trace.py $guestLog --json
python tools/diff_desync.py --strict --json --min-battles 1 $hostLog $guestLog
```

前两条用于单端排查。第三条要求每份文件只有一场完整联机会话，房主在前，覆盖 P57 原生装箱模式。默认至少完成一场战斗。省略所有选项仍可输出旧版上下文，旧版退出码不能判定测试通过。自动化只消费严格 JSON。该结果的 `scope` 是 `paired_traces`，由调用方另行证明进程身份和实机、模拟或混合模式。

| 退出码 | 结果 | 典型含义 |
| --- | --- | --- |
| 0 | PASS | 同一版本、双方角色与控制表互补、屏障开放。每个战斗内从第 0 回合起连续，完整哈希和双方确认逐条配对，双向指令均有原生应用记录，结束计数闭合，并有共同地图检查点 |
| 1 | FAIL | 哈希、回合数、角色归属、发送接收或应用序列存在冲突，遗留输入、传输错误、HALT、MISMATCH 或崩溃 |
| 2 | BLOCKED | 文件不可读。参数错误也返回 2，由 argparse 输出用法 |
| 3 | INCONCLUSIVE | 未测量状态、缺确认或检查点、单向操作、会话未结束、无法归因的额外应用或样本不足 |

按战斗出现次序、战斗 ID 和局内回合配对。全局日志序号仅供各端回查。使用 `first_divergence`、`last_agreed`、`preceding_action` 和最多 40 个 `issues` 定位，`issue_count` 为实际总数。最后一次动作取自差异回合之前的房主记录。输出不带原始哈希、种子、名称或路径。

现有日志提供初始槽位、控制阵营和属性摘要，无法单独证明永久猫身份或所有 AI 效果。应用通过指令顺序、类型和目标与原生 APPLY 对照，另核对两端方向和 RNG。动作计数覆盖整个会话，强制行动可能产生额外计数。墙钟、单端退出、只看末回合相同均无法证明通关。返回地图以双方战斗后同一代非零 RESUME 检查点为据，不推断胜负。技能、装备、AI 和长期压力覆盖需要独立场景证据。
 --output-on-failure
python tools/automation/kit.py --pair
# 在推送归档之后，使用新的递增序号生成清单
python tools/automation/station_channel.py --pair --serial $nextSerial
```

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
```

- 每条实机命令独立运行，使用全新预检、独立配置、本轮随机密钥和一份已验证的测试副本。进入选档前检查主菜单自身的暂停和输入限制，启动时可能同时存在 Tutorial、Cutscene 和 PauseMenu。脚本通过原版 Play 按钮进入选档，只允许 1 号测试副本，经游戏已有的镜像重定向进入住宅。确认可读的测试住宅后返回猫咪数量。箱子尚未观察到时 `box_observed=false`，不能据此断言箱子为空。
- `listen` 继续从住宅创建本机 TCP 房主，按进程及端口核对系统监听地址是 `127.0.0.1`，仅在没有客机时断开。它只验证单端监听，不证明联机握手。
- `box` 从可出发的猫中按本地编号升序选择前两只。在邀请前逐只装箱、移回第一只、再次装入。每步独立核对箱内名单和猫卡归属，只有数量依次为 1、2、1、2 且身份完全相符才通过。报告仅记录数量。不能据此判定双方已准备或已经出发。
- `prep` 单端装入两只猫后点击原版出发按钮，若出现可验证的两猫出发确认则处理一次。读到可操作的原版整备页才算成功。报告中的 `dispatched_actions` 记录已发起的玩家操作，`player_actions` 仅计结果已核实的操作。确认按钮单独计数。
- `prep-view` 在单端进入职业页后要求至少两次观察一致，核对实际队伍、本地焦点和每项已分配职业，并至少一个职业按钮显示就绪。只记录数量及已识别按钮的就绪数。该场景不点选职业。
- 仅对脚本自己创建且仍符合进程、生成时间和模块路径检查的客户端发命令。遇到拒绝或超时立即停止发命令，正常关闭本轮客户端，核对正式档，撤下临时控制配置。只记录白名单场景和结果。完整原始文件保存在忽略目录。详见[控制协议](../MGMP-CTL.zh-CN.md#独立测试操作)。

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

## 双端战斗日志严格判定

```powershell
python tools/coop_trace.py $hostLog --json
python tools/coop_trace.py $guestLog --json
python tools/diff_desync.py --strict --json --min-battles 1 $hostLog $guestLog
```

前两条用于单端排查。第三条要求每份文件只有一场完整联机会话，房主在前，覆盖 P57 原生装箱模式。默认至少完成一场战斗。省略所有选项仍可输出旧版上下文，旧版退出码不能判定测试通过。自动化只消费严格 JSON。该结果的 `scope` 是 `paired_traces`，由调用方另行证明进程身份和实机、模拟或混合模式。

| 退出码 | 结果 | 典型含义 |
| --- | --- | --- |
| 0 | PASS | 同一版本、双方角色与控制表互补、屏障开放。每个战斗内从第 0 回合起连续，完整哈希和双方确认逐条配对，双向指令均有原生应用记录，结束计数闭合，并有共同地图检查点 |
| 1 | FAIL | 哈希、回合数、角色归属、发送接收或应用序列存在冲突，遗留输入、传输错误、HALT、MISMATCH 或崩溃 |
| 2 | BLOCKED | 文件不可读。参数错误也返回 2，由 argparse 输出用法 |
| 3 | INCONCLUSIVE | 未测量状态、缺确认或检查点、单向操作、会话未结束、无法归因的额外应用或样本不足 |

按战斗出现次序、战斗 ID 和局内回合配对。全局日志序号仅供各端回查。使用 `first_divergence`、`last_agreed`、`preceding_action` 和最多 40 个 `issues` 定位，`issue_count` 为实际总数。最后一次动作取自差异回合之前的房主记录。输出不带原始哈希、种子、名称或路径。

现有日志提供初始槽位、控制阵营和属性摘要，无法单独证明永久猫身份或所有 AI 效果。应用通过指令顺序、类型和目标与原生 APPLY 对照，另核对两端方向和 RNG。动作计数覆盖整个会话，强制行动可能产生额外计数。墙钟、单端退出、只看末回合相同均无法证明通关。返回地图以双方战斗后同一代非零 RESUME 检查点为据，不推断胜负。技能、装备、AI 和长期压力覆盖需要独立场景证据。
