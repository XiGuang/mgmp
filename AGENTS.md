# Mewgenics Multiplayer Mod (`mgmp`)

Shared-run co-op multiplayer for Mewgenics (2–4 players, direct-IP TCP, injected DLL `mgmp.dll` + `mgmp_loader.exe`).

## Architecture

| Layer | Mechanism |
|---|---|
| **Battle** | Deterministic lockstep over TCP (`TLS+0x178` sim RNG, human inputs synced via `PlayerBrain::OnRequestAction`, AI & status overrides run locally) |
| **Adventure Meta** (map, shop, events, level-up, inventory) | Host-authoritative state sync (`CatData`, `Inventory`, `RunHistory`, `SQLSaveFile`) + choice replication |
| **House & Prep** | Host-authoritative entity/pose/drag sync + checkpoint reload (`mgmp_house.cpp`) |

## Project Layout

- `src/core/` — `mgmp_addresses.h` (all hook/call RVAs, struct offsets, `SDL_DYNAPI` `.data` slots), `mgmp_sigs.generated.h` (122 byte signatures: 117 code, 5 data), `mgmp_resolve.cpp`, `mgmp_hooks.cpp`, `mgmp_tuning.h`, `mgmp_config.*`, `mgmp_gpak.*`, `mgmp_log.*`, `mgmp_crash.*`.
- `src/determinism/` — `TurnAction` layout (`0x88` B), sim RNG stream (`TLS+0x178`), ability slot/GON resolution, `TimeDelayStatusApplication` turn conversion.
- `src/net/` — TCP transport (`mgmp_net.*`), wire protocol (`mgmp_proto.h`), consistent hash ring.
- `src/session/` — core gameplay sync:
  - Battle: `mgmp_lockstep.*`, `mgmp_barrier.*`, `mgmp_split.*`, `mgmp_draft.*`, `mgmp_aim.*`, `mgmp_combatlock.*`, `mgmp_cursor.*` (board reticles).
  - Meta: `mgmp_session.*`, `mgmp_follow.*`, `mgmp_choice.*`, `mgmp_catsync.*`, `mgmp_invsync.*`, `mgmp_runhist.*`, `mgmp_savefile.*`, `mgmp_nodehash.*`, `mgmp_leave.*`, `mgmp_bytestream.*`.
  - House & UI overlay: `mgmp_house.*`, `mgmp_overlay.*` (GL 3.2 core screen-space cursors/pings across all screens).
- `src/ui/` — ImGui panel (`mgmp_ui.*`) and game UI helpers (`mgmp_gameui.*`).
- `lab/` — opt-in DLL inspection, control, paired transport and shared diagnostic headers. Only diagnostic targets and offline fixtures may add this include directory. Keep `MGMP_LIVE_INSPECT`, `MGMP_LIVE_CONTROL` and `MGMP_LAB_PAIR` off for shipping builds.
- `tools/` — `diff_desync.py`, `verify_sigs.py`, `gpak.py`, `net_test.ps1`, `save_snapshot.ps1`, `ida/gen_sigs.py`, `ida/recover_symbols.py`.

## Build, Verify & Debug Workflow

### Attended combat

- Start with the [shared gameplay notes](docs/testing/gameplay/README.md) and the [local dual-client handoff](docs/testing/local-dual-client-handoff.zh-CN.md). Read only the sections relevant to the encounter.
- The main Agent owns development, authorization checks, scheduling, save protection, fault investigation and acceptance. For an authorized combat session delegate tactical play to one battle Subagent with `fork_turns="none"`. Pass only the objective, approved scope, build/session details, stop conditions and document paths.
- One operator per session. The battle Subagent alone drives the attended CLI, including bounded auto play and takeover. The main Agent observes read-only evidence. Stop and confirm release before replacing an operator. Never run competing input streams. Do not expand automatic tactics to solve an encounter.
- The battle Subagent must leave mod and test code untouched. Stop on missing evidence or a fault, preserve local artifacts and return only a short outcome, exceptions, reusable findings and evidence paths. The main Agent rechecks receipts, paired traces, shutdown and saves, then merges verified lessons into the gameplay notes. Keep raw traces, identities and turn transcripts out of Git.

### Local validation

- **P57 default:** Run focused offline tests first. For live tests prefer an isolated local host and guest on one PC, using the CLI before desktop automation. Reserve a separate guest machine for platform, cross-machine or release checks that need it.
  - After the [local dual-client setup](docs/testing/local-dual-client-handoff.zh-CN.md), run `python -B tools/automation/local_menu.py $env:MGMP_LEGACY_EXE --home` in PowerShell. Use `--mod` with the menu build for menu-only checks. Keep `MGMP_LOCAL_MENU_PROBE` and `MGMP_LOCAL_HOME_PROBE` off in regular builds.
