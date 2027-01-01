"""Prepare fresh P57-R1 test copies and probe the supported Steam installation.

Only this invocation's freshly deployed clients can be operated or closed.
Only the explicit control scenarios may select the lab copy. No force-kill,
Steam emulation or loader attach. Raw artifacts
stay in build/test-results. Run from the source checkout with Python 3.13.
"""
import argparse
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import re
import secrets
import shutil
import socket
import subprocess
import tempfile
import time

if __package__:
    from . import battle_sync
    from .steam_launch import Launch
else:
    import battle_sync
    from steam_launch import Launch

ROOT = Path(__file__).resolve().parents[2]
RESULTS = ROOT / "build/test-results"
BINARIES = ("mgmp_loader.exe", "mgmp_preflight.exe", "mgmp_ctl.exe", "mgmp.dll")
BUILD = "P57-R1"
STEAM_BUILD = "25143593"
BOOT_NAMES = ("MainMenu", "SaveSelectionScreen", "House", "Map", "Battle", "LevelUp", "Tutorial",
              "Cutscene", "PauseMenu", "YesNoPrompt", "ClassChooser", "StorageItems", "ActSelection")
CONFIRM_SCENARIOS = {"confirm-attack": "attack", "confirm-move": "move", "confirm-spell": "spell"}
TARGET_SCENARIOS = {"targets": "attack", "targets-move": "move", **CONFIRM_SCENARIOS}
TURN_SCENARIOS = ("turn", "preview", *TARGET_SCENARIOS)
CLASS_SCENARIOS = ("classes", "launch", *TURN_SCENARIOS)
PREP_SCENARIOS = ("prep", "prep-view", *CLASS_SCENARIOS)
CONTROL_SCENARIOS = ("home", "listen", "box", *PREP_SCENARIOS)
PREP_ERRORS = ("outside_prep", "prep_blocked", "prep_detached", "prep_controller_unavailable",
               "prep_focus_pending", "prep_roster_pending", "prep_roster_invalid", "prep_entries_unavailable", "prep_tag_unreadable",
               "prep_item_unreadable", "prep_buttons_unavailable")
PREP_BUTTONS = ("class_tag", "item_box", "selector_1", "selector_2", "selector_3",
                "chooser_1", "storage_1", "storage_2", "storage_3", "storage_4", "storage_5")
OUTCOMES = ("battle_slot_presented", "picker_observed", "lab_home_observed", "loopback_listener", "connected",
            "private_save_verified", "review_observed", "home_requested", "invalid_resume", "stale_review", "wrong_exit",
            "suspend_proposed", "suspend_committed", "stale_run", "suspend_changed",
            "event_choice_observed", "event_closed", "missing_event_callback", "event_offer_changed", "not_event_owner",
            "treasure_returned", "treasure_spent", "treasure_entry_changed", "wrong_treasure_binding",
            "missing_chest_button", "multiple_treasure_buttons", "shop_returned", "not_shop_host",
            "shop_entry_changed", "shop_exit_spent", "wrong_shop_binding", "multiple_shop_exits", "missing_shop_exit",
            "event_spent", "event_unavailable", "pause_peer_unavailable",
            "box_add_observed", "box_remove_observed", "box_mismatch", "native_placement_rejected",
            "drag_in_progress", "home_unavailable", "ineligible_cat", "placement_unavailable",
            "unreadable_actor", "ambiguous_actor", "actor_unavailable", "box_unavailable",
            "unreadable_box", "box_limit", "inconsistent_location", "already_boxed",
            "room_unavailable", "not_boxed", "unknown_origin", "invalid_cat",
            "prompt_owner", "prompt_missing", "unexpected_prompt", "prompt_roster",
            "prep_observed", "ready_observed", "roster_or_session_changed",
            "proposal_observed", "route_agreed", "route_changed", "stale_route", "wrong_role",
            "route_not_editable", "route_unavailable", "disconnected", "deadline", "precondition",
            "build_incompatible", "resources_incompatible", "handshake_refused", "scene_or_profile_changed",
            "chapter_page_observed", "native_start_returned", "multiple_starts",
            "safety_gate", *PREP_ERRORS, "invalid_job", "prep_unavailable", "prep_party_changed",
            "prep_assignment_invalid", "not_local_cat", "already_focused", "prep_index_limit",
            "wrong_prep_page", "unassigned_class", "wrong_focus", "class_already_set",
            "class_unavailable", "ambiguous_class", "ambiguous_prep_button", "prep_button_unavailable",
            "prep_binding_changed", "prep_changed", "focus_observed", "class_observed", "storage_observed",
            "button_unavailable", "connection_unavailable", "control_error", "reader_left",
            "map_choice_unavailable", "map_choice_changed", "map_choice_spent", "map_entry_changed",
            "node_entry_observed", "stale_battle_input", "wrong_battle_owner", "end_button_unavailable",
            "battle_input_spent", "battle_receipt_changed", "end_turn_observed",
            "skill_unavailable", "skill_already_selected", "skill_binding_changed",
            "skill_preview_observed", "skill_preview_changed", "target_unavailable",
            "ability_applied", "concurrent_input", "target_adapter_unavailable",
            "invalid_request", "stale_or_conflicting_id", "busy", "control_unavailable",
            "pid_mismatch", "missing_lab_key", "reply_timeout", "reply_lost", "pipe_busy")


class Stop(Exception):
    def __init__(self, reason, status="BLOCKED"):
        super().__init__(reason)
        self.status = status


def check(condition, reason, status="BLOCKED"):
    if not condition:
        raise Stop(reason, status)


def utc():
    return datetime.now(timezone.utc).isoformat(timespec="seconds")


def sha(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").digest()


def game_path():
    """Locate the supported installation without reading account state."""
    import winreg
    key = r"SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\Steam App 686060"
    for view in (winreg.KEY_WOW64_64KEY, winreg.KEY_WOW64_32KEY):
        try:
            with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, key, 0, winreg.KEY_READ | view) as k:
                game = Path(winreg.QueryValueEx(k, "InstallLocation")[0]) / "Mewgenics.exe"
                if game.is_file():
                    break
        except FileNotFoundError:
            pass
    else:
        raise Stop("game_unregistered")
    manifest = game.parents[2] / "appmanifest_686060.acf"
    check(manifest.is_file() and re.search(r'(?im)^\s*"buildid"\s+"' + STEAM_BUILD + r'"\s*$',
                                          manifest.read_text(encoding="utf-8")), "unsupported_build")
    check((game.parent / "steam_api64.dll").is_file() and
          not (game.parent / "steam_appid.txt").exists(), "unexpected_steam_install")
    return game


def installed():
    import winreg
    game = game_path()
    with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r"Software\Valve\Steam\ActiveProcess") as k:
        user = winreg.QueryValueEx(k, "ActiveUser")[0]
        check(user, "no_steam_user")
    return game, str(76561197960265728 + user)


