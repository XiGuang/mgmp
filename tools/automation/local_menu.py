"""Check two native game windows, a mod handshake or two isolated lab homes."""
import argparse
import json
import os
from pathlib import Path
import re
import secrets
import shutil
import socket
import sqlite3
import subprocess
import time

if __package__:
    from . import duo, lab, local_adventure, local_profiles
else:
    import duo
    import lab
    import local_adventure
    import local_profiles


GAME_SHA = "c3a41e436a93fa58cd386ec46dad5c2a6f21a583d33c3a57a15a2604c726439e"
FILES = ("mgmp_loader.exe", "mgmp.dll", "mgmp_ctl.exe")


def verify_game(game):
    lab.check(game.name.lower() == "mewgenics.exe" and game.is_file()
              and lab.sha(game).hex() == GAME_SHA, "wrong_local_game_build")
    lab.check(all((game.parent / name).is_file() for name in ("resources.gpak", "steam_api64.dll")),
              "incomplete_game_directory")


def game_window(pid):
    import ctypes
    user = ctypes.windll.user32
    user.FindWindowExW.restype = ctypes.c_void_p
    hwnd = None
    while True:
        hwnd = user.FindWindowExW(None, ctypes.c_void_p(hwnd), None, "Mewgenics!")
        if not hwnd:
            return None
        owner = ctypes.c_ulong()
        user.GetWindowThreadProcessId(ctypes.c_void_p(hwnd), ctypes.byref(owner))
        if owner.value == pid:
            return hwnd


def skip_binding(original):
    # Add F7 (SDL scancode 64) to the skip action in this test profile only.
    key = rb"(?m)^zcontrolbinding_skip_numbindings ([0-9]+)\r?$"
    counts = re.findall(key, original)
    if not counts and b"zcontrolbinding_skip_" not in original:
        original += b"\nzcontrolbinding_skip_numbindings 0\n"
        counts = [b"0"]
    lab.check(len(counts) == 1, "unexpected_skip_bindings")
    index = int(counts[0])
    if index >= 3 or re.search(rb"(?m)^zcontrolbinding_\w+_buttonid 64\r?$", original):
        return None  # Respect a full binding list or another use of F7.
    prefix = b"zcontrolbinding_skip_%d_" % index
    lab.check(prefix not in original, "unexpected_skip_bindings")
    binding = (prefix + b"buttonid 64\n" + prefix + b"direction 0\n" + prefix + b"type 1\n"
               + b"zcontrolbinding_skip_numbindings %d" % (index + 1))
    return re.sub(key, binding, original)


def window_key(hwnd, pid, down, *, pause=False):
    """Only the intro binding or Escape, only on this observer's window."""
    import ctypes
    key, scan = (0x1b, 0x00010001) if pause else (0x76, 0x00410001)
    user = ctypes.windll.user32
    owner = ctypes.c_ulong()
    user.GetWindowThreadProcessId(ctypes.c_void_p(hwnd), ctypes.byref(owner))
    if owner.value != pid or (down and user.GetAsyncKeyState(key) & 0x8000):
        return False
    if down and lab.foreground_window() != hwnd:
        return False
    return bool(user.PostMessageW(ctypes.c_void_p(hwnd), 0x100 if down else 0x101, key,
                                  ctypes.c_ssize_t(scan if down else scan | 0xc0000000)))


