"""Drive two private peers through the public observer and control CLIs.

Select --mode explicitly. A failed real launch never falls back to fixtures.
"""
import argparse
import itertools
import json
import os
from pathlib import Path
import queue
import re
import secrets
import subprocess
import threading
import time

if __package__:
    from . import lab
else:
    import lab

check = lab.check
SIDES = ("host", "guest")
DEFAULT = lab.ROOT / "tests/scenarios/prep.json"
CODES = {"PASS": 0, "FAIL": 1, "BLOCKED": 2, "INCONCLUSIVE": 3, "NOT_RUN": 4}


def scenario(path):
    def unique(pairs):
        check(len(dict(pairs)) == len(pairs), "duplicate_option")
        return dict(pairs)

    check(path.stat().st_size <= 4096, "oversized_scenario")
    cfg = json.loads(path.read_bytes(), object_pairs_hook=unique)
    check(type(cfg) is dict and set(cfg) == {"version", "goal", "act", "preference"}
          and type(cfg["version"]) is int and cfg["version"] == 1 and cfg["goal"] == "ClassChooser"
          and cfg["act"] in ("alley", "desert", "lab")
          and cfg["preference"] in ("normal", "hard", "crazy", "impossible"), "invalid_scenario")
    return {k: cfg[k] for k in ("act", "preference")}


def eligible(view):
    s = view["state"]
    check(s["scene"] == "House" and s["home_source"] == "last_lab_save"
          and s["role"] == "solo" and not s["connected"] and not s["switching"]
          and s["scene_controllable"] and not s.get("cats_truncated")
          and (s.get("local") or {}).get("ids") == [], "private_home_required")
    return residents(view)


def residents(view):
    pairs = [(row["id"], row["identity"]) for row in view["data"]["cats"] if not row.get("unavailable")]
    check(2 <= len(pairs) <= 128 and
          all(type(i) is int and 0 < i < 2**63 and type(u) is int and 0 < u < 2**64 for i, u in pairs)
          and len(dict(pairs)) == len(pairs) == len({u for i, u in pairs}), "ambiguous_residents")
    return sorted(pairs)


def choose(host, guest):
    return distinct_party(eligible(host), eligible(guest))


def distinct_party(left, right):
    # Local row keys are not cross-save identities. A mirrored save often
    # has identical candidates on both sides. Leave two for the guest.
    for pair in itertools.combinations(left, 2):
        candidates = [c for c in right if c[1] not in (pair[0][1], pair[1][1])]
        if len(candidates) >= 2:
            return {"host": list(pair), "guest": candidates[:2]}
    raise lab.Stop("need_four_distinct_cats")


def verify_party(view, side, roster):
    s = view["state"]
    paired = s["connected"]
    check((paired and s["role"] == side) or
          (not paired and s["role"] == "solo" and s["scene"] == "House"
           and s["home_source"] == "last_lab_save" and not s["switching"]),
          "wrong_party_context", "FAIL")
    expected = []
    for owner, cats in roster.items():
        local = owner == side
        ids = s.get("local" if local else "remote", {}).get("ids")
        check(isinstance(ids, list), "unobserved_box", "INCONCLUSIVE")
        check(sorted(ids) == sorted(i for i, _ in cats), "box_mismatch", "FAIL")
        expected.extend((owner if paired else "solo", i, u) for i, u in cats)
    rows = view["data"]["party"]
    check(all(not c.get("unavailable") and "identity" in c for c in rows),
          "unobserved_identity", "INCONCLUSIVE")
    check(sorted((c["owner"], c["id"], c["identity"]) for c in rows) == sorted(expected),
          "owner_or_identity_mismatch", "FAIL")


def verify_session(views, run):
    for side, v in views.items():
        s = v["state"]
        check(s["connected"] and s["role"] == side and s["stage"] != "aborted" and
              s.get("run") == run, "session_changed", "FAIL")
        check(not s["battle"].get("halted"), "lockstep_halted", "FAIL")


