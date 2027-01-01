"""Local route decisions use the existing paired map samples and native choice receipts."""
import re
import time

if __package__:
    from . import battle_player, battle_return, battle_sync, duo, encounter_report, lab, paired, pair_summary, policy_replay, strict_trace
else:
    import battle_player
    import battle_return
    import battle_sync
    import duo
    import encounter_report
    import lab
    import pair_summary
    import policy_replay
    import paired
    import strict_trace


def stable_map(driver, entry=None):
    last = None
    until = time.monotonic()+10
    while time.monotonic() < until:
        views = driver.both("map inspect")
        current = paired.map_checkpoint(views, driver.selected, driver.choice)
        if current and all(v["map"]["direct_status"] == "observed" for v in views.values()):
            key, frames = current
            if entry:
                battle_return.map_boundary(driver.joint_key, entry, key, views)
            else:
                lab.check(key == driver.joint_key, "route_changed", "FAIL")
            if last and last[0] == key and all(a < b for a, b in zip(last[1], frames, strict=True)):
                readings = [last[2], views]
                edges = battle_return.stable_edges(readings)
                lab.check(edges is not None, "missing_map_edges", "INCONCLUSIVE")
                return readings, key, edges
            last = key, frames, views
        else:
            last = None
        time.sleep(.1)
    raise lab.Stop("route_map_unconfirmed", "INCONCLUSIVE")


def event_point(states, entry, decision=None):
    offers = []
    exits = {}
    shop = entry["type"] in (12, 13)
    if not shop and decision is None and all((s.get("event") or {}).get("ending") is True for s in states.values()):
        # Some events open directly on a single result. Validate the two
        # close buttons here, but never supply an invented pick to the logs.
        decision = states["host"]["event"]["owner"], dict(index=0, count=1, node=entry["index"])
    for side in duo.SIDES:
        state = states[side]
        lab.check(state["role"] == side and state["connected"] is True and
                  state["pair"]["matched"] is True and state["pair"]["ready"] is True and
                  state["pair"]["hosting"] is (side == "host") and state["pair"]["frozen"] is False and
                  state["pair"]["local_events"] is True and state["stage"] == "adventure" and
                  state["switching"] is False, "event_session_changed", "FAIL")
        if state["scene"] != ("Shop" if shop else "Event") or state["scene_controllable"] is not True:
            return None
        obs = state["map"].get("last_entry_request") or {}
        lab.check(all(obs.get(k) == entry[k] for k in ("index", "type", "count", "fingerprint")),
                  "event_entry_mismatch", "FAIL")
        if shop:
            if (state.get("shop_exit" if entry["type"] == 12 else "treasure") or {}).get("ready") is not True:
                return None
            seq = obs.get("entry_sequence")
            lab.check(type(seq) is int and 0 < seq < 2**32-1, "bad_shop_sequence", "FAIL")
            exits[side] = dict(sequence=seq, node=entry["index"], fingerprint=entry["fingerprint"])
            continue
        offer = state.get("event") or {}
        if offer.get("observed") is not True or offer.get("ending") is not (decision is not None):
            return None
        lab.check(offer["owner"] in duo.SIDES and battle_sync.digest(offer["offer"]) and
                  offer["node"] == entry["index"] and offer["sequence"] == obs["entry_sequence"] and
                  type(offer["count"]) is int and 1 <= offer["count"] <= 64 and
                  type(offer["available"]) is list and
                  all(type(i) is int and 0 <= i < offer["count"] for i in offer["available"]) and
                  offer["available"] == sorted(set(offer["available"])), "invalid_event_offer", "FAIL")
        offers.append(offer)
    if shop:
        return exits
    a, b = offers
    lab.check(all(a[k] == b[k] for k in ("owner", "offer", "node", "count")), "event_mismatch", "FAIL")
    owner = a["owner"]
    if decision:
        side, choice = decision
        if not all(o["available"] for o in offers):
            return None
        lab.check(owner == side and a["count"] == choice["count"] and
                  all(o["available"] == [choice["index"]] for o in offers), "wrong_event_result", "FAIL")
        return {s: dict(choice, offer=states[s]["event"]["offer"], sequence=states[s]["event"]["sequence"])
                for s in duo.SIDES}
    offer = states[owner]["event"]
    if not offer["available"]:
        return None
    fields = {k: offer[k] for k in ("offer", "node", "sequence", "count")}
    return owner, dict(fields, index=offer["available"][0])