def campaign_files():
    root = Path(os.environ["APPDATA"]) / "Glaiel Games/Mewgenics"
    # mx* files are working mirrors. Compare all real campaign files on disk
    # without opening a database or taking a checkpoint.
    return {p: sha(p) for p in root.glob("*/saves/*.sav")
            if re.fullmatch(r"(?:steam)?campaign\d+\.sav", p.name, re.I)}


def profiles():
    result = campaign_files()
    check(result, "no_campaign_files")
    return result


def environment():
    check(not any(os.environ.get(k) for k in
                  ("MGMP_DLL", "MGMP_NOFOLLOW", "MGMP_NOINJECT", "MGMP_WAIT")),
          "loader_override")
    return dict(os.environ, MGMP_FOLLOW_TIMEOUT="30")


def run(args, timeout=30, **kwargs):
    return subprocess.run(args, stdin=subprocess.DEVNULL, capture_output=True, timeout=timeout,
                          creationflags=subprocess.CREATE_NO_WINDOW, **kwargs)


def processes(close=None, *, steam_parent=None):
    # Only JSON data crosses this boundary. No caller-supplied shell commands.
    script = r"""
    $ErrorActionPreference = 'Stop'
    [Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
    foreach ($client in [Diagnostics.Process]::GetProcessesByName('Mewgenics')) {
        $client.Refresh()
        $birth = $client.StartTime.ToUniversalTime().Ticks.ToString()
        $mods = @($client.Modules | Where-Object ModuleName -eq 'mgmp.dll' |
                  ForEach-Object { $_.FileName })
        $late = $false
        if ($env:LAB_CLOSE_ID -and $client.Id -eq [int]$env:LAB_CLOSE_ID -and
            $birth -eq $env:LAB_CLOSE_TIME -and $client.Path -eq $env:LAB_CLOSE_GAME) {
            if ($env:LAB_CLOSE_STEAM -and !$mods.Count -and $client.MainWindowHandle) {
                $record = Get-CimInstance Win32_Process -Filter ("ProcessId=" + $client.Id)
                $launcher = [Diagnostics.Process]::GetProcessById($record.ParentProcessId)
                if ($launcher.Path -eq $env:LAB_CLOSE_STEAM -and $launcher.StartTime -lt $client.StartTime) {
                    $late = $client.CloseMainWindow()
                }
            } elseif (!$env:LAB_CLOSE_STEAM -and $mods.Count -eq 1 -and $mods[0] -eq $env:LAB_CLOSE_MOD) {
                [void]$client.CloseMainWindow()
            }
        }
        $info = @{pid=$client.Id; birth=$birth; exe=$client.Path; mods=$mods}
        if ($late) { $info["late_close"] = $true }
        $info | ConvertTo-Json -Compress
    }
    exit 0
    """
    env = dict(os.environ, LAB_CLOSE_ID="", LAB_CLOSE_STEAM="")
    if close:
        env.update(LAB_CLOSE_ID=str(close["pid"]), LAB_CLOSE_TIME=close["birth"],
                   LAB_CLOSE_GAME=close["exe"], LAB_CLOSE_MOD="" if steam_parent else close["mods"][0],
                   LAB_CLOSE_STEAM=str(steam_parent) if steam_parent else "")
    ps = Path(os.environ["SystemRoot"]) / "System32/WindowsPowerShell/v1.0/powershell.exe"
    p = run([ps, "-NoProfile", "-NonInteractive", "-Command", script], env=env, timeout=12)
    check(p.returncode == 0, "process_check_failed")
    return [json.loads(line) for line in p.stdout.splitlines() if line.strip()]


def matching(client, game, folder):
    return (Path(client["exe"]) == game and len(client["mods"]) == 1
            and Path(client["mods"][0]) == folder / "mgmp.dll")


def configuration(role, port, key=None):
    cfg = json.loads((ROOT / "mgmp.json.template").read_text(encoding="utf-8"))
    cfg["game"] = "auto"
    cfg["net"].update(role={"host": "host", "guest": "client", "solo": "off"}[role],
                      port=port, addr="127.0.0.1", control="auto", loopback_only=True,
                      own_cats=True, native_box=True)
    cfg["ui"].update(enabled=True, visible=False)
    cfg["debug"].update(test_copy=True, live_inspect=True, follow=True, join_barrier=True,
                        desync_halt=True, follow_delay_ms=0)
    if key:
        check(role == "solo" and re.fullmatch("[0-9a-f]{32}", key), "bad_control_profile")
        cfg["debug"].update(live_control=True, control_key=key)
    return cfg


def verify_preflight(code, output):
    check(code == 0 and re.search(rb"(?m)^VERIFIED\s", output)
          and re.search(rb"(?m)^LAB\s", output) and not re.search(rb"(?m)^STOP\b", output),
          "preflight_refused")


def loader_result(code, log):
    if code and b"Game already running" in log:
        raise Stop("loader_rejected_duplicate")
    if code and b"first process exited before frame 1" in log:
        if b"0xC0000005" in log:
            raise Stop("access_violation_before_first_frame")
        raise Stop("exited_before_first_frame_no_steam_relaunch")
    if code and b"No new game ready at" in log:
        raise Stop("steam_launch_timeout")
    check(not code, "loader_failed")


def snapshot(folder, pid, *, source="game"):
    p = run([folder / "mgmp_ctl.exe", "--live", "--json", "--pid", str(pid), "snapshot"],
            timeout=6)
    check(not p.returncode, "observer_unavailable")
    r = json.loads(p.stdout)
    s = r["state"]
    check(r["ok"] is True and r["mode"] == "live" and s["source"] == source and
          s["schema"] == 1 and s["build"] == BUILD and s["pid"] == pid, "observer_mismatch")
    return r


def foreground_window():
    import ctypes
    u = ctypes.windll.user32
    u.GetForegroundWindow.restype = ctypes.c_void_p
    return u.GetForegroundWindow()


def focus(pid):
    import ctypes
    window = foreground_window()
    if not window:
        return None
    owner = ctypes.c_ulong()
    ctypes.windll.user32.GetWindowThreadProcessId(ctypes.c_void_p(window), ctypes.byref(owner))
    return owner.value == pid if owner.value else None


def startup(history, state):
    """Keep only known scene transitions, including suspended tutorial overlays."""
    current = [(name if row["suspended"] is False else name + "_suspended")
               for name in BOOT_NAMES for row in state["scenes"] if row["name"] == name]
    if not history or history[-1] != current:
        if len(history) == 32:
            history.pop(1)
        history.append(current)
    return (state["scene"] == "MainMenu" and "MainMenu" in current
            and state["switching"] is False and state.get("scene_controllable") is True)