class IntroHold:
    def __init__(self, role, report, enabled):
        self.role = role
        self.report = report
        self.report["hold"] = "waiting" if enabled else "disabled"
        self.report.update(holds=0, skip="not_observed" if enabled else "disabled")
        self.hwnd = None
        self.started = time.monotonic()

    def observe(self, state):
        now = time.monotonic()
        # PauseMenu is also active during the film and wins the observer's
        # display label. Require the actual cutscene row, not that label.
        active = {s["name"] for s in state["scenes"] if s["suspended"] is False}
        intro = (state["role"] == self.role and not state["switching"]
                 and state["scene"] in ("Cutscene", "PauseMenu")
                 and any(s["name"] == "Cutscene" and s["suspended"] is False
                         and s.get("controllable") is True for s in state["scenes"])
                 and active <= {"Cutscene", "PauseMenu", "Shared", "ToolTip", "Transition",
                                "PostProcess", "DebugOverlay"})
        if self.hwnd:
            if not intro or now - self.pressed >= 4:
                self.report["skip"] = "transition" if now - self.pressed < 4 else "hold_expired"
                self.release()
            elif lab.foreground_window() != self.hwnd:
                self.release()
                self.report["skip"] = "lost_focus"
        elif intro and "menu_ms" not in self.report and (
                self.report["hold"] == "waiting" or
                (self.report["skip"] == "lost_focus" and self.report["holds"] == 1)):
            self.pid = state["pid"]
            window = game_window(self.pid)
            if not window or lab.foreground_window() != window:
                if self.report["hold"] == "waiting":
                    self.report["skip"] = "background"
            elif window_key(window, self.pid, True):
                self.hwnd = window
                self.pressed = now
                self.report["hold"] = "pressed"
                self.report["holds"] += 1
                self.report["skip"] = "pending"
        if state["scene"] == "MainMenu" and state.get("scene_controllable"):
            self.report.setdefault("menu_ms", int((now - self.started) * 1000))
            if self.report["skip"] == "transition":
                # A delivered key alone is not evidence that the title film ended.
                self.report["skip"] = "short_transition" if now - self.pressed < 4 else "late_menu"

    def release(self):
        if self.hwnd:
            window, self.hwnd = self.hwnd, None
            self.report["hold_ms"] = int((time.monotonic() - self.pressed) * 1000)
            lab.check(window_key(window, self.pid, False), self.role + "_release_failed", "FAIL")
            self.report["hold"] = "released"


class LocalPair(lab.Lab):
    run_prefix = "local-menu-"
    menu_timeout = 100  # Allow the full opening cutscene on a fresh profile.

    def __init__(self, game, build):
        super().__init__("pair", build, guest_path=True)
        self.game = game.resolve()
        self.pair = lab.ROOT / "build_local_profiles"
        self.accounts = {}
        self.report.update(game_build="legacy-c3a41e", scenario="local-menu", host_launch="path")

    def prepare(self):
        lab.check(os.name == "nt", "requires_windows")
        lab.check(not lab.processes(), "preexisting_game")
        verify_game(self.game)
        self.appdata = local_profiles.game_profiles()
        self.before = lab.campaign_files()
        backup = self.root / "campaign-backup"
        backup.mkdir()
        for path, digest in self.before.items():
            lab.check(not any(Path(str(path) + suffix).exists()
                              for suffix in ("-wal", "-shm", "-journal")), "pending_campaign_write")
            copy = backup / path.parent.parent.name / path.name
            copy.parent.mkdir(exist_ok=True)
            shutil.copyfile(path, copy)
            lab.check(lab.sha(copy) == digest, "campaign_backup_mismatch")
        self.mark("campaign_backup_verified" if self.before else "no_existing_campaigns")
        lab.check(lab.campaign_files() == self.before, "campaign_changed_during_preparation", "FAIL")

    def prepare_profiles(self):
        self.accounts = local_profiles.deploy(self.game, self.pair, self.appdata)
        self.log_times = {}
        for role, account in self.accounts.items():
            log = account / "logs/debug.log"
            self.log_times[role] = log.stat().st_mtime_ns if log.exists() else None
        lab.check(not lab.processes() and lab.campaign_files() == self.before, "deployment_changed")
        self.mark("private_client_copies")

    def cleanup(self):
        super().cleanup()
        if self.report["mode"] in ("two_native_windows", "real_pair") and "closed" in self.report["checks"]:
            local_profiles.check_outputs(self.accounts, self.log_times)
            self.mark("separate_profile_writes")


