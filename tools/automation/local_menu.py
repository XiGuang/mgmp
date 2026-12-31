"""Check two native game windows. --mod additionally requires a real menu handshake."""
import argparse
import json
import os
from pathlib import Path
import shutil
import socket

if __package__:
    from . import lab
else:
    import lab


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
        self.report.update(game_build="legacy-c3a41e", scenario="local-menu", host_launch="path")

    def prepare(self):
        lab.check(os.name == "nt", "requires_windows")
        lab.check(not lab.processes(), "preexisting_game")
        verify_game(self.game)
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


class NativePair(LocalPair):
    def __init__(self, game, build):
        super().__init__(game, build)
        self.report.update(scenario="native-pair", mod=None, uncovered=["handshake", "gameplay", "battle"])

    def probe(self):
        self.prepare()
        shell = Path(os.environ["SystemRoot"]) / "System32/WindowsPowerShell/v1.0/powershell.exe"
        script = Path(__file__).with_name("native_pair.ps1")
        result = lab.run([shell, "-NoProfile", "-NonInteractive", "-File", script, self.game],
                         timeout=150)
        (self.root / "native.log").write_bytes(result.stdout + result.stderr)
        lab.check(result.returncode == 0 and b"PAIR_OK" in result.stdout, "native_pair_failed")
        self.report["mode"] = "two_native_windows"
        self.mark("both_windows_responding")
        self.mark("closed")


class LocalMenu(LocalPair):
    def prepare(self):
        lab.environment()
        super().prepare()
        cache = (self.bin.parent / "CMakeCache.txt").read_text(encoding="utf-8").splitlines()
        lab.check({"MGMP_LOCAL_MENU_PROBE:BOOL=ON", "MGMP_LIVE_INSPECT:BOOL=ON",
                   "MGMP_LIVE_CONTROL:BOOL=OFF"}.issubset(cache)
                  and b"LOCAL MENU PROBE:" in (self.bin / "mgmp.dll").read_bytes(),
                  "requires_local_menu_build")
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
    parser.add_argument("--mod", action="store_true", help="Use the separate local menu probe build")
    parser.add_argument("--build", type=Path, default=lab.ROOT / "build_local_menu")
    args = parser.parse_args()
    game = args.game / "Mewgenics.exe" if args.game.is_dir() else args.game
    probe = (LocalMenu if args.mod else NativePair)(game, args.build)
    result = probe.execute()
    print(json.dumps(result))
    return 0 if result["status"] == "PASS" else 1


if __name__ == "__main__":
    raise SystemExit(main())
