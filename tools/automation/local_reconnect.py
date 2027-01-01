"""Attended local reconnect from an interrupted battle with a recorded opening."""
import json
import re

if __package__:
    from . import battle_player, battle_sync, duo, encounter_report, lab, local_adventure, local_profiles, paired
else:
    import battle_player
    import battle_sync
    import duo
    import encounter_report
    import lab
    import local_adventure
    import local_profiles
    import paired


def verify_opening(messages, target, generation, opening, side, *, from_map=False):
    evidence = [msg for tag, msg in messages if tag == "RESUME" and
                msg.startswith(("entry verified", "opening "))]
    prefix = f"entry verified gen={generation} type={target['type']} node={target['node']} rng="
    mode = "observed" if from_map else "verified"
    lab.check(len(evidence) == 2 and re.fullmatch(prefix + r"[0-9a-f]{16} attempt=0", evidence[0])
              and evidence[1] == f"opening {mode} gen={generation} hash={opening}",
              "unverified_battle_restart", "INCONCLUSIVE")
    ready = [m for tag, m in messages if tag == "RESUME" and m.startswith("both maps ready")]
    peer = int(side == "host")
    nodes = [match[1] for tag, m in messages if tag == "NODEHASH" and
             (match := re.fullmatch(rf"node ([0-9a-f]{{16}}) at node entry AGREES with peer {peer} "
                                    r"\(rng\+history\+cats\+inventory\)", m))]
    if from_map:
        checkpoints = [m for tag, m in messages if tag == "RESUME" and m.startswith("checkpoint confirmed ")]
        commits = [m for m in checkpoints if m.endswith(" target=1")]
        match = re.fullmatch(rf"checkpoint confirmed gen={generation} id=([0-9a-f]{{16}}) target=1",
                             commits[0]) if len(commits) == 1 else None
        lab.check(match and checkpoints[0] == commits[0] and int(match[1], 16),
                  "unbound_map_entry", "INCONCLUSIVE")
    start = generation - int(from_map)
    lab.check(ready == [f"both maps ready gen={start} attempt=0 auto_entry={int(not from_map)}"] and len(nodes) == 1
              and battle_sync.digest(nodes[0]), "missing_joint_resume_map", "INCONCLUSIVE")
    return evidence[0], nodes[0]


def check_record(diagnostics, target, generation, point):
    # Require the same live trace reader used by the upgrade and return gates
    # to recognize the opening before spending the first player request.
    for side, host in (("host", True), ("guest", False)):
        trace = diagnostics[side].get("trace", {})
        combat = trace.get("combat")
        lab.check(trace.get("source") == "open" and isinstance(combat, dict)
                  and combat.get("entered") is True and combat.get("control_checked") is True
                  and combat.get("barrier_open") is True and combat.get("issue") is None
                  and combat.get("turns") == combat.get("agreed") == point["turn"] + 1,
                  "missing_combat_record", "INCONCLUSIVE")
        lab.check(combat["host"] is host and combat["battle_id"] == point["battle_id"]
                  and combat["generation"] == generation and combat["node"] == target["node"]
                  and combat["type"] == target["type"], "wrong_restored_combat", "FAIL")


def play_attended(driver):
    """One resumed local battle, with a second, manual-only window for long bosses."""
    result = battle_player.play_node(driver)
    if (result["status"] != "INCONCLUSIVE" or result.get("reason") != "action_limit"
            or result.get("returned") or driver.kit is not None or not getattr(driver, "agent", None)
            or result.get("actions") != 64 or len(driver.policy) != 64
            or not all(row["synchronized"] and row["battle_id"] == result["battle_id"] for row in driver.policy)):
        return result
    driver.agent.auto = 0
    return battle_player.run(driver, 64, levelups=True)


