"""Resume exactly one verified pair of private map journals. Never start a new adventure."""
import re
import shutil
import tempfile
import time
from pathlib import Path

if __package__:
    from . import battle_return, duo, lab, local_adventure, local_agent, local_journey, local_profiles, local_reconnect, strict_trace
    from .local_menu import LocalBox
else:
    import battle_return
    import duo
    import lab
    import local_adventure
    import local_agent
    import local_journey
    import local_profiles
    import local_reconnect
    import strict_trace
    from local_menu import LocalBox


def manifest(root, account):
    lab.check(root.is_dir() and root.resolve() == root and not root.is_junction(), "unsafe_resume_directory")
    files = {}
    for path in root.rglob("*"):
        lab.check(path.resolve() == path and not path.is_junction() and not path.is_symlink(),
                  "unsafe_resume_entry")
        rel = path.relative_to(root)
        lab.check(rel.parts[0] == account, "wrong_resume_profile")
        if path.is_dir():
            lab.check(rel.parts[1:] in ((), ("mgmp_returns",), ("mgmp_runs",)), "unexpected_resume_directory")
            continue
        name = rel.relative_to(account).as_posix()
        lab.check(re.fullmatch(r"campaign01\.sav|mgmp_runs/(campaign01\.sav\.p51|[a-f0-9]{16}\.[a-f0-9]{16}\.point)"
                               r"|mgmp_returns/[a-f0-9]{16}\.(launch|home)\.savbackup", name),
                  "unexpected_resume_file")
        files[name] = lab.sha(local_profiles.private(path))
    lab.check({"campaign01.sav", "mgmp_runs/campaign01.sav.p51"} <= files.keys(), "missing_resume_files")
    return files


def verify_copy(output, side, generation, battle=None, *, event=False):
    match = re.search(rb"^Resume (host|guest) ([0-9a-f]{16}) ([0-9a-f]{16}) (\d+) (\d+) 0\r?$", output, re.M)
    # Interrupted events reopen the map before the choice. Only the attended
    # event path may use this point, and both journals must name the same node.
    node = re.search(rb"^Event node (\d+) type 9\r?$", output, re.M) if event and not battle else None
    kind = battle["type"] if battle else (9 if node else 0)
    lab.check(match and match[1].decode() == side and int(match[4]) == generation and
              (int(node[1]) < int(match[5]) if node else int(match[5]) == (battle["count"] if battle else 0)) and
              f"Verified slot 1, generation {generation}, target {kind}, party 4, map ".encode() in output,
              "wrong_checkpoint")
    pair = str(int(match[2], 16)), match[3].decode()
    if battle:
        prefix = f"Battle node {battle['node']} type {kind} opening ".encode()
        found = re.search(rb"^" + prefix + rb"([0-9a-f]{16})\r?$", output, re.M)
        lab.check(5 <= kind <= 8 and found and int(found[1], 16), "missing_opening")
        return (*pair, found[1].decode())
    return (*pair, int(node[1]), int(match[5])) if node else pair


def verify_redirect(messages, generation, image):
    selected = f"selected gen={generation} fallback=0 image={image}"
    starts = [msg for tag, msg in messages if
              (tag == "RESUME" and msg.startswith(("selected gen=", "redirect ready"))) or
              (tag == "HOME" and msg == "verified private profile and Play button")]
    lab.check(starts == [selected, "verified private profile and Play button",
                         "redirect ready slot=0, fresh mirror verified"], "resume_binding_mismatch", "FAIL")


def checked_edges(readings, generation):
    maps = [v["map"] for pair in readings for v in pair.values()]
    states = [v for pair in readings for v in pair.values()]
    lab.check(all(v["resume"]["generation"] == generation for v in states), "fallback_checkpoint", "FAIL")
    keys = states[0]["resume"]["keys"]
    lab.check(len(set(keys)) == 4 and all(keys) and all(v["resume"]["keys"] == keys for v in states),
              "restored_party_changed", "FAIL")
    lab.check(len({(m["at"], m["count"], m["fingerprint"]) for m in maps}) == 1 and
              all(readings[0][s]["map"]["sample_ms"] < readings[1][s]["map"]["sample_ms"] for s in duo.SIDES),
              "unstable_return_map", "FAIL")
    return battle_return.stable_edges(readings)