class NativePair(LocalPair):
    def __init__(self, game, build, interactive=False):
        super().__init__(game, build)
        self.interactive = interactive
        self.report.update(scenario="native-pair", mod=None, uncovered=["handshake", "gameplay", "battle"])

    def verify_campaigns(self):
        if not self.interactive:
            return super().verify_campaigns()
        def originals(images):
            return {p: h for p, h in images.items() if p.parent.parent not in self.accounts.values()}
        lab.check(originals(lab.campaign_files()) == originals(self.before), "campaign_changed", "FAIL")
        self.mark("original_campaign_bytes_unchanged")

    def probe(self):
        self.prepare()
        self.prepare_profiles()
        shell = Path(os.environ["SystemRoot"]) / "System32/WindowsPowerShell/v1.0/powershell.exe"
        script = Path(__file__).with_name("native_pair.ps1")
        args = [shell, "-NoProfile", "-NonInteractive", "-File", script, self.pair,
                self.accounts["host"], self.accounts["guest"]]
        if self.interactive:
            args.append("-Interactive")
        result = lab.run(args, timeout=None if self.interactive else 150)
        (self.root / "native.log").write_bytes(result.stdout + result.stderr)
        lab.check(result.returncode == 0 and b"PAIR_OK" in result.stdout, "native_pair_failed")
        self.report["mode"] = "two_native_windows"
        self.mark("both_windows_responding")
        self.mark("closed")


