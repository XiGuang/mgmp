"""Use the paired station's commands on an already verified local loopback run."""
from contextlib import ExitStack
import json
import os
import re
import secrets
import subprocess
import tempfile
import time

if __package__:
    from . import battle_player, duo, encounter_report, lab, local_profiles, pair_summary, paired, policy_replay
else:
    import battle_player
    import duo
    import encounter_report
    import lab
    import local_profiles
    import pair_summary
    import paired
    import policy_replay


def pause_binding(settings):
    """A new profile uses game defaults. Never overwrite a customized pause action."""
    if b"zcontrolbinding_pause_" not in settings:
        return True
    pairs = re.findall(rb"(?m)^zcontrolbinding_pause_(\w+) (\d+)\r?$", settings)
    fields = dict(pairs)
    count = fields.get(b"numbindings")
    return (count in (b"1", b"2", b"3") and len(fields) == len(pairs) and
            any(fields.get(b"%d_buttonid" % i) == b"41" and fields.get(b"%d_type" % i) == b"1"
                and fields.get(b"%d_direction" % i) == b"0" for i in range(int(count))))


def preflight(probe, issues):
    """Check static dependencies together. Only a live frame can attest installed hooks."""
    resolver = probe.bin.parent / "tests/Release/test_resolve_legacy.exe"
    try:
        # The resolver maps the image as data. It does not run the game.
        result = lab.run([resolver, probe.game])
        if result.returncode or b"legacy battle: 12 unique sites" not in result.stdout:
            issues.append("legacy_addresses")
        if b"legacy SDL: verified" not in result.stdout:
            issues.append("legacy_ui_slots")
        if b"legacy upgrades: available" not in result.stdout:
            issues.append("legacy_upgrade_sites")
        if (probe.goal == "run" or getattr(probe, "interactive", False)) and b"legacy events: available" not in result.stdout:
            issues.append("legacy_event_sites")
    except (OSError, subprocess.SubprocessError):
        issues.append("legacy_resolver_unavailable")
    if len(set(probe.keys.values())) != 2:
        issues.append("shared_control_key")
    if len(set(probe.accounts.values())) != 2 or len(set(probe.fixtures.values())) != 2:
        issues.append("distinct_homes_required")
    # Inspect the compiled command and receipt names in the exact artifacts
    # staged for each side. Presence does not grant a live operation.
    commands = ("--local-pair", "box add", "box ready", "route propose", "route accept", "prep focus",
                "class select", "class confirm", "adventure launch", "map select", "battle select",
                "battle confirm", "battle end-turn", "occupants", "level select", "local_levels", "session suspend")
    required = {"mgmp_ctl.exe": commands, "mgmp_loader.exe": (),
                "mgmp.dll": ("LOCAL CONTROL PROBE:", "local_levels", "open_pause", "level_choice_observed",
                             "node_entry_observed", "skill_preview_observed", "ability_applied", "occupants",
                             "end_turn_observed", "suspend_proposed", "suspend_committed", "pause_peer_unavailable")}
    if probe.goal == "run":
        required["mgmp_ctl.exe"] += ("event select", "event finish", "treasure open", "shop exit")
        required["mgmp.dll"] += ("local_events", "event_choice_observed", "event_closed", "treasure_returned", "shop_returned")
    if probe.goal == "resume":
        required["mgmp_ctl.exe"] += ("settlement pick", "settlement approve", "settlement apply", "settlement reopen")
        if getattr(probe, "agent", None):
            required["mgmp_ctl.exe"] += ("session resume-battle",)
            required["mgmp.dll"] += ("battle_slot_presented",)
        required["mgmp.dll"] += ("private_save_verified", "review_observed", "home_requested", "invalid_resume")
    for side in duo.SIDES:
        folder = probe.root / side
        if side in probe.accounts:
            try:
                settings = local_profiles.private(probe.accounts[side] / "settings.txt")
                if not pause_binding(settings.read_bytes()):
                    issues.append(side + ".pause_binding")
            except (lab.Stop, OSError):
                issues.append(side + ".settings")
        for name, markers in required.items():
            try:
                path = folder / name
                data = path.read_bytes()
                if path.resolve() != path or path.stat().st_nlink != 1 or lab.sha(path) != lab.sha(probe.bin / name):
                    issues.append(side + "." + name + ".changed")
                for marker in (lab.BUILD, *markers):
                    if marker.encode("ascii") not in data:
                        issues.append(side + "." + marker)
            except OSError:
                issues.append(side + "." + name)
        try:
            cfg = folder / "mgmp.json"
            if cfg.resolve() != cfg or cfg.stat().st_nlink != 1 or json.loads(cfg.read_bytes()) != probe.profile(side):
                issues.append(side + ".configuration_changed")
        except (OSError, ValueError):
            issues.append(side + ".configuration")
        try:
            if (folder.resolve() != folder or not folder.is_dir() or any(folder.glob("mgmp_trace_*.log"))
                    or (folder / "mgmp-lab").exists()):
                issues.append(side + ".unavailable_output")
            else:
                with tempfile.TemporaryFile(dir=folder) as stream:
                    stream.write(b"trace")
                    stream.flush()
        except OSError:
            issues.append(side + ".trace_directory")