def event_trace(lines, side, entry, decision=None):
    """A receipt is tied to this entry, this owner and this choice on both peers."""
    nodes, screens, checkpoints, picks = [], [], [], []
    shop_exit = False
    peer = int(side == "host")
    for line in lines:
        match = strict_trace.ENTRY.fullmatch(line.strip())
        if not match:
            continue
        tag, text = match[2], match[3]
        if fault := strict_trace.fault(tag, text):
            raise lab.Stop(fault, "FAIL")
        if tag in ("CHOICE", "NODEHASH", "FOLLOW") and text.startswith("!!"):
            raise lab.Stop("event_sync_fault", "FAIL")
        if tag == "RESUME":
            if checkpoint := strict_trace.CHECKPOINT.fullmatch(text):
                lab.check(int(checkpoint[1]) > (int(checkpoints[-1][0]) if checkpoints else 0)
                          and int(checkpoint[2], 16) and not (nodes and checkpoint[3] == "1"),
                          "invalid_event_checkpoint", "FAIL")
                if nodes and checkpoints[-1][2] == "1":
                    lab.check(int(checkpoint[1]) == int(nodes[0][0])+1 and checkpoint[2] != checkpoints[-1][1],
                              "unbound_event_return", "FAIL")
                checkpoints.append(checkpoint.groups())
            if text.startswith("entry verified "):
                m = re.fullmatch(r"entry verified gen=(\d+) type=(\d+) node=(\d+) rng=([0-9a-f]{16}) attempt=0", text)
                lab.check(m and (int(m[2]), int(m[3])) == (entry["type"], entry["index"])
                          and checkpoints and (m[1], "1") == (checkpoints[-1][0], checkpoints[-1][2]),
                          "event_entry_changed", "FAIL")
                if entry["type"] == 4:
                    lab.check(int(m[1]) == entry["generation"], "wrong_return_generation", "FAIL")
                nodes.append(m.groups())
        if tag == "NODEHASH":
            if m := re.fullmatch(r"node ([0-9a-f]{16}) at (node entry|the event screen) AGREES with peer (\d+) "
                                 r"\(rng\+history\+cats\+inventory\)", text):
                lab.check(int(m[3]) == peer, "wrong_event_peer", "FAIL")
                screens.append((m[1], m[2]))
        if tag == "CHOICE":
            if text == "-> shop exit":
                lab.check(entry["type"] == 12 and side == "host" and nodes and not shop_exit
                          and checkpoints[-1][2] == "1", "unexpected_shop_exit", "FAIL")
                shop_exit = True
            # Opening a chest can suppress the guest's native purchase callback.
            # It is not a purchase in the host-only shop exit scenario.
            if "shop purchase" in text and (entry["type"] == 12 or
                    text.startswith(("-> shop purchase", "applied host's shop purchase"))):
                raise lab.Stop("unexpected_shop_purchase", "FAIL")
            m = re.fullmatch(r"(-> event option|applied the host's event choice: option) (\d+)/(\d+) \('([^']*)'\)",
                             text)
            if m:
                lab.check(decision and nodes and checkpoints[-1][2] == "1",
                          "unexpected_event_choice", "FAIL")
                owner, offer = decision
                lab.check(m[1].startswith("->") == (side == owner) and
                          (int(m[2]), int(m[3])) == (offer["index"], offer["count"]),
                          "event_receipt_mismatch", "FAIL")
                picks.append(m[4])
    if entry["type"] == 12 and side == "host" and checkpoints and checkpoints[-1][2] == "0":
        lab.check(shop_exit, "missing_shop_exit_receipt", "FAIL")
    points = {"node entry"} if entry["type"] in (4, 12, 13) else {"node entry", "the event screen"}
    lab.check(len(nodes) <= 1 and len(screens) <= len(points) and len(picks) <= 1, "duplicate_event_receipt", "FAIL")
    if not nodes or len(screens) < len(points) or (decision and not picks):
        return None
    lab.check(len({s[0] for s in screens}) == 1 and {s[1] for s in screens} == points,
              "event_node_mismatch", "FAIL")
    return nodes, sorted(screens), checkpoints, picks