class LocalMenu(LocalPair):
    marker = b"LOCAL MENU PROBE:"
    skip_intro = True

    def __init__(self, game, build):
        super().__init__(game, build)
        self.settings = {}

    def cleanup(self):
        try:
            super().cleanup()
        finally:
            if self.settings and not lab.processes():
                for path, original in self.settings.items():
                    local_profiles.private(path).write_bytes(original)
                    lab.check(path.read_bytes() == original, "settings_restore_failed", "FAIL")
                self.mark("intro_settings_restored")

    def peer_port(self):
        """Verify both endpoints in one TCP table snapshot, without logging other sockets."""
        shell = Path(os.environ["SystemRoot"]) / "System32/WindowsPowerShell/v1.0/powershell.exe"
        script = r"""
        $ErrorActionPreference = 'Stop'
        $rows = @(Get-NetTCPConnection | Where-Object {
            $_.State -eq 'Established' -and
            ($_.LocalPort -eq [int]$env:LAB_PORT -or $_.RemotePort -eq [int]$env:LAB_PORT)
        } | Select-Object OwningProcess,LocalAddress,LocalPort,RemoteAddress,RemotePort)
        ConvertTo-Json -InputObject $rows -Compress
        """
        result = lab.run([shell, "-NoProfile", "-NonInteractive", "-Command", script],
                         env=dict(os.environ, LAB_PORT=str(self.port)), timeout=12)
        lab.check(result.returncode == 0, "connection_query_unavailable")
        rows = json.loads(result.stdout)
        endpoints = [(r["OwningProcess"], r["LocalPort"], r["RemotePort"]) for r in rows
                     if r["LocalAddress"] == r["RemoteAddress"] == "127.0.0.1"]
        host, guest = (self.clients[k]["pid"] for k in ("host", "guest"))
        peers = [remote for pid, local, remote in endpoints if (pid, local) == (host, self.port)]
        lab.check(host != guest and len(peers) == 1 and (guest, peers[0], self.port) in endpoints,
                  "wrong_loopback_endpoints", "FAIL")
        return peers[0]

    def probe(self):
        super().probe()
        port = self.peer_port()
        self.mark("loopback_endpoints_verified")
        ticks = {}
        background = {"host": 0, "guest": 0}
        started = time.monotonic()
        evidence = self.report["menu_watch"] = dict(samples=0, elapsed_ms=0, background_samples=background)
        for sample in range(11):
            if sample:
                time.sleep(1)
            for role in ("host", "guest"):
                pid = self.clients[role]["pid"]
                inactive = lab.focus(pid) is False
                state = self.read(role)["state"]
                lab.check(state["connected"] is True and state["role"] == role
                          and self.connected_run not in (None, "", "0", 0)
                          and state.get("run") == self.connected_run,
                          role + "_session_changed", "FAIL")
                lab.check(lab.startup([], state), role + "_left_menu", "FAIL")
                lab.check(state["tick_ms"] > ticks.get(role, -1), role + "_stalled", "FAIL")
                ticks[role] = state["tick_ms"]
                if inactive and lab.focus(pid) is False:
                    background[role] += 1
            evidence.update(samples=sample + 1, elapsed_ms=int((time.monotonic() - started) * 1000))
        lab.check(self.peer_port() == port, "loopback_connection_changed", "FAIL")
        lab.check(lab.processes_match(lab.processes(), self.clients), "unexpected_process")
        self.mark("stable_menu_session")
        self.finish_session(ticks["host"], port)

    def finish_session(self, last_tick, peer_port):
        self.verify_disconnect(last_tick)

    def verify_disconnect(self, last_tick):
        # Request the same window close as cleanup, but keep the host under observation.
        lab.close_client(self.clients["guest"])
        lab.check(lab.processes_match(lab.processes(), {"host": self.clients["host"]}),
                  "guest_exit_unconfirmed")
        del self.clients["guest"]
        self.mark("guest_exited")
        until = time.monotonic() + 5
        while time.monotonic() < until:
            state = self.read("host")["state"]
            if state["connected"] is False and state["tick_ms"] > last_tick and lab.startup([], state):
                self.mark("host_observed_disconnect")
                return
            time.sleep(.25)
        raise lab.Stop("host_disconnect_unconfirmed", "FAIL")

    def prepare(self):
        lab.environment()
        super().prepare()
        lab.check((self.bin / "mgmp_loader.exe").is_file(), "local_loader_unavailable")
        cache = (self.bin.parent / "CMakeCache.txt").read_text(encoding="utf-8").splitlines()
        control = "ON" if self.keys else "OFF"
        lab.check({"MGMP_LOCAL_MENU_PROBE:BOOL=ON", "MGMP_LIVE_INSPECT:BOOL=ON",
                   "MGMP_LAB_PAIR:BOOL=OFF", "MGMP_LIVE_CONTROL:BOOL=" + control}.issubset(cache)
                  and (not self.keys or "MGMP_LOCAL_HOME_PROBE:BOOL=ON" in cache)
                  and self.marker in (self.bin / "mgmp.dll").read_bytes(),
                  "requires_local_menu_build")
        self.prepare_profiles()
        with socket.socket() as sock:
            sock.bind(("127.0.0.1", 0))
            self.port = sock.getsockname()[1]
        for role in ("host", "guest"):
            folder = self.root / role
            folder.mkdir()
            for name in FILES:
                shutil.copyfile(self.bin / name, folder / name)
            (folder / "mgmp.json").write_text(json.dumps(self.profile(role)), encoding="utf-8")

    def launch(self, role, explicit=True):
        folder = self.root / role
        self.game = self.pair / role / "Mewgenics.exe"
        verify_game(self.game)
        lab.check(lab.processes_match(lab.processes(), self.clients), "unexpected_process")
        lab.check(lab.campaign_files() == self.before, "campaign_changed", "FAIL")
        lab.check(all(lab.sha(folder / name) == lab.sha(self.bin / name) for name in FILES)
                  and json.loads((folder / "mgmp.json").read_bytes()) == self.profile(role)
                  and not (folder / "mgmp-lab").exists(), "deployment_changed")
        report = self.report.setdefault("intro", {}).setdefault(role, {})
        enabled = self.skip_intro
        if enabled:
            settings = local_profiles.private(self.accounts[role] / "settings.txt")
            original = settings.read_bytes()
            patched = skip_binding(original)
            if patched is None:
                enabled = False
                report["binding_conflict"] = True
            else:
                (folder / "settings-before.txt").write_bytes(original)
                self.settings[settings] = original
                settings.write_bytes(patched)
        hold = IntroHold(role, report, enabled)
        try:
            self.launch_verified(role, explicit=True, on_startup=hold.observe)
        finally:
            hold.release()
        if role == "host":
            lab.loopback_listener(self.clients[role]["pid"], self.port)
            self.mark("loopback_only_listener")