class Fixture:
    """Only the just-created synthetic child may be terminated on cleanup timeout."""
    def __init__(self, build, cwd, key, port=None, direct=False):
        self.cwd = cwd
        cwd.mkdir()
        exe = build / "tests/Release/test_ctl_observer.exe"
        args = [exe, "control-direct" if direct else "control"]
        if port:
            args.append(str(port))
        self.p = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  stderr=subprocess.DEVNULL, cwd=cwd,
                                  creationflags=subprocess.CREATE_NO_WINDOW,
                                  env=dict(os.environ, MGMP_FIXTURE_KEY=key, TMP=str(cwd), TEMP=str(cwd)))

    def start(self):
        # Only read the startup receipt. No private fixture commands.
        ready = queue.Queue()
        threading.Thread(target=lambda: ready.put(self.p.stdout.readline(128)), daemon=True).start()
        try:
            port = json.loads(ready.get(timeout=6))["port"]
        except queue.Empty:
            raise lab.Stop("fixture_start_timeout") from None
        check(type(port) is int and 0 < port < 65536, "invalid_fixture_port")
        return port

    def close(self):
        try:
            self.p.stdin.close()
            try:
                result = self.p.wait(6)
            except subprocess.TimeoutExpired:
                self.p.kill()
                self.p.wait(5)
                raise lab.Stop("fixture_close_timeout", "FAIL") from None
            check(result == 0 and not any(self.cwd.iterdir()), "fixture_cleanup_failed", "FAIL")
        finally:
            self.p.stdout.close()