def matching_logs(files, offsets, entry, decision=None, *, target="1"):
    signatures = []
    for s, path in files.items():
        with path.open("rb") as stream:
            stream.seek(offsets[s])
            signatures.append(event_trace(stream.read().decode("utf-8", "replace").splitlines(), s, entry, decision))
    if not all(p and p[2][-1][2] == target for p in signatures):
        return False
    lab.check(signatures[0] == signatures[1], "event_trace_mismatch", "FAIL")
    return True


def dispatch(driver, probe, side, command, selection):
    lab.check(not driver.frozen and not driver.entry and not driver.pending_level,
              "not_at_route_boundary", "FAIL")
    try:
        probe.dispatch(side, command, selection=selection)
    finally:
        for row in probe.report.pop("operations", []):
            row["command"] = row.pop("operation")
            row["parameters"] = selection
            driver.events.append(row)
    record = driver.events[-1]
    reason = {"map select": "node_entry_observed", "event select": "event_choice_observed",
              "event finish": "event_closed", "treasure open": "treasure_returned",
              "shop exit": "shop_returned"}[command]
    lab.check(record["reason"] == reason and record["confirmation_dispatched"] is False,
              "unconfirmed_node_action", "FAIL")
    return record["id"]


def event_states(probe):
    states = {}
    for side in duo.SIDES:
        s = probe.read(side)["state"]
        lab.check(s.get("run") == probe.connected_run, "event_session_changed", "FAIL")
        state = {k: s.get(k) for k in ("role", "connected", "stage", "switching", "scene", "scene_controllable",
                                       "pair", "event", "treasure", "shop_exit", "tick_ms", "scenes")}
        state["map"] = {"last_entry_request": s["map"].get("last_entry_request")}
        states[side] = state
    return states


def logs(probe):
    paths = {}
    for side in duo.SIDES:
        files = list((probe.root/side).glob("mgmp_trace_*.log"))
        lab.check(len(files) == 1, "missing_trace", "INCONCLUSIVE")
        paths[side] = files[0]
    return paths


