"""Private, reusable client copies for the offline c3a41e lab only."""
import os
from pathlib import Path
import re
import secrets
import shutil
import tempfile

if __package__:
    from . import lab
else:
    import lab


ROLES = ("host", "guest")
BASE = 76561197960265728
INI = "steam_emu.ini"
PAYLOAD = ("Mewgenics.exe", "resources.gpak", "steam_api64.dll", "steam_api64.rne",
           "data/text/combined.csv")
ACCOUNT = re.compile(rb"(?im)^[ \t]*[#;]?[ \t]*AccountId[ \t]*=[ \t]*[0-9]+[ \t]*(?=\r?$)")


def game_profiles():
    # The game asks the shell for CSIDL_APPDATA. Refuse to back up or launch
    # against a caller-supplied APPDATA that points somewhere else.
    import ctypes
    path = ctypes.create_unicode_buffer(260)
    lab.check(ctypes.windll.shell32.SHGetFolderPathW(None, 26, None, 0, path) == 0
              and path.value and Path(path.value) == Path(os.environ["APPDATA"]),
              "appdata_mismatch")
    return Path(path.value) / "Glaiel Games/Mewgenics"


def profile_ini(original, number):
    lab.check(len(ACCOUNT.findall(original)) == 1 and
              100000000 <= number < 1000000000, "unexpected_local_profile")
    return ACCOUNT.sub(b"AccountId=" + str(number).encode("ascii"), original)


def private(path):
    lab.check(path.resolve() == path and path.is_file() and path.stat().st_nlink == 1,
              "shared_or_missing_profile_file")
    return path


def deploy(game, root, appdata):
    """Never edit the installation, adopt an existing user, or update copies in place."""
    source = game.parent
    lab.check(root.resolve() == root and not root.is_relative_to(source), "unsafe_copy_root")
    original = (source / INI).read_bytes()
    if not root.exists():
        ids = secrets.SystemRandom().sample(range(100000000, 1000000000), 2)
        lab.check(all(not os.path.lexists(appdata / str(BASE + n)) for n in ids),
                  "profile_already_exists")
        configs = [profile_ini(original, n) for n in ids]
        required = sum((source / f).stat().st_size for f in PAYLOAD) * 2
        lab.check(shutil.disk_usage(root.parent).free > required + (256 << 20), "insufficient_disk")
        with tempfile.TemporaryDirectory(dir=root.parent, prefix="build_local_stage_") as stage:
            pair = Path(stage) / "pair"
            for role, config in zip(ROLES, configs):
                for name in PAYLOAD:
                    dest = pair / role / name
                    dest.parent.mkdir(exist_ok=True, parents=True)
                    shutil.copyfile(source / name, dest)
                (pair / role / INI).write_bytes(config)
            (pair / "profiles.txt").write_text("%d\n%d\n" % tuple(ids), encoding="ascii")
            pair.rename(root)
    lines = private(root / "profiles.txt").read_text(encoding="ascii").splitlines()
    lab.check(len(lines) == 2 and lines[0] != lines[1] and
              all(re.fullmatch(r"[1-9][0-9]{8}", s) for s in lines), "invalid_local_pair")
    accounts = {}
    for role, value in zip(ROLES, lines):
        folder = root / role
        account = appdata / str(BASE + int(value))
        lab.check(private(folder / INI).read_bytes() == profile_ini(original, int(value)),
                  "profile_configuration_changed")
        for path in (account, account / "saves", account / "logs"):
            lab.check(path.resolve() == path, "redirected_profile")
        marker = account / ".mgmp-local-pair"
        if not os.path.lexists(account):
            account.mkdir(parents=True)
            marker.write_text(role, encoding="ascii")
            (account / "settings.txt").write_text(
                "screen_mode windowed\nwindow__width 1024\nwindow_height 576\n", encoding="ascii")
        lab.check(private(marker).read_text(encoding="ascii") == role, "unowned_profile")
        for path in (account / "settings.txt", account / "logs/debug.log",
                     *(account / "saves").glob("*")):
            if os.path.lexists(path) and not path.is_dir():
                private(path)
        accounts[role] = account
    for name in PAYLOAD:
        digest = lab.sha(source / name)
        for role in ROLES:
            lab.check(lab.sha(private(root / role / name)) == digest, "client_copy_changed")
    return accounts


def check_outputs(accounts, previous):
    for role, account in accounts.items():
        log = private(account / "logs/debug.log")
        lab.check(log.stat().st_mtime_ns != previous[role] and log.stat().st_size > 0,
                  "profile_log_unchanged")
        private(account / "settings.txt")
        with private(account / "saves/test00.sav").open("rb") as stream:
            lab.check(stream.read(16) == b"SQLite format 3\0", "invalid_profile_database")
        for slot in (account / "saves").glob("*campaign??.sav"):
            private(slot)
