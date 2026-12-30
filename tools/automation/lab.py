"""Prepare fresh P57-R1 test copies and probe the supported Steam installation.

Only this invocation's freshly deployed clients can be operated or closed.
No slot clicks, Steam emulation, force-kill or loader attach. Raw artifacts
stay in build/test-results. Run from the source checkout with Python 3.13.
"""
import argparse
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import socket
import subprocess
import tempfile
import time

ROOT = Path(__file__).resolve().parents[2]
RESULTS = ROOT / "build/test-results"
BINARIES = ("mgmp_loader.exe", "mgmp_preflight.exe", "mgmp_ctl.exe", "mgmp.dll")
BUILD = "P57-R1"
STEAM_BUILD = "25143593"
BOOT_NAMES = ("MainMenu", "SaveSelectionScreen", "House", "Map", "Battle", "Tutorial",
              "Cutscene", "PauseMenu")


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


def installed():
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
    with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r"Software\Valve\Steam\ActiveProcess") as k:
        user = winreg.QueryValueEx(k, "ActiveUser")[0]
        check(user, "no_steam_user")
    return game, str(76561197960265728 + user)


def profiles():
    root = Path(os.environ["APPDATA"]) / "Glaiel Games/Mewgenics"
    # mx* files are working mirrors. Compare all real campaign files on disk
    # without opening a database or taking a checkpoint.
    result = {p: sha(p) for p in root.glob("*/saves/*.sav")
              if re.fullmatch(r"(?:steam)?campaign\d+\.sav", p.name, re.I)}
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


def processes(close=None):
    # Only JSON data crosses this boundary. No caller-supplied shell commands.
    script = r"""
    $ErrorActionPreference = 'Stop'
    [Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
    foreach ($client in [Diagnostics.Process]::GetProcessesByName('Mewgenics')) {
        $client.Refresh()
        $birth = $client.StartTime.ToUniversalTime().Ticks.ToString()
        $mods = @($client.Modules | Where-Object ModuleName -eq 'mgmp.dll' |
                  ForEach-Object { $_.FileName })
        if ($env:LAB_CLOSE_ID -and $client.Id -eq [int]$env:LAB_CLOSE_ID -and
            $birth -eq $env:LAB_CLOSE_TIME -and $client.Path -eq $env:LAB_CLOSE_GAME -and
            $mods.Count -eq 1 -and $mods[0] -eq $env:LAB_CLOSE_MOD) {
            [void]$client.CloseMainWindow()
        }
        [pscustomobject]@{pid=$client.Id; birth=$birth; exe=$client.Path; mods=$mods} |
            ConvertTo-Json -Compress
    }
    exit 0
    """
    env = dict(os.environ, LAB_CLOSE_ID="")
    if close:
        env.update(LAB_CLOSE_ID=str(close["pid"]), LAB_CLOSE_TIME=close["birth"],
                   LAB_CLOSE_GAME=close["exe"], LAB_CLOSE_MOD=close["mods"][0])
    ps = Path(os.environ["SystemRoot"]) / "System32/WindowsPowerShell/v1.0/powershell.exe"
    p = run([ps, "-NoProfile", "-NonInteractive", "-Command", script], env=env, timeout=12)
    check(p.returncode == 0, "process_check_failed")
    return [json.loads(line) for line in p.stdout.splitlines() if line.strip()]


def matching(client, game, folder):
    return (Path(client["exe"]) == game and len(client["mods"]) == 1
            and Path(client["mods"][0]) == folder / "mgmp.dll")


def configuration(role, port):
    cfg = json.loads((ROOT / "mgmp.json.template").read_text(encoding="utf-8"))
    cfg["game"] = "auto"
    cfg["net"].update(role={"host": "host", "guest": "client", "solo": "off"}[role],
                      port=port, addr="127.0.0.1", control="auto", loopback_only=True,
                      own_cats=True, native_box=True)
    cfg["ui"].update(enabled=True, visible=False)
    cfg["debug"].update(test_copy=True, live_inspect=True, follow=True, join_barrier=True,
                        desync_halt=True, follow_delay_ms=0)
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
    check(not code, "loader_failed")


def snapshot(folder, pid):
    p = run([folder / "mgmp_ctl.exe", "--live", "--json", "--pid", str(pid), "snapshot"],
            timeout=6)
    check(not p.returncode, "observer_unavailable")
    r = json.loads(p.stdout)
    s = r["state"]
    check(r["ok"] is True and r["mode"] == "live" and s["source"] == "game" and
          s["schema"] == 1 and s["build"] == BUILD and s["pid"] == pid, "observer_mismatch")
    return r


def focus(pid):
    import ctypes
    u = ctypes.windll.user32
    u.GetForegroundWindow.restype = ctypes.c_void_p
    window = u.GetForegroundWindow()
    if not window:
        return None
    owner = ctypes.c_ulong()
    u.GetWindowThreadProcessId(ctypes.c_void_p(window), ctypes.byref(owner))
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
            and state["switching"] is False and "PauseMenu" not in current)