def event(driver, probe, readings, key, target):
    node = target["node"]
    entry = dict(index=node, type=target["type"], fingerprint=key[4], count=key[0])
    shop = entry["type"] in (12, 13)
    packet = dict(entry_maps=readings, origin=key, entry=entry, offers=[],
                  choice=dict(driver.choice, round=key[3]),
                  selected={s: [dict(tag=c["tag"]) for c in driver.selected[s]] for s in duo.SIDES})
    probe.report["journey"].append(packet)
    lab.check(all(event_target(sample) == target for sample in readings),
              "unstable_event_target", "INCONCLUSIVE")
    files = logs(probe)
    offsets = {s: p.stat().st_size for s, p in files.items()}
    packet["offsets"] = offsets
    packet["map_id"] = dispatch(driver, probe, "host", "map select",
                                dict(fingerprint=key[4], at=key[1], node=node, type=entry["type"]))
    until = time.monotonic()+15
    decision = None
    for phase in (("offers",) if shop else ("offers", "results")):
        previous = None
        while time.monotonic() < until:
            states = event_states(probe)
            packet[phase] = (packet.get(phase, [])+[states])[-2:]
            current = event_point(states, entry, decision)
            if current and not matching_logs(files, offsets, entry, decision):
                current = None
            if current and previous == current and all(
                    states[s]["tick_ms"] > packet[phase][-2][s]["tick_ms"] for s in duo.SIDES):
                break
            previous = current
            time.sleep(.1)
        else:
            if shop:
                raise lab.Stop("no_shared_shop_exit" if entry["type"] == 12 else "no_shared_chest_button",
                               "INCONCLUSIVE")
            raise lab.Stop("no_shared_event_result" if decision else "no_shared_event_choice", "INCONCLUSIVE")
        if entry["type"] == 12:
            packet["finish_ids"] = {"host": dispatch(driver, probe, "host", "shop exit", current["host"])}
        elif shop:
            packet["finish_ids"] = {s: dispatch(driver, probe, s, "treasure open", current[s]) for s in duo.SIDES}
        elif not isinstance(current, dict):
            decision = current
            packet["event_id"] = dispatch(driver, probe, current[0], "event select", current[1])
        else:
            lab.check(all(current[s]["sequence"] == packet["offers"][-1][s]["event"]["sequence"]
                          for s in duo.SIDES), "event_entry_changed", "FAIL")
            packet["finish_ids"] = {}
            for side in duo.SIDES:
                packet["finish_ids"][side] = dispatch(driver, probe, side, "event finish", current[side])
            break
    try:
        views, key, edges = stable_map(driver, entry)
    except lab.Stop as exc:
        if str(exc) == "route_map_unconfirmed":
            packet["after_choice"] = event_states(probe)
        raise
    packet["readings"] = views
    while not matching_logs(files, offsets, entry, decision, target="0"):
        lab.check(time.monotonic() < until, "missing_event_receipt", "INCONCLUSIVE")
        time.sleep(.1)
    packet["ends"] = {s: p.stat().st_size for s, p in files.items()}
    driver.joint_key = key
    driver.map_summary = dict(count=key[0], at=key[1], act=key[2], samples=2, direct_exits=edges)
    driver.mark({9: "joint_event_return", 12: "joint_shop_return", 13: "joint_treasure_return"}[entry["type"]])


def continue_route(driver, probe, first):
    """Continue only from a proven common map. No guesses at unknown native pages."""
    probe.sequences = driver.sequence
    result = first
    journey = probe.report["journey"] = []
    visited = set()
    until = time.monotonic()+3600
    while time.monotonic() < until:
        if result:
            lab.check(result.get("status") == "PASS" and result.get("returned") is True and
                      result.get("reason") == "common_map_return", result.get("reason", "incomplete_encounter"),
                      "FAIL" if result.get("status") == "FAIL" else "INCONCLUSIVE")
            binding = {k: probe.report[k] for k in ("mode", "started", "generation", "kit_commit")}
            journey.append(dict(battle_id=result["battle_id"], evidence=dict(driver.last_return_evidence, binding=binding),
                                command_end=len(driver.events), check_end=len(driver.battle_checks),
                                policy_end=len(driver.policy)))
        readings, key, edges = stable_map(driver)
        lab.check((key[6], key[1]) not in visited, "route_node_revisited", "FAIL")
        visited.add((key[6], key[1]))
        if paired.direct_target(readings[-1]):
            driver.enter_battle()
            result = battle_player.play_node(driver)
            continue
        target = event_target(readings[-1])
        if target:
            event(driver, probe, readings, key, target)
            result = None
            continue
        probe.report["route_frontier"] = edges
        if __package__:
            from . import local_agent
        else:
            import local_agent
        console = getattr(probe, "agent", None)
        if not console:
            console = local_agent.Console()
            console.start()
        probe.report["frontier_stop"] = console.frontier(
            f"{key[4]}-{key[1]}", edges, lambda: stable_map(driver)[2])
        driver.mark("route_frontier")
        return dict(status="INCONCLUSIVE", reason="unhandled_route_node")
    raise lab.Stop("journey_time_limit", "INCONCLUSIVE")


def event_target(views):
    if paired.direct_target(views):
        return None
    edges = battle_return.joint_edges(views)
    events = [(kind, node) for (kind, node), (h, g) in edges.items() if kind in (9, 12, 13) and h == "available"
              and g not in ("closed_node", "not_adjacent", "wrong_map", "bad_incoming")]
    if events:
        # Retain historical event/treasure choices. Shop exit only extends a blocked frontier.
        kind, node = min(events, key=lambda item: (item[0] == 12, item))
        return dict(at=views["host"]["map"]["at"], node=node, type=kind)


