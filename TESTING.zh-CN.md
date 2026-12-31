# P57-R1 跨设备测试开发

测试分支为 `test/p57-live-inspect`。先读 [AGENTS.md](AGENTS.md)，再核对分支、最新提交和 [协议版本](src/core/mgmp_build.h)。此分支用于开发验证，发布与自动更新另行处理。

## 在新设备建立基线

使用 Windows x64、Visual Studio 的 C++ 桌面开发工具、CMake 3.21 及以上版本和 Python 3.13。在 PowerShell 中运行以下命令。首次克隆请选择新的空目录。

```powershell
git clone --branch test/p57-live-inspect https://github.com/XiGuang/mgmp.git mgmp-test
Set-Location mgmp-test
git status --short --branch
git rev-parse HEAD
cmake -S . -B build -A x64 -DMGMP_BUILD_TESTS=ON -DMGMP_LIVE_INSPECT=OFF
cmake --build build --config Release --target mgmp_ctl test_ctl_observer --parallel 4
ctest --test-dir build -C Release -R '^(test_mgmp_ctl_demo|test_mgmp_ctl|test_ctl_live)$' --no-tests=error --output-on-failure
```

这三项测试仅使用隔离进程。确认 CTest 列出三项，若缺少 Python 测试则检查 `python --version` 与 CMake 的 `MGMP_TEST_PYTHON`。全量回归请先构建所有目标。

```powershell
cmake --build build --config Release --parallel 4
ctest --test-dir build -C Release --output-on-failure --no-tests=error -j 4
```

交接时源机的完整回归为 125/125 通过。观察端用例使用真实 Windows 命名管道、模拟游戏场景和临时住宅。真实游戏中的场景时序仍待验证。

## 本地双开与登记版

离线回归后，实机测试需先获得同意。日常双端验证优先使用[隔离双开流程](docs/testing/local-dual-client-handoff.zh-CN.md)，通过 `--home` 核对回环握手、选档、双端进家与退出保护。旧版使用 `MGMP_LEGACY_EXE`，登记版使用 `MEWGENICS_EXE`。涉及真实 Steam 身份、跨机连接和新版兼容性时，另行验证登记版。正式构建保持两个 `MGMP_LOCAL_*` 开关关闭。

## 下一步验证单客户端选章

1. 先完成上述无游戏回归。实机测试需用户同意。只使用 [Steam 说明](STEAM.zh-CN.md) 所列的受支持版本和独立测试副本。不要直接运行会共享存档的多开脚本。
2. 按 [命令行指南](tools/MGMP-CTL.zh-CN.md) 末尾的诊断构建命令生成 `build_inspect`。Git 构建时加载器只会在缺少配置时复制通用模板。首次构建后，可在仓库根目录用下列命令为全新的测试目录准备配置。已有本地配置时先检查并保留原文件。

```powershell
$lab = 'build_inspect/Release'
$target = Join-Path $lab 'mgmp.json'
if (!(Test-Path -LiteralPath (Join-Path $lab 'mgmp_loader.exe'))) { throw '请先完成诊断构建' }
if ((Test-Path -LiteralPath $target) -and
    (Get-FileHash -LiteralPath $target).Hash -ne (Get-FileHash -LiteralPath 'mgmp.json.template').Hash) {
    throw '已有自定义配置，请保留并人工核对'
}
$config = Get-Content -LiteralPath 'mgmp.json.template' -Raw | ConvertFrom-Json
$config.net.own_cats = $true
$config.net.native_box = $true
$config.ui.enabled = $true
$config.debug | Add-Member -NotePropertyName test_copy -NotePropertyValue $true -Force
$config.debug | Add-Member -NotePropertyName live_inspect -NotePropertyValue $true -Force
[IO.File]::WriteAllText((Join-Path (Get-Location).Path $target), ($config | ConvertTo-Json -Depth 8), [Text.UTF8Encoding]::new($false))
```

