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


def verify_opening(messages, target, generation, opening, side):
    evidence = [msg for tag, msg in messages if tag == "RESUME" and
                msg.startswith(("entry verified", "opening "))]
    prefix = f"entry verified gen={generation} type={target['type']} node={target['node']} rng="
    lab.check(len(evidence) == 2 and re.fullmatch(prefix + r"[0-9a-f]{16} attempt=0", evidence[0])
              and evidence[1] == f"opening verified gen={generation} hash={opening}",
              "unverified_battle_restart", "INCONCLUSIVE")
    ready = [m for tag, m in messages if tag == "RESUME" and m.startswith("both maps ready")]
    peer = int(side == "host")
    nodes = [match[1] for tag, m in messages if tag == "NODEHASH" and
             (match := re.fullmatch(rf"node ([0-9a-f]{{16}}) at node entry AGREES with peer {peer} "
                                    r"\(rng\+history\+cats\+inventory\)", m))]
    lab.check(ready == [f"both maps ready gen={generation} attempt=0 auto_entry=1"] and len(nodes) == 1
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


class Recovery:
    def __init__(self, probe):
        self.probe = probe
        prior = json.loads(local_profiles.private(probe.source / "report.json").read_bytes(),
                           object_pairs_hook=paired.unique)
        self.target = t = prior["battle_entry"]
        self.expected = tuple(prior["battle_opening"])
        lab.check(prior["next_checkpoint"] == probe.generation and len(self.expected) == 3
                  and all(type(t[k]) is int for k in ("node", "at", "count", "type"))
                  and 0 <= t["node"] < t["count"] <= 512 and 0 <= t["at"] < t["count"]
                  and t["node"] != t["at"] and 5 <= t["type"] <= 8
                  and battle_sync.digest(t["fingerprint"]), "invalid_interruption")
        probe.report.pop("settlement_control", None)

    def receipt(self, messages, side):
        return verify_opening(messages, self.target, self.probe.generation, self.expected[2], side)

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
        port = p.peer_port()
        p.logs()
        p.mark("original_opening_verified")
        p.report["lobby"] = p.report["operations"]
        p.report["operations"] = []
        result = local_adventure.run(p, self.play)
        lab.check(result.get("status") == "PASS" and result.get("returned") is True
                  and result.get("reason") == "common_map_return", result.get("reason", "battle_incomplete"),
                  "FAIL" if result.get("status") == "FAIL" else "INCONCLUSIVE")
        lab.check(p.peer_port() == port, "resume_connection_changed", "FAIL")
        print("Common map verified. Vote to suspend in both windows.", flush=True)
        p.wait_exit()

    def play(self, driver):
        p = self.probe
        t = self.target
        p.report.update(scenario="local-battle-reconnect", battle_entry=t, generation=p.generation,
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
        driver.choice = p.report["choice"] = dict(checkpoint=p.generation, journey=journey)
        driver.entry = dict(index=t["node"], type=t["type"], count=t["count"], fingerprint=t["fingerprint"])
        # The engine re-enters directly. Never fabricate a map command, vote or map-frame samples.
        driver.joint_key = (t["count"], t["at"], "resume", p.generation, t["fingerprint"], None, journey)
        for row in rows.values():
            paired.verify_entry(row["state"], driver.entry)
        check = driver.sync_check()
        lab.check(check["status"] == "PASS", check["reason"], check["status"])
        check_record(driver.diagnostics(), t, p.generation, check)
        driver.mark("joint_map_verified")
        driver.mark("joint_battle_input")
        return battle_player.play_node(driver)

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
            p.journal_pair(p.generation+2)
            row["next_checkpoint"] = p.generation+2
        lab.check(trace["status"] == "PASS", "reconnected_logs", trace["status"])
        lab.check(trace["joint_suspend"] and trace["completed_battles"] == 1 and turns
                  and trace["compared_turns"] == row["compared_turns"], "incomplete_restart", "INCONCLUSIVE")
        p.mark("reconnected_battle_verified")