def verify_event(packet, commands, paths, ends):
    selected = battle_return.replay_maps(packet, paired.map_checkpoint, event_target)
    battle_return.stable_edges(packet["readings"])
    entry = packet["entry"]
    before, after = packet["offers"]
    pick = event_point(after, entry)
    battle_return.measured(pick and pick == event_point(before, entry) and all(
        after[s]["tick_ms"] > before[s]["tick_ms"] for s in duo.SIDES), "unconfirmed_event")
    fields = dict(fingerprint=entry["fingerprint"], node=entry["index"], type=entry["type"], at=selected["at"])
    expected_rows = [("host", packet["map_id"], "map select", "node_entry_observed", fields)]
    action, reason = "event finish", "event_closed"
    if isinstance(pick, dict):
        battle_return.require("results" not in packet and "event_id" not in packet, "unexpected_event_choice")
        closes, pick = pick, None
        if entry["type"] == 12:
            action, reason = "shop exit", "shop_returned"
        elif entry["type"] == 13:
            action, reason = "treasure open", "treasure_returned"
    else:
        owner, params = pick
        first, second = packet["results"]
        closes = event_point(second, entry, pick)
        battle_return.measured(closes and closes == event_point(first, entry, pick) and all(
            second[s]["tick_ms"] > first[s]["tick_ms"] > after[s]["tick_ms"] and
            closes[s]["sequence"] == after[s]["event"]["sequence"] for s in duo.SIDES), "unconfirmed_event_end")
        expected_rows.append((owner, packet["event_id"], "event select", "event_choice_observed", params))
    owners = ("host",) if entry["type"] == 12 else duo.SIDES
    battle_return.require(set(packet["finish_ids"]) == set(owners), "wrong_finish_owners")
    expected_rows.extend((s, packet["finish_ids"][s], action, reason, closes[s]) for s in owners)
    battle_return.measured(len(commands) == len(expected_rows), "missing_event_commands")
    for actual, expected in zip(commands, expected_rows, strict=True):
        fields = [actual.get(k) for k in ("side", "id", "command", "reason", "parameters")]
        battle_return.require(battle_return.same(fields, expected) and actual.get("confirmation_dispatched") is False,
                              "event_command_changed")
    proof = []
    for s in duo.SIDES:
        left, right = packet["offsets"][s], packet["ends"][s]
        battle_return.require(type(left) is type(right) is int and ends[s] <= left < right <= paths[s].stat().st_size,
                    "event_log_window")
        ends[s] = right
        with paths[s].open("rb") as stream:
            stream.seek(left)
            lines = stream.read(right-left).decode("utf-8", "replace").splitlines()
        proof.append(event_trace(lines, s, entry, pick))
    battle_return.measured(all(p and p[2][-1][2] == "0" for p in proof), "missing_event_receipt")
    battle_return.require(proof[0] == proof[1], "event_trace_mismatch")


