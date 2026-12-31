"""Check two native game windows, a mod handshake or two isolated lab homes."""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import socket
import sqlite3
import time

if __package__:
    from . import lab, local_profiles
else:
    import lab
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


def skip_key(hwnd, pid, down):
    """Post F7 only to the game window associated with the live observer."""
    import ctypes
    user = ctypes.windll.user32
    owner = ctypes.c_ulong()
    user.GetWindowThreadProcessId(ctypes.c_void_p(hwnd), ctypes.byref(owner))
    if owner.value != pid or (down and user.GetAsyncKeyState(0x76) & 0x8000):
        return False
    return bool(user.PostMessageW(ctypes.c_void_p(hwnd), 0x100 if down else 0x101, 0x76,
                                  ctypes.c_ssize_t(0x00410001 if down else 0xc0410001)))


class IntroHold:
    def __init__(self, role, report, enabled):
        self.role = role
        self.report = report
        self.report["hold"] = "waiting" if enabled else "disabled"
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
                self.release()
        elif intro and self.report["hold"] == "waiting":
            self.pid = state["pid"]
            window = game_window(self.pid)
            if window and skip_key(window, self.pid, True):
                self.hwnd = window
                self.pressed = now
                self.report["hold"] = "pressed"
        if state["scene"] == "MainMenu" and state.get("scene_controllable"):
            self.report["menu_ms"] = int((now - self.started) * 1000)

    def release(self):
        if self.hwnd:
            window, self.hwnd = self.hwnd, None
            self.report["hold_ms"] = int((time.monotonic() - self.pressed) * 1000)
            lab.check(skip_key(window, self.pid, False), self.role + "_release_failed", "FAIL")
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
        lab.check({"MGMP_LOCAL_MENU_PROBE:BOOL=ON", "MGMP_LIVE_INSPECT:BOOL=ON",
                   "MGMP_LIVE_CONTROL:BOOL=OFF"}.issubset(cache)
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
        for role, source in zip(("host", "guest"), sorted(homes)):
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

    def observe_home(self, role):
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
        if (state["scene"] == "House" and state["scene_controllable"] is True
                and state["switching"] is False and state["stage"] == "home"
                and state.get("home_source") == "session_home" and evidence["mirror"] is True
                and evidence["app_layout"] is True and evidence["save_idle"] is True
                and not state.get("cats_truncated") and matched == len(cats) > 0
                and evidence["empty_box"] is True):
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


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("game", type=Path, help="Path to the game directory or executable")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--mod", action="store_true", help="Use the separate local menu probe build")
    mode.add_argument("--home", action="store_true", help="Open two distinct backed-up homes in lab mirrors")
    mode.add_argument("--interactive", action="store_true", help="Wait for both native test games to exit")
    parser.add_argument("--build", type=Path)
    parser.add_argument("--skip-intro", action=argparse.BooleanOptionalAction,
                        help="Hold to skip the opening with --mod or --home (default on)")
    args = parser.parse_args()
    if args.skip_intro is not None and not (args.mod or args.home):
        parser.error("--skip-intro requires --mod or --home")
    game = args.game / "Mewgenics.exe" if args.game.is_dir() else args.game
    build = args.build or lab.ROOT / ("build_local_home" if args.home else "build_local_menu")
    if args.home:
        probe = LocalHome(game, build)
    else:
        probe = LocalMenu(game, build) if args.mod else NativePair(game, build, args.interactive)
    if args.skip_intro is not None:
        probe.skip_intro = args.skip_intro
    result = probe.execute()
    print(json.dumps(result))
    return 0 if result["status"] == "PASS" else 1


if __name__ == "__main__":
    raise SystemExit(main())
