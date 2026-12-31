"""Check two native game windows. --mod additionally requires a real menu handshake."""
import argparse
import json
import os
from pathlib import Path
import shutil
import socket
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
        self.verify_disconnect(ticks["host"])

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
                  and b"LOCAL MENU PROBE:" in (self.bin / "mgmp.dll").read_bytes(),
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
        self.launch_verified(role, explicit=True)
        if role == "host":
            lab.loopback_listener(self.clients[role]["pid"], self.port)
            self.mark("loopback_only_listener")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("game", type=Path, help="Path to the game directory or executable")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--mod", action="store_true", help="Use the separate local menu probe build")
    mode.add_argument("--interactive", action="store_true", help="Wait for both native test games to exit")
    parser.add_argument("--build", type=Path, default=lab.ROOT / "build_local_menu")
    args = parser.parse_args()
    game = args.game / "Mewgenics.exe" if args.game.is_dir() else args.game
    probe = LocalMenu(game, args.build) if args.mod else NativePair(game, args.build, args.interactive)
    result = probe.execute()
    print(json.dumps(result))
    return 0 if result["status"] == "PASS" else 1


if __name__ == "__main__":
    raise SystemExit(main())