class LocalEndpoint:
    def __init__(self, probe, stack):
        self.probe = probe
        self.streams = {}
        # Same one-run pseudonyms on both ends. The independent per-process
        # control keys never go to the other endpoint or the archive.
        salt = [secrets.randbelow(2**64 - 1) + 1 for _ in range(2)]
        for side in duo.SIDES:
            folder, pid = probe.controller(side)
            proc = subprocess.Popen([folder / "mgmp_ctl.exe", "--local-pair", "--pid", str(pid),
                                     "--side", side, "--json", "--batch"], cwd=folder,
                                    env=dict(os.environ, MGMP_LAB_KEY=probe.keys[side]),
                                    stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                                    creationflags=subprocess.CREATE_NO_WINDOW)
            stack.callback(self.close, proc)
            self.streams[side] = proc
            proc.stdin.write(f"{probe.connected_run} {salt[0]} {salt[1]}\n".encode("ascii"))
            proc.stdin.flush()

    @staticmethod
    def close(proc):
        try:
            proc.stdin.close()
            lab.check(proc.wait(timeout=5) == 0, "local_controller_exited", "FAIL")
        finally:
            if proc.poll() is None:
                proc.kill()  # Only our CLI child, never a game.
                proc.wait()
            proc.stdout.close()

    def request(self, side, request):
        proc = self.streams[side]
        if request["command"] in paired.WRITES:
            self.probe.controller(side)
        try:
            lab.check(proc.poll() is None, "local_controller_exited", "FAIL")
            proc.stdin.write(json.dumps(request).encode("ascii") + b"\n")
            proc.stdin.flush()
            line = paired.station_line(proc, 24, 17000)
            lab.check(line and line.endswith(b"\n") and self.probe.keys[side].encode() not in line,
                      "invalid_response", "FAIL")
            r = json.loads(line, object_pairs_hook=paired.unique)
            lab.check(r.get("mode") == "local_pair" and r.get("side") == side
                      and r.get("id") == request["id"] and r.get("command") == request["command"],
                      "wrong_response", "FAIL")
            return r
        except (OSError, ValueError, TypeError) as exc:
            raise lab.Stop("local_controller_unavailable", "INCONCLUSIVE") from exc

    def skill_names(self, prior):
        """Bind existing local-only slot labels to the agreed input, without exposing them over RPC."""
        side = prior["owner"]
        state = self.probe.read(side)["state"]
        battle = state.get("battle") or {}
        poll = battle.get("input") or {}
        expected = prior["battle"]["input"]
        lab.check(state.get("role") == side and state.get("scene") == "Battle"
                  and battle.get("waiting_input") is True and poll.get("local_poll") is True
                  and poll.get("slots_read") is True and poll.get("owner") == side
                  and poll.get("actor") == prior["actor"] and poll.get("request") == expected["request"]
                  and battle.get("native_applies") == prior["battle"]["native_applies"]
                  and all(battle.get(k) == prior[k] for k in ("battle_id", "turn"))
                  and lab.local_bar(poll).get("slots") == expected["slots"],
                  "skill_input_changed", "INCONCLUSIVE")
        attack = next((s.get("name") for s in poll["slots"] if s["kind"] == "attack"), None)
        return attack, {s["index"]: s.get("name") for s in poll["slots"] if s["kind"] == "spell"}


