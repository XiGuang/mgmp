"""Wait on a local read-only lab observer or compare two joint-map reports."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import time

SCENES = ("MainMenu", "SaveSelectionScreen", "House", "ClassChooser",
          "StorageItems", "ActSelection", "Map", "PauseMenu")
ROLES = ("host", "guest")
ACTS = ("alley", "desert", "lab")
GOALS = ("menu", "home", "boxed", "act", "map", "joint", "shared-map")
STAGES = ("off", "picking", "locked", "staging", "house", "home", "route", "prep",
          "loading", "adventure", "prepared", "confirming", "review", "applied", "aborted")


class Failure(Exception):
    """Only constant diagnostics may reach the report."""


def scenes(rows):
    return [name for name in SCENES if any(
        row["name"] == name and row["suspended"] is False for row in rows)]


def suspended_picker(rows):
    return any(row["name"] == "ActSelection" and row["suspended"] is True for row in rows)


def joint(state, party):
    # Both sides must be looking at the same verified *new* departure.
    route = state["route"]
    chapter = state.get("actual", "")
    act = route["act"]
    if (state["role"] not in ROLES or state["connected"] is not True
            or route["phase"] != "agreed" or act not in ACTS
            or route["preference"] not in ("normal", "hard", "crazy", "impossible")
            or chapter != state.get("peer_chapter")
            or chapter.removeprefix("data/maps/").removesuffix(".gon") != act):
        raise Failure("unverified route")
    run, launch = state.get("run"), state.get("launch_hash")
    if not all(isinstance(v, str) and re.fullmatch(r"[1-9][0-9]{0,19}", v)
               for v in (run, launch)):
        raise Failure("missing run or launch hash")
    roster = []
    for cat in party:
        uid = cat.get("identity")
        if (cat.get("source") != "verified_launch" or type(uid) is not int
                or not uid or cat["owner"] not in ROLES):
            raise Failure("unverified cat")
        roster.append((cat["owner"], uid))
    if (len({uid for _, uid in roster}) != 4
            or sorted(owner for owner, _ in roster) != ["guest", "guest", "host", "host"]):
        raise Failure("invalid joint roster")
    # The receipt is for equality across machines, never authentication.
    evidence = [run, launch, route["round"], act, route["preference"], chapter, sorted(roster)]
    digest = hashlib.sha256(json.dumps(evidence).encode()).hexdigest()
    return dict(role=state["role"], chapter=act, receipt=digest)


def shared_map(state, data):
    """Only stationary, fresh, complete map ticks can substantiate a common node."""
    m = state.get("map", {})
    if (state.get("scene") != "Map" or m.get("observed") is not True
            or m.get("marker_read") is not True or m.get("at") is None
            or m["next"] is not None or m["selected"] is not None):
        return None
    count, at = m["count"], m["at"]
    if (type(count) is not int or not 1 <= count <= 512 or type(at) is not int or not 0 <= at < count
            or not re.fullmatch("[0-9a-f]{16}", m["fingerprint"]) or int(m["fingerprint"], 16) == 0
            or type(m["sample_ms"]) is not int or not 0 <= state["tick_ms"]-m["sample_ms"] < 250
            or len(data["nodes"]) != count):
        raise Failure("invalid map observation")
    types = []
    for i, node in enumerate(data["nodes"]):
        if (type(node["index"]) is not int or node["index"] != i or type(node["type"]) is not int
                or not 0 <= node["type"] < 2**32 or node["combat"] is not (5 <= node["type"] <= 8)):
            raise Failure("invalid map nodes")
        types.append(node["type"])
    result = joint(state, data["party"])
    evidence = [result["receipt"], m["fingerprint"], at, types]
    result["receipt"] = hashlib.sha256(json.dumps(evidence).encode()).hexdigest()
    return dict(result, node_count=count, node_index=at, node_type=types[at])


def compare(files, source):
    reports = [json.loads(path.read_text(encoding="utf-8-sig")) for path in files]
    for r in reports:
        if (r["ok"] is not True or r["goal"] not in ("joint", "shared-map") or r["source"] != source
                or r["chapter"] not in ACTS or not re.fullmatch("[0-9a-f]{64}", r["receipt"])):
            raise Failure("expected two successful joint reports")
    a, b = reports
    if {a["role"], b["role"]} != set(ROLES):
        raise Failure("expected one host and one guest")
    if a["goal"] != b["goal"] or a["receipt"] != b["receipt"] or a["chapter"] != b["chapter"]:
        raise Failure("joint evidence mismatch")
    return dict(chapter=a["chapter"], verified=a["goal"])


class Timeline:
    def __init__(self, report):
        self.report = report
        self.first = self.previous = self.sequence = None
        self.last_view = None
        self.home = self.party = None
        self.map_candidate = None

    def sample(self, state, data):
        now = state["tick_ms"]
        edge = state.get("last_start", {})
        seq = edge.get("sequence", 0)
        if self.first is None:
            self.first = self.previous = now
            self.sequence = seq  # A callback from a previous trip is not a new start.
        if now < self.previous or seq < self.sequence:
            raise Failure("observer restarted")
        if seq > self.sequence + 1:
            raise Failure("missed start callback")
        events = self.report["events"]
        if seq > self.sequence:
            if "after_ms" not in edge:
                return False
            if not self.previous <= edge["before_ms"] <= edge["after_ms"] <= now:
                raise Failure("inconsistent start timing")
            for side in ("before", "after"):
                active = scenes(edge[side])
                events.append(dict(ms=edge[side+"_ms"]-self.first, callback=side, active=active,
                                   act_suspended=suspended_picker(edge[side])))
                if "ActSelection" in active:
                    self.report["act"] = "observed"
            self.sequence = seq
            self.report["starts"] += 1
        self.previous = now
        active = scenes(state["scenes"])
        if "ActSelection" in active:
            self.report["act"] = "observed"
        cats, party = data.get("cats"), data["party"]
        box = state.get("local", {}).get("ids")
        preview = [s for s in SCENES if any(c.get("preview_stage") == s for c in party)]
        view = dict(active=active, home=len(cats) if cats is not None else None,
                    stage=state["stage"] if state["stage"] in STAGES else "unknown",
                    act_suspended=suspended_picker(state["scenes"]),
                    boxed=len(box) if box is not None else None, preview=preview,
                    switching=state["switching"] is True,
                    truncated=state.get("cats_truncated") is True)
        # Compare private data only in memory. Emit counts and change flags.
        changes = []
        if cats is not None and self.home is not None and cats != self.home:
            changes.append("home")
        if self.party is not None and self.party != party:
            changes.append("party")
        if changes or view != self.last_view:
            events.append(dict(ms=now-self.first, changed=changes, **view))
        self.last_view, self.home, self.party = view, cats, party
        if state["stage"] == "aborted":
            raise Failure("session aborted")
        if state["switching"] or state["stage"] != "adventure" or "Map" not in active:
            self.map_candidate = None
        if state["switching"]:
            return False
        goal = self.report["goal"]
        if goal == "menu":
            return "MainMenu" in active
        if goal == "home":
            return "House" in active and cats is not None
        if goal == "boxed":
            return "House" in active and bool(box)
        if goal == "act":
            return "ActSelection" in active
        if goal == "map":
            return self.report["starts"] > 0 and "Map" in active
        if goal == "joint" and state["stage"] == "adventure" and "Map" in active:
            self.report.update(joint(state, party))
            return True
        if goal == "shared-map" and state["stage"] == "adventure" and "Map" in active:
            candidate = shared_map(state, data)
            if candidate and self.map_candidate and self.map_candidate[0] == candidate:
                if state["map"]["sample_ms"] > self.map_candidate[1]:
                    self.report.update(candidate)
                    return True
            self.map_candidate = (candidate, state["map"]["sample_ms"]) if candidate else None
        return False


def wait(args, report):
    pid = args.pid
    timeline = Timeline(report)
    deadline = time.monotonic() + args.timeout
    while (remaining := deadline - time.monotonic()) > 0:
        cmd = [args.ctl, "--live", "--json"]
        if pid:
            cmd.extend(["--pid", str(pid)])
        p = subprocess.run([*cmd, "snapshot"], capture_output=True, timeout=remaining)
        if p.returncode:
            raise Failure("observer unavailable or snapshot rejected")
        r = json.loads(p.stdout)
        state = r["state"]
        if (r["ok"] is not True or r["mode"] != "live" or state["source"] != report["source"]
                or state["build"] != "P57-R1" or state["schema"] != 1):
            raise Failure("unexpected observer source or build")
        if not state["pid"] or (pid and pid != state["pid"]):
            raise Failure("observer changed")
        pid = state["pid"]
        if timeline.sample(state, r["data"]):
            return
        time.sleep(max(0, min(0.25, deadline - time.monotonic())))
    raise Failure("timeout")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("goal", choices=(*GOALS, "pair"))
    parser.add_argument("files", type=Path, nargs="*", help="two joint JSON reports for pair")
    parser.add_argument("--fixture", action="store_true", help="require a test observer instead of a game")
    parser.add_argument("--ctl", type=Path, default=Path(__file__).resolve().parents[1]
                        / "build_inspect" / "Release" / "mgmp_ctl.exe")
    parser.add_argument("--pid", type=int)
    parser.add_argument("--timeout", type=int, default=120, help="seconds, 1..3600")
    args = parser.parse_args()
    if len(args.files) != (2 if args.goal == "pair" else 0):
        parser.error("only pair takes files, supply both reports")
    if not 1 <= args.timeout <= 3600 or (args.pid is not None and not 0 < args.pid < 2**32):
        parser.error("invalid timeout or PID")
    report = dict(goal=args.goal, source="fixture" if args.fixture else "game", ok=False)
    try:
        if args.goal == "pair":
            report.update(compare(args.files, report["source"]))
        else:
            report.update(events=[], act="unobserved", starts=0)
            wait(args, report)
        report["ok"] = True
    except Failure as e:
        report["error"] = str(e)
    except subprocess.TimeoutExpired:
        report["error"] = "timeout"
    except (OSError, ValueError, TypeError, KeyError, AttributeError):
        report["error"] = "unreadable input or invalid snapshot"
    print(json.dumps(report))
    return 0 if report["ok"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