class Recovery:
    def __init__(self, probe):
        self.probe = probe
        self.generation = probe.generation + int(probe.interactive)
        if probe.interactive:
            prior = probe.report
        else:
            prior = json.loads(local_profiles.private(probe.source / "report.json").read_bytes(),
                               object_pairs_hook=paired.unique)
            lab.check(prior["next_checkpoint"] == self.generation, "wrong_restart_generation")
        self.target = t = prior["battle_entry"]
        self.expected = tuple(prior["battle_opening"])
        lab.check(len(self.expected) == 3
                  and all(type(t[k]) is int for k in ("node", "at", "count", "type"))
                  and 0 <= t["node"] < t["count"] <= 512 and 0 <= t["at"] < t["count"]
                  and t["node"] != t["at"] and 5 <= t["type"] <= 8
                  and battle_sync.digest(t["fingerprint"]), "invalid_interruption")
        probe.report.pop("settlement_control", None)

    def receipt(self, messages, side):
        return verify_opening(messages, self.target, self.generation, self.expected[2], side, from_map=self.probe.interactive)

    def rejoin(self):
        p = self.probe
        p.connected_run = self.expected[0]
        for s in duo.SIDES:
            p.dispatch(s, "session resume-battle")
            lab.check(p.report["operations"][-1]["reason"] == "battle_slot_presented", "missing_slot")
        print("Confirm the reserved slot on both windows, host then join over loopback.", flush=True)
        p.wait_pair("reconnect", lambda v: v.get("resume") and v["stage"] == "adventure" and
                    v["scene"] == "Battle" and v["battle"].get("waiting_input"), restored=False)
        lab.loopback_listener(p.clients["host"]["pid"], p.port)
        return self.run(p.peer_port())

    def run(self, port):
        p = self.probe
        p.logs()
        p.mark("new_opening_verified" if p.interactive else "original_opening_verified")
        p.report["lobby"] = p.report["operations"]
        p.report["operations"] = []
        try:
            result = local_adventure.run(p, self.play)
        except lab.Stop as exc:
            # The controller has already closed. Never retry the input or
            # promote a later screen to a receipt for the timed-out action.
            pending_upgrade = p.report.get("writes_frozen") and p.report.get("pending_level")
            if p.agent and exc.status == "INCONCLUSIVE" and (pending_upgrade or str(exc) in (
                    "ability_sync_timeout", "end_turn_sync_timeout")):
                def observe():
                    views = p.wait_pair("inspection", lambda _: True)
                    return [dict(side=s, scene=v["scene"]) for s, v in views.items()]

                print("Read-only inspection after", str(exc), flush=True)
                p.agent.frontier("timeout-" + self.expected[2], observe(), observe, stop="stop")
            raise
        lab.check(result.get("status") == "PASS" and result.get("returned") is True
                  and result.get("reason") == "common_map_return", result.get("reason", "battle_incomplete"),
                  "FAIL" if result.get("status") == "FAIL" else "INCONCLUSIVE")
        lab.check(p.peer_port() == port, "resume_connection_changed", "FAIL")
        print("Common map verified. Vote to suspend in both windows.", flush=True)
        p.wait_exit()

    def play(self, driver):
        p = self.probe
        t = self.target
        p.report.update(scenario="local-map-battle" if p.interactive else "local-battle-reconnect",
                        battle_entry=t, generation=self.generation,
                        uncovered=["settlement", "full adventure"])
        rows = driver.both("party inspect")
        party = rows["host"]["party"]
        members = party["members"]
        labels = {c["tag"]: c["owner"] for c in members if c["source"] == "verified_launch"}
        journey = rows["host"].get("journey")
        lab.check(party["four"] and len(labels) == 4 and all(battle_sync.digest(k, 32) for k in labels)
                  and party == rows["guest"]["party"] and battle_sync.digest(journey, 32)
                  and journey == rows["guest"].get("journey"), "unverified_restored_party", "FAIL")
        driver.selected = {s: [dict(tag=k) for k, owner in labels.items() if owner == s] for s in duo.SIDES}
        driver.choice = p.report["choice"] = dict(checkpoint=self.generation, journey=journey)
        driver.entry = dict(index=t["node"], type=t["type"], count=t["count"], fingerprint=t["fingerprint"])
        # Native UI or direct re-entry. Never fabricate a map command or vote.
        driver.joint_key = (t["count"], t["at"], "resume", self.generation, t["fingerprint"], None, journey)
        for row in rows.values():
            paired.verify_entry(row["state"], driver.entry)
        check = driver.sync_check()
        lab.check(check["status"] == "PASS", check["reason"], check["status"])
        check_record(driver.diagnostics(), t, self.generation, check)
        driver.mark("joint_map_verified")
        driver.mark("joint_battle_input")
        return play_attended(driver)

    def closed(self):
        p = self.probe
        p.logs(completed=True)
        row = p.report
        logs = [next((p.root / side).glob("mgmp_trace_*.log")) for side in duo.SIDES]
        key = row["battle_returns"][-1]["battle_id"]
        turns = encounter_report.sampled_turns(row["commands"], key, dict(replay={}))
        expected = key, encounter_report.action_inputs(row["battle_policy"]), turns
        trace = encounter_report.compare_logs(logs, expected)
        row.update(two_raw_logs=trace["status"], trace_issues=trace["issues"])
        if trace["joint_suspend"] and trace["status"] != "FAIL":
            p.journal_pair(self.generation+2)
            row["next_checkpoint"] = self.generation+2
        lab.check(trace["status"] == "PASS", "reconnected_logs", trace["status"])
        lab.check(trace["joint_suspend"] and trace["completed_battles"] == 1 and turns
                  and trace["compared_turns"] == row["compared_turns"], "incomplete_restart", "INCONCLUSIVE")
        p.mark("reconnected_battle_verified")