def run(probe, recovery=None):
    report = probe.report
    report.update(choice=duo.scenario(duo.DEFAULT), uncovered=["battle", "settlement", "equipment"])
    combat = probe.goal in ("encounter", "run") or recovery is not None
    if combat:
        report.update(scenario=probe.goal, generation=1, kit_commit=report["commit"], two_raw_logs="NOT_RUN")

    faults = []

    def failed(status, reason):
        faults.append(lab.Stop(reason, status))

    saved = None

    def checkpoint(driver):
        nonlocal saved
        if not driver.last_agreed or driver.last_agreed is saved:
            return
        # Preserve actual readings and requests before the next decision,
        # including when a client exits before final log collection.
        path = probe.root / "last-agreed.json"
        data = dict(mode=report["mode"], commit=report["commit"], started=report["started"],
                    last_agreed=driver.last_agreed, commands=driver.events, battle_policy=driver.policy)
        path.with_suffix(".tmp").write_text(json.dumps(data), encoding="utf-8")
        path.with_suffix(".tmp").replace(path)
        saved = driver.last_agreed

    with ExitStack() as stack:
        driver = paired.Driver(LocalEndpoint(probe, stack), report["choice"])
        if (probe.goal == "run" or recovery) and getattr(probe, "agent", None):
            driver.agent = probe.agent
            report["attended"] = True
        driver.marks = report["checks"]
        if combat:
            driver.save = checkpoint
        driver.sequence.update(probe.sequences)
        for row in report.pop("operations"):
            row["command"] = row.pop("operation")
            driver.events.append(row)
        try:
            if recovery:
                return recovery(driver)
            homes = driver.both("cats list")
            driver.selected = {side: [c for c in r["cats"] if c["boxed"]] for side, r in homes.items()}
            lab.check(all(len(cats) == 2 and all(paired.TAG.fullmatch(c["tag"]) for c in cats)
                          for cats in driver.selected.values()), "unverified_residents", "FAIL")
            for side, view in probe.boxes().items():
                duo.verify_party(view, side, probe.roster)
            driver.from_packed_homes("battle" if combat else "map")
            lab.check(driver.joint_key and driver.map_summary, "joint_map_unconfirmed", "INCONCLUSIVE")
            if combat:
                result = battle_player.encounter(driver)
                if probe.goal == "run":
                    if __package__:
                        from . import local_journey
                    else:
                        import local_journey
                    return local_journey.continue_route(driver, probe, result)
                lab.check(result.get("status") == "PASS" and result.get("returned") is True
                          and result.get("reason") == "common_map_return",
                          result.get("reason", "incomplete_encounter"),
                          "FAIL" if result.get("status") == "FAIL" else "INCONCLUSIVE")
                return result
        finally:
            if combat:
                driver.diagnostics()
            probe.sequences.update(driver.sequence)
            pair_summary.capture(report, driver, failed)
            if faults:
                raise next((f for f in faults if f.status == "FAIL"), faults[0])


def at_menu(state):
    return state["switching"] is False and any(
        page["name"] in ("MainMenu", "SaveSelectionScreen") and page["suspended"] is False
        for page in state["scenes"])


