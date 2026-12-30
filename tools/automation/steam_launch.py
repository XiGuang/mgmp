"""Classify delayed launches and attribute a game solely for normal window cleanup.

No attached DLL, no game commands. Discard log text locally, including paths.
A stale, incomplete, ambiguous or rotated log never authorizes a close.
"""
from pathlib import Path
import re
import time

APP = b"686060"
ACTION = re.compile(rb"GameAction \[AppID " + APP + rb", ActionID (\d+)\] : LaunchApp changed task to (\w+)")
ADDED = re.compile(rb"Game process added : AppID " + APP + rb" .+, ProcID (\d+),")
STAMP = re.compile(rb"^\[(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d)\] ")
WAIT = re.compile(rb"GameAction \[AppID " + APP + rb", ActionID (\d+)\] : LaunchApp waiting for user response to "
                  rb"KickingOtherSession(?:\s|$)")
TICKS = 621355968000000000  # .NET ticks at the Unix epoch


def observations(log):
    actions, added, waits = [], [], []
    for line in log.splitlines():
        action, proc, wait = ACTION.search(line), ADDED.search(line), WAIT.search(line)
        if not (action or proc or wait):
            continue
        stamp = STAMP.match(line)
        if not stamp:
            return [], [], []
        try:
            local = time.strptime(stamp[1].decode("ascii"), "%Y-%m-%d %H:%M:%S")
            when = time.mktime(local)
        except (ValueError, OverflowError, OSError):
            return [], [], []
        if action:
            actions.append((when, action[1], action[2]))
        elif proc:
            if len(proc[1]) > 10:
                return [], [], []
            added.append((when, int(proc[1]), len(actions)))
        else:
            waits.append((when, wait[1], len(actions)))
    return actions, added, waits


def session_conflict(log, started):
    """A symptom of this failed attempt. Never accept a prompt or infer who owns another session."""
    actions, added, waits = observations(log)
    if len(actions) < 2 or added or len(waits) != 1 or len({a[1] for a in actions}) != 1:
        return False
    when, attempt, index = waits[0]
    tasks = [a[2] for a in actions]
    return (index == len(actions) and actions[0][1] == attempt and
            -1 <= actions[0][0] - started <= 3 and actions[0][0] <= actions[-1][0] <= when and
            tasks[0] == b"CheckShaderDepotManifest" and tasks.count(tasks[0]) == 1 and
            tasks[-1] == b"KickingOtherSession" and b"CreatingProcess" not in tasks and b"Completed" not in tasks)


def attributed(log, started, client):
    """Only a single new action starting at our launch can establish ownership."""
    actions, added, _ = observations(log)
    if len(added) != 1 or not actions or len({a[1] for a in actions}) != 1:
        return False
    when, pid, index = added[0]
    birth = (int(client["birth"]) - TICKS) / 10_000_000
    tasks = [a[2] for a in actions]
    return (pid == client["pid"] and not client["mods"] and started <= birth and
            -1 <= actions[0][0] - started <= 3 and abs(when - birth) <= 2 and
            actions[0][0] <= when <= actions[-1][0] and
            tasks[0] == b"CheckShaderDepotManifest" and tasks.count(tasks[0]) == 1 and
            tasks.count(b"CreatingProcess") == 1 and b"CreatingProcess" in tasks[:index] and
            tasks[-1] == b"Completed" and index < len(tasks))


class Launch:
    def __init__(self, root):
        self.steam = root / "steam.exe"
        self.console = root / "logs/console_log.txt"
        stat = self.console.stat()
        self.identity = (stat.st_dev, stat.st_ino)
        self.pos = stat.st_size
        self.started = time.time()

    @classmethod
    def capture(cls):
        import winreg
        try:
            with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r"Software\Valve\Steam") as key:
                root = Path(winreg.QueryValueEx(key, "SteamPath")[0])
            if root.is_absolute() and (root / "steam.exe").is_file():
                return cls(root)
        except OSError:
            pass
        return None

    def _recent(self):
        try:
            with self.console.open("rb") as stream:
                stat = self.console.stat()
                if (stat.st_dev, stat.st_ino) != self.identity or not 0 < stat.st_size - self.pos <= 1_048_576:
                    return b""
                stream.seek(self.pos)
                data = stream.read(1_048_577)
            return data if len(data) <= 1_048_576 else b""
        except OSError:
            return b""

    def conflict(self):
        return session_conflict(self._recent(), self.started)

    def owns(self, client, game):
        if Path(client["exe"]) != game or client["mods"]:
            return False
        return attributed(self._recent(), self.started, client)