def control(folder, pid, key, request_id, command, timeout_ms=10000, *, cat=None, run=None,
            round=None, act=None, preference=None, job=None, selection=None):
    request = dict(id=request_id, command=command, timeout_ms=timeout_ms)
    if selection is not None:
        keys = {"map select": {"fingerprint", "at", "node", "type"},
                "event select": {"offer", "node", "sequence", "count", "index"},
                "shop exit": {"fingerprint", "node", "sequence"},
                "treasure open": {"fingerprint", "node", "sequence"},
                "settlement pick": {"review", "picked", "index"},
                "settlement approve": {"review", "picked"},
                "settlement apply": {"review", "picked"},
                "settlement reopen": {"review", "picked"},
                "session suspend": {"run"},
                "battle end-turn": {"ordinal", "turn", "actor", "request", "native_applies"},
                "battle select": {"ordinal", "turn", "actor", "request", "native_applies", "skill", "index"}}
        keys["battle confirm"] = keys["battle select"] | {"mode", "x", "y"}
        keys["event finish"] = keys["event select"]
        check(type(selection) is dict and set(selection) == keys.get(command)
              and all(x is None for x in (cat, run, round, act, preference, job)), "invalid_selection")
        if command == "battle confirm":
            m, x, y = (selection[k] for k in ("mode", "x", "y"))
            check(battle_sync.number(m, 2) and battle_sync.vector([x, y]) and
                  ((0 <= x < 256 and 0 <= y < 256) if not m else
                   (max(abs(x), abs(y)) == 1)), "invalid_selection")
        if command in ("battle select", "battle confirm"):
            check(battle_sync.valid_skill(dict(kind=selection["skill"], index=selection["index"])),
                  "invalid_selection")
        request.update(selection)
    if cat is not None:
        request["cat"] = cat
    if job is not None:
        check(command == "class select" and cat is not None, "invalid_class_fields")
        request["job"] = job
    if any(x is not None for x in (run, round, act, preference)):
        check(command in ("route propose", "route accept") and cat is None, "invalid_route_fields")
        request.update(run=run, round=round, act=act, preference=preference)
    result = subprocess.run([folder / "mgmp_ctl.exe", "--control", "--pid", str(pid),
                             "--json", "--batch"], input=(json.dumps(request)+"\n").encode(),
                            env=dict(os.environ, MGMP_LAB_KEY=key), capture_output=True,
                            timeout=timeout_ms/1000+4, creationflags=subprocess.CREATE_NO_WINDOW)
    r = json.loads(result.stdout)
    check(r["mode"] == "control" and r["id"] == request_id and r["command"] == command and
          r["result"] in ("success", "refused", "timeout", "failed") and
          (command != "map select" or request.get("type") != 4 or type(r.get("confirmation_dispatched")) is bool) and
          r["ok"] is (r["result"] == "success") and result.returncode == int(not r["ok"]),
          "invalid_control_response", "FAIL")
    return r


def loopback_listener(pid, port):
    ps = Path(os.environ["SystemRoot"]) / "System32/WindowsPowerShell/v1.0/powershell.exe"
    script = r"""
    $ErrorActionPreference='Stop'
    $listeners=@(Get-NetTCPConnection -State Listen | Where-Object {
        $_.OwningProcess -eq [int]$env:LAB_OWNER -and $_.LocalPort -eq [int]$env:LAB_PORT
    })
    if ($listeners.Count -eq 1 -and $listeners[0].LocalAddress -eq '127.0.0.1') {exit 0}
    exit 2
    """
    p = run([ps, "-NoProfile", "-NonInteractive", "-Command", script],
            env=dict(os.environ, LAB_OWNER=str(pid), LAB_PORT=str(port)), timeout=12)
    check(p.returncode != 2, "unexpected_listener", "FAIL")
    check(p.returncode == 0, "listener_query_unavailable")


MAP_EVIDENCE = ("observed", "unobserved", "moving", "wrong_source", "source_incomplete",
                "bad_outgoing", "ambiguous_node", "unknown_node", "wrong_map", "bad_incoming",
                "not_adjacent", "closed_node", "wrong_clip", "inactive")
BUTTON_EVIDENCE = ("available", "unobserved", "unbound_button", "unsupported_trigger", "disabled",
                   "blocked", "cooldown", "wrong_subject", "stale_subject", "invalid_bar",
                   "ambiguous_button", "not_local")


def local_bar(p):
    """Strip local-only labels before applying the same bar checks as the paired driver."""
    slots = p.get("slots")
    if type(slots) is not list or len(slots) > 67 or not all(type(s) is dict for s in slots):
        return {}
    return dict(p, slots=[dict(kind=s.get("kind"), index=s.get("index")) for s in slots])


def ready_preview(p, kind=None):
    choices = battle_sync.local_selection_options(local_bar(p))
    if kind:
        choices = [s for s in choices if s["kind"] == kind]
    if not choices:
        return None
    order = ("attack", "move", "spell", "bonus")
    return min(choices, key=lambda x: (order.index(x["kind"]), x["index"]))


def map_edges(m):
    """One-step destinations keyed by native type and node index. No pathfinding."""
    check(m.get("direct_status") == "observed", "unobserved_map_edges", "INCONCLUSIVE")
    full = "direct_other" in m or "direct_count" in m
    check(type(m.get("count")) is int and type(m.get("at")) is int
          and 0 <= m["at"] < m["count"] <= 512, "invalid_map_edges", "FAIL")
    ids, edges = set(), {}
    for field in (("direct_combat", "direct_other") if full else ("direct_combat",)):
        rows = m.get(field)
        check(type(rows) is list and len(rows)+len(ids) <= 16, "invalid_map_edges", "FAIL")
        for row in rows:
            check(type(row) is dict and type(row.get("index")) is int
                  and 0 <= row["index"] < m["count"] and row["index"] != m["at"] and row["index"] not in ids
                  and type(row.get("type")) is int and 0 <= row["type"] < 2**32
                  and (5 <= row["type"] <= 8) == (field == "direct_combat")
                  and row.get("ready") is (row.get("reason") == "available")
                  and row.get("reason") in ("available", "wrong_map", "bad_incoming", "not_adjacent",
                                            "closed_node", "unbound_button", "wrong_clip", "inactive",
                                            "unsupported_trigger", "disabled", "blocked", "cooldown"),
                  "invalid_map_edges", "FAIL")
            ids.add(row["index"])
            edges[row["type"], row["index"]] = row["reason"]
    if full:
        check(type(m.get("direct_count")) is int and len(edges) == m["direct_count"],
              "invalid_map_edges", "FAIL")
    return edges


def combat_nodes(m):
    """Only combat buttons can be selected. Older stations show just that subset."""
    if m.get("direct_status") != "observed":
        return []
    return sorted(k for k, reason in map_edges(m).items() if 5 <= k[0] <= 8 and reason == "available")