def exit_choice(readings, generation, kind=4, *, refresh=None, console=None):
    edges = checked_edges(readings, generation)
    point = readings[0]["host"]["map"]
    choices = [e["index"] for e in edges or [] if e["stable"] and e["type"] == kind and
               e["host"] == "available" and e["guest"] == "available"]
    # Only the human-operated area crossing may branch. The actual node
    # is bound by both native entry receipts, never chosen by index order.
    if kind == 3 and len(choices) > 1:
        return dict(fingerprint=point["fingerprint"], at=point["at"], candidates=choices, type=kind)
    if len(choices) != 1:
        if refresh:
            if console is None:
                console = local_agent.Console()
                console.start()
            # No movement since resume. The protected journal already holds this map.
            console.frontier(f"{point['fingerprint']}-{point['at']}", edges, refresh, stop="stop")
        reason = "no_unique_home_exit" if kind == 4 else "no_unique_area_exit"
        raise lab.Stop("no_unique_battle_exit" if kind is None or kind in range(5, 9) else reason, "INCONCLUSIVE")
    return dict(fingerprint=point["fingerprint"], at=point["at"], node=choices[0], type=kind)


def route_stop(available):
    # A hard battle can be offered beside the normal noncombat path.
    other = [k for k in available if k not in range(5, 9)]
    return other[0] if other in ([9], [12], [13]) else 3


def area_trace(messages, choice, generation, final):
    entries = [m for tag, m in messages if tag == "RESUME" and m.startswith(("entry verified", "joint suspend"))]
    nodes = choice.get("candidates", [choice.get("node")]) if choice["type"] == 3 else [choice.get("node")]
    prefix = f"entry verified gen={generation+1} type={choice['type']} node="
    lab.check(len(entries) == 2 and any(re.fullmatch(prefix + str(node) + r" rng=[0-9a-f]{16} attempt=0",
                                                    entries[0]) for node in nodes)
              and re.fullmatch(r"joint suspend ticket=\d+ gen=" + str(final), entries[1]),
              "missing_area_receipts", "INCONCLUSIVE")
    return tuple(entries)


def return_unlock(state, generation):
    # The active cutscene can be labelled PauseMenu. Only the actual unlock
    # card for this entry separates the cinematic from the review handshake.
    return (state["stage"] == "adventure" and (state.get("resume") or {}).get("generation") == generation
            and not state["switching"] and any(s["name"] == "UnlockMessage" and s["suspended"] is False
                                               for s in state["scenes"]))


def verify_return(result, edges, node, generation, files):
    lab.check(result["side"] == "host" and result["operation"] == "map select"
              and result["result"] == "success" and result["dispatched"] is True
              and result["reason"] == "node_entry_observed", "missing_return_receipt", "INCONCLUSIVE")
    if result["confirmation_dispatched"] is True:
        return
    # At a dead end the game can enter home without dispatching a prompt.
    # The caller has already selected the unique jointly available home.
    lab.check(result["confirmation_dispatched"] is False and all(
        e["stable"] and e["host"] == e["guest"] == ("available" if e["index"] == node else "closed_node")
        for e in edges), "missing_return_receipt", "INCONCLUSIVE")
    entry = dict(type=4, index=node, generation=generation)
    lab.check(local_journey.matching_logs(files, dict.fromkeys(files, 0), entry),
              "missing_home_entry", "INCONCLUSIVE")