def verify_route(probe):
    """Recompute a closed prefix. This alone cannot attest settlement or a whole adventure."""
    row = probe.report
    row["two_raw_logs"] = "NOT_RUN"
    out = row["verified_route"] = dict(replay={}, battles=0, events=0, treasures=0, shops=0, verified_actions=0,
                                       compared_turns=0, coverage={s: {} for s in duo.SIDES})
    battle_return.measured(row["scenario"] == "run" and row.get("journey") and
                           row["mode"] in ("fixture", "real_pair"), "missing_route_evidence")
    battle_return.measured(row["journey"][0].get("battle_id"), "missing_first_battle")
    paths = logs(probe)
    commands, conflict = pair_summary.unique_requests(row["commands"])
    require = battle_return.require
    require(not conflict and len(commands) == len(row["commands"]), conflict or "duplicate_command")
    require(not row.get("evidence_error") and all(c["result"] == "success" and c["dispatched"] is True
                                               for c in commands), "incomplete_dispatch")
    totals = pair_summary.command_totals(commands)
    require(all(pair_summary.same(row[k], v) for k, v in totals.items()), "dispatch_totals_changed")
    expected = []
    left = policy_start = check_start = 0
    end_offsets = dict.fromkeys(duo.SIDES, 0)
    last = None
    for part in row["journey"]:
        if "battle_id" in part:
            packet = part["evidence"]
            n = out["battles"]
            right, count, checked = (part[k] for k in ("command_end", "policy_end", "check_end"))
            require(all(type(v) is int for v in (right, count, checked)) and
                    left < right <= len(commands) and policy_start < count <= len(row["battle_policy"]) and
                    check_start < checked <= len(row["battle_checks"]), "bad_battle_window")
            key = part["battle_id"]
            plan = row["battle_policy"][policy_start:count]
            entries = commands[left:right]
            if not n:
                i = next((i for i, c in enumerate(entries) if c["command"] == "map select"), None)
                require(i is not None and all(c["command"] in paired.WRITES and not c.get("battle_id")
                                              for c in entries[:i]), "unknown_launch_command")
                entries = entries[i:]
            # A poll crossing a frame boundary has no agreed turn or battle.
            # Keep its position for replay, but never count it as a checkpoint.
            points = row["battle_checks"][check_start:checked]
            require(entries and all(c.get("battle_id") == key for c in entries+plan)
                    and all(c.get("battle_id") == key or ("battle_id" not in c and
                            c.get("status") == "INCONCLUSIVE" and c.get("compared_turns") == 0)
                            for c in points),
                    "mixed_battle_window")
            summary = dict(row, commands=commands[:right], battle_returns=row["battle_returns"][:n+1],
                           last_return_evidence=packet, battle_policy=row["battle_policy"][:count],
                           battle_checks=row["battle_checks"][:checked])
            proof = dict(verified_actions=0, coverage={s: {} for s in duo.SIDES})
            result = policy_replay.replay(summary, proof)
            require(proof["battle_id"] == key and proof["verified_actions"] == len(plan), "unverified_action")
            turns = encounter_report.sampled_turns(entries, key, out)
            battle_return.measured(turns and max(turns) < result["compared_turns"], "turn_outside_trace")
            expected.append((key, encounter_report.action_inputs(plan), turns))
            out["battles"] += 1
            out["verified_actions"] += len(plan)
            if row.get("attended"):
                out["agent_actions"] = out.get("agent_actions", 0)+sum(p["reason"] == "agent" for p in plan)
            out["compared_turns"] += result["compared_turns"]
            for side in duo.SIDES:
                for kind, value in proof["coverage"][side].items():
                    bins = out["coverage"][side]
                    bins[kind] = bins.get(kind, 0)+value
            left, policy_start, check_start = right, count, checked
        else:
            packet = part
            kind = packet["entry"]["type"]
            right = left + {9: 3 + int("event_id" in packet), 12: 2, 13: 3}[kind]
            verify_event(packet, commands[left:right], paths, end_offsets)
            left = right
            out[{9: "events", 12: "shops", 13: "treasures"}[kind]] += 1
        if last:
            require(pair_summary.same(packet["origin"], last), "broken_route")
        last, _ = paired.map_checkpoint(packet["readings"][-1], packet["selected"], packet["choice"])
    require(left == len(commands) and check_start == len(row["battle_checks"]) and
            policy_start == len(row["battle_policy"]) and out["battles"] == len(row["battle_returns"]) and
            out["battles"] == row["completed_battles"] == row["bidirectional_battles"] and
            out["compared_turns"] == row["compared_turns"] and out["verified_actions"] == sum(
                totals["synchronized_battle_actions"].values()), "unreviewed_route_evidence")
    try:
        trace = encounter_report.verify_logs([paths[s] for s in duo.SIDES], expected, out)
    finally:
        row["two_raw_logs"] = out.get("two_raw_logs", "NOT_RUN")
    battle_return.measured(trace["joint_suspend"] and "both_at_menu" in row["checks"], "unconfirmed_suspend")
    probe.mark("route_prefix_verified")