3. 获准后先做副本预检，确认 **VERIFIED** 和 **LAB** 再启动加载器。遵循命令行指南，在玩家手动操作时用 `--live` 观察。核对 `state.source=game`，记录装箱、职业、装备、选章、出发回调与地图载入的先后顺序。优先覆盖直接出发和多章可选两种情形。对照 `scenes`、`act_active` 和 `last_start`，避免把采样遗漏判成跳过选章。
4. 首先确认住宅快照和整备预览的刷新时机。保持观察接口只读，查询不触发存档或 SQLite 写回。获准操作测试实例时可使用[独立控制构建](tools/automation/README.zh-CN.md)运行 `home` 与 `listen`。混联需要另行验证握手、身份、资源版本、地图和存档格式。[进度记录](docs/testing/PROGRESS.md)列出模拟和实机覆盖范围。

## 自动核对观察结果

参见[命令行等待与双端比对](tools/MGMP-CTL.zh-CN.md#从命令行等待场景并核对两端)。单机在装箱前执行 `python tools/live_check.py map --timeout 300`。双端各自执行 `joint`，再用 `pair` 比对两份结果。均需玩家操作游戏。隔离回归可在构建后执行以下命令，无需启动游戏。

```powershell
ctest --test-dir build -C Release -R '^(test_mgmp_ctl_demo|test_mgmp_ctl|test_ctl_live|test_live_check)$' --no-tests=error --output-on-failure
```

## 测试工具维护约定

每轮只沿一条实际调用链改动。先记录基线，再用相同构建和用例复测。新增测试能力时，在现有 [进度记录](docs/testing/PROGRESS.md) 中说明谁会使用、要解决的故障或证据缺口、何时可以退出、长期保留有什么价值。只被自身测试引用不代表存在实际使用者，也不能单凭这一点删除。

目标完成时复查为它增加的临时命令、诊断字段和兼容分支。用 Git 历史、实际调用、既有报告和已分发的工作站核实替代路径。能用保留的入口复现原故障时，迁移断言并删除冗余实现。仍有独立诊断价值或外部依赖时，写明删除会损失的能力和重新审查条件。不得弱化断言、跳过有效回归或放宽通过条件。

每轮收尾列出新增和淘汰的功能及接口、保留理由、复查触发条件、精简前后结果与未覆盖风险。按本轮基线用 `git diff --numstat` 分列生产、测试、工具代码的新增和删除行数，文档另计。实机、归档离线重放和模拟的证据分别报告。

## 用 Git 回传结果

每个新任务从最新测试分支创建独立分支。先用 `git status --short --branch` 核对当前分支及改动。工作区干净且没有待回传的提交时，执行以下命令，将示例分支名换成本次任务名。

```powershell
git fetch origin test/p57-live-inspect
git switch --no-track -c task/p57-example origin/test/p57-live-inspect
```

如果本地测试分支已有修改或未推送提交，先用 `git switch -c task/p57-example` 从当前提交建分支保留工作，再获取远端基线并核对差异。已在任务分支上就继续使用该分支。遇到分叉时保留两侧提交，核对后再合并。

仓库公开。每轮提交包含相关代码、回归用例和必要的脱敏结论。纯测试结果可写到 `docs/testing/`，记录基线提交、版本、执行命令、预期、实测和未覆盖项。仅按文件名暂存，核对 `git diff --cached` 和 `git diff --cached --check` 后提交。不要提交本地配置、存档、原始日志、采样文件、个人标识、游戏二进制或密钥。

按 [AGENTS.md](AGENTS.md) 完成自检，确认当前分支为任务分支后用 `git push -u origin HEAD` 回传。向 `test/p57-live-inspect` 提 PR。禁止直接推送测试分支或强推。

本仓库的非草稿 PR 通过 `Windows x64 Release` 后，工作流会自动合入测试分支。需要人工复核或等待实机结果时先建草稿，转为可审阅状态后会重新检查。检查失败就在原任务分支修复。确认 PR 显示 Merged 后，报告链接、合并提交号和验证结果。若未合并，报告阻塞原因。

功能开发设备用 `git fetch origin test/p57-live-inspect` 和 `git log --oneline HEAD..FETCH_HEAD` 查看新增提交，核对差异后按需合并。无需改动 `main` 或 `mgmp-updates`。