class Duo(lab.Lab):
    def __init__(self, mode, path=DEFAULT, direct=False, build=lab.ROOT / "build_control"):
        super().__init__("pair", build)
        check(mode in ("fixture", "real") and (mode == "fixture" or not direct), "invalid_mode")
        self.simulated = mode == "fixture"
        self.path = path
        self.direct = direct
        self.fixtures = {}
        self.keys = {k: secrets.token_hex(16) for k in SIDES}
        self.run = None
        self.report.update(requested_mode=mode, scenario="pair_prep", uncovered=[
            "class_selection", "equipment", "adventure", "battle", "shared_map"])
        if self.simulated:
            self.report.update(game_build=None, mode="simulated_pair", fixture_direct=direct)
            self.report.pop("guest_launch")
            self.report["uncovered"].append("real_clients")

    def start(self):
        if self.simulated:
            for side in SIDES:
                f = self.fixtures[side] = Fixture(self.bin.parent, self.root / side, self.keys[side],
                                                  self.port if side == "guest" else None, self.direct)
                port = f.start()
                if side == "host":
                    self.port = port
                check(self.port == port, "different_ports")
                self.clients[side] = dict(pid=f.p.pid)
        else:
            self.prepare()
            for side in SIDES:
                self.launch(side)
        check(len({c["pid"] for c in self.clients.values()}) == 2, "same_process", "FAIL")
        for side in SIDES:
            s = self.read(side)["state"]
            check(lab.startup([], s) and s["role"] == "solo" and not s["connected"], "wrong_menu")
        self.mark("two_private_menus")

    def read(self, role):
        if not self.simulated:
            return super().read(role)
        f = self.fixtures[role]
        check(f.p.poll() is None, "fixture_exited", "FAIL")
        return lab.snapshot(self.bin, f.p.pid, source="fixture")

    def check_control(self, role, command):
        if not self.simulated:
            return super().check_control(role, command)
        check(all(self.fixtures[k].p.poll() is None and
                  self.clients[k]["pid"] == self.fixtures[k].p.pid for k in SIDES),
              "fixture_process_changed", "FAIL")
        return self.bin, self.fixtures[role].p.pid

    def needs_cleanup(self):
        return bool(self.fixtures) if self.simulated else super().needs_cleanup()

    def cleanup(self):
        if not self.simulated:
            return super().cleanup()
        for side in reversed(SIDES):
            if side in self.fixtures:
                try:
                    self.fixtures[side].close()
                except (lab.Stop, OSError, subprocess.SubprocessError):
                    self.report.setdefault("cleanup_failed", []).append(side)
        check("cleanup_failed" not in self.report, "fixture_cleanup_failed", "FAIL")
        self.mark("fictional_slots_unchanged_and_children_closed")

    def pair(self):
        views = {k: self.read(k) for k in SIDES}
        if self.run:
            verify_session(views, self.run)
            for side, view in views.items():
                verify_party(view, side, self.roster)
        return views

    def wait(self, checkpoint, ready):
        until = time.monotonic() + 10
        while time.monotonic() < until:
            views = self.pair()
            states = {k: v["state"] for k, v in views.items()}
            check(all(s["stage"] != "aborted" for s in states.values()), "aborted", "FAIL")
            if ready(states):
                self.mark(checkpoint)
                return views
            time.sleep(.08)
        raise lab.Stop(checkpoint + "_timeout", "INCONCLUSIVE")

    def pack(self):
        homes = {}
        for side in SIDES:
            s = self.dispatch(side, "game play")["state"]
            check(s["scene"] == "SaveSelectionScreen", "picker_unconfirmed", "INCONCLUSIVE")
            homes[side] = self.dispatch(side, "game load-lab", 20000)
        self.roster = choose(homes["host"], homes["guest"])
        for side, cats in self.roster.items():
            for n, (cat, _) in enumerate(cats, 1):
                v = self.dispatch(side, "box add", cat=cat)
                verify_party(v, side, {side: cats[:n]})
        self.mark("four_private_identities")

    def connect(self):
        s = self.dispatch("host", "session host")["state"]
        check(s["role"] == "host" and not s["connected"], "wrong_listener", "FAIL")
        lab.loopback_listener(self.clients["host"]["pid"], self.port)
        self.mark("loopback_listener")
        self.dispatch("guest", "session join")
        views = self.wait("paired_home", lambda states: all(s["stage"] == "home" and
                          len(s.get("remote", {}).get("ids", [])) == 2 for s in states.values()))
        self.run = views["host"]["state"].get("run")
        check(isinstance(self.run, str) and re.fullmatch("[1-9][0-9]{0,19}", self.run), "missing_run")
        verify_session(views, self.run)
        for side, v in views.items():
            verify_party(v, side, self.roster)
            check(not v["state"]["local"]["ready"] and not v["state"]["remote"]["ready"],
                  "unexpected_ready", "FAIL")
        self.mark("two_matching_rosters")
        self.dispatch("host", "box ready")
        self.wait("host_ready_seen", lambda s: s["host"]["local"]["ready"] and s["guest"]["remote"]["ready"])
        self.dispatch("guest", "box ready")

    def vote(self):
        views = self.wait("both_ready", lambda states: all(
            s["local"]["ready"] and s["remote"]["ready"] for s in states.values()) and
            len({(s["stage"], s["route"]["phase"]) for s in states.values()}) == 1 and
            (states["host"]["stage"], states["host"]["route"]["phase"]) in
            (("route", "editing"), ("prep", "agreed")))

        votes = [v["state"]["route"] for v in views.values()]
        check(votes[0] == votes[1], "route_mismatch", "FAIL")
        vote = votes[0]
        choice = self.report["choice"]
        check(choice["act"] in vote["available"] and
              (not vote["normal_only"] or choice["preference"] == "normal"), "route_unavailable")
        expected = dict(choice, round=vote["round"])
        if vote["phase"] == "editing":
            self.dispatch("host", "route propose", run=self.run, **expected)
            expected["round"] += 1
            offered = self.wait("proposal_received", lambda states: all(
                s["route"]["phase"] == "proposed" for s in states.values()))
            for v in offered.values():
                check(expected.items() <= v["state"]["route"].items(), "proposal_changed", "FAIL")
            self.dispatch("guest", "route accept", run=self.run, **expected)
        else:
            check(vote["available"] == ["alley"], "unexpected_direct_route", "FAIL")
            self.mark("direct_chapter")

        views = self.wait("class_chooser", lambda states: all(
            s["stage"] == "prep" and s["scene"] == "ClassChooser" and s["scene_controllable"]
            and not s["switching"] and s["route"]["phase"] == "agreed" for s in states.values()))
        for v in views.values():
            check(expected.items() <= v["state"]["route"].items(), "route_mismatch", "FAIL")
        self.mark("same_agreed_route")

    def probe(self):
        self.report["choice"] = scenario(self.path)
        try:
            self.start()
            self.pack()
            self.connect()
            self.vote()
        except lab.Stop as e:
            if e.status == "FAIL":
                self.report["first_divergence"] = dict(reason=str(e), after=(self.report["checks"] or [None])[-1])
            raise


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--mode", choices=["fixture", "real"], required=True)
    parser.add_argument("--scenario", type=Path, default=DEFAULT)
    parser.add_argument("--direct", action="store_true", help="chapter-one-only fixtures")
    args = parser.parse_args()
    if args.direct and args.mode != "fixture":
        parser.error("--direct requires --mode fixture")
    result = Duo(args.mode, args.scenario, args.direct).execute()
    print(json.dumps(result))
    return CODES[result["status"]]


if __name__ == "__main__":
    raise SystemExit(main())