class LocalHome(LocalMenu):
    marker = b"LOCAL HOME PROBE:"
    run_prefix = "local-home-"

    def __init__(self, game, build):
        super().__init__(game, build)
        self.report.update(scenario="local-home", uncovered=["adventure", "battle", "settlement"])
        self.fixtures = {}
        self.reverse_homes = False

    def stage_homes(self):
        # Only copies of uniquely identified, backed-up homes. Neither private
        # profile has to abandon an existing adventure or start a new one.
        homes = {}
        for path, digest in self.before.items():
            if path.parent.parent in self.accounts.values():
                continue
            backup = self.root / "campaign-backup" / path.parent.parent.name / path.name
            lab.check(lab.sha(local_profiles.private(backup)) == digest, "backup_changed")
            try:
                db = sqlite3.connect(backup.as_uri() + "?mode=ro&immutable=1", uri=True)
                try:
                    if db.execute("SELECT data FROM properties WHERE key='on_adventure'").fetchone() != (0,):
                        continue
                    if not db.execute("SELECT 1 FROM files WHERE key='house_state'").fetchone():
                        continue
                    lab.check(db.execute("PRAGMA quick_check").fetchall() == [("ok",)], "invalid_home")
                finally:
                    db.close()
            except sqlite3.Error:
                raise lab.Stop("invalid_home")
            homes[backup] = digest
        lab.check(len(homes) == 2 and len(set(homes.values())) == 2, "need_two_distinct_homes")
        for role, source in zip(("host", "guest"), sorted(homes, reverse=self.reverse_homes)):
            account = self.accounts[role]
            pending = self.root / role / "pending" / account.name / "campaign01.sav"
            pending.parent.mkdir(parents=True)
            shutil.copyfile(source, pending)
            lab.check(lab.sha(local_profiles.private(pending)) == homes[source], "home_copy_mismatch")
            self.fixtures[role] = homes[source]
        self.mark("distinct_home_copies")

    def prepare(self):
        super().prepare()
        self.stage_homes()

    def verify_fixtures(self):
        for role, digest in self.fixtures.items():
            folder = self.root / role
            base = folder / ("mgmp-lab" if (folder / "mgmp-lab").exists() else "pending")
            slot = base / self.accounts[role].name / "campaign01.sav"
            lab.check(lab.sha(local_profiles.private(slot)) == digest, "home_copy_changed", "FAIL")

    def verify_campaigns(self):
        super().verify_campaigns()
        if self.fixtures:
            self.verify_fixtures()
            self.mark("fixture_bytes_unchanged")

    def observe_home(self, role, *, expected=None):
        snapshot = self.read(role)
        state = snapshot["state"]
        lab.check(state["connected"] is True and state["role"] == role
                  and state.get("run") == self.connected_run, role + "_session_changed", "FAIL")
        cats = snapshot.get("data", {}).get("cats", [])
        matched = sum(c.get("live_location") in ("assigned", "unassigned") for c in cats)
        evidence = dict(scene=state["scene"], stage=state["stage"], mirror=state.get("lab_mirror_live"),
                        app_layout=state.get("app_layout"), save_idle=state.get("save_idle"),
                        eligible=len(cats), matched=matched, empty_box=state.get("empty_box_verified"))
        self.report["homes"][role] = evidence
        roster = bool(cats) if expected is None else (
            "cats" in snapshot.get("data", {}) and len(cats) == len(expected)
            and {c.get("id") for c in cats} == expected)
        if (state["scene"] == "House" and state["scene_controllable"] is True
                and state["switching"] is False and state["stage"] == "home"
                and state.get("home_source") == "session_home" and evidence["mirror"] is True
                and evidence["app_layout"] is True and evidence["save_idle"] is True
                and not state.get("cats_truncated") and roster and matched == len(cats)
                and evidence["empty_box"] is True):
            flags = state.get("npc_unlocked")
            if isinstance(flags, dict) and all(type(flags.get(k)) is bool for k in ("frank", "tracy")):
                evidence["npc_unlocked"] = {k: flags[k] for k in ("frank", "tracy")}
            return state["tick_ms"]
        return None

    def finish_session(self, last_tick, peer_port):
        lab.check(lab.campaign_files() == self.before, "campaign_changed", "FAIL")
        self.verify_fixtures()
        for role in self.fixtures:
            folder = self.root / role
            (folder / "pending").rename(folder / "mgmp-lab")
        self.report["homes"] = {}
        ticks = {"host": last_tick}
        until = time.monotonic() + 60
        consecutive = 0
        while time.monotonic() < until:
            current = {role: self.observe_home(role) for role in ("host", "guest")}
            if all(t is not None for t in current.values()):
                lab.check(all(t > ticks.get(r, -1) for r, t in current.items()), "home_stalled", "FAIL")
                ticks = current
                consecutive += 1
                if consecutive == 3:
                    lab.check(self.peer_port() == peer_port, "loopback_connection_changed", "FAIL")
                    lab.check(lab.processes_match(lab.processes(), self.clients), "unexpected_process")
                    self.report["home_samples"] = consecutive
                    self.mark("both_live_homes")
                    return
            else:
                consecutive = 0
            time.sleep(.5)
        raise lab.Stop("home_unconfirmed", "INCONCLUSIVE")


