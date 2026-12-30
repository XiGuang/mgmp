# mgmp — mew genics multi player

an awesome and very cool mod that allows you to play with your friends

you can watch the gameplay [here](https://youtu.be/tgWJtkz0ujo)

currently it uses own loader (cause i wasn't into mewgenics modding)

## Status

This fork supports the following ways to play. See the [中文联机与结算指南](STEAM.zh-CN.md)
for setup, backups, and the two-PC test plan.

| Connection | Shared host campaign | Own cats |
| --- | --- | --- |
| TCP, direct IP | 2–4 players | 2 players |
| Steam friends | 2 players | 2 players |
| Steam room code, host approval per request | 2 players | 2 players |

Steam and Own cats are experimental. Two real Steam accounts completed an
alley adventure on P46-R3. A later P47-R1 session matched 267 turns and 34
node checks but timed out before settlement. On P53-R2 the host could start
a battle while the guest still had an event or the backpack open. P54-R1 waits
for the guest to return to the map before committing the checkpoint. Its tests use local
Windows processes, real loopback TCP, simulated Steam callbacks and archived
copies. Live two-PC play and native character rendering still need testing.
Live reports are kept separately from public packages.
Desyncs can occur. Use separate test saves and back up
both players' saves with the game closed. **Play only with trusted people.**
The host sends a campaign copy, even with Own cats enabled. TCP has no
authentication or encryption. Use a trusted LAN or a private VPN for TCP.

## What you need

- 64-bit Windows, Mewgenics `1.1.21239` (Steam build `25143593`).
- The same mod build on all PCs. **P57-R1** uses protocol **57** for starting
  route agreement. P56 and earlier clients cannot connect. Keep the game
  data and other mods identical.
- Own cats needs Windows SQLite 3.37+ with serialize/deserialize support.

## Windows updates

[Download the slot or lab build](https://github.com/XiGuang/mgmp/tree/mgmp-updates).
Starting with P56-R3, packaged launches check a signed manifest on GitHub.
Accept to update and relaunch, or decline to play offline. Close the game
before updating. Local settings and saves stay in place. Previous files move
to `mgmp-backup-*/old`. Remove `mgmp-update.enabled` to opt out.
Use `--check-update` for a read-only check, `--update` for manual installation
or `--no-update` to launch once without checking.

Maintainers increment the revision and label in `src/core/mgmp_build.h`.
On the signing PC, run `python tools/publish_release.py --publish` after
CMake configuration. Omit `--publish` for a local package. The script builds
Release, runs CTest and installer checks, signs both ZIP digests and pushes
the distribution branch and tag together. It needs Python packages
`cryptography` and `pywin32`, Git push access and the original Windows user's
DPAPI-protected signing key under `%LOCALAPPDATA%/mgmp-publish`. Keep this
key private. Losing access requires manual distribution of a new trust root.
Player installs need none of those build tools.

## Choosing a starting route together in P57-R1

With **Own cats** and the native box, wait for 4/4, then both click the
game's adventure button. Before class selection, the starting route sheet
shows the chapters unlocked in both home saves. If neither player has
unlocked the Desert, both automatically agree on the Alley on Normal.
If only one has unlocked it, both confirm the Alley on Normal.

The host picks a difficulty and proposes a chapter. The guest can accept
the proposal or suggest a different combination. If the host adopts a
suggestion, the guest still has to accept it. A change or withdrawal
invalidates earlier confirmations. Cancelling ends this departure for both
players. Return to the main menu to regroup.

After agreement each player chooses classes and equipment independently.
**If the game shows chapter selection, pick the agreed chapter and
difficulty on each PC.** The mod reminds you during prep. It does not
operate the native selector. Difficulty is a preference. The mod verifies
the actual chapter of each private map before sharing the loadout and
requires the two map filenames to match before merging. Even two identical
choices of the wrong chapter stop the launch. Regroup from the main menu.
Solo play, shared host campaigns and route suggestions on the joint map
keep their previous controls.

## Inspecting the party and returning home

With **Own cats** and the native box, hover over a partner cat in the
house, class chooser or equipment screen. Click to pin its details and
press Esc to dismiss them. Hover over a worn item or select one of the five
slots on the pinned card. The paw tab opens a four-cat roster even when
the native models are hidden. It also appears while waiting on the map.
The roster shows growth and injury-adjusted stats, with the fixed class
and equipment modifiers on a separate line. Triggered effects, passive
bonuses and other modifiers can change the numbers in battle.

Hover over an attribute to see individual contributions from growth, injuries,
class and each worn item. Hover over skills for the locally available effect
at that rank. Click to pin a note, then press Esc to close the note first.
The guest and host can both inspect the four cats while the group loads.

Each player still uses the original menus and their own temporary copy.
Only their own two cats can be equipped. Before sending the final loadout,
the mod checks each worn and packed item against that player's home
inventory, backpack and the two selected cats' gear. Known launch gifts
have a separate allowance. The shared adventure inventory starts after
the two private launches have been merged.

On a successful return, select a cat on either side to compare its verified
launch and return records. The loot grid uses equipment **slot** symbols
and keeps each item's original number. Click a tile to inspect it before
committing a pick. Review each player's awards, carried item changes and
local overflow before confirming the split. Each player still authorizes
their own backup and save. Missing optional details do not prevent a payout.

## Joining the four-cat map in P56-R3

Departure order is flexible. Wait for the party banner to clear on both maps
before using the backpack. If it is already open, close it without editing gear.
Each peer keeps the validated joint save queued until the local map is clear.
The reload checks again before destroying the old director.

## Steam battle recovery in P56-R3

Both players must update. Steam control splits, human actions and turn hashes
use one ordered sequence in each direction. Receipts confirm queue admission.
Unconfirmed frames retry after 750 ms. A 45-second loss of progress ends
the connection so the pair can resume the last confirmed checkpoint.

The slot-resume package uses native slots. Run preflight with the game closed
and reopen your original slot in the same role. The separate lab package uses
a private copy. Do not move saves between modes.

## Adventure box in P56-R3

Adult strays in the current house roster can depart on arrival. Kittens
under age two cannot join. Use the same revision on both PCs. The game
can show X instead of End Day when emergency strays arrive. Select two
eligible cats per player and wait for 4/4 before both players depart.

## Resume a suspended P54 test run

Close the game on both PCs. On each PC, copy its own entire `mgmp-lab` folder
into a fresh P57-R1 extraction **before** preflight. Keep the old folders as
backups. Reopen the original slot in P57-R1 in the same roles. Battle checkpoints
automatically replay from the start. With a map checkpoint, the host picks
the next node after both players return to the map.

P56-R3 identifies native passive grants in each player's launch bag. If P54-R1
refused to settle a return before the draft because of Smash sticks, resume
the same checkpoint on both PCs, then select the home node again. The guest
picks first. Each player must approve the split and save separately. Unresolved
ownership of genuine private equipment still stops settlement safely.

## Getting it running

### 1. Build or extract this fork

The P57-R1 Windows x64 lab ZIP includes a ready-to-use private test
profile. Extract it into a fresh writable folder on each PC. With Steam
signed in and the game closed, run `mgmp_preflight.exe` once on each PC and
check for **VERIFIED** and **LAB**. The tool checks local backups and creates
a private copy based on Steam slot 1 in `mgmp-lab/<account>/campaign01.sav`.
If it says **STOP**, resolve that problem before playing. Existing copies are
preserved. The game makes new `mx*.sav` temporary mirrors in its saves directory.

With `debug.test_copy` enabled, Own cats is locked on, and only the lab
copy can receive settlement. Its backups are in the adjacent `mgmp_backups`
directory. To select other backed-up test slots, set `debug.test_copy` to
`false` before launching. In this mode the native game saves ordinary home play
directly in the selected slot. Adventure rewards still require explicit approval. The source template defaults to shared campaign mode.

[Upstream releases](https://github.com/SanTertrust/mgmp/releases) cover the
original TCP version. Build this branch with CMake, MSVC and a recent Windows SDK.

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release
```

Keep `mgmp_loader.exe`, `mgmp.dll` and `mgmp.json` in one directory
(`build\Release` after building). The build preserves an existing config.
The template uses `"game": "auto"` for a registered Steam installation.
If detection fails, set the full path to `Mewgenics.exe` in the JSON, with
doubled backslashes.

### 2. Launch and choose a campaign mode

Leave `net.role` set to `off` and `ui.enabled` set to `true` for manual
connections. Sign in to Steam for Steam play and run `mgmp_loader.exe` on
each PC. P56-R4 adds **Multiplayer** at the title and a paw tab for your
room and party. F1 toggles diagnostics. For a game already running at the main
menu, `mgmp_loader.exe --attach <pid>` is also supported.

Choose **Own cats** and create or join a room. Select your own save when
prompted. The room flow continues at home. Lab players use slot 1. You can
also click the paw in your home with an empty box in this mode. Keep at most
two cats in the box when connecting. The X folds away the paper and leaves
the room connected. Use **Leave party** before both players confirm
departure to keep playing solo. In **Host's save** mode, connect at the main
menu before the host chooses a campaign. Setting `ui.visible` to `true` opens
the paper on the first title screen. The default is folded.

### 3. Connect

- **Steam room code** — Create room, copy the code and share it privately.
  Any Steam player with the code can request access. The host checks the Steam
  ID and approves or declines each request. The code is valid for ten minutes.
  Closing the room invalidates it. An established game outlives the code.
- **Steam friends** — Refresh Steam friends, select each other and choose
  Host for friend or Join friend. The host can also send an invitation.
  With the mod already running, accepting the Steam invite opens a confirmation
  under **Steam friends**. Choose **Accept and join**. Manual selection works independently.
- **TCP** — On the host, choose Host. On each client, enter the host's address
  and the same port, then Join. For automatic TCP startup set `net.role` to
  `host` on one PC and `client` on the rest. A client example follows.

```json
{
  "game": "auto",
  "net": { "role": "client", "addr": "192.168.1.10", "port": 27600,
           "control": "auto", "own_cats": false }
}
```

### 4. Play and settle

**Shared campaign** — the host selects the campaign and keeps progress.
Clients follow a local mirror. Split control of the host's party.

**Own cats** — the default `net.native_box` is true. Each player
loads their own home. Put two adult, unretired cats in the native adventure
box. Read-only partner cats use native models and equipment icons. The mod
does not capture or transmit screen images. Only local cats can be moved.
Either player's roster change invalidates both ready flags. Both players
click the original adventure button at 4/4 and confirm the game's short-party
prompt. Agree on a starting route, then choose classes and gear from your own
inventory. Match the agreement if the native chapter selector appears.
Either player can launch first. Wait until
both maps have loaded the four-cat party. If the merge stops, return to the
menu and reselect your slot. Each player controls their own cats.

**During the run** the guest can click a node to suggest it to the host.
The host chooses the route. Finish any event or close the inventory when
prompted. The guest sees a read-only preview of the host's equipment and bag.
Return to the map before reopening native slots to check the changes.
The loot draft reads item names and effects from the installed game.

**Save and resume together**. In the joint adventure, click the paw tab for
**Save and exit together** or **Retry this battle**. Either player can
initiate. Their partner has 30 seconds to agree. Let the game return to
its own menu. If prompted, use Esc and Quit to Menu. Keep the same mod
directory and the original save on each PC. Next time, select the same
local slot and choose **Continue co-op adventure**. Reconnect in the
original roles via Steam (same accounts, friends, invite or a new room
with manual approval) or the original TCP pairing.

The host saves a map before entering each node and after stable returns
to the map. Both peers verify it before entering. A restart checks the
current node and all 32 seed bytes, then replays the battle from its
start. Unfinished shops, events and upgrades resume on their preceding
map. An interruption can lose activity since the last common checkpoint.
The mod reserves this slot until the adventure is resumed and finished
or explicitly abandoned. Keep `mgmp_runs`, `mgmp_returns` and
`mgmp_backups` private. Do not edit the reserved slot or open it in
another instance. Keep each suspended native box run on its original build.

A successful return opens a shared in-game draft. The guest picks first.
Each pick waits for a receipt. Approve the split, then back up and apply
locally on each PC. Wait for both saves and both return buttons. The
connection remains open for another trip. Select an item to view its effects
before pressing **Pick this item**. Picks are final.
After a disconnect, reconnect from the original slot to finish the draft
and any pending local payments. Check both receipts. A recovered draft
finishes at the save picker, where you can reopen your own home.

- Each player receives the full positive gold gain and 80% of the positive
  food gain, rounded to the nearest whole unit. For example, gaining 18 food
  gives 14 to each player. Returns already recorded for review on P54 retain
  the previous split. Shared chapter clears advance each player's
  own normal-mode win counts, supported maps, classes and boss thresholds.
  When both players have unlocked the hard path, a first hard clear of
  the Alley or Junkyard can also advance local chapter and class records.
  Local quest state, NPC conversations, housing and furniture stay private
  to each settlement. Unsupported events are skipped. The host still sends
  a temporary campaign snapshot, so connect only to trusted partners.
- Survivors keep growth, birthdays and newly worn gear. Dead cats retain
  their original records. Used and broken carried items are deducted,
  remaining old gear returns to the original owner with wear. The last
  verified home-entry checkpoint can distinguish a used backpack item
  from a fresh drop if wear and relative sort positions agree. Identical
  items consumed and replaced between two observations can be ambiguous.
  Recover any overflow from trash before ending the day.
- Before approval a failed or interrupted adventure preserves the departure
  slot. Completed writes on one PC cannot automatically roll back if the
  other PC disconnects. See `mgmp_returns` for private checkpoints and
  `mgmp_backups` for the original slot backup. Never share these folders.
- Set `net.native_box` to false on both PCs for the legacy temporary house
  workflow. Both independent modes use the new gold rule. The separate
  historical recovery tool retains its original payout rules.

## While you are playing

F1 toggles diagnostics and the log viewer. File logging continues with F1 hidden.
Each PC keeps its own timestamped trace beside the loader. Run
`python tools/coop_trace.py <log-or-loader-folder>` from the source tree for
a read-only summary with trace sequence numbers. The other player's cursor is visible
in battle. For a desync, compare both timestamped traces next to the loaders
with `python tools/diff_desync.py <host.log> <client.log>`. Remove personal
paths, names and account details before sharing logs.

---

## Terminal simulation for developers

Build the `mgmp_ctl` target with `MGMP_BUILD_TESTS=ON` and run
`build\Release\mgmp_ctl.exe --demo` for a scripted departure. Run without
arguments to send commands interactively. Try `help`, `both box add 1 2`,
`both ready`, `host route propose desert hard`, `guest route accept 1`,
`both launch` and `sync check` in one session.

The tool starts two temporary peers over real loopback TCP. It exercises
the mod's route negotiation, loadout checks and shared map creation using
synthetic homes and simulated native scenes. It stops at the joint map.
It never launches the game. Use `--json` for one response per command and
`--batch` to exit on the first failure. The interactive tests are registered
in CTest under `test_mgmp_ctl`.

For read-only queries against an already running lab copy, build a separate
DLL with `MGMP_LIVE_INSPECT=ON` and enable `debug.test_copy`,
`debug.live_inspect` and `net.native_box`. Try `mgmp_ctl --live status` or
`mgmp_ctl --live --json --watch 120 route status`. The diagnostic DLL only
publishes local snapshots. See the [Chinese CLI guide](tools/MGMP-CTL.zh-CN.md)
for snapshot sources and limits. The default DLL omits the observer.

## Project layout

```
src/core/          loading, hooking, logging, config, crash reporting
src/determinism/   random number tracking, recording and replay
src/net/           the network transport and the message format
src/session/       everything that actually keeps two games in step
src/ui/            the debug panel and the on-screen overlay
loader/            mgmp_loader.exe
tests/             unit tests for the logic that can be tested alone
tools/             Python and PowerShell helpers used while developing
third_party/       Dear ImGui, MinHook, stb_image, nlohmann/json
```

Run the tests with:

```powershell
ctest --test-dir build --build-config Release
```

---

## A note on what this is

there's no mewgenics code and data. to use mgmp you HAVE to buy the game

Tyler Glaiel and Edmund McMillen clearly have nothing to do with this project

(but ​​AI certainly does)