def review(states):
    h, g = (states[s]["resume"] for s in duo.SIDES)
    lab.check(h["review"] and all(h[k] == g[k] for k in ("review", "picked", "choices", "keys")),
              "review_conflict", "FAIL")
    n, rows = h["picked"], h["choices"]
    owners = [r["owner"] for r in rows]
    lab.check(all(o in (-1, 0, 1) for o in owners) and owners.count(0) == n//2 and
              owners.count(1) == (n+1)//2 and not (h["pending"] or g["pending"]), "bad_distribution", "FAIL")
    fields = dict(review=f"{h['review']:016x}", picked=n)
    if n == len(rows):
        lab.check(not h["turn"] and not g["turn"], "unexpected_pick_turn", "FAIL")
        return None, fields
    lab.check(h["turn"] == bool(n % 2) and g["turn"] != h["turn"], "wrong_pick_turn", "FAIL")
    fields["index"] = owners.index(-1)
    return "host" if h["turn"] else "guest", fields


def picked_item(before, after, side):
    # An observed click can choose any free item. A count or an old receipt
    # alone cannot identify the choice or prove which player made it.
    review(after)
    old, new = (states["host"]["resume"] for states in (before, after))
    changes = [i for i, (a, b) in enumerate(zip(old["choices"], new["choices"], strict=True)) if a != b]
    lab.check(len(changes) == 1 and new["picked"] == old["picked"]+1 and old["review"] != new["review"],
              "unexpected_distribution_change", "FAIL")
    index = changes[0]
    choice = old["choices"][index]
    lab.check(choice["owner"] == -1 and new["choices"][index] == dict(choice, owner=int(side == "guest")),
              "wrong_item_owner", "FAIL")
    return index


def eligible_after(result):
    # Fresh home probes require available cats. A return can retire the entire
    # eligible roster, but only accept that when both local return records prove it.
    residents = set(result["residents"])
    returned = result["returnees"]
    selected = {c["id"] for c in returned}
    lab.check(len(residents) == len(result["residents"]) and len(returned) == len(selected) == 2
              and selected <= residents and all(c["survived"] is True and type(c["retired"]) is bool
                                                for c in returned), "unverified_returnees", "INCONCLUSIVE")
    return residents - {c["id"] for c in returned if c["retired"]}


class LocalResume(LocalBox):
    run_prefix = "local-resume-"

    def __init__(self, game, build, source, generation, *, review_ui=False, interactive=False):
        super().__init__(game, build, "resume")
        self.review_ui = review_ui
        self.interactive = interactive
        self.agent = None
        self.recovery = None
        if interactive:
            self.report.update(scenario="local-area-ui", uncovered=["battle", "settlement"])
        else:
            self.report["settlement_control"] = "windows" if review_ui else "cli"
        self.source = source.absolute()
        self.generation = generation
        self.originals = {}
        self.expected = None
        self.report.update(checkpoint=generation, uncovered=["new battle", "settlement", "reopen"])

    def stage_homes(self):
        lab.check(self.source.resolve() == self.source and self.source.is_relative_to(lab.RESULTS)
                  and not self.root.is_relative_to(self.source), "unsafe_resume_source")
        if getattr(self, "agent", None) and not self.interactive:
            self.recovery = local_reconnect.Recovery(self)
        for side in duo.SIDES:
            account = self.accounts[side].name
            base = self.source / side / "mgmp-lab"
            files = self.originals[side] = manifest(base, account)
            pending = shutil.copytree(base, self.root / side / "pending", symlinks=True)
            lab.check(manifest(pending, account) == files, "stage_mismatch")
            checker = self.bin.parent / "tests/Release/test_journal.exe"
            result = lab.run([checker, "--check-copy", pending / account / "campaign01.sav"])
            lab.check(not result.returncode and manifest(pending, account) == files, "bad_journal")
            info = verify_copy(result.stdout, side, self.generation, self.recovery.target if self.recovery else None,
                               event=self.interactive and not self.agent)
            if self.recovery:
                lab.check(info == self.recovery.expected, "unbound_opening", "FAIL")
            lab.check(self.expected in (None, info), "different_checkpoints")
            self.expected = info
            self.fixtures[side] = files["campaign01.sav"]
        self.verify_fixtures()
        self.mark("common_journal_verified")

    def verify_fixtures(self):
        super().verify_fixtures()
        for side, files in self.originals.items():
            lab.check(manifest(self.source / side / "mgmp-lab", self.accounts[side].name) == files,
                      "protected_journal_changed", "FAIL")

    def verify_campaigns(self):
        lab.Lab.verify_campaigns(self)
        self.verify_fixtures()
        self.mark("protected_source_and_expected_slots_verified")

    def check_control(self, role, command):
        lab.check(not (self.review_ui and command.startswith("settlement ")), "ui_owns_review")
        if getattr(self, "interactive", False):
            lab.check(command in ("session host", "session join", "session disconnect"), "ui_owns_map")
        if getattr(self, "recovery", None):
            lab.check(command == "session resume-battle" or (role == "host" and command == "session disconnect"),
                      "wrong_reconnect_command")
            return self.controller(role)
        lab.check(command in ("settlement pick", "settlement approve",
                              "settlement apply", "settlement reopen") or
                  (role == "host" and command in ("session disconnect", "session host", "map select")) or
                  (role == "guest" and command == "session join"), "wrong_resume_command")
        return self.controller(role)

    def logs(self, completed=False):
        entries = []
        for side in duo.SIDES:
            paths = list((self.root / side).glob("mgmp_trace_*.log"))
            lab.check(len(paths) == 1, "missing_trace", "INCONCLUSIVE")
            lines = paths[0].read_text("utf8", errors="replace").splitlines()
            messages = [(m[2], m[3].strip()) for line in lines if (m := strict_trace.ENTRY.match(line))]
            for tag, msg in messages:
                fault = strict_trace.fault(tag, msg)
                lab.check(not fault, fault, "FAIL")
            verify_redirect(messages, self.generation, self.expected[1])
            if (self.review_ui or self.interactive or self.recovery) and completed:
                lab.check(any(tag == "UI" and msg.startswith("panel up --") for tag, msg in messages)
                          and not any(tag == "UI" and msg.startswith("!!") for tag, msg in messages),
                          "ui_unverified", "INCONCLUSIVE")
            if self.recovery:
                entries.append(self.recovery.receipt(messages, side))
                continue
            if self.interactive and completed:
                evidence = area_trace(messages, self.report["area_exit"], self.generation, self.report["next_checkpoint"])
                entries.append(evidence)
                continue
            if "approved" not in self.report:
                lab.check(not completed, "missing_approval", "INCONCLUSIVE")
                continue
            node = self.report["return_choice"]["node"]
            prefix = f"entry verified gen={self.generation+1} type=4 node={node} rng="
            evidence = [msg for tag, msg in messages if tag == "RESUME" and msg.startswith("entry verified")]
            lab.check(len(evidence) == 1 and re.fullmatch(prefix + r"[0-9a-f]{16} attempt=0", evidence[0]),
                      "missing_home_entry", "INCONCLUSIVE")
            entries.extend(evidence)
            events = [msg for tag, msg in messages if tag == "EXPEDITION"]
            picks = self.report["picks"]
            expected = []
            for i, p in enumerate(picks):
                arrow = "->" if p["side"] == side else "<-"
                expected.append(f"{arrow} Pick hash={p['review']} pick={p['index']} step={i} stage=8")
            lab.check([m for m in events if m.startswith(("-> Pick ", "<- Pick "))] == expected,
                      "unverified_picks", "INCONCLUSIVE")
            for event in (("Approve", "Applied", "HomeAgain", "HomeLoaded") if completed else ("Approve",)):
                for arrow in ("->", "<-"):
                    prefix = f"{arrow} {event} hash={self.report['approved']} pick=0 step={len(picks)} "
                    lab.check(sum(msg.startswith(prefix) for msg in events) == 1, "unverified_" + event, "INCONCLUSIVE")
            if completed:
                lab.check(("RESUME", "both settlements verified, slot unlocked") in messages,
                          "missing_unlock", "INCONCLUSIVE")
        if entries:
            lab.check(len(set(entries)) == 1, "return_rng_changed", "FAIL")
            if "candidates" in self.report.get("area_exit", {}):
                self.report["area_exit"]["node"] = int(re.search(r"node=(\d+)", entries[0][0])[1])

    def wait_pair(self, name, ready, *, restored=True):
        attended = (self.review_ui and name in ("pick", "approval", "delivery", "home")) or name in ("cross_area", "opening", "reconnect", "event_ui")
        if attended:
            print("Waiting for game UI:", name, len(self.report.get("picks", [])), flush=True)
        until = time.monotonic() + (120 if attended else 45)
        while time.monotonic() < until:
            states = {s: self.read(s)["state"] for s in duo.SIDES}
            self.report["last_pair"] = {s: {k: v.get(k) for k in ("stage", "role", "scene", "connected",
                                        "switching", "tick_ms", "resume")} for s, v in states.items()}
            for s, v in states.items():
                lab.check((name == "disconnect" or v["stage"] != "aborted") and not v.get("battle", {}).get("halted"), "session_aborted", "FAIL")
                if restored:
                    lab.check(v["connected"] and v["role"] == s and v.get("run") == self.connected_run
                              and v["pair"]["matched"], "resume_session_changed", "FAIL")
            if all(ready(v) for v in states.values()):
                return states
            time.sleep(.2)
        raise lab.Stop(name + "_timeout", "INCONCLUSIVE")

    def finish_session(self, last_tick, peer_port):
        # The host keeps listening after its last guest disconnects. Closing
        # the listener first lets both native sessions finish their teardown.
        self.dispatch("host", "session disconnect")
        self.wait_pair("disconnect", lambda v: v["stage"] == "off" and v["role"] == "solo" and not v["connected"]
                       and v["scene"] == "MainMenu", restored=False)
        self.verify_fixtures()
        for s in duo.SIDES:
            folder = self.root / s
            (folder / "pending").rename(folder / "mgmp-lab")
        if self.recovery:
            return self.recovery.rejoin()
        self.dispatch("host", "session host")
        lab.loopback_listener(self.clients["host"]["pid"], self.port)
        self.dispatch("guest", "session join")
        port = self.peer_port()
        self.connected_run = self.expected[0]
        self.mark("loopback_rejoined")

        def on_map(v):
            return (v["stage"] == "adventure" and v["scene"] == "Map" and v["scene_controllable"]
                    and not v["switching"] and v.get("resume") and v["map"].get("direct_status") == "observed")

        readings = [self.wait_pair("resume", on_map, restored=False)]
        time.sleep(.3)
        readings.append(self.wait_pair("resume", on_map))
        self.logs()

        def refresh():
            now = self.wait_pair("resume", on_map)
            self.logs()
            return checked_edges([readings[-1], now], self.generation)

        if self.interactive:
            edges = checked_edges(readings, self.generation)
            if len(self.expected) == 4:
                return self.follow_exit(readings, on_map, port, refresh, 9)
            available = [e["type"] for e in edges or [] if e["host"] == "available"]
            if self.agent or (edges and len(edges) == 1 and 5 <= edges[0]["type"] <= 8):
                kind = available[0] if len(available) == 1 and 5 <= available[0] <= 8 else None
                choice = exit_choice(readings, self.generation, kind, refresh=refresh, console=self.agent)
                return self.enter_combat(readings, choice, port)
            return self.follow_exit(readings, on_map, port, refresh, route_stop(available))
        selection = self.report["return_choice"] = exit_choice(readings, self.generation, refresh=refresh)
        self.mark("exact_map_restored")
        self.dispatch("host", "map select", selection=selection)
        self.distribute(checked_edges(readings, self.generation))
        lab.check(self.peer_port() == port, "resume_connection_changed", "FAIL")
        self.report["homes"] = {}
        homes = self.wait_pair("home", lambda v: v["stage"] == "home" and v["scene"] == "House", restored=False)
        self.connected_run = homes["host"]["run"]
        lab.check(self.connected_run and self.connected_run != self.expected[0], "old_home_run", "FAIL")
        until = time.monotonic()+30
        ticks = {}
        while True:
            current = {s: self.observe_home(s, expected=self.eligible[s]) for s in duo.SIDES}
            if all(current.values()) and ticks and all(current[s] > ticks[s] for s in duo.SIDES):
                break
            ticks = current if all(current.values()) else {}
            lab.check(time.monotonic() < until, "home_not_verified", "INCONCLUSIVE")
            time.sleep(.2)
        self.mark("both_updated_homes")
        self.report["uncovered"] = ["new battle"]

    def enter_combat(self, readings, choice, port):
        """Hand off verified input, or observe an intentional interruption without action credit."""
        choice["count"] = readings[0]["host"]["map"]["count"]
        self.report.update(scenario="local-battle-interruption", battle_entry=choice)
        self.mark("exact_map_restored")
        print("Host window: enter combat", choice, flush=True)
        states = self.wait_pair("opening", lambda v: v["scene"] == "Battle"
                                and v.get("battle", {}).get("waiting_input"))
        gen = self.generation + 1
        lab.check(all(v["resume"]["generation"] == gen and
                      v["resume"]["keys"] == readings[0]["host"]["resume"]["keys"] for v in states.values())
                  and self.peer_port() == port, "interrupted_run_changed", "FAIL")
        self.logs()
        self.report["battle_opening"] = opening = self.journal_pair(gen, battle=choice)
        self.mark("opening_preserved")
        if self.agent:
            self.recovery = local_reconnect.Recovery(self)
            return self.recovery.run(port)
        print("Ready for guest window close", gen, flush=True)
        until = time.monotonic()+120
        while time.monotonic() < until:
            state = self.read("host")["state"]
            if not state["connected"] and local_adventure.at_menu(state):
                lab.check(lab.processes_match(lab.processes(), {"host": self.clients["host"]}),
                          "guest_close_unverified")
                self.mark("host_back_at_menu")
                break
            time.sleep(.2)
        else:
            raise lab.Stop("interruption_unconfirmed", "INCONCLUSIVE")
        lab.check(self.journal_pair(gen, battle=choice) == opening, "opening_changed", "FAIL")
        self.report["next_checkpoint"] = gen
        raise lab.Stop("intentional_guest_close", "INCONCLUSIVE")

    def observe_event(self, entry, files, offsets):
        # The window owns all clicks. Keep the same paired offers, owner and
        # receipt checks used for command-driven events.
        decision = None
        button = {12: "shop_exit", 13: "treasure"}.get(entry["type"])
        for ending in ((False,) if button else (False, True)):
            def ready(state):
                if button:
                    return (state["scene"] == "Shop" and state["scene_controllable"] and not state["switching"]
                            and (state.get(button) or {}).get("ready") is True)
                offer = state.get("event") or {}
                return (state["scene"] == "Event" and state["scene_controllable"] and not state["switching"]
                        and offer.get("observed") and (not ending or offer.get("ending") is True)
                        and ((not offer.get("ending") and offer.get("owner") != state["role"]) or offer.get("available")))

            first = self.wait_pair("event_ui", ready)
            time.sleep(.2)
            second = self.wait_pair("event_ui", ready)
            lab.check(all(state["resume"]["generation"] == self.generation+1 for views in (first, second)
                          for state in views.values()), "wrong_event_generation", "FAIL")
            result = local_journey.event_point(second, entry, decision)
            lab.check(result and result == local_journey.event_point(first, entry, decision)
                      and all(second[s]["tick_ms"] > first[s]["tick_ms"] for s in duo.SIDES)
                      and local_journey.matching_logs(files, offsets, entry, decision),
                      "unconfirmed_event_ui", "INCONCLUSIVE")
            if not button and not ending and isinstance(result, dict):
                self.report["direct_result"] = result
                print("Both windows: close the sole event result", flush=True)
                return None
            if button == "shop_exit":
                self.report["shop_ready"] = result
                print("Host window: leave the shop without buying", flush=True)
            elif button:
                self.report["chest_ready"] = result
                print("Both windows: open the treasure", flush=True)
            elif not ending:
                decision = self.report["event_choice"] = result
                print("Window event choice", decision[0], decision[1]["index"], "of", decision[1]["count"], flush=True)
            else:
                print("Both windows: close the event result", flush=True)
        return decision

    def follow_exit(self, readings, on_map, port, refresh, kind):
        choice = self.report["area_exit"] = exit_choice(readings, self.generation, kind, refresh=refresh)
        self.mark("exact_map_restored")
        keys = readings[0]["host"]["resume"]["keys"]
        count = readings[0]["host"]["map"]["count"]
        if len(self.expected) == 4:
            lab.check((choice["node"], count) == self.expected[2:], "restored_event_changed", "FAIL")
        gen = self.generation + 2

        def arrived(state):
            return on_map(state) and state["resume"]["generation"] >= gen

        stop = {9: "event", 12: "shop", 13: "treasure"}.get(kind)
        if stop:
            self.report["scenario"] = f"local-{stop}-ui"
            files = local_journey.logs(self)
            offsets = {s: path.stat().st_size for s, path in files.items()}
            entry = dict(index=choice["node"], type=kind, count=count, fingerprint=choice["fingerprint"])
            print("Host window: select", stop, choice["node"], flush=True)
            decision = self.observe_event(entry, files, offsets)
        else:
            print("Host window: select area exit", choice.get("node", choice.get("candidates")), flush=True)
        first = self.wait_pair("cross_area", arrived)
        time.sleep(.3)
        second = self.wait_pair("cross_area", arrived)
        edges = checked_edges([first, second], gen)
        point = first["host"]["map"]
        if stop:
            lab.check((point["at"], point["fingerprint"], point["count"]) ==
                      (choice["node"], choice["fingerprint"], count), "wrong_event_return", "FAIL")
            lab.check(local_journey.matching_logs(files, offsets, entry, decision, target="0"),
                      "missing_event_receipt", "INCONCLUSIVE")
            self.mark(f"joint_{stop}_return")
        else:
            lab.check(point["fingerprint"] != choice["fingerprint"], "area_unchanged", "FAIL")
        lab.check(first["host"]["resume"]["keys"] == keys and edges and self.peer_port() == port,
                  "area_session_changed", "FAIL")
        self.report.update(area_map=first["host"]["map"]["fingerprint"], route_frontier=edges)
        self.mark("both_on_next_map")
        print("Both windows: vote to suspend", self.report["area_map"], edges, flush=True)
        self.wait_exit()

    def wait_exit(self):
        until = time.monotonic()+120
        pending = {}
        while time.monotonic() < until:
            states = {s: self.read(s)["state"] for s in duo.SIDES}
            lab.check(all(not v.get("battle", {}).get("halted") for v in states.values()), "session_aborted", "FAIL")
            if all(local_adventure.at_menu(v) and not v["connected"] for v in states.values()):
                self.mark("both_at_menu")
                return
            # One side can miss the foreground Escape. Let the operator check
            # the actual manual-exit prompt, never send a second key blindly.
            for side, v in states.items():
                if v["scene"] != "Map" or all(s["scene"] == "Map" for s in states.values()):
                    pending.pop(side, None)
                elif time.monotonic() >= pending.setdefault(side, time.monotonic()+8):
                    print("Check", side, "window. Press Esc only if the game asks for manual exit.", flush=True)
                    pending[side] = until
            time.sleep(.2)
        raise lab.Stop("ui_suspend_timeout", "INCONCLUSIVE")

    def distribute(self, edges):
        def ready(v):
            return v["stage"] == "review" and not v["resume"]["pending"]

        if self.review_ui:
            print("Waiting for game UI: review 0", flush=True)
        states = self.wait_pair("review", lambda v: ready(v) or return_unlock(v, self.generation+1))
        verify_return(self.report["operations"][-1], edges, self.report["return_choice"]["node"],
                      self.generation+1, local_journey.logs(self))
        self.mark("return_entered")
        if not all(ready(v) for v in states.values()):
            self.mark("return_unlock_observed")
            print("Waiting for game UI: check the host unlock card before settlement", flush=True)
            states = self.wait_pair("after_unlock", ready)
        picks = self.report["picks"] = []
        while True:
            s, fields = review(states)
            if s is None:
                break
            before = states
            if not self.review_ui:
                self.dispatch(s, "settlement pick", selection=fields)
            states = self.wait_pair("pick", lambda v: ready(v) and v["resume"]["picked"] == len(picks)+1)
            index = picked_item(before, states, s)
            lab.check(self.review_ui or index == fields["index"], "wrong_item_owner", "FAIL")
            picks.append(dict(side=s, index=index, review=fields["review"],
                              item=states[s]["resume"]["choices"][index]["item"]))
        self.mark("shared_distribution_verified")
        if not self.review_ui:
            for s in duo.SIDES:
                self.dispatch(s, "settlement approve", selection=fields)
        states = self.wait_pair("approval", lambda v: ready(v) and v["resume"]["ready"]
                                and v["resume"]["approved"] and v["resume"]["peer_approved"])
        lab.check(review(states) == (None, fields), "approval_changed", "FAIL")
        self.eligible = {s: eligible_after(v["resume"]) for s, v in states.items()}
        self.report["approved"] = fields["review"]
        self.report["rewards"] = {s: {k: v["resume"][k] for k in
                                  ("gold", "food", "stored", "worn", "overflow", "returnees")}
                                  for s, v in states.items()}
        self.logs()
        if not self.review_ui:
            for s in duo.SIDES:
                self.dispatch(s, "settlement apply", selection=fields)
                lab.check(self.report["operations"][-1]["reason"] == "private_save_verified", "missing_write_receipt")
                self.verify_write(s)
                self.verify_fixtures()
        states = self.wait_pair("delivery", lambda v: v["stage"] == "applied" and v["resume"]["peer_applied"]
                                and not v["resume"]["pending"])
        if self.review_ui:
            for s in duo.SIDES:
                self.verify_write(s)
            self.verify_fixtures()
        lab.check(review(states) == (None, fields) and len(set(self.fixtures.values())) == 2,
                  "settlement_mismatch", "FAIL")
        self.mark("independent_writes_verified")
        if not self.review_ui:
            for s in duo.SIDES:
                self.dispatch(s, "settlement reopen", selection=fields)

    def verify_write(self, side):
        base = self.root / side / "mgmp-lab" / self.accounts[side].name
        run = f"{int(self.expected[0]):016x}"
        backup = base / "mgmp_backups" / f"campaign01.sav.{run}.bak"
        approved = base / "mgmp_returns" / f"{run}.approved.savbackup"
        digest = lab.sha(local_profiles.private(base / "campaign01.sav"))
        lab.check(digest != self.fixtures[side] and lab.sha(local_profiles.private(backup)) == self.fixtures[side]
                  and lab.sha(local_profiles.private(approved)) == digest, "settlement_archive_mismatch", "FAIL")
        self.fixtures[side] = digest

    def journal_pair(self, gen, battle=None):
        points = []
        for side in duo.SIDES:
            base = self.root / side / "mgmp-lab"
            account = self.accounts[side].name
            before = manifest(base, account)
            with tempfile.TemporaryDirectory(dir=self.root) as tmp:
                copy = shutil.copytree(base, Path(tmp) / "mgmp-lab", symlinks=True)
                lab.check(manifest(copy, account) == before, "checkpoint_copy_changed")
                p = lab.run([self.bin.parent / "tests/Release/test_journal.exe", "--check-copy",
                             copy / account / "campaign01.sav"])
            lab.check(not p.returncode and manifest(base, account) == before, "invalid_area_checkpoint")
            points.append(verify_copy(p.stdout, side, gen, battle))
        lab.check(points[0] == points[1] and points[0][0] == self.expected[0] and
                  (battle is not None or points[0][1] != self.expected[1]), "wrong_area_checkpoint", "FAIL")
        return points[0]

    def cleanup(self):
        super().cleanup()
        if getattr(self, "recovery", None) and "both_at_menu" in self.report["checks"]:
            self.recovery.closed()
        elif self.interactive and "both_at_menu" in self.report["checks"]:
            gen = self.report["next_checkpoint"] = self.generation + 3
            self.journal_pair(gen)
            self.logs(completed=True)
            self.mark("area_suspend_verified")
        if "both_updated_homes" in self.report["checks"]:
            self.logs(completed=True)
            self.mark("both_journals_closed")