class Lab:
    run_prefix = "lab-"
    menu_timeout = 45

    def __init__(self, scenario, build, guest_path=False):
        self.bin = build.resolve() / "Release"
        self.scenario = scenario
        self.guest_path = guest_path
        self.clients = {}
        self.connected_run = None
        self.slots = {}
        self.key = secrets.token_hex(16) if scenario in CONTROL_SCENARIOS else None
        self.keys = {"solo": self.key} if self.key else {}
        self.sequences = {}
        self.before = None
        RESULTS.mkdir(parents=True, exist_ok=True)
        self.root = Path(tempfile.mkdtemp(prefix=self.run_prefix+time.strftime("%Y%m%d-%H%M%S-"), dir=RESULTS))
        revision = subprocess.check_output(["git", "-C", ROOT, "rev-parse", "HEAD"]).decode().strip()
        self.report = dict(started=utc(), commit=revision, mod=BUILD, game_build=STEAM_BUILD,
                           scenario=scenario, mode="not_started", status="NOT_RUN", checks=[],
                           guest_launch="path" if guest_path else "default",
                           battles=0, player_actions=0, host_actions=0, guest_actions=0,
                           compared_turns=0, first_divergence=None, reason=None,
                           uncovered=["gameplay", "battle"], fix=None)

    def mark(self, item):
        self.report["checks"].append(item)

    def profile(self, role):
        return configuration("solo" if role in self.keys else role, self.port, self.keys.get(role))

    def preflight(self, folder, cfg):
        for name in BINARIES:
            shutil.copyfile(self.bin / name, folder / name)
        (folder / "mgmp.json").write_text(json.dumps(cfg, indent=2), encoding="utf-8")
        p = run([folder / "mgmp_preflight.exe", "--quiet"], timeout=120, cwd=folder)
        (folder / "preflight.log").write_bytes(p.stdout + p.stderr)
        verify_preflight(p.returncode, p.stdout)
        slot = folder / "mgmp-lab" / self.account / "campaign01.sav"
        check(slot.is_file() and slot.stat().st_nlink == 1 and slot.resolve() == slot,
              "lab_not_private")
        return slot

    def prepare_copy(self, role, folder):
        return self.preflight(folder, self.profile(role))

    def prepare(self):
        check(os.name == "nt", "requires_windows")
        check(not processes(), "preexisting_game")
        self.game, self.account = installed()
        environment()
        cache = (self.bin.parent / "CMakeCache.txt").read_text(encoding="utf-8")
        check("MGMP_LIVE_INSPECT:BOOL=ON" in cache.splitlines(), "requires_diagnostic_build")
        if self.keys:
            check("MGMP_LIVE_CONTROL:BOOL=ON" in cache.splitlines(), "requires_control_build")
        self.before = profiles()
        with socket.socket() as sock:
            sock.bind(("127.0.0.1", 0))
            self.port = sock.getsockname()[1]
        roles = ["solo"] if self.scenario == "solo" or self.key else ["host", "guest"]
        for role in roles:
            folder = self.root / role
            folder.mkdir()
            slot = self.prepare_copy(role, folder)
            self.slots[role] = sha(slot)
            self.mark(role + "_verified_lab")
        check(profiles() == self.before, "campaign_changed_during_preparation", "FAIL")
        self.mark("separate_files")

    def retire_late_launch(self, watch):
        # The test has already failed. Allow a bounded cleanup window only.
        if not watch:
            self.mark("steam_launch_unattributed")
            return
        until = time.monotonic() + 75
        current = None
        seen = sent = False
        while time.monotonic() < until:
            current = processes()
            if not current and sent:
                self.mark("late_steam_game_closed")
                return
            if current and not sent:
                seen = True
                if len(current) != 1 or current[0]["mods"] or Path(current[0]["exe"]) != self.game:
                    break
                if watch.owns(current[0], self.game):
                    reply = processes(close=current[0], steam_parent=watch.steam)
                    sent = any(r.get("late_close") is True for r in reply)
            time.sleep(.4)
        # Keep the normal cleanup window. This evidence only classifies
        # the failed launch. It never authorizes a close or a retry.
        if not seen and current == [] and watch.conflict():
            self.mark("steam_launch_timeout")
            self.mark("no_game_during_cleanup")
            raise Stop("steam_other_session_prompt")
        self.mark("late_steam_close_unconfirmed")

    def launch(self, role, explicit=False):
        folder = self.root / role
        check(installed() == (self.game, self.account), "installation_changed")
        check(processes_match(processes(), self.clients), "unexpected_process")
        check(all(sha(folder / name) == sha(self.bin / name) for name in BINARIES)
              and json.loads((folder / "mgmp.json").read_bytes()) == self.profile(role)
              and self.slots[role] == sha(folder / "mgmp-lab" / self.account / "campaign01.sav"),
              "deployment_changed")
        self.launch_verified(role, explicit)

    def launch_verified(self, role, explicit, on_startup=None):
        folder = self.root / role
        # The documented explicit-path launch still runs the original Steam
        # initialization. A Steam relaunch must create a new process.
        mode = "path" if explicit else "default"
        launch = [folder / "mgmp_loader.exe", self.game if explicit else "--no-update"]
        watch = Launch.capture() if not explicit and not self.clients else None
        p = run(launch, env=environment(), cwd=folder, timeout=240)
        log = p.stdout + p.stderr
        (folder / ("loader-" + mode + ".log")).write_bytes(log)
        all_games = processes()
        found = [c for c in all_games if matching(c, self.game, folder)]
        if len(found) == 1:
            client = found[0]
            check(re.search(rb"\bpid " + str(client["pid"]).encode() + rb"\b", log),
                  "loader_pid_unverified")
            self.clients[role] = client
            self.report["mode"] = "real_pair" if len(self.clients) == 2 else "real_single"
        if (p.returncode and not explicit and not self.clients and b"starting Mewgenics via Steam" in log
                and b"No new game ready at" in log and b"Could not start Steam" not in log):
            self.retire_late_launch(watch)
        loader_result(p.returncode, log)
        check(len(found) == 1, role + "_missing_module")
        check(processes_match(all_games, self.clients), "unexpected_process")
        self.mark(role + "_module_and_pid")
        history = self.report.setdefault("startup", {}).setdefault(role, [])
        expected_role = {"off": "solo", "client": "guest", "host": "host"}[self.profile(role)["net"]["role"]]
        until = time.monotonic() + self.menu_timeout
        while time.monotonic() < until:
            try:
                s = snapshot(folder, client["pid"])["state"]
            except Stop as e:
                if str(e) != "observer_unavailable":
                    raise
                time.sleep(.25)
                continue
            if on_startup:
                on_startup(s)
            if startup(history, s) and s["role"] == expected_role:
                check(len(list(folder.glob("mgmp_trace_*.log"))) == 1, "missing_trace")
                self.mark(role + "_menu_and_trace")
                check(s.get("battle") == {"observed": False, "reason": "outside_battle"},
                      "unexpected_menu_battle_state", "FAIL")
                self.mark(role + "_outside_battle")
                return
            time.sleep(.25)
        raise Stop(role + "_menu_timeout", "INCONCLUSIVE")

    def read(self, role):
        return snapshot(self.root / role, self.clients[role]["pid"])

    def act(self, command, timeout_ms=10000, *, cat=None, job=None):
        params = {} if job is None else dict(job=job)
        return self.dispatch("solo", command, timeout_ms, cat=cat, **params)

    def check_control(self, role, command):
        check(role in self.keys and set(self.clients) == set(self.keys) and
              processes_match(processes(), self.clients),
              "control_process_changed")
        check(installed() == (self.game, self.account), "installation_changed")
        folder = self.root / role
        check(sha(folder / "mgmp_ctl.exe") == sha(self.bin / "mgmp_ctl.exe"), "controller_changed")
        if command == "game load-lab":
            slot = folder / "mgmp-lab" / self.account / "campaign01.sav"
            check(slot.is_file() and slot.stat().st_nlink == 1 and slot.resolve() == slot
                  and sha(slot) == self.slots[role] and profiles() == self.before, "slot_changed")
        return folder, self.clients[role]["pid"]

    def dispatch(self, role, command, timeout_ms=10000, **args):
        folder, pid = self.check_control(role, command)
        sequence = self.sequences[role] = self.sequences.get(role, 0) + 1
        result = control(folder, pid, self.keys[role], sequence, command, timeout_ms, **args)
        record = dict(side=role, id=sequence, operation=command, result=result["result"],
                      reason=result.get("reason") if result.get("reason") in OUTCOMES else "unknown",
                      dispatched=result.get("dispatched") is True,
                      confirmation_dispatched=result.get("confirmation_dispatched") is True)
        self.report.setdefault("operations", []).append(record)
        action = not command.startswith("session ") and command != "battle select"
        if action:
            self.report["dispatched_actions"] = (self.report.get("dispatched_actions", 0)
                                                 + int(record["dispatched"])
                                                 + int(record["confirmation_dispatched"]))
        if not result["ok"]:
            try:
                s = self.read(role)["state"]
                record["last_scene"] = s["scene"] if s["scene"] in BOOT_NAMES else "other"
                record["attached"] = [row["name"] for row in s["scenes"] if row["name"] in BOOT_NAMES]
                record["available"] = [row["name"] for row in s["scenes"] if row.get("controllable")
                                       and row["name"] in BOOT_NAMES]
            except (Stop, KeyError, OSError, ValueError, subprocess.SubprocessError):
                record["last_scene"] = "unavailable"
        check(result["ok"], "command_" + result["result"],
              {"timeout": "INCONCLUSIVE", "refused": "BLOCKED"}.get(result["result"], "FAIL"))
        check(record["dispatched"] and result["replayed"] is False, "invalid_receipt", "FAIL")
        if command in ("box add", "box remove"):
            check(record["reason"] == command.replace(" ", "_") + "_observed"
                  and not record["confirmation_dispatched"], "invalid_box_receipt", "FAIL")
        if command == "battle select":
            check(record["reason"] == "skill_preview_observed" and not record["confirmation_dispatched"],
                  "invalid_preview_receipt", "FAIL")
        if command == "battle confirm":
            check(record["reason"] == "ability_applied" and not record["confirmation_dispatched"],
                  "invalid_ability_receipt", "FAIL")
        if action:
            self.report["player_actions"] += 1 + int(record["confirmation_dispatched"])
            self.report[role + "_actions"] = self.report.get(role + "_actions", 0) + 1 + int(
                record["confirmation_dispatched"])
        return self.read(role)

    def box(self, home, *, order=None):
        keys = [c.get("id") for c in home["data"]["cats"] if not c.get("unavailable")]
        check(len(keys) >= 2 and all(type(i) is int and 0 < i < 2**63 for i in keys)
              and len(set(keys)) == len(keys), "need_two_eligible_residents")
        initial = (home["state"].get("local") or {}).get("ids")
        check(isinstance(initial, list), "box_unobserved", "INCONCLUSIVE")
        check(not initial, "box_already_in_use")
        self.mark("verified_empty_box")
        if self.scenario in CLASS_SCENARIOS:
            keys = [c["id"] for c in home["data"]["cats"]
                    if not c.get("unavailable") and c.get("job") == "Colorless"]
            check(len(keys) >= 2, "need_two_colorless_residents")
        if order is None:
            order = sorted(keys)[:2]
        check(len(order) == 2 and all(type(n) is int and n in keys for n in order)
              and order[0] != order[1], "invalid_resident_pair")
        first, second = order
        moves = [("add", first, [first]), ("add", second, [first, second])]
        roundtrip = False
        if self.scenario == "box":
            outside = {c["id"] for c in home["data"]["cats"] if c.get("saved_outdoor") is True}
            # Never guess where an outdoor cat should go. Keep template
            # insertion order, then exercise removal on an indoor member.
            if first not in outside or second not in outside:
                move, stay = (second, first) if first in outside else (first, second)
                moves.extend([("remove", move, [stay]), ("add", move, [first, second])])
                roundtrip = True
        for action, key, expected in moves:
            view = self.act("box " + action, cat=key)
            state = view["state"]
            check(state["scene"] == "House" and state["role"] == "solo" and
                  not state["connected"] and not state["switching"] and
                  state["home_source"] == "last_lab_save", "box_scene_changed", "FAIL")
            observed = state.get("local", {}).get("ids")
            check(isinstance(observed, list), "box_unobserved", "INCONCLUSIVE")
            party = view["data"]["party"]
            check(len(observed) == len(expected) and set(observed) == set(expected)
                  and len(party) == len(expected)
                  and {c["id"] for c in party if c.get("owner") == "solo" and
                       not c.get("unavailable")} == set(expected), "box_roster_mismatch", "FAIL")
            self.report.setdefault("box_counts", []).append(len(observed))
        self.report["box_observed"] = True
        if self.scenario == "box":
            self.report["box_roundtrip"] = "PASS" if roundtrip else "NOT_RUN"
            if not roundtrip:
                self.report["uncovered"].append("box_removal")
        self.mark("native_box_roundtrip" if roundtrip else "native_box_pair")
        return first, second

    def inspect_prep(self, cats, page="ClassChooser"):
        until = time.monotonic() + 5
        previous = None
        while time.monotonic() < until:
            view = self.read("solo")
            state = view["state"]
            check(state["role"] == "solo" and not state["connected"], "unexpected_session", "FAIL")
            p = state.get("prep", {})
            if p.get("observed") and p["page"] == page and p["focus_matches"]:
                data = view["data"]["prep"]
                buttons = data["buttons"]
                summary = dict(page=page, count=p["count"], entries=len(data["entries"]),
                               focus_in_pair=p["cat"] in cats, bindings={})
                for kind in PREP_BUTTONS:
                    matches = [b for b in buttons if b["kind"] == kind]
                    if matches:
                        binding = summary["bindings"][kind] = dict(total=len(matches),
                                                                    ready=sum(b["ready"] for b in matches))
                        for trigger in ("press", "release"):
                            binding[trigger] = sum(b.get("trigger") == trigger for b in matches)
                        binding["on_press"] = sum(b.get("on_press") is True for b in matches)
                        for why in ("disabled", "unknown_state", "mode", "cooldown", "blocked", "unknown_trigger"):
                            count = sum(b.get("blocked") == why for b in matches)
                            if count:
                                binding[why] = count
                self.report["prep_view"] = summary
                check(p["cat"] in cats and p["count"] == len(cats) and set(p["ids"]) == set(cats),
                      "prep_roster_mismatch", "FAIL")
                if page == "ClassChooser":
                    assigned = [e["assigned_to"] for e in data["entries"] if e["assigned_to"] is not None]
                    check(len(set(assigned)) == len(assigned) and set(assigned) <= set(cats),
                          "unexpected_assignment", "FAIL")
                    summary["assigned"] = len(assigned)
                current = (p, data)
                ready = page != "ClassChooser" or len(assigned) == len(cats) or any(
                    b["kind"] == "class_tag" and b["ready"] for b in buttons)
                if previous == current and data["entries"] and ready:
                    self.mark("stable_" + page)
                    return view
                previous = current
            else:
                reason = p.get("reason")
                self.report["prep_pending"] = reason if reason in PREP_ERRORS else "unconfirmed_focus"
                previous = None
            time.sleep(.1)
        raise Stop("prep_unconfirmed", "INCONCLUSIVE")

    def classes(self, cats):
        view = self.inspect_prep(cats)
        self.report["class_view"] = self.report["prep_view"]
        expected = {}
        for cat, job in zip(cats, ("Fighter", "Medic"), strict=True):
            if view["state"]["prep"]["cat"] != cat:
                self.act("prep focus", cat=cat)
                view = self.inspect_prep(cats)
            check(view["state"]["prep"]["cat"] == cat, "focus_unconfirmed", "FAIL")
            data = view["data"]["prep"]
            options = [i for i, e in enumerate(data["entries"])
                       if e["job"] == job and e["assigned_to"] is None]
            check(len(options) == 1 and any(b["kind"] == "class_tag" and b.get("entry") == options[0]
                  and b["ready"] and b.get("trigger") == "press" and b.get("on_press") is False
                  for b in data["buttons"]), "class_unavailable")
            self.act("class select", cat=cat, job=job)
            view = self.inspect_prep(cats)
            expected[cat] = job
            assignments = {e["assigned_to"]: e["job"] for e in view["data"]["prep"]["entries"]
                           if e["assigned_to"] is not None}
            check(assignments == expected, "class_result_mismatch", "FAIL")
            self.report["selected_jobs"] = list(expected.values())
        self.act("class confirm")
        self.inspect_prep(cats, "StorageItems")
        self.mark("native_classes_to_storage")

    def depart(self):
        before = self.read("solo")["state"]
        check(before["scene"] == "StorageItems" and before["scene_controllable"] and
              not before["connected"] and not before["switching"] and not before.get("last_start"),
              "storage_changed", "FAIL")
        view = self.act("adventure launch")
        until = time.monotonic()+10
        previous = None
        while time.monotonic() < until:
            s = view["state"]
            check(s["role"] == "solo" and not s["connected"], "unexpected_session", "FAIL")
            edge = s.get("last_start", {})
            if edge:
                check(edge.get("sequence") == 1, "multiple_starts", "FAIL")
            ready = s["scene_controllable"] and not s["switching"]
            if ready and s["scene"] == "ActSelection" and not edge:
                self.report["launch_checkpoint"] = "ActSelection"
                self.mark("native_chapter_page")
                return
            m = s.get("map", {})
            if (ready and s["scene"] == "Map" and edge.get("after_ms") and m.get("observed") and
                    m["marker_read"] and type(m["at"]) is int and 0 <= m["at"] < m["count"] and
                    m["next"] is None and m["selected"] is None):
                key = (m["fingerprint"], m["count"], m["at"])
                if previous and previous[0] == key and previous[1] < m["sample_ms"]:
                    self.report.update(launch_checkpoint="Map", map_nodes=m["count"], start_callbacks=1)
                    self.mark("native_single_map")
                    if (previous[2].get("direct_status") == m.get("direct_status") == "observed"
                            and all("direct_count" in point for point in (previous[2], m))):
                        first, last = map_edges(previous[2]), map_edges(m)
                        check(first.keys() == last.keys(), "map_edges_changed", "FAIL")
                        self.report["direct_exits"] = [
                            dict(type=t, index=i, combat=5 <= t <= 8, reason=last[t, i],
                                 stable=first[t, i] == last[t, i]) for t, i in sorted(first)]
                    return
                previous = (key, m["sample_ms"], m)
            else:
                previous = None
            time.sleep(.1)
            view = self.read("solo")
        raise Stop("launch_unconfirmed", "INCONCLUSIVE")

    def enter_combat(self):
        check(self.report.get("launch_checkpoint") == "Map", "need_map")
        until = time.monotonic()+10
        previous = None
        while time.monotonic() < until:
            view = self.read("solo")
            s = view["state"]
            check(s.get("role") == "solo" and s.get("connected") is False and s.get("switching") is False
                  and s.get("scene") == "Map", "map_changed", "FAIL")
            m = s["map"]
            status = m.get("direct_status")
            self.report["direct_status"] = status if status in MAP_EVIDENCE else "unknown"
            choices = combat_nodes(m)
            if status == "observed":
                self.report["combat_buttons"] = [r["reason"] for r in m["direct_combat"]]
            if (choices and s.get("scene_controllable") is True and m.get("marker_read") is True
                    and m.get("observed") is True and m["next"] is None and m["selected"] is None
                    and m["count"] == self.report["map_nodes"] and type(m["sample_ms"]) is int):
                kind, index = choices[0]
                params = dict(fingerprint=m["fingerprint"], at=m["at"], node=index, type=kind)
                nodes = view["data"]["nodes"]
                check(len(nodes) == m["count"] and nodes[index]["index"] == index
                      and nodes[index]["type"] == kind and nodes[index]["combat"] is True,
                      "map_node_mismatch", "FAIL")
                if previous and previous[0] == params and previous[1] < m["sample_ms"]:
                    self.report.update(node=index, node_type=kind, from_node=m["at"])
                    self.dispatch("solo", "map select", selection=params)
                    self.mark("native_node_entry")
                    return params
                previous = params, m["sample_ms"]
            else:
                previous = None
            time.sleep(.1)
        raise Stop("no_direct_combat_button", "INCONCLUSIVE")

    def select_preview(self, fields, skill, before):
        result = self.dispatch("solo", "battle select",
                               selection=dict(fields, skill=skill["kind"], index=skill["index"]))
        p = self.verify_preview(result["state"], skill, before)
        self.report["skill_preview"] = skill
        self.mark("native_solo_preview")
        if self.scenario not in TARGET_SCENARIOS:
            return
        previous = None
        confirm = self.scenario in CONFIRM_SCENARIOS
        for i in range(11):
            if i:
                time.sleep(.1)
                p = self.verify_preview(self.read("solo")["state"], skill, before)
            bar = local_bar(p)
            targets = battle_sync.local_targets(bar, skill)
            choices = battle_sync.confirmed_options(bar, skill) if confirm else []
            identity = (targets, choices)
            if targets is not None and previous and identity == previous[0] and p["poll_ms"] > previous[1]:
                self.report["target_check"] = dict(mode=targets["mode"], count=len(targets["values"]))
                if not confirm or choices:
                    self.mark("native_target_list_observed")
                    if confirm:
                        self.confirm_target(fields, targets, choices)
                    return
            previous = (identity, p["poll_ms"]) if targets is not None else None
        raise Stop("no_usable_target" if "target_check" in self.report else "no_stable_target_list", "INCONCLUSIVE")

    def confirm_target(self, fields, data, choices):
        skill = data["skill"]
        x, y = data["origin"]
        if data["mode"]:
            goal = choices[0]  # preserve native order, no assumption about enemy presence
        else:
            goal = min(choices, key=lambda t: (abs(t["x"]-x)+abs(t["y"]-y), t["y"], t["x"]))
        self.report["target_request"] = dict(goal, skill=skill, origin=data["origin"])
        params = dict(fields, skill=skill["kind"], index=skill["index"], **goal)
        row = self.dispatch("solo", "battle confirm", selection=params)
        b = row["state"]["battle"]
        r = b.get("last_player")
        expected = dict(actor=fields["actor"], owner="solo", turn=fields["turn"],
                        request=fields["request"], native_index=fields["native_applies"]+1)
        check(b.get("ordinal") == fields["ordinal"] and b.get("lockstep") is False and type(r) is dict
              and b.get("halted") is False and b.get("diverged") is False,
              "missing_solo_receipt", "INCONCLUSIVE")
        check(all(r.get(k) == v and type(r[k]) is type(v) for k, v in expected.items())
              and battle_sync.applied_point(data, goal, r), "wrong_solo_receipt", "FAIL")
        self.report["player_receipt"] = dict(expected, kind="ability", skill=skill,
                                             target=r["target"], direction=r["direction"])
        self.report["solo_battle_actions"] = 1
        self.report["uncovered"].remove("target_confirmation")
        self.report["uncovered"].append("hit_effect")
        self.mark("native_solo_ability")

    @staticmethod
    def verify_preview(state, skill, before):
        b = state.get("battle") or {}
        p = b.get("input") or {}
        check(state.get("role") == "solo" and state.get("connected") is False
              and state.get("switching") is False and state.get("scene") == "Battle"
              and state.get("scene_controllable") is True and b.get("observed") is True
              and b.get("waiting_input") is True and b.get("lockstep") is False
              and b.get("halted") is False and b.get("diverged") is False
              and p.get("owner") == "solo" and p.get("local_poll") is True,
              "lost_preview_input", "INCONCLUSIVE")
        check(all(b.get(k) == before.get(k) for k in
                  ("ordinal", "battle_id", "turn", "boundary_ms", "native_applies", "last_apply",
                   "last_player", "rng_hash", "state_hash", "queue_depth", "actors"))
              and all(p.get(k) == before["input"].get(k) for k in ("actor", "request", "slots")),
              "preview_changed_checkpoint", "FAIL")
        check(type(p.get("poll_ms")) is int and p["poll_ms"] > before["input"]["poll_ms"]
              and battle_sync.preview_matches(local_bar(p), skill),
              "missing_solo_preview", "INCONCLUSIVE")
        return p

    def first_turn(self, preview=False):
        self.report["solo_battle_actions"] = 0
        self.report["uncovered"] = ["paired_gameplay", "target_confirmation", "battle_outcome",
                                    "map_return", "settlement", "end_turn" if preview else "skill_preview"]
        target = self.enter_combat()
        previous = None
        until = time.monotonic()+10
        while time.monotonic() < until:
            view = self.read("solo")
            s = view["state"]
            check(s.get("role") == "solo" and s.get("connected") is False and s.get("switching") is False,
                  "unexpected_session", "FAIL")
            b = s["battle"]
            if s.get("scene") == "Battle" and b.get("observed") is True:
                e = s["map"].get("last_entry_request", {})
                check(e.get("index") == target["node"] and e.get("type") == target["type"]
                      and e.get("fingerprint") == target["fingerprint"], "map_entry_changed", "FAIL")
                self.report["battles"] = 1
                check(b.get("lockstep") is False and b.get("battle_id") is None
                      and b.get("halted") is False and b.get("diverged") is False,
                      "unexpected_battle_mode", "FAIL")
                if s.get("scene_controllable") is True and b.get("waiting_input") is True:
                    p = b["input"]
                    reason = p.get("end_turn", {}).get("reason")
                    self.report["end_button"] = reason if reason in BUTTON_EVIDENCE else "unknown"
                    check(p.get("owner") == "solo" and p.get("local_poll") is True,
                          "wrong_battle_owner", "FAIL")
                    fields = dict(ordinal=b["ordinal"], turn=b["turn"], native_applies=b["native_applies"],
                                  actor=p["actor"], request=p["request"])
                    check(all(type(v) is int and 0 <= v < 2**32-1 for v in fields.values())
                          and fields["ordinal"] and fields["request"] and fields["actor"] < 254
                          and type(p["poll_ms"]) is int and p["poll_ms"] >= 0, "invalid_battle_input", "FAIL")
                    self.report["input"] = fields
                    if preview:
                        bar = p.get("button_status")
                        known = (*BUTTON_EVIDENCE, "observed", "unverified_binding")
                        self.report["skill_bar"] = bar if bar in known else "unknown"
                        skill = ready_preview(p, TARGET_SCENARIOS.get(self.scenario))
                        ready = skill is not None
                        identity = (fields, skill, p.get("slots"), p.get("buttons"))
                    else:
                        ready = reason == "available" and p["end_turn"].get("ready") is True
                        identity = fields
                    if ready and previous and previous[0] == identity and previous[1] < p["poll_ms"]:
                        self.mark("solo_input_confirmed")
                        if preview:
                            return self.select_preview(fields, skill, b)
                        result = self.dispatch("solo", "battle end-turn", selection=fields)
                        current = result["state"]["battle"]
                        expected = dict(actor=fields["actor"], owner="solo", turn=fields["turn"],
                                        kind="endturn", request=fields["request"],
                                        native_index=fields["native_applies"]+1)
                        check(current.get("ordinal") == fields["ordinal"] and current.get("lockstep") is False
                              and current.get("last_player") == expected, "missing_solo_receipt", "INCONCLUSIVE")
                        self.report["player_receipt"] = expected
                        self.report["solo_battle_actions"] = 1
                        self.mark("native_solo_end_turn")
                        return
                    previous = (identity, p["poll_ms"]) if ready else None
                else:
                    previous = None
            else:
                previous = None
            time.sleep(.1)
        raise Stop("no_solo_preview" if preview else "no_solo_end_turn", "INCONCLUSIVE")

    def home(self):
        picker = self.act("game play")
        check(picker["state"]["scene"] == "SaveSelectionScreen", "picker_unconfirmed", "INCONCLUSIVE")
        r = self.act("game load-lab", 20000)
        s = r["state"]
        check(s["scene"] == "House" and s["home_source"] == "last_lab_save" and
              s["role"] == "solo" and not s["connected"] and not s["switching"] and
              isinstance(r["data"].get("cats"), list), "home_unconfirmed", "INCONCLUSIVE")
        self.report["eligible_cats"] = len(r["data"]["cats"])
        self.report["box_observed"] = "ids" in s.get("local", {})
        self.mark("verified_lab_home")
        if self.scenario in ("box", *PREP_SCENARIOS):
            cats = self.box(r)
        if self.scenario in PREP_SCENARIOS:
            s = self.act("adventure prepare")["state"]
            check(s["scene"] in ("ClassChooser", "StorageItems", "ActSelection")
                  and s["scene_controllable"] and s["role"] == "solo" and not s["connected"]
                  and not s["switching"], "prep_unconfirmed", "INCONCLUSIVE")
            self.report["prep_scene"] = s["scene"]
            self.mark("native_prep_page")
            if self.scenario == "prep-view":
                self.inspect_prep(cats)
            elif self.scenario in CLASS_SCENARIOS:
                self.classes(cats)
                if self.scenario in ("launch", *TURN_SCENARIOS):
                    self.depart()
                    if self.scenario in TURN_SCENARIOS:
                        self.first_turn(preview=self.scenario != "turn")
        if self.scenario == "listen":
            s = self.act("session host")["state"]
            check(s["role"] == "host" and not s["connected"], "listener_not_idle", "FAIL")
            loopback_listener(self.clients["solo"]["pid"], self.port)
            self.mark("loopback_only_listener")
            s = self.act("session disconnect")["state"]
            check(s["role"] == "solo" and not s["connected"], "disconnect_unconfirmed", "FAIL")
            self.mark("closed_listener")

    def probe(self):
        self.prepare()
        if self.scenario == "prepare":
            return
        if self.scenario == "solo" or self.key:
            self.launch("solo")
            if self.key:
                self.home()
        else:
            self.launch("host")
            self.launch("guest", explicit=self.guest_path)
            until = time.monotonic() + 25
            while time.monotonic() < until:
                host, guest = (self.read(k)["state"] for k in ("host", "guest"))
                if host["connected"] and guest["connected"]:
                    check(host["role"] == "host" and guest["role"] == "guest"
                          and host.get("run") and host["run"] == guest.get("run"),
                          "wrong_session", "FAIL")
                    self.connected_run = host["run"]
                    self.mark("same_loopback_session")
                    break
                time.sleep(.25)
            else:
                raise Stop("handshake_timeout", "FAIL")
        for role, c in self.clients.items():
            background = focus(c["pid"]) is False
            samples = [self.read(role)["state"]["tick_ms"] for _ in range(3)]
            check(samples[0] < samples[1] < samples[2], "observer_stalled", "FAIL")
            self.mark(role + ("_background_frames" if background and focus(c["pid"]) is False
                              else "_frames"))

    def verify_campaigns(self):
        check(campaign_files() == self.before, "campaign_changed", "FAIL")
        self.mark("campaign_bytes_unchanged")

    def cleanup(self):
        for client in reversed(list(self.clients.values())):
            close_client(client)
        check(not processes(), "game_still_running")
        if self.clients:
            self.mark("closed")
        if self.before is not None:
            self.verify_campaigns()
        for role in self.keys:
            cfg = self.root / role / "mgmp.json"
            if cfg.is_file() and cfg.resolve() == cfg and cfg.stat().st_nlink == 1:
                if json.loads(cfg.read_bytes()) == self.profile(role):
                    cfg.write_text(json.dumps(configuration("solo", self.port), indent=2), encoding="utf-8")
                    self.mark("control_config_retired")

    def needs_cleanup(self):
        return os.name == "nt" and (bool(self.clients) or self.before is not None)

    def execute(self):
        try:
            try:
                self.probe()
            finally:
                if self.needs_cleanup():
                    self.cleanup()
            self.report["status"] = "PASS"
        except Stop as e:
            self.report.update(reason=str(e), status=e.status)
        except (OSError, subprocess.SubprocessError, ValueError, KeyError, TypeError) as e:
            self.report.update(reason=type(e).__name__, status="BLOCKED")
        finally:
            self.report["ended"] = utc()
            (self.root / "report.json").write_text(json.dumps(self.report, indent=2), encoding="utf-8")
        return self.report


def processes_match(actual, expected):
    return len(actual) == len(expected) and all(c in actual for c in expected.values())


def close_client(client):
    processes(close=client)
    until = time.monotonic() + 15
    while client in processes() and time.monotonic() < until:
        time.sleep(.4)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("scenario", choices=["prepare", "solo", "pair", *CONTROL_SCENARIOS])
    parser.add_argument("--build", type=Path)
    parser.add_argument("--guest-path", action="store_true",
                        help="diagnose the loader's explicit game-path launch (pair only)")
    args = parser.parse_args()
    if args.guest_path and args.scenario != "pair":
        parser.error("--guest-path requires pair")
    build = args.build or ROOT / ("build_control" if args.scenario in CONTROL_SCENARIOS else "build_inspect")
    lab = Lab(args.scenario, build, args.guest_path)
    result = lab.execute()
    print(json.dumps(result))
    return 0 if result["status"] == "PASS" else 1


if __name__ == "__main__":
    raise SystemExit(main())