def suspend(probe):
    """Use the mod's normal two-player vote. Closing a live adventure is a disconnect."""
    for side in duo.SIDES:
        probe.dispatch(side, "session suspend", selection=dict(run=f"{int(probe.connected_run):016x}"))
        row = probe.report["operations"][-1]
        lab.check(row["reason"] == ("suspend_proposed" if side == "host" else "suspend_committed")
                  and not row["confirmation_dispatched"], "invalid_suspend_receipt", "FAIL")
    with ExitStack() as releases:
        holds = {side: probe.title_hold(side) for side in duo.SIDES}
        for hold in holds.values():
            releases.callback(hold.release)
        wait_menus(probe, holds)


def wait_menus(probe, holds):
    scenes = probe.report["exit_scenes"] = {side: [] for side in duo.SIDES}
    opened, seen = set(), set()
    waiting_focus = False
    until = time.monotonic() + 15
    while time.monotonic() < until:
        states = {side: probe.read(side)["state"] for side in duo.SIDES}
        for side, state in states.items():
            lab.startup(scenes[side], state)
            if side in opened:
                holds[side].observe(state)
        menu = {side for side, s in states.items() if at_menu(s)}
        for side in menu - seen:
            probe.mark(side + "_native_menu")
        seen.update(menu)
        if len(menu) == 2 and all(s["connected"] is False for s in states.values()):
            probe.mark("both_at_menu")
            return
        pending = {side for side, s in states.items() if s.get("pair", {}).get("open_pause") is True}
        pending -= opened | menu
        # A successful PostMessage to the background process is not input
        # evidence. The foreground peer itself offers focus after its menu.
        if pending and opened <= menu:
            active = next((side for side, s in states.items() if lab.focus(s["pid"]) is True), None)
            lab.check(active is not None or not lab.foreground_window(), "pause_foreground_unavailable")
            if active in pending and probe.open_pause(active):
                opened.add(active)
                waiting_focus = False
            elif active in menu:
                waiting_focus = True
        time.sleep(.1)
    lab.check(not waiting_focus, "pause_focus_denied")
    raise lab.Stop("native_quit_unconfirmed", "INCONCLUSIVE")


def verify_closed(probe):
    """Require a fresh policy replay and both final log files after native shutdown."""
    row = probe.report
    journey = row["scenario"] == "run"
    if not journey:
        proof = row["policy_audit"] = policy_replay.audit(row)
    row["two_raw_logs"] = "BLOCKED"
    logs = []
    for side in duo.SIDES:
        files = list((probe.root / side).glob("mgmp_trace_*.log"))
        if len(files) != 1 and row["status"] != "PASS":
            return
        lab.check(len(files) == 1, "missing_trace", "INCONCLUSIVE")
        logs.append(files[0])
    if journey or row["status"] != "PASS":
        # Keep the original failure and separately diagnose both unmodified
        # log tails even when a native exit was never confirmed.
        trace = encounter_report.compare_logs(logs)
        row.update(two_raw_logs=trace["status"], trace_issues=trace["issues"])
        if trace["status"] == "FAIL":
            row["first_divergence"] = trace["first_divergence"]
            raise lab.Stop(trace["issues"][0]["code"], "FAIL")
        return
    summary = row["verified_encounter"] = dict(replay={})
    expected = encounter_report.verify_actions(row, summary, True, proof)
    try:
        trace = encounter_report.verify_logs(logs, expected, summary)
        if not trace["joint_suspend"] or "both_at_menu" not in row["checks"]:
            summary["two_raw_logs"] = "INCONCLUSIVE"
            raise lab.Stop("unconfirmed_suspend", "INCONCLUSIVE")
    finally:
        row["two_raw_logs"] = summary.get("two_raw_logs", "BLOCKED")
    row["uncovered"].remove("battle")
    probe.mark("policy_and_traces_verified")