- **Build:** `cmake --build build --config Release` → outputs `build\Release\mgmp.dll` and `build\Release\mgmp_loader.exe`. Runtime trace logs are written to `build\Release\mgmp_trace_*.log`.
- **Desync triage:** `python tools/diff_desync.py <host_trace.log> <client_trace.log>` — pinpoints the first diverging turn hash (`rng`/`state`/`queue`) or `HALT`/`CRASH` and dumps paired context.
- **Verify signatures:** `python tools/verify_sigs.py "<path-to-Mewgenics.exe>"` — run whenever `mgmp_addresses.h` or `mgmp_sigs.generated.h` changes.
- **Inspect game data:** `python tools/gpak.py "<path-to-resources.gpak>" <filter>` to inspect `.gon` files inside the ~5 GB archive.
- **Legacy shared-save diagnostic (`tools/net_test.ps1`, opt-in only):**
  - Derives `build_host/` and `build_client/` configs from `build\Release\mgmp.json` (not `build\mgmp.json`).
  - Both instances share `%APPDATA%` saves — run `save_snapshot.ps1 -Snapshot` first.

## Quality checks and maintenance

- For P57 test work, branch from the latest `origin/test/p57-live-inspect`, push only the task branch and target `test/p57-live-inspect` in the PR. Same-repository PRs merge automatically after `Windows x64 Release` passes. Use a draft to hold for review. Verify the merge before reporting completion. See [TESTING.zh-CN.md](TESTING.zh-CN.md) for existing local work.
- Run `python -B tools/quality.py` for working changes. Add `--base <ref>` to include commits since the merge base. Checks cover tracked and non-ignored untracked files.
- Run `python -B tools/quality.py --release` before integration. It builds x64 in `build_quality/`, checks DLL and loader dependencies for lab sources and flags, and requires every named core test to run and pass. Use `--full` for all registered Release tests. Report skips and live coverage separately.
- Run `python -B tools/quality.py --lab` for paired diagnostics and station changes. It builds separately in `build_quality_lab/` and runs the offline fixtures. Never distribute that DLL as a regular release.
- Keep direct dependencies on networking, session, UI and lab code out of `src/determinism/`. Keep saves, private configuration, logs, game assets and build outputs out of Git.
- Treat growth, repeated blocks and frequently edited files as review prompts. Reassess responsibilities above roughly 800 code lines and explain growth above 1200. Avoid mechanical splits and keep file moves separate from behavior changes.
- Before adding a command, RPC or test helper, check existing consumers and alternatives. Record the user, purpose and retirement condition in the change description. When replacing a path, check released stations, historical evidence and manual diagnostics before removal. Preserve save protection, authorization and sync checks.

## Adding a Hook / Updating for a New Game Build

1. Open `Mewgenics.exe.i64` in IDA; on a new game build run `tools/ida/recover_symbols.py` first (treat recovered `glaiel::` names as leads — MSVC inlining/outlining can misattribute).
2. Update RVAs/offsets in `src/core/mgmp_addresses.h` (and on game updates, manually update the 3 `SDL_DYNAPI` `.data` slot RVAs by decoding `jmp cs:off_...` from each SDL thunk).
3. Run `tools/ida/gen_sigs.py` in IDA to regenerate `src/core/mgmp_sigs.generated.h`.
4. Verify with `python tools/verify_sigs.py "<Mewgenics.exe>"` and rebuild `Release`.

## Repo Rules & Non-Obvious Dead Ends

- **Use `python` (3.13), not `python3`.**
- **Commit `src/core/mgmp_sigs.generated.h`** (regenerating requires `.i64`, which clones don't have).
- **No hardcoded local paths** in `tools/` scripts (use `argv[1]`, `MEWGENICS_EXE` / `MGMP_ROOT`, or derived defaults).
- **Vendored `third_party/`** must be committed as files (no nested `.git`).
- **Dead ends (do not retry):**
  - Hooking static `SDL_*` stubs instead of `SDL_DYNAPI` `.data` slots (overwritten at runtime by `SDL_InitDynamicAPI`).
  - `MewDirector::ContinueAdventure` live-apply (unconditionally destroys `House` and frees the live cat registry).
  - Vtable-slot name propagation across game updates (MSVC ICF folds ~1600 empty virtuals into one function).
  - Creating a bare SWF `glaiel::Renderer` (`Renderer::init`) without its native controller: every SWF `MovieClip` starts with `playing = true`, and Mewgenics stores UI layouts/states on root timeline frames (`CatTest`, `CombatMenu`, buttons, etc.), so an unstopped clip cycles all states at 60 fps. Always call `gotoAndStop` (`gameui_goto_label` / `gameui_goto_frame`) immediately after creating a `Renderer` unless the root timeline is genuinely meant to loop.
  - Detailed per-module invariants live in the module headers/comments (`mgmp_lockstep.cpp`, `mgmp_catsync.cpp`, `mgmp_house.cpp`, `mgmp_overlay.cpp`, `mgmp_cursor.cpp`) — read them before editing.