class LocalBox(LocalHome):
    marker = b"LOCAL CONTROL PROBE:"
    run_prefix = "local-box-"

    def __init__(self, game, build, goal="box"):
        super().__init__(game, build)
        self.goal = goal
        self.keys = {side: secrets.token_hex(16) for side in duo.SIDES}
        self.report.update(scenario="local-" + goal, box_counts={})
        if goal == "box":
            self.report["box_roundtrip"] = {}

    def profile(self, role):
        cfg = lab.configuration(role, self.port)
        cfg["debug"].update(live_control=True, control_key=self.keys[role])
        return cfg

    def prepare(self):
        if self.goal == "box":
            return super().prepare()
        issues = self.report["preflight_issues"] = []
        try:
            super().prepare()
        except lab.Stop as exc:
            issues.append(str(exc))
            if exc.status == "FAIL":
                raise
        except (OSError, ValueError, subprocess.SubprocessError) as exc:
            issues.append(type(exc).__name__)
        local_adventure.preflight(self, issues)
        lab.check(not issues, "encounter_preflight")
        self.mark("encounter_preflight_verified")

    def check_control(self, role, command):
        boundary = {"map": "joint_map_verified", "encounter": "joint_map_return", "run": "route_frontier"}.get(self.goal)
        lab.check(command in ("box add", "box remove") or
                  (self.goal == "run" and "joint_map_return" in self.report["checks"] and
                   (command in ("event select", "event finish", "treasure open") or
                    (command in ("map select", "shop exit") and role == "host"))) or
                  (boundary and command == "session suspend" and boundary in self.report["checks"]),
                  "control_process_changed")
        return self.controller(role)

    def controller(self, role):
        lab.check(role in self.keys and set(self.clients) == set(self.keys)
                  and lab.processes_match(lab.processes(), self.clients), "control_process_changed")
        folder = self.root / role
        lab.check(lab.sha(folder / "mgmp_ctl.exe") == lab.sha(self.bin / "mgmp_ctl.exe")
                  and json.loads((folder / "mgmp.json").read_bytes()) == self.profile(role),
                  "deployment_changed")
        lab.check(lab.campaign_files() == self.before, "campaign_changed", "FAIL")
        self.verify_fixtures()
        return folder, self.clients[role]["pid"]

    def open_pause(self, side):
        # For a CLI vote the controller owns the single foreground Escape.
        # The mod still owns its Quit to Menu button, including the receipt.
        _, pid = self.controller(side)
        state = self.read(side)["state"]
        lab.check(state["pid"] == pid and state["role"] == side and state["connected"] is True
                  and state.get("run") == self.connected_run and state["switching"] is False,
                  "pause_session_changed", "FAIL")
        if state.get("pair", {}).get("open_pause") is not True:
            return False
        window = game_window(pid)
        lab.check(window and window_key(window, pid, True, pause=True), "pause_key_unavailable")
        try:
            time.sleep(.09)
        finally:
            lab.check(window_key(window, pid, False, pause=True), "pause_release_failed", "FAIL")
        self.mark(side + "_pause_key")
        return True

    def title_hold(self, side):
        # Quit To Menu plays the same intro on the legacy build. The temporary
        # binding is still installed until both clients have exited.
        return IntroHold(side, self.report.setdefault("exit_intro", {}).setdefault(side, {}),
                         self.report["intro"][side]["hold"] in ("waiting", "released"))

    def boxes(self):
        views = {side: self.read(side) for side in duo.SIDES}
        duo.verify_session(views, self.connected_run)
        for view in views.values():
            s = view["state"]
            lab.check(s["scene"] == "House" and s["scene_controllable"] is True
                      and s["stage"] == "home" and s["switching"] is False
                      and s.get("home_source") == "session_home" and s.get("lab_mirror_live") is True
                      and s.get("app_layout") is True and s.get("save_idle") is True
                      and not s.get("cats_truncated") and s["local"]["ready"] is False
                      and s["remote"]["ready"] is False, "box_scene_changed", "FAIL")
        return views

    def move(self, side, action, cat, roster, views):
        peer = "guest" if side == "host" else "host"
        previous = views[side]["state"]["local"]
        self.dispatch(side, "box " + action, cat=cat[0])
        updated = {owner: list(cats) for owner, cats in roster.items()}
        if action == "add":
            updated[side].append(cat)
        else:
            updated[side].remove(cat)
        # A native receipt is local. Only the immediately preceding remote
        # revision is allowed to lag while the peer applies this placement.
        until = time.monotonic() + 10
        while time.monotonic() < until:
            current = self.boxes()
            local = current[side]["state"]["local"]
            remote = current[peer]["state"]["remote"]
            duo.verify_party(current[side], side, updated)
            lab.check(local["revision"] > previous["revision"]
                      and current[side]["state"]["remote"] == current[peer]["state"]["local"]
                      and remote in (previous, local), "box_revision_changed", "FAIL")
            duo.verify_party(current[peer], peer, updated if remote == local else roster)
            if remote == local:
                self.report["box_counts"].setdefault(side, []).append(len(local["ids"]))
                return updated, current
            time.sleep(.08)
        raise lab.Stop("box_replication_timeout", "INCONCLUSIVE")

    def pack(self):
        views = self.boxes()
        if self.goal in ("encounter", "run"):
            lab.check(all(v["state"].get("pair", {}).get("local_levels") is True for v in views.values()),
                      "local_level_controls_required")
        if self.goal == "run":
            lab.check(all(v["state"].get("pair", {}).get("local_events") is True for v in views.values()),
                      "local_event_controls_required")
        roster = {side: [] for side in duo.SIDES}
        for side, view in views.items():
            duo.verify_party(view, side, roster)
            lab.check(view["state"].get("empty_box_verified") is True, "box_already_in_use")
        selected = duo.distinct_party(*(duo.residents(views[side]) for side in duo.SIDES))
        for side, cats in selected.items():
            residents = views[side]["data"]["cats"]
            for cat in cats:
                roster, views = self.move(side, "add", cat, roster, views)
            if self.goal != "box":
                continue
            # Only the exact original room can receive a returning resident.
            indoor = {c["id"] for c in residents
                      if c.get("saved_outdoor") is False and c.get("live_location") == "assigned"}
            move = next((cat for cat in cats if cat[0] in indoor), None)
            if move:
                for action in ("remove", "add"):
                    roster, views = self.move(side, action, move, roster, views)
            else:
                self.report["uncovered"].append(side + "_box_removal")
            self.report["box_roundtrip"][side] = "PASS" if move else "NOT_RUN"
        for side, view in views.items():
            duo.verify_party(view, side, selected)
        self.mark("four_paired_identities")
        if self.goal == "box":
            lab.check("PASS" in self.report["box_roundtrip"].values(), "no_indoor_roundtrip", "INCONCLUSIVE")
        return selected

    def finish_session(self, last_tick, peer_port):
        super().finish_session(last_tick, peer_port)
        self.roster = self.pack()
        lab.check(self.peer_port() == peer_port, "loopback_connection_changed", "FAIL")
        if self.goal != "box":
            result = local_adventure.run(self)
            lab.check(self.peer_port() == peer_port, "loopback_connection_changed", "FAIL")
            local_adventure.suspend(self)
            if self.goal == "run":
                raise lab.Stop(result["reason"], result["status"])
            if self.goal == "encounter":
                self.report["status"] = result["status"]

    def cleanup(self):
        super().cleanup()
        checks = self.report["checks"]
        if self.goal == "run" and "route_frontier" in checks and "both_at_menu" in checks:
            if __package__:
                from . import local_journey
            else:
                import local_journey
            local_journey.verify_route(self)
        elif self.goal in ("run", "encounter") and "joint_map_verified" in checks:
            local_adventure.verify_closed(self)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("game", type=Path, help="Path to the game directory or executable")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--mod", action="store_true", help="Use the separate local menu probe build")
    mode.add_argument("--home", action="store_true", help="Open two distinct backed-up homes in lab mirrors")
    mode.add_argument("--box", action="store_true", help="Verify native placement and both owners over loopback")
    mode.add_argument("--adventure", choices=("map", "encounter", "run"),
                      help="Stop at the shared map, after one battle, or follow verified native route choices")
    parser.add_argument("--interactive", action="store_true", help="Use native windows, or cross areas and suspend via UI after --resume")
    mode.add_argument("--resume", type=Path, help="Resume a protected two-owner map copy and return home")
    parser.add_argument("--reverse-homes", action="store_true",
                        help="Swap the two verified home sources for a fresh local adventure only")
    parser.add_argument("--review-ui", action="store_true", help="Leave all return review decisions to the two game windows")
    parser.add_argument("--generation", type=int, help="Require this exact common checkpoint")
    parser.add_argument("--build", type=Path)
    parser.add_argument("--agent", action="store_true", help="Choose local battle inputs on stdin during a run")
    parser.add_argument("--skip-intro", action=argparse.BooleanOptionalAction,
                        help="Hold to skip the opening in mod scenarios (default on)")
    args = parser.parse_args()
    if bool(args.resume) != (args.generation is not None) or (args.resume and args.generation < 1):
        parser.error("--resume and a positive --generation must be specified together")
    if args.interactive and (args.mod or args.home or args.box or args.adventure or args.review_ui):
        parser.error("--interactive accepts only native windows or --resume")
    if args.reverse_homes and not args.adventure:
        parser.error("--reverse-homes requires a fresh --adventure")
    if args.review_ui and not args.resume:
        parser.error("--review-ui requires --resume")
    if args.agent and args.adventure != "run" and (not args.resume or args.review_ui):
        parser.error("--agent requires --adventure run or --resume without --review-ui")
    if args.skip_intro is not None and not (args.mod or args.home or args.box or args.adventure or args.resume):
        parser.error("--skip-intro requires a mod scenario")
    game = args.game / "Mewgenics.exe" if args.game.is_dir() else args.game
    default = "build_local_control" if args.box or args.adventure or args.resume else "build_local_home" if args.home else "build_local_menu"
    build = args.build or lab.ROOT / default
    if args.resume:
        if __package__:
            from .local_resume import LocalResume
        else:
            from local_resume import LocalResume
        probe = LocalResume(game, build, args.resume, args.generation, review_ui=args.review_ui, interactive=args.interactive)
    elif args.box or args.adventure:
        probe = LocalBox(game, build, args.adventure or "box")
        if args.reverse_homes:
            probe.reverse_homes = True
            probe.report["reverse_homes"] = True
    elif args.home:
        probe = LocalHome(game, build)
    else:
        probe = LocalMenu(game, build) if args.mod else NativePair(game, build, args.interactive)
    if args.agent:
        if __package__:
            from . import local_agent
        else:
            import local_agent
        probe.agent = local_agent.Console()
        probe.agent.start()
    if args.skip_intro is not None:
        probe.skip_intro = args.skip_intro
    result = probe.execute()
    if args.agent:
        result = {k: result.get(k) for k in ("status", "reason", "completed_battles", "two_raw_logs",
                                             "synchronized_battle_actions", "verified_route")}
    print(json.dumps(result))
    return 0 if result["status"] == "PASS" else 1


if __name__ == "__main__":
    raise SystemExit(main())