class Lab:
    def __init__(self, scenario, build, guest_path=False):
        self.bin = build.resolve() / "Release"
        self.scenario = scenario
        self.guest_path = guest_path
        self.clients = {}
        self.slots = {}
        self.before = None
        RESULTS.mkdir(parents=True, exist_ok=True)
        self.root = Path(tempfile.mkdtemp(prefix="lab-"+time.strftime("%Y%m%d-%H%M%S-"), dir=RESULTS))
        revision = subprocess.check_output(["git", "-C", ROOT, "rev-parse", "HEAD"]).decode().strip()
        self.report = dict(started=utc(), commit=revision, mod=BUILD, game_build=STEAM_BUILD,
                           scenario=scenario, mode="not_started", status="NOT_RUN", checks=[],
                           guest_launch="path" if guest_path else "default",
                           battles=0, player_actions=0, host_actions=0, guest_actions=0,
                           compared_turns=0, first_divergence=None, reason=None,
                           uncovered=["gameplay", "battle"], fix=None)

    def mark(self, item):
        self.report["checks"].append(item)

    def prepare(self):
        check(os.name == "nt", "requires_windows")
        check(not processes(), "preexisting_game")
        self.game, self.account = installed()
        environment()
        cache = (self.bin.parent / "CMakeCache.txt").read_text(encoding="utf-8")
        check("MGMP_LIVE_INSPECT:BOOL=ON" in cache.splitlines(), "requires_diagnostic_build")
        self.before = profiles()
        with socket.socket() as sock:
            sock.bind(("127.0.0.1", 0))
            self.port = sock.getsockname()[1]
        roles = ["solo"] if self.scenario == "solo" else ["host", "guest"]
        for role in roles:
            folder = self.root / role
            folder.mkdir()
            for name in BINARIES:
                shutil.copyfile(self.bin / name, folder / name)
            cfg = configuration(role, self.port)
            (folder / "mgmp.json").write_text(json.dumps(cfg, indent=2), encoding="utf-8")
            p = run([folder / "mgmp_preflight.exe", "--quiet"], timeout=120, cwd=folder)
            (folder / "preflight.log").write_bytes(p.stdout + p.stderr)
            verify_preflight(p.returncode, p.stdout)
            slot = folder / "mgmp-lab" / self.account / "campaign01.sav"
            check(slot.is_file() and slot.stat().st_nlink == 1 and slot.resolve() == slot,
                  "lab_not_private")
            self.slots[role] = sha(slot)
            self.mark(role + "_verified_lab")
        check(profiles() == self.before, "campaign_changed_during_preparation", "FAIL")
        self.mark("separate_files")

    def launch(self, role, explicit=False):
        folder = self.root / role
        check(installed() == (self.game, self.account), "installation_changed")
        check(processes_match(processes(), self.clients), "unexpected_process")
        check(all(sha(folder / name) == sha(self.bin / name) for name in BINARIES)
              and json.loads((folder / "mgmp.json").read_bytes()) == configuration(role, self.port)
              and self.slots[role] == sha(folder / "mgmp-lab" / self.account / "campaign01.sav"),
              "deployment_changed")
        # The documented explicit-path launch still runs the original Steam
        # initialization. A Steam relaunch must create a new process.
        mode = "path" if explicit else "default"
        launch = [folder / "mgmp_loader.exe", self.game if explicit else "--no-update"]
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
        loader_result(p.returncode, log)
        check(len(found) == 1, role + "_missing_module")
        check(processes_match(all_games, self.clients), "unexpected_process")
        self.mark(role + "_module_and_pid")
        history = self.report.setdefault("startup", {}).setdefault(role, [])
        until = time.monotonic() + 45
        while time.monotonic() < until:
            try:
                s = snapshot(folder, client["pid"])["state"]
            except Stop as e:
                if str(e) != "observer_unavailable":
                    raise
                time.sleep(.25)
                continue
            if startup(history, s) and s["role"] == role:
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

    def probe(self):
        self.prepare()
        if self.scenario == "prepare":
            return
        if self.scenario == "solo":
            self.launch("solo")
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

    def cleanup(self):
        for client in reversed(list(self.clients.values())):
            processes(close=client)
            until = time.monotonic() + 15
            while client in processes() and time.monotonic() < until:
                time.sleep(.4)
        check(not processes(), "game_still_running")
        if self.clients:
            self.mark("closed")
        if self.before is not None:
            check(profiles() == self.before, "campaign_changed", "FAIL")
            self.mark("campaign_bytes_unchanged")

    def execute(self):
        try:
            try:
                self.probe()
            finally:
                if os.name == "nt" and (self.clients or self.before is not None):
                    self.cleanup()
            self.report["status"] = "PASS"
        except Stop as e:
            self.report.update(reason=str(e), status=e.status)
        except (OSError, subprocess.SubprocessError, ValueError, KeyError) as e:
            self.report.update(reason=type(e).__name__, status="BLOCKED")
        finally:
            self.report["ended"] = utc()
            (self.root / "report.json").write_text(json.dumps(self.report, indent=2), encoding="utf-8")
        return self.report


def processes_match(actual, expected):
    return len(actual) == len(expected) and all(c in actual for c in expected.values())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("scenario", choices=["prepare", "solo", "pair"])
    parser.add_argument("--build", type=Path, default=ROOT / "build_inspect")
    parser.add_argument("--guest-path", action="store_true",
                        help="diagnose the loader's explicit game-path launch (pair only)")
    args = parser.parse_args()
    if args.guest_path and args.scenario != "pair":
        parser.error("--guest-path requires pair")
    lab = Lab(args.scenario, args.build, args.guest_path)
    result = lab.execute()
    print(json.dumps(result))
    return 0 if result["status"] == "PASS" else 1


if __name__ == "__main__":
    raise SystemExit(main())
