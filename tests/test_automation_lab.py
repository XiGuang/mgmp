"""Offline lab guards. No loader, desktop or user profile required."""
import json
import sqlite3
from pathlib import Path
import sys
import tempfile
import time
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from automation import lab, local_menu, local_profiles, local_resume, steam_launch


class ResumeTests(unittest.TestCase):
    def test_frontier_waits_for_bound_decision(self):
        from automation import local_agent
        import queue
        console = local_agent.Console()
        console.auto = 12
        stale = json.dumps(dict(at="previous", action="suspend"))
        inspect = json.dumps(dict(at="current", action="inspect"))
        stop = json.dumps(dict(at="current", action="suspend"))
        with patch.object(console.lines, "get", side_effect=[stale, queue.Empty, inspect, stop]), \
                patch.object(local_agent.paired, "emit") as emit:
            refreshed = []
            result = console.frontier("current", [], lambda: refreshed.append(True))
            self.assertEqual(result, "agent")
            self.assertEqual(len(refreshed), 3)
            self.assertEqual([e.args[0]["event"] for e in emit.call_args_list],
                             ["route_frontier", "rejected", "route_frontier"])
        with patch.object(local_agent.paired, "emit"), patch.object(console.lines, "get", return_value=stop):
            def changed():
                raise lab.Stop("map_changed", "FAIL")
            with self.assertRaisesRegex(lab.Stop, "map_changed"):
                console.frontier("current", [], changed)

    def test_reconnect_requires_verified_opening_and_next_map(self):
        from automation import local_reconnect, paired
        t = dict(type=5, node=1)
        lines = [("RESUME", "entry verified gen=30 type=5 node=1 rng=1234567890abcdef attempt=0"),
                 ("RESUME", "opening verified gen=30 hash=0123456789abcdef")]
        prefix = [("RESUME", "both maps ready gen=30 attempt=0 auto_entry=1"),
                  ("NODEHASH", "node 0123456789abcdea at node entry AGREES with peer 1 (rng+history+cats+inventory)")]
        local_reconnect.verify_opening(prefix + lines, t, 30, "0123456789abcdef", "host")
        fresh = [("RESUME", "both maps ready gen=29 attempt=0 auto_entry=0"),
                 ("RESUME", "checkpoint confirmed gen=30 id=1111222233334444 target=1"),
                 prefix[1], lines[0], ("RESUME", "opening observed gen=30 hash=0123456789abcdef")]
        local_reconnect.verify_opening(fresh, t, 30, "0123456789abcdef", "host", from_map=True)
        for wrong in (prefix + lines, fresh[1:], fresh[:1]+fresh[2:], fresh[:-1]+lines[-1:]):
            with self.assertRaises(lab.Stop):
                local_reconnect.verify_opening(wrong, t, 30, "0123456789abcdef", "host", from_map=True)
        for bad in (prefix[:1], prefix[1:], prefix + prefix):
            with self.assertRaises(lab.Stop):
                local_reconnect.verify_opening(bad + lines, t, 30, "0123456789abcdef", "host")
        for bad in (lines[:1], lines + lines, [lines[0], ("RESUME", lines[1][1].replace("verified", "observed"))]):
            with self.assertRaises(lab.Stop):
                local_reconnect.verify_opening(prefix + bad, t, 30, "0123456789abcdef", "host")
        team = {s: [dict(tag=str(i+j)*32, owner=s, source="verified_launch") for j in range(2)]
                for s, i in (("host", 1), ("guest", 3))}
        rows = {s: dict(state=dict(role=s, connected=True, pair=dict(matched=True), stage="adventure", scene="Map",
                                   controllable=True, switching=False, starts=0),
                        map=dict(observed=True, checkpoint=31, journey="a"*32, count=21, at=1, frame=2,
                                 fingerprint="b"*16, receipt="c"*32, party=dict(four=True, members=sum(team.values(), []))))
                for s in team}
        choice = dict(checkpoint=30, journey="a"*32)
        self.assertEqual(paired.map_checkpoint(rows, team, choice)[0][1], 1)
        for bad in (dict(choice, checkpoint=29), dict(choice, journey="d"*32), dict(act="alley")):
            with self.assertRaises(lab.Stop):
                paired.map_checkpoint(rows, team, bad)
        rows["guest"]["map"]["checkpoint"] = 30
        self.assertIsNone(paired.map_checkpoint(rows, team, choice))
        rows["guest"]["map"]["checkpoint"] = 31
        rows["guest"]["state"]["starts"] = 1
        with self.assertRaises(lab.Stop):
            paired.map_checkpoint(rows, team, choice)

    def test_missing_or_foreign_restart_trace_stops_before_play(self):
        from automation.local_reconnect import check_record
        point = dict(turn=0, battle_id="b"*16)
        target = dict(node=1, type=5)
        rows = {s: dict(trace=dict(source="open", combat=dict(
            **target, entered=True, generation=30, battle_id=point["battle_id"], host=s=="host",
            control_checked=True, barrier_open=True, issue=None, turns=1, agreed=1))) for s in ("host", "guest")}
        check_record(rows, target, 30, point)
        good = rows["guest"]["trace"]["combat"]
        for bad in (None, dict(good, agreed=0), dict(good, issue="missing_opening"),
                    dict(good, host=True), dict(good, generation=31), dict(good, battle_id="a"*16)):
            rows["guest"]["trace"]["combat"] = bad
            with self.assertRaises(lab.Stop):
                check_record(rows, target, 30, point)

    def test_window_event_follows_owner_and_rejects_wrong_receipt(self):
        from unittest.mock import Mock
        probe = object.__new__(local_resume.LocalResume)
        probe.report, probe.generation = {}, 32
        entry = dict(index=5, type=9, fingerprint="a"*16, count=21)
        with tempfile.TemporaryDirectory() as tmp:
            files = {s: Path(tmp)/s for s in ("host", "guest")}
            offsets = dict.fromkeys(files, 0)

            def sample(name, ready):
                frame = probe.wait_pair.call_count
                ending = frame > 2
                states = {}
                for side, file in files.items():
                    host = side == "host"
                    if frame == 1:
                        lines = ["RESUME checkpoint confirmed gen=33 id=1111222233334444 target=1",
                                 f"RESUME entry verified gen=33 type={entry['type']} node=5 rng=1234567890abcdef attempt=0"]
                        for point in (("node entry",) if entry["type"] in (12, 13) else ("node entry", "the event screen")):
                            lines.append(f"NODEHASH node aaaaaaaaaaaaaaaa at {point} AGREES with peer {int(host)} "
                                         "(rng+history+cats+inventory)")
                        file.write_text("".join(f"000001 0000 {l}\n" for l in lines))
                    if frame == 3:
                        action = "-> event option" if host else "applied the host's event choice: option"
                        with file.open("a") as out:
                            out.write(f"000005 0000 CHOICE {action} {index}/2 ('A')\n")
                    pair = dict(matched=True, ready=True, frozen=False, hosting=host, local_events=True)
                    offer = dict(observed=True, ending=ending, owner="host", offer="a"*16, sequence=1,
                                 count=2, node=5, available=[1] if ending or host else [])
                    state = dict(scene="Event", scene_controllable=True, role=side, switching=False,
                                 connected=True, pair=pair, stage="adventure", tick_ms=frame,
                                 resume=dict(generation=33), event=offer,
                                 map=dict(last_entry_request=dict(entry, entry_sequence=1)))
                    if direct:
                        offer.update(ending=True, count=direct, available=[0])
                    if entry["type"] in (12, 13):
                        state["scene"] = "Shop"
                        state["shop_exit" if entry["type"] == 12 else "treasure"] = dict(ready=True)
                    self.assertTrue(ready(state))
                    states[side] = state
                return states

            with patch("builtins.print"), patch.object(time, "sleep"):
                direct = 0
                for index in (1, 0):
                    probe.wait_pair = Mock(side_effect=sample)
                    if index:
                        side, fields = probe.observe_event(entry, files, offsets)
                        self.assertEqual((side, fields["index"]), ("host", 1))
                    else:
                        with self.assertRaisesRegex(lab.Stop, "event_receipt_mismatch"):
                            probe.observe_event(entry, files, offsets)
                for direct in (1, 2):
                    probe.report.clear()
                    probe.wait_pair = Mock(side_effect=sample)
                    if direct == 1:
                        self.assertIsNone(probe.observe_event(entry, files, offsets))
                        self.assertIn("direct_result", probe.report)
                        after = sample("", lambda _: True)
                        journey = local_resume.local_journey
                        closes = journey.event_point(after, entry)
                        self.assertEqual(closes, probe.report["direct_result"])
                        self.assertEqual(closes["guest"]["node"], entry["index"])
                        after["guest"]["event"]["ending"] = False
                        self.assertIsNone(journey.event_point(after, entry))
                        with files["host"].open("a") as out:
                            out.write("000005 0000 CHOICE -> event option 0/1 ('A')\n")
                        with self.assertRaisesRegex(lab.Stop, "unexpected_event_choice"):
                            journey.matching_logs(files, offsets, entry)
                        self.assertNotIn("event_choice", probe.report)
                    else:
                        with self.assertRaisesRegex(lab.Stop, "wrong_event_result"):
                            probe.observe_event(entry, files, offsets)
                direct = 0
                entry["type"] = 13
                probe.wait_pair = Mock(side_effect=sample)
                self.assertIsNone(probe.observe_event(entry, files, offsets))
                self.assertEqual(set(probe.report["chest_ready"]), set(files))
                entry["type"] = 12
                probe.wait_pair = Mock(side_effect=sample)
                self.assertIsNone(probe.observe_event(entry, files, offsets))
                self.assertEqual(set(probe.report["shop_ready"]), set(files))
                returned = "000006 0000 RESUME checkpoint confirmed gen=34 id=1111222233334445 target=0\n"
                for file in files.values():
                    with file.open("a") as out:
                        out.write(returned)
                with self.assertRaisesRegex(lab.Stop, "missing_shop_exit_receipt"):
                    local_resume.local_journey.matching_logs(files, offsets, entry, target="0")
                host = files["host"]
                host.write_text(host.read_text().replace(returned, "000005 0000 CHOICE -> shop exit\n" + returned))
                self.assertTrue(local_resume.local_journey.matching_logs(files, offsets, entry, target="0"))

    def test_exit_warns_about_stranded_guest_without_claiming_menu(self):
        from unittest.mock import Mock
        probe = object.__new__(local_resume.LocalResume)
        probe.report = {"checks": []}
        menu = dict(scene="MainMenu", switching=False, connected=False,
                    scenes=[dict(name="MainMenu", suspended=False)])
        stuck = dict(scene="Map", switching=False, connected=False, scenes=[])
        probe.read = Mock(side_effect=lambda s: {"state": menu if s=="host" else stuck})
        with patch.object(time, "monotonic", side_effect=iter(range(0, 200, 3))), \
                patch.object(time, "sleep"), patch("builtins.print") as notify:
            with self.assertRaisesRegex(lab.Stop, "ui_suspend_timeout"):
                probe.wait_exit()
            notify.assert_called_once()
            self.assertEqual(notify.call_args.args[1], "guest")
            self.assertNotIn("both_at_menu", probe.report["checks"])

    def test_area_receipts(self):
        lines = [("RESUME", "entry verified gen=27 type=3 node=20 rng=1234567890abcdef attempt=0"),
                 ("RESUME", "joint suspend ticket=1 gen=29")]
        choice = dict(node=20, type=3)
        self.assertEqual(local_resume.area_trace(lines, choice, 26, 29), tuple(v for _, v in lines))
        fork = dict(candidates=[21, 20], type=3)
        self.assertEqual(local_resume.area_trace(lines, fork, 26, 29), tuple(v for _, v in lines))
        for bad in (dict(fork, candidates=[21, 22]), dict(fork, type=9)):
            with self.assertRaises(lab.Stop):
                local_resume.area_trace(lines, bad, 26, 29)
        event = dict(node=20, type=9)
        with self.assertRaises(lab.Stop):
            local_resume.area_trace(lines, event, 26, 29)
        local_resume.area_trace([("RESUME", lines[0][1].replace("type=3", "type=9")), lines[1]], event, 26, 29)
        for wrong in (lines[:1], lines[::-1], lines + lines, [("RESUME", lines[0][1].replace("20", "15")), lines[1]]):
            with self.assertRaises(lab.Stop):
                local_resume.area_trace(wrong, choice, 26, 29)

    def test_play_cannot_bind_to_handshake_trip(self):
        selected = ("RESUME", "selected gen=26 fallback=0 image=abc")
        play = ("HOME", "verified private profile and Play button")
        redirect = ("RESUME", "redirect ready slot=0, fresh mirror verified")
        local_resume.verify_redirect([selected, play, redirect], 26, "abc")
        for bad in ([play, selected], [play, selected, redirect], [selected, play, play, redirect],
                    [selected, redirect], [selected, play]):
            with self.assertRaisesRegex(lab.Stop, "resume_binding_mismatch"):
                local_resume.verify_redirect(bad, 26, "abc")

    def test_checkpoint_identity(self):
        row = (b"Resume host 0000000000000001 0000000000000002 26 0 0\n"
               b"Verified slot 1, generation 26, target 0, party 4, map 61440 bytes")
        self.assertEqual(local_resume.verify_copy(row, "host", 26), ("1", "0000000000000002"))
        for bad in (row.replace(b"host", b"guest"), row.replace(b"26", b"25"),
                    row.replace(b"0 0", b"1 0"), row.replace(b"0 0", b"0 1"), row[:60]):
            with self.assertRaises(lab.Stop):
                local_resume.verify_copy(bad, "host", 26)

    def test_interrupted_event_requires_exact_interactive_target(self):
        row = (b"Resume guest 0000000000000001 0000000000000002 4 22 0\n"
               b"Event node 1 type 9\nVerified slot 1, generation 4, target 9, party 4, map 73728 bytes")
        self.assertEqual(local_resume.verify_copy(row, "guest", 4, event=True),
                         ("1", "0000000000000002", 1, 22))
        with self.assertRaises(lab.Stop):
            local_resume.verify_copy(row, "guest", 4)
        for bad in (row.replace(b"node 1", b"node 22"), row.replace(b"type 9", b"type 5"),
                    row.replace(b"target 9", b"target 0"), row.replace(b"guest", b"host")):
            with self.assertRaises(lab.Stop):
                local_resume.verify_copy(bad, "guest", 4, event=True)

    def test_interrupted_opening_is_not_a_map(self):
        row = (b"Resume host 0000000000000001 0000000000000002 30 15 0\n"
               b"Battle node 1 type 5 opening 00000000000000ab\n"
               b"Verified slot 1, generation 30, target 5, party 4, map 61440 bytes")
        choice = dict(type=5, count=15, node=1)
        self.assertEqual(local_resume.verify_copy(row, "host", 30, choice)[2], "00000000000000ab")
        for bad in (None, dict(choice, node=2), dict(choice, count=22), dict(choice, type=6)):
            with self.assertRaises(lab.Stop):
                local_resume.verify_copy(row, "host", 30, bad)
        with self.assertRaises(lab.Stop):
            local_resume.verify_copy(row.replace(b"ab", b"00"), "host", 30, choice)

    def test_exact_resume_and_stable_exit(self):
        def pair(sample):
            return {s: dict(resume=dict(generation=26, keys=[1, 2, 3, 4]),
                            map=dict(at=18, count=22, sample_ms=sample, fingerprint='a'*16, direct_count=2,
                                     direct_status='observed', direct_combat=[],
                                     direct_other=[dict(index=i, type=k, ready=True, reason="available")
                                                   for i, k in ((15, 4), (20, 3))])) for s in ("host", "guest")}
        self.assertEqual(local_resume.route_stop([6, 9]), 9)
        self.assertEqual(local_resume.route_stop([9, 6]), 9)
        for ambiguous in ([9, 9], [12, 13], [3, 4]):
            self.assertEqual(local_resume.route_stop(ambiguous), 3)
        self.assertEqual(local_resume.exit_choice([pair(1), pair(2)], 26)["node"], 15)
        self.assertEqual(local_resume.exit_choice([pair(1), pair(2)], 26, 3)["node"], 20)
        fork = [pair(1), pair(2)]
        for sample in fork:
            for state in sample.values():
                state['map']['direct_other'][0].update(index=21, type=3)
        self.assertCountEqual(local_resume.exit_choice(fork, 26, 3)['candidates'], [20, 21])
        with self.assertRaises(lab.Stop):
            local_resume.exit_choice(fork, 26)
        for change in ("generation", "keys", "exit", "stale"):
            current = pair(2)["guest"]
            if change == "generation":
                current["resume"]["generation"] = 25
            elif change == "keys":
                current["resume"]["keys"].reverse()
            elif change == "exit":
                current["map"]["direct_other"][0].update(ready=False, reason="closed_node")
            else:
                current["map"]["sample_ms"] = 1
            with self.assertRaises(lab.Stop):
                local_resume.exit_choice([pair(1), dict(pair(2), guest=current)], 26)

    def test_return_unlock_requires_current_active_card(self):
        frame = dict(stage="adventure", resume=dict(generation=65), switching=False,
                     scenes=[dict(name="UnlockMessage", suspended=False)])
        self.assertTrue(local_resume.return_unlock(frame, 65))
        for change in (dict(stage="review"), dict(resume=dict(generation=64)), dict(switching=True),
                       dict(scenes=[dict(name="Cutscene", suspended=False)]),
                       dict(scenes=[dict(name="UnlockMessage", suspended=True)])):
            self.assertFalse(local_resume.return_unlock(dict(frame, **change), 65))

    def test_missing_prompt_field_is_not_a_direct_return(self):
        choice = dict(type=4, fingerprint="a"*16, at=2, node=19)
        reply = dict(mode="control", id=1, command="map select", result="success", ok=True, dispatched=True)
        with patch.object(lab.subprocess, "CREATE_NO_WINDOW", 0, create=True), patch.object(lab.subprocess, "run") as run:
            run.return_value.stdout, run.return_value.returncode = json.dumps(reply), 0
            with self.assertRaisesRegex(lab.Stop, "invalid_control_response"):
                lab.control(Path(), 1, "key", 1, "map select", selection=choice)

    def test_home_without_prompt_needs_sole_exit_and_both_entry_receipts(self):
        open_home = dict(type=4, index=19, stable=True, host="available", guest="available")
        closed = dict(type=3, index=0, stable=True, host="closed_node", guest="closed_node")
        opened = dict(closed, host="available", guest="available")
        record = dict(side="host", operation="map select", result="success", reason="node_entry_observed",
                      dispatched=True, confirmation_dispatched=False)
        with tempfile.TemporaryDirectory() as tmp:
            files = {s: Path(tmp)/s for s in ("host", "guest")}

            def check(edge=closed, **changes):
                local_resume.verify_return(dict(record, **changes), [open_home, edge], 19, 65, files)

            check(opened, confirmation_dispatched=True)
            with self.assertRaises(lab.Stop):
                check(opened)
            for side, path in files.items():
                path.write_text("000001 0000 RESUME checkpoint confirmed gen=65 id=1111222233334444 target=1\n"
                                "000002 0000 RESUME entry verified gen=65 type=4 node=19 rng=1234567890abcdef attempt=0\n"
                                f"000003 0000 NODEHASH node aaaaaaaaaaaaaaaa at node entry AGREES with peer "
                                f"{int(side == 'host')} (rng+history+cats+inventory)\n")
            check()
            for edge in (opened, dict(closed, stable=False), dict(closed, guest="available")):
                with self.assertRaises(lab.Stop):
                    check(edge)
            for change in (dict(dispatched=False), dict(reason="pending"), dict(confirmation_dispatched=None)):
                with self.assertRaises(lab.Stop):
                    check(**change)
            guest = files["guest"]
            ok = guest.read_text()
            for bad in (ok.split("NODEHASH")[0], ok.replace("65", "66"), ok.replace("19", "18"),
                        ok.replace("1111", "ffff"), ok.replace("aaaa", "bbbb"), ok+ok):
                guest.write_text(bad)
                with self.assertRaises(lab.Stop):
                    check()
            files["host"].write_text(ok.replace("peer 0", "peer 1").replace("65", "66"))
            guest.write_text(ok.replace("65", "66"))
            with self.assertRaises(lab.Stop):
                check()

    def test_only_verified_retirements_leave_roster(self):
        rows = [dict(id=i, survived=True, retired=True) for i in (3, 4)]
        result = dict(residents=[3, 4], returnees=rows)
        self.assertEqual(local_resume.eligible_after(result), set())
        rows[0]["retired"] = False
        self.assertEqual(local_resume.eligible_after(result), {3})
        for altered in (rows[:1], rows*2, [rows[0], rows[0]], [rows[0], dict(rows[1], id=8)],
                        [rows[0], dict(rows[1], survived=False)]):
            with self.assertRaises(lab.Stop):
                local_resume.eligible_after(dict(result, returnees=altered))

    def test_observed_ui_pick_and_control_exclusion(self):
        def pair(owners, digest):
            return {s: dict(resume=dict(review=digest, picked=owners.count(1), turn=(s == "guest") == (1 not in owners),
                                       choices=[dict(item=str(i), owner=o) for i, o in enumerate(owners)],
                                       pending=False, keys=[1, 2, 3, 4])) for s in ("host", "guest")}
        before = pair([-1, -1], 1)
        after = pair([-1, 1], 2)
        self.assertEqual(local_resume.picked_item(before, after, "guest"), 1)
        with self.assertRaises(lab.Stop):
            local_resume.picked_item(before, after, "host")
        with self.assertRaises(lab.Stop):
            local_resume.picked_item(before, pair([1, -1], 1), "guest")
        after["host"]["resume"]["choices"][1]["owner"] = -1
        with self.assertRaises(lab.Stop):
            local_resume.picked_item(before, after, "guest")
        probe = object.__new__(local_resume.LocalResume)
        probe.review_ui = True
        for op in ("pick", "approve", "apply", "reopen"):
            with self.assertRaisesRegex(lab.Stop, "ui_owns_review"):
                probe.check_control("host", "settlement " + op)

    def test_synchronized_distribution(self):
        states = {s: dict(resume=dict(review=1, picked=0, choices=[dict(item="x", owner=-1) for _ in range(2)],
                                     turn=s=="guest", pending=False, keys=[1, 2, 3, 4])) for s in ("host", "guest")}
        self.assertEqual(local_resume.review(states)[0], "guest")
        for s in ("host", "guest"):
            r = states[s]["resume"]
            r.update(turn=s=="host", picked=1, review=2)
            r["choices"][0]["owner"] = 1
            if s == "host":
                with self.assertRaises(lab.Stop):
                    local_resume.review(states)
        who, fields = local_resume.review(states)
        self.assertEqual((who, fields["index"]), ("host", 1))
        states["guest"]["resume"]["pending"] = True
        with self.assertRaises(lab.Stop):
            local_resume.review(states)
        for v in states.values():
            v["resume"].update(turn=False, picked=2, review=3, pending=False)
            v["resume"]["choices"][1]["owner"] = 0
        self.assertIsNone(local_resume.review(states)[0])
        for v in states.values():
            v["resume"]["choices"][1]["owner"] = 1
        with self.assertRaises(lab.Stop):
            local_resume.review(states)


class LocalMenuTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        # Match lab.ROOT even when the runner's TEMP uses an 8.3 alias.
        self.root = Path(tmp.name).resolve()
        source = self.root / "source"
        self.game = source / "Mewgenics.exe"
        for name in local_profiles.PAYLOAD:
            (source / name).parent.mkdir(exist_ok=True, parents=True)
            (source / name).write_bytes(b"fixture")
        (source / local_profiles.INI).write_bytes(b"[Settings]\r\n#AccountId=0\r\nOther=yes\r\n")
        self.enterContext(patch.object(lab, "ROOT", self.root))
        self.enterContext(patch.object(lab, "RESULTS", self.root))
        self.enterContext(patch.dict(lab.os.environ, APPDATA=str(self.root), SystemRoot=str(self.root)))
        self.enterContext(patch.object(lab.subprocess, "check_output", return_value=b"fixture"))
        self.processes = self.enterContext(patch.object(lab, "processes", return_value=[]))
        self.run_script = self.enterContext(patch.object(lab, "run"))
        self.probe = local_menu.NativePair(self.game, self.root)
        self.probe.appdata = self.root / "Glaiel Games/Mewgenics"
        self.enterContext(patch.object(local_profiles, "game_profiles", return_value=self.probe.appdata))

    def simulate_windows(self, args, **kwargs):
        for account in self.probe.accounts.values():
            (account / "logs").mkdir(exist_ok=True)
            (account / "logs/debug.log").write_bytes(b"boot")
            (account / "saves").mkdir(exist_ok=True)
            (account / "saves/test00.sav").write_bytes(b"SQLite format 3\0")
        return lab.subprocess.CompletedProcess(args, 0, b"PAIR_OK", b"")

    def test_wrong_build_or_running_client_never_launched(self):
        with self.assertRaisesRegex(lab.Stop, "wrong_local_game_build"):
            local_menu.verify_game(self.game)
        self.processes.return_value = [{"pid": 42}]
        with self.assertRaisesRegex(lab.Stop, "preexisting_game"):
            self.probe.prepare()
        self.run_script.assert_not_called()

    def test_skip_binding_preserves_other_controls(self):
        prior = (b"other 1\r\nzcontrolbinding_skip_0_type 5\r\n"
                 b"zcontrolbinding_skip_numbindings 1\r\nvolume 5\r\n")
        edited = local_menu.skip_binding(prior)
        self.assertIn(b"zcontrolbinding_skip_1_buttonid 64", edited)
        self.assertIn(b"zcontrolbinding_skip_numbindings 2", edited)
        self.assertIn(b"zcontrolbinding_skip_0_type 5", edited)
        self.assertTrue(edited.endswith(b"volume 5\r\n"))
        self.assertIn(b"zcontrolbinding_skip_numbindings 1", local_menu.skip_binding(b"other 1"))
        self.assertIsNone(local_menu.skip_binding(prior + b"zcontrolbinding_pause_0_buttonid 64\n"))
        self.assertIsNone(local_menu.skip_binding(b"zcontrolbinding_skip_numbindings 3\n"))
        with self.assertRaisesRegex(lab.Stop, "unexpected_skip_bindings"):
            local_menu.skip_binding(prior + prior)

    def test_skip_only_active_startup_cutscene_and_release_once(self):
        film = dict(name="Cutscene", suspended=False, controllable=True)
        intro = dict(pid=11, role="host", switching=False, scene="PauseMenu",
                     scenes=[film, dict(name="PauseMenu", suspended=False)])
        menu = dict(intro, scene="MainMenu", scene_controllable=True, scenes=[])
        info = {}
        with patch.object(local_menu, "game_window", return_value=42), \
                patch.object(lab, "foreground_window", return_value=42), \
                patch.object(local_menu, "window_key", return_value=True) as key:
            hold = local_menu.IntroHold("host", info, True)
            for state in (dict(intro, role="guest"), dict(intro, switching=True),
                          dict(intro, scenes=[dict(film, suspended=True)]),
                          dict(intro, scenes=[film, dict(name="House", suspended=False)])):
                hold.observe(state)
            local_menu.IntroHold("host", {}, False).observe(intro)
            key.assert_not_called()
            hold.observe(intro)
            hold.observe(intro)
            key.assert_called_once_with(42, 11, True)
            hold.observe(menu)
            hold.observe(intro)
            hold.release()
            self.assertEqual(key.call_count, 2)
            key.assert_called_with(42, 11, False)
        self.assertEqual(info["hold"], "released")
        self.assertIn("menu_ms", info)
        self.assertEqual(info["skip"], "short_transition")

    def test_intro_uses_actual_foreground_and_releases_on_lost_focus(self):
        film = dict(pid=12, role="guest", switching=False, scene="Cutscene",
                    scenes=[dict(name="Cutscene", suspended=False, controllable=True)])
        menu = dict(film, scene="MainMenu", scene_controllable=True, scenes=[])
        info = {}
        with patch.object(local_menu, "game_window", return_value=77), \
                patch.object(lab, "foreground_window", return_value=51) as active, \
                patch.object(local_menu, "window_key", return_value=True) as key:
            hold = local_menu.IntroHold("guest", info, True)
            hold.observe(film)
            key.assert_not_called()
            active.return_value = 77
            hold.observe(film)
            key.assert_called_once_with(77, 12, True)
            active.return_value = 51
            hold.observe(film)
            key.assert_called_with(77, 12, False)
            active.return_value = 77
            hold.observe(film)
            hold.observe(menu)
            hold.observe(film)
            self.assertEqual(key.call_count, 4)
            self.assertEqual(info["skip"], "short_transition")
            self.assertEqual(info["holds"], 2)
            active.return_value = 51
            report = {}
            waiting = local_menu.IntroHold("guest", report, True)
            waiting.observe(film)
            waiting.observe(menu)
            active.return_value = 77
            waiting.observe(film)
            self.assertEqual(report["skip"], "background")
            self.assertEqual(key.call_count, 4)

    def test_skip_releases_after_deadline_even_if_film_continues(self):
        state = dict(pid=12, role="guest", switching=False, scene="Cutscene",
                     scenes=[dict(name="Cutscene", suspended=False, controllable=True)])
        with patch.object(local_menu, "game_window", return_value=77), \
                patch.object(lab, "foreground_window", return_value=77), \
                patch.object(local_menu, "window_key", return_value=True) as key, \
                patch.object(time, "monotonic", side_effect=[0, 1, 5, 5, 6]):
            hold = local_menu.IntroHold("guest", {}, True)
            for _ in range(3):
                hold.observe(state)
            self.assertEqual(key.call_count, 2)
            key.assert_called_with(77, 12, False)
            self.assertEqual(hold.report["skip"], "hold_expired")

    def test_pause_key_is_checked_in_each_private_profile(self):
        valid = (b"zcontrolbinding_pause_numbindings 1\r\nzcontrolbinding_pause_0_buttonid 41\r\n"
                 b"zcontrolbinding_pause_0_type 1\r\nzcontrolbinding_pause_0_direction 0\r\n")
        check = local_menu.local_adventure.pause_binding
        self.assertTrue(check(valid))
        self.assertTrue(check(b"screen_mode windowed\n"))
        for bad in (valid*2, valid.replace(b"41", b"42"), valid.replace(b"type 1", b"type 3"),
                    valid.replace(b"direction 0", b"direction 1"), valid.replace(b"bindings 1", b"bindings 0")):
            self.assertFalse(check(bad))

    def test_pause_requires_the_requested_map_boundary(self):
        for goal, mark in (("box", None), ("map", "joint_map_verified"), ("encounter", "joint_map_return")):
            probe = local_menu.LocalBox(self.game, self.root, goal)
            with patch.object(probe, "controller", return_value=(self.root, 5)):
                for boundary in ("both_live_homes", "joint_map_verified", "joint_map_return"):
                    probe.report["checks"] = [boundary]
                    if mark == boundary:
                        self.assertEqual(probe.check_control("host", "session suspend"), (self.root, 5))
                    else:
                        with self.assertRaisesRegex(lab.Stop, "control_process_changed"):
                            probe.check_control("host", "session suspend")

    def test_pause_needs_fresh_owner_and_open_request_and_releases_on_error(self):
        probe = local_menu.LocalBox(self.game, self.root, "encounter")
        probe.connected_run = "7"
        state = dict(pid=12, role="guest", connected=True, run="7", switching=False, pair={"open_pause": True})
        with patch.object(probe, "controller", return_value=(self.root, 12)), \
                patch.object(probe, "read", return_value={"state": state}), \
                patch.object(local_menu, "game_window", return_value=77), \
                patch.object(local_menu, "window_key", return_value=True) as key:
            for changed in (dict(run="8"), dict(role="host"), dict(pid=13), dict(connected=False),
                            dict(switching=True)):
                with patch.dict(state, changed), self.assertRaisesRegex(lab.Stop, "pause_session_changed"):
                    probe.open_pause("guest")
            for pair in ({}, {"open_pause": 1}, {"open_pause": False}):
                with patch.dict(state, pair=pair):
                    self.assertFalse(probe.open_pause("guest"))
            key.assert_not_called()
            with patch.object(time, "sleep", side_effect=OSError), self.assertRaises(OSError):
                probe.open_pause("guest")
            self.assertEqual(key.call_count, 2)
            key.assert_called_with(77, 12, False, pause=True)

    def test_pause_never_takes_focus_from_another_app_or_an_unfinished_peer(self):
        probe = local_menu.LocalBox(self.game, self.root, "encounter")
        host = dict(pid=12, scene="Map", switching=False, scenes=[], pair={"open_pause": True})
        page = dict(name="MainMenu", suspended=False)
        guest = dict(pid=13, scene="MainMenu", switching=False, scenes=[page])
        states = dict(host=host, guest=guest)
        probe.read = lambda side: {"state": states[side]}
        with patch.object(lab, "focus", side_effect=lambda pid: pid == 13) as focus, \
                patch.object(lab, "foreground_window", return_value=999), \
                patch.object(probe, "open_pause") as key, patch.object(time, "sleep"):
            for changed in (dict(switching=True), dict(scenes=[]),
                            dict(scenes=[dict(page, suspended=True)])):
                with patch.dict(guest, changed), patch.object(time, "monotonic", side_effect=[0, 1, 16]), \
                        self.assertRaisesRegex(lab.Stop, "native_quit_unconfirmed"):
                    local_menu.local_adventure.wait_menus(probe, {})
                self.assertNotIn("guest_native_menu", probe.report["checks"])
            with patch.object(time, "monotonic", side_effect=[0, 1, 16]), \
                    self.assertRaisesRegex(lab.Stop, "pause_focus_denied"):
                local_menu.local_adventure.wait_menus(probe, {})
            focus.side_effect = lambda _: False
            with self.assertRaisesRegex(lab.Stop, "pause_foreground_unavailable"):
                local_menu.local_adventure.wait_menus(probe, {})
            key.assert_not_called()

    def test_private_settings_restored_after_probe_failure(self):
        probe = local_menu.LocalHome(self.game, self.root)
        path = self.root / "settings.txt"
        path.write_bytes(b"temporary")
        probe.settings[path] = b"before"
        with patch.object(local_menu.LocalPair, "cleanup", side_effect=lab.Stop("failed_check")), \
                self.assertRaisesRegex(lab.Stop, "failed_check"):
            probe.cleanup()
        self.assertEqual(path.read_bytes(), b"before")
        self.assertIn("intro_settings_restored", probe.report["checks"])

    def test_no_campaign_and_no_mod_are_distinct_from_handshake(self):
        with patch.object(local_menu, "GAME_SHA", lab.sha(self.game).hex()):
            self.run_script.side_effect = self.simulate_windows
            report = self.probe.execute()
        self.assertEqual(report["status"], "PASS")
        self.assertIn("handshake", report["uncovered"])
        self.assertNotIn("same_loopback_session", report["checks"])
        self.assertIn("no_existing_campaigns", report["checks"])
        self.assertIn("separate_profile_writes", report["checks"])
        with self.assertRaisesRegex(lab.Stop, "no_campaign_files"):
            lab.profiles()

    def test_distinct_persistent_accounts_and_unchanged_source(self):
        original = (self.game.parent / local_profiles.INI).read_bytes()
        self.probe.before = {}
        self.probe.prepare_profiles()
        accounts = self.probe.accounts.copy()
        self.assertNotEqual(accounts["host"], accounts["guest"])
        for role, account in accounts.items():
            expected = local_profiles.profile_ini(original, int(account.name) - local_profiles.BASE)
            self.assertEqual((self.probe.pair / role / local_profiles.INI).read_bytes(), expected)
        self.assertEqual((self.game.parent / local_profiles.INI).read_bytes(), original)
        self.probe.prepare_profiles()
        self.assertEqual(accounts, self.probe.accounts)
        (accounts["guest"] / ".mgmp-local-pair").write_text("host")
        with self.assertRaisesRegex(lab.Stop, "unowned_profile"):
            self.probe.prepare_profiles()

    def test_loopback_must_belong_to_both_games(self):
        probe = local_menu.LocalMenu(self.game, self.root)
        probe.clients = {"host": {"pid": 11}, "guest": {"pid": 12}}
        probe.port = 25000
        host = dict(OwningProcess=11, LocalAddress="127.0.0.1", RemoteAddress="127.0.0.1",
                    LocalPort=25000, RemotePort=30000)
        guest = dict(host, OwningProcess=12, LocalPort=30000, RemotePort=25000)
        self.run_script.return_value.returncode = 0
        self.run_script.return_value.stdout = json.dumps([guest, host])
        self.assertEqual(probe.peer_port(), 30000)
        for rows in ([], [host], [host, guest, host], [host, dict(guest, OwningProcess=13)],
                     [host, dict(guest, LocalPort=30001)], [host, dict(guest, RemoteAddress="::1")]):
            self.run_script.return_value.stdout = json.dumps(rows)
            with self.assertRaisesRegex(lab.Stop, "wrong_loopback_endpoints"):
                probe.peer_port()

    def watch_menu(self, change=None, ports=(30000, 30000)):
        probe = local_menu.LocalMenu(self.game, self.root)
        probe.connected_run = "12345"
        probe.clients = {"host": {"pid": 11}, "guest": {"pid": 12}}
        self.processes.return_value = list(probe.clients.values())

        def snapshots():
            for tick in range(11):
                for role in ("host", "guest"):
                    state = dict(connected=True, role=role, run="12345", tick_ms=tick,
                                 scene="MainMenu", scenes=[dict(name="MainMenu", suspended=False)],
                                 switching=False, scene_controllable=True)
                    if tick == 4 and role == "guest" and change:
                        state.update(change)
                    yield {"state": state}
        with patch.object(lab.Lab, "probe"), patch.object(time, "sleep") as sleep, \
                patch.object(lab, "focus", side_effect=lambda pid: pid == 11), \
                patch.object(probe, "verify_disconnect") as disconnect, \
                patch.object(probe, "peer_port", side_effect=ports), \
                patch.object(probe, "read", side_effect=snapshots()):
            probe.probe()
        self.assertEqual(sleep.call_count, 10)
        disconnect.assert_called_once_with(10)
        return probe.report

    def test_stable_menu_requires_repeated_observations(self):
        report = self.watch_menu()
        self.assertEqual(report["menu_watch"]["samples"], 11)
        self.assertEqual(report["menu_watch"]["background_samples"], {"host": 0, "guest": 11})
        self.assertIn("stable_menu_session", report["checks"])
        with self.assertRaisesRegex(lab.Stop, "loopback_connection_changed"):
            self.watch_menu(ports=(30000, 30001))

    def test_transient_menu_failures_are_not_hidden_by_later_frames(self):
        for change, reason in ((dict(run="54321"), "session_changed"),
                               (dict(connected=False), "session_changed"),
                               (dict(role="host"), "session_changed"),
                               (dict(switching=True), "left_menu"),
                               (dict(tick_ms=3), "stalled")):
            with self.subTest(change=change), self.assertRaisesRegex(lab.Stop, "guest_" + reason):
                self.watch_menu(change)

    def test_guest_exit_requires_fresh_disconnected_host_frame(self):
        probe = local_menu.LocalMenu(self.game, self.root)
        host, guest = {"pid": 11}, {"pid": 12}
        probe.clients = dict(host=host, guest=guest)
        self.processes.return_value = [host]
        state = dict(connected=False, tick_ms=14, scene="MainMenu", switching=False,
                     scenes=[dict(name="MainMenu", suspended=False)], scene_controllable=True)
        frames = [{"state": s} for s in (dict(state, tick_ms=10), dict(state, connected=True),
                                         dict(state, switching=True), state)]
        with patch.object(lab, "close_client") as close, patch.object(time, "sleep"), \
                patch.object(probe, "read", side_effect=frames) as read:
            probe.verify_disconnect(10)
        close.assert_called_once_with(guest)
        self.assertEqual(probe.clients, {"host": host})
        self.assertEqual(read.call_count, 4)
        self.assertIn("host_observed_disconnect", probe.report["checks"])

    def test_two_windows_without_profile_writes_do_not_pass(self):
        self.run_script.return_value = lab.subprocess.CompletedProcess([], 0, b"PAIR_OK", b"")
        with patch.object(local_menu, "GAME_SHA", lab.sha(self.game).hex()):
            self.assertEqual(self.probe.execute()["reason"], "shared_or_missing_profile_file")

    def test_home_probe_stages_only_distinct_idle_backups(self):
        probe = local_menu.LocalHome(self.game, self.root)
        probe.accounts = {"host": self.root / "host", "guest": self.root / "guest"}
        probe.before = {}
        for name, away in (("host", 0), ("away", 1), ("one", 0), ("two", 0)):
            path = self.root / name / "saves/campaign01.sav"
            backup = probe.root / "campaign-backup" / name / path.name
            backup.parent.mkdir(parents=True)
            db = sqlite3.connect(backup)
            with db:
                db.execute("CREATE TABLE properties(key,data)")
                db.execute("INSERT INTO properties VALUES ('on_adventure',?)", (away,))
                db.execute("CREATE TABLE files(key,data)")
                db.execute("INSERT INTO files VALUES ('house_state',?)", (name,))
            db.close()
            probe.before[path] = lab.sha(backup)
            if name == "one":
                with self.assertRaisesRegex(lab.Stop, "need_two_distinct_homes"):
                    probe.stage_homes()
        probe.stage_homes()
        for role, name in (("host", "one"), ("guest", "two")):
            folder = probe.root / role
            self.assertFalse((folder / "mgmp-lab").exists())
            slot = folder / "pending" / role / "campaign01.sav"
            self.assertEqual(lab.sha(slot), probe.before[self.root / name / "saves/campaign01.sav"])
            self.assertEqual(slot.stat().st_nlink, 1)

        reverse = local_menu.LocalBox(self.game, self.root, "run")
        reverse.accounts, reverse.before = probe.accounts, probe.before
        reverse.root = self.root / "reverse"
        for path in reverse.before:
            name = path.parent.parent.name
            saved = reverse.root / "campaign-backup" / name / path.name
            saved.parent.mkdir(parents=True)
            saved.write_bytes((probe.root / "campaign-backup" / name / path.name).read_bytes())
        reverse.reverse_homes = True
        reverse.stage_homes()
        self.assertEqual(reverse.fixtures, dict(host=probe.fixtures["guest"], guest=probe.fixtures["host"]))
        reverse.verify_fixtures()
        probe.verify_fixtures()
        with patch.object(sys, "argv", ["local_menu", "game", "--resume", "copy", "--generation", "1",
                                       "--reverse-homes"]), patch("sys.stderr"):
            with self.assertRaises(SystemExit) as exc:
                local_menu.main()
            self.assertEqual(exc.exception.code, 2)

    def test_local_encounter_collects_static_blockers_before_launch(self):
        probe = local_menu.LocalBox(self.game, self.root, "encounter")
        probe.keys["guest"] = probe.keys["host"]
        for side in probe.keys:
            folder = probe.root / side
            folder.mkdir()
            (folder / "mgmp_ctl.exe").write_bytes(b"old")
            (folder / "mgmp_trace_old.log").write_bytes(b"old")
        probe.bin.mkdir()
        (probe.bin / "mgmp_ctl.exe").write_bytes(b"old")
        self.run_script.return_value = lab.subprocess.CompletedProcess([], 1, b"", b"")
        with patch.object(probe, "launch") as launch:
            result = probe.execute()
            launch.assert_not_called()
        self.assertEqual((result["status"], result["reason"]), ("BLOCKED", "encounter_preflight"))
        issues = result["preflight_issues"]
        for reason in ("wrong_local_game_build", "legacy_addresses", "legacy_upgrade_sites",
                       "shared_control_key", "distinct_homes_required"):
            self.assertIn(reason, issues)
        for side in probe.keys:
            for reason in ("mgmp.dll", "mgmp_loader.exe", "level select", "session suspend",
                           "battle confirm", "configuration", "unavailable_output"):
                self.assertIn(side + "." + reason, issues)
            self.assertEqual((probe.root / side / "mgmp_trace_old.log").read_bytes(), b"old")
        self.assertNotIn(str(self.root), json.dumps(result))

    def test_home_requires_live_mirror_and_matching_actors(self):
        probe = local_menu.LocalHome(self.game, self.root)
        probe.connected_run = "456"
        probe.report["homes"] = {}
        state = dict(connected=True, role="host", run="456", scene="House", stage="home",
                     scene_controllable=True, switching=False, tick_ms=13, home_source="session_home",
                     lab_mirror_live=True, empty_box_verified=True, app_layout=True, save_idle=True)
        data = {"cats": [{"live_location": "assigned"}]}
        with patch.object(probe, "read", return_value=dict(state=state, data=data)):
            self.assertEqual(probe.observe_home("host"), 13)
            for flags in (None, {"frank": 1, "tracy": False}, {"frank": True}):
                with patch.dict(state, npc_unlocked=flags):
                    self.assertEqual(probe.observe_home("host"), 13)
                    self.assertNotIn("npc_unlocked", probe.report["homes"]["host"])
            for flags in ({"frank": True, "tracy": False}, {"frank": True, "tracy": True}):
                with patch.dict(state, npc_unlocked=flags):
                    self.assertEqual(probe.observe_home("host"), 13)
                    self.assertEqual(probe.report["homes"]["host"]["npc_unlocked"], flags)
            for field in ("lab_mirror_live", "empty_box_verified", "scene_controllable", "app_layout", "save_idle"):
                with patch.dict(state, {field: False}):
                    self.assertIsNone(probe.observe_home("host"))
            with patch.dict(data, cats=[{"live_location": "assigned"}, {"live_location": "unobserved"}]):
                self.assertIsNone(probe.observe_home("host"))
            with patch.dict(data, cats=[]):
                self.assertIsNone(probe.observe_home("host"))
                self.assertIsNone(probe.observe_home("host", expected={1}))
                self.assertEqual(probe.observe_home("host", expected=set()), 13)
            with patch.dict(data, clear=True):
                self.assertIsNone(probe.observe_home("host", expected=set()))
            with patch.dict(state, run="789"), self.assertRaisesRegex(lab.Stop, "session_changed"):
                probe.observe_home("host")

    def test_duplicate_account_and_shared_save_rejected(self):
        with self.assertRaisesRegex(lab.Stop, "unexpected_local_profile"):
            local_profiles.profile_ini(b"AccountId=1\nAccountId=2", 123456789)
        self.probe.before = {}
        self.probe.prepare_profiles()
        self.simulate_windows([])
        saves = [account / "saves" for account in self.probe.accounts.values()]
        first = saves[0] / "steamcampaign01.sav"
        first.write_bytes(b"test")
        (saves[1] / first.name).hardlink_to(first)
        self.probe.before = lab.campaign_files()
        with self.assertRaisesRegex(lab.Stop, "shared_or_missing_profile_file"):
            self.probe.prepare_profiles()

    def test_interactive_allows_only_its_two_profiles_to_change(self):
        self.probe.interactive = True
        self.probe.before = {}
        self.probe.prepare_profiles()
        self.simulate_windows([])
        for account in self.probe.accounts.values():
            (account / "saves/steamcampaign01.sav").write_bytes(b"test")
        self.probe.verify_campaigns()
        other = self.root / "Glaiel Games/Mewgenics/other/saves"
        other.mkdir(parents=True)
        (other / "steamcampaign01.sav").write_bytes(b"unexpected")
        with self.assertRaisesRegex(lab.Stop, "campaign_changed"):
            self.probe.verify_campaigns()

    def test_pending_write_and_changed_campaign(self):
        slot = self.root / "Glaiel Games/Mewgenics/123/saves/campaign01.sav"
        slot.parent.mkdir(parents=True)
        slot.write_bytes(b"initial")
        sidecar = Path(str(slot) + "-wal")
        sidecar.touch()
        with patch.object(local_menu, "GAME_SHA", lab.sha(self.game).hex()):
            self.assertEqual(self.probe.execute()["reason"], "pending_campaign_write")
            self.run_script.assert_not_called()
            sidecar.unlink()
            probe = local_menu.NativePair(self.game, self.root)
            probe.prepare()
            slot.write_bytes(b"changed")
            with self.assertRaisesRegex(lab.Stop, "campaign_changed"):
                probe.cleanup()
            self.assertEqual((probe.root / "campaign-backup/123/campaign01.sav").read_bytes(), b"initial")
            self.assertEqual(slot.read_bytes(), b"changed")


class LabTests(unittest.TestCase):
    def test_separate_loopback_profiles(self):
        host = lab.configuration("host", 30123)
        guest = lab.configuration("guest", 30123)
        self.assertEqual(host["net"]["role"], "host")
        self.assertEqual(guest["net"]["role"], "client")
        self.assertEqual(lab.configuration("solo", 30123)["net"]["role"], "off")
        for cfg in (host, guest):
            self.assertEqual(cfg["game"], "auto")
            self.assertEqual(cfg["net"]["addr"], "127.0.0.1")
            self.assertEqual(cfg["net"]["port"], 30123)
            self.assertEqual(cfg["net"]["control"], "auto")
            for key in ("loopback_only", "own_cats", "native_box"):
                self.assertIs(cfg["net"][key], True)
            for key in ("desync_halt", "join_barrier", "follow", "live_inspect", "test_copy"):
                self.assertIs(cfg["debug"][key], True)
        guest["net"]["own_cats"] = False
        self.assertTrue(host["net"]["own_cats"])

    def test_menu_overlays_and_private_scene_names(self):
        history = []
        scenes = [{"name": n, "suspended": n == "Tutorial"}
                  for n in ("MainMenu", "PauseMenu", "Tutorial", "private")]
        s = dict(scene="PauseMenu", switching=False, scenes=scenes, scene_controllable=False)
        self.assertFalse(lab.startup(history, s))
        self.assertFalse(lab.startup(history, dict(s, scene="MainMenu")))
        self.assertEqual(history, [["MainMenu", "Tutorial_suspended", "PauseMenu"]])
        self.assertTrue(lab.startup(history, dict(s, scene="MainMenu", scene_controllable=True)))
        scenes[1]["suspended"] = True
        s["scene"] = "MainMenu"
        s["scene_controllable"] = True
        self.assertTrue(lab.startup(history, s))
        self.assertFalse(lab.startup(history, dict(s, switching=True)))
        for i in range(50):
            scenes[0]["suspended"] = bool(i % 2)
            self.assertEqual(lab.startup(history, s), not i % 2)
        self.assertEqual(len(history), 32)
        self.assertNotIn("private", json.dumps(history))

    def test_control_requires_own_client_and_key(self):
        cfg = lab.configuration("solo", 40000)
        self.assertNotIn("control_key", cfg["debug"])
        self.assertNotIn("live_control", cfg["debug"])
        with self.assertRaises(lab.Stop):
            lab.configuration("host", 40000, "a"*32)
        # Match the resolved production root even when TEMP uses a Windows 8.3 alias.
        with tempfile.TemporaryDirectory() as temp, patch.object(lab, "RESULTS", Path(temp).resolve()), \
                patch.object(lab.subprocess, "check_output", return_value=b"fixture"), \
                patch.object(lab, "processes", return_value=[]), patch.object(lab, "control") as act:
            run = lab.Lab("home", Path(temp))
            self.assertNotIn(run.key, json.dumps(run.report))
            with self.assertRaisesRegex(lab.Stop, "control_process_changed"):
                run.act("game play")
            act.assert_not_called()
            run.port = 40000
            d = run.root/"solo"
            d.mkdir()
            path = d/"mgmp.json"
            path.write_text(json.dumps(lab.configuration("solo", run.port, run.key)))
            run.cleanup()
            self.assertIn("control_config_retired", run.report["checks"])
            self.assertEqual(json.loads(path.read_text()), cfg)
            self.assertNotIn(run.key, json.dumps(run.report))

    def test_home_and_listener_require_observed_outcome(self):
        with tempfile.TemporaryDirectory() as temp, patch.object(lab, "RESULTS", Path(temp)), \
                patch.object(lab.subprocess, "check_output", return_value=b"fixture"):
            run = lab.Lab("listen", Path(temp))
            with patch.object(run, "act", return_value={"state": {"scene": "MainMenu"}}) as request:
                with self.assertRaisesRegex(lab.Stop, "picker_unconfirmed"):
                    run.home()
                request.assert_called_once_with("game play")
            run.port = 40200
            run.clients = {"solo": {"pid": 13}}
            frames = [dict(state=dict(scene="SaveSelectionScreen")),
                      dict(state=dict(scene="House", role="solo", connected=False, switching=False,
                                      home_source="last_lab_save"), data=dict(cats=[])),
                      dict(state=dict(role="host", connected=False)),
                      dict(state=dict(role="solo", connected=False))]
            with patch.object(run, "act", side_effect=frames), patch.object(lab, "loopback_listener") as tcp:
                run.home()
                tcp.assert_called_once_with(13, 40200)
                self.assertIn("closed_listener", run.report["checks"])

    def test_box_requires_roster_observations_and_redacts(self):
        home = dict(data=dict(cats=[dict(id=92845), dict(id=63274)]), state=dict(local=dict(ids=[])))

        def frame(*ids):
            return dict(state=dict(scene="House", role="solo", connected=False, switching=False,
                                   home_source="last_lab_save", local=dict(ids=list(ids))),
                        data=dict(party=[dict(id=i, owner="solo") for i in ids]))

        with tempfile.TemporaryDirectory() as temp, patch.object(lab, "RESULTS", Path(temp)), \
                patch.object(lab.subprocess, "check_output", return_value=b"fixture"):
            run = lab.Lab("box", Path(temp))
            self.assertTrue(run.key)
            for duplicate in ([], [123], [123, 123], [True, 4], [None, 4]):
                with self.assertRaisesRegex(lab.Stop, "need_two_eligible"):
                    run.box(dict(data=dict(cats=[dict(id=i) for i in duplicate])))
            with patch.object(run, "act") as act:
                for bad in ([], [63274], [63274, 63274], [False, 63274], [92845, 9]):
                    with self.assertRaisesRegex(lab.Stop, "invalid_resident_pair"):
                        run.box(home, order=bad)
                for state in ({}, dict(local=None), dict(local={}), dict(local=dict(ids=None))):
                    with self.assertRaisesRegex(lab.Stop, "box_unobserved"):
                        run.box(dict(home, state=state))
                act.assert_not_called()
            with patch.object(run, "act", return_value=frame(92845)) as act:
                with self.assertRaisesRegex(lab.Stop, "box_roster_mismatch"):
                    run.box(home)
                act.assert_called_once_with("box add", cat=63274)
            bad = frame(63274)
            bad["data"]["party"][0]["owner"] = "guest"
            with patch.object(run, "act", return_value=bad):
                with self.assertRaisesRegex(lab.Stop, "box_roster_mismatch"):
                    run.box(home)
            frames = [frame(63274), frame(92845, 63274), frame(92845), frame(63274, 92845)]
            with patch.object(run, "act", side_effect=frames):
                run.box(home)
            self.assertEqual(run.report["box_counts"], [1, 2, 1, 2])
            for hidden in ("92845", "63274", run.key):
                self.assertNotIn(hidden, json.dumps(run.report))

    def test_outdoor_member_does_not_get_an_invented_return_room(self):
        def frame(*ids):
            return dict(state=dict(scene="House", role="solo", connected=False, switching=False,
                                   home_source="last_lab_save", local=dict(ids=list(ids))),
                        data=dict(party=[dict(id=i, owner="solo") for i in ids]))

        for both in (False, True):
            with tempfile.TemporaryDirectory() as temp, patch.object(lab, "RESULTS", Path(temp)), \
                    patch.object(lab.subprocess, "check_output", return_value=b"fixture"):
                run = lab.Lab("box", Path(temp))
                home = dict(state=dict(local=dict(ids=[])),
                            data=dict(cats=[dict(id=2, saved_outdoor=True), dict(id=1, saved_outdoor=both)]))
                samples = [frame(2), frame(2, 1)]
                if not both:
                    samples.extend([frame(2), frame(2, 1)])
                with patch.object(run, "act", side_effect=samples) as send:
                    self.assertEqual(run.box(home, order=[2, 1]), (2, 1))
                self.assertEqual([c.kwargs["cat"] for c in send.call_args_list], [2, 1] if both else [2, 1, 1, 1])
                self.assertEqual(run.report["box_roundtrip"], "NOT_RUN" if both else "PASS")
                self.assertEqual("box_removal" in run.report["uncovered"], both)

    def test_prep_stops_on_missing_or_blocked_page(self):
        run = object.__new__(lab.Lab)
        run.scenario = "prep"
        run.report = dict(checks=[])
        house = dict(scene="House", role="solo", connected=False, switching=False,
                     home_source="last_lab_save", scene_controllable=True)
        def frame(*ids):
            return dict(state=dict(house, local=dict(ids=list(ids))),
                        data=dict(cats=[dict(id=i) for i in (1, 2)],
                                  party=[dict(id=i, owner="solo") for i in ids]))
        for scene, enabled in (("House", True), ("ClassChooser", False), ("ClassChooser", True)):
            frames = [dict(state=dict(scene="SaveSelectionScreen")), frame(), frame(1), frame(1, 2),
                      dict(state=dict(house, scene=scene, scene_controllable=enabled))]
            with patch.object(run, "act", side_effect=frames) as act:
                if scene == "ClassChooser" and enabled:
                    run.home()
                    self.assertEqual(run.report["prep_scene"], "ClassChooser")
                else:
                    with self.assertRaisesRegex(lab.Stop, "prep_unconfirmed"):
                        run.home()
                self.assertEqual(act.call_count, 5)

    def test_prep_view_compares_focus_and_filters_details(self):
        run = object.__new__(lab.Lab)
        run.report = dict(checks=[])
        frame = dict(state=dict(role="solo", connected=False, prep=dict(
            observed=True, page="ClassChooser", focus_matches=True, count=2, cat=908123, ids=[908123, 937241])),
            data=dict(prep=dict(entries=[dict(assigned_to=None, job="private")],
                                buttons=[dict(kind="class_tag", ready=True, trigger="press", on_press=False),
                                         dict(kind="private", ready=False)])))
        with patch.object(run, "read", return_value=frame) as read, patch.object(lab.time, "sleep"):
            run.inspect_prep((908123, 937241))
            self.assertEqual(read.call_count, 2)
            self.assertEqual(run.report["prep_view"]["bindings"]["class_tag"],
                             dict(total=1, ready=1, press=1, release=0, on_press=0))
            self.assertNotIn("private", json.dumps(run.report))
            self.assertNotIn("908123", json.dumps(run.report))
            with self.assertRaisesRegex(lab.Stop, "prep_roster_mismatch"):
                run.inspect_prep((1, 2))
            frame["data"]["prep"]["entries"][0]["assigned_to"] = 9
            with self.assertRaisesRegex(lab.Stop, "unexpected_assignment"):
                run.inspect_prep((908123, 937241))

    def test_classes_check_assignments_before_continuing(self):
        run = object.__new__(lab.Lab)
        run.scenario = "classes"
        run.report = dict(checks=[], prep_view=dict(count=2))
        pair = (82391, 30972)

        def view(focus, count):
            labels = ("Fighter", "Medic")
            data = dict(entries=[dict(job=job, assigned_to=pair[i] if i < count else None)
                                 for i, job in enumerate(labels)],
                        buttons=[dict(kind="class_tag", entry=i, ready=True, trigger="press", on_press=False)
                                 for i in range(2)])
            return dict(state=dict(prep=dict(cat=pair[focus])), data=dict(prep=data))

        with patch.object(run, "inspect_prep", side_effect=[view(0, 0), view(0, 0)]), \
                patch.object(run, "act") as act:
            with self.assertRaisesRegex(lab.Stop, "class_result_mismatch"):
                run.classes(pair)
            act.assert_called_once_with("class select", cat=pair[0], job="Fighter")
        with patch.object(run, "inspect_prep", side_effect=[view(0, 0), view(0, 1), view(1, 1),
                                                           view(1, 2), {}]) as read, \
                patch.object(run, "act") as act:
            run.classes(pair)
            self.assertEqual([call.args[0] for call in act.call_args_list],
                             ["class select", "prep focus", "class select", "class confirm"])
            read.assert_called_with(pair, "StorageItems")
            self.assertEqual(run.report["selected_jobs"], ["Fighter", "Medic"])
            self.assertNotIn(str(pair[0]), json.dumps(run.report))
        with self.assertRaisesRegex(lab.Stop, "need_two_colorless"):
            run.box(dict(state=dict(local=dict(ids=[])), data=dict(cats=[
                dict(id=1, job="Mage"), dict(id=2, job="Colorless")])))

    def test_native_launch_separates_chapter_ui_and_new_map_ticks(self):
        run = object.__new__(lab.Lab)
        run.report = dict(checks=[])
        base = dict(role="solo", scene_controllable=True, connected=False, switching=False)
        storage = dict(state=dict(base, scene="StorageItems"))
        menu = dict(state=dict(base, scene="ActSelection"))
        with patch.object(run, "read", return_value=storage), patch.object(run, "act", return_value=menu):
            run.depart()
            self.assertEqual(run.report["launch_checkpoint"], "ActSelection")
            self.assertNotIn("start_callbacks", run.report)

        def sample(ms, seq=1):
            return dict(state=dict(base, scene="Map", last_start=dict(sequence=seq, after_ms=88),
                                   map=dict(observed=True, marker_read=True, at=1, next=None, selected=None,
                                            fingerprint="0123456789abcdef", count=14, sample_ms=ms)))

        with patch.object(run, "read", side_effect=[storage, sample(100), sample(101)]) as read, \
                patch.object(run, "act", return_value=sample(100)), patch.object(lab.time, "sleep"):
            run.depart()
            self.assertEqual(read.call_count, 3)
            self.assertEqual(run.report["launch_checkpoint"], "Map")
            self.assertEqual(run.report["map_nodes"], 14)
            self.assertNotIn("0123456789abcdef", json.dumps(run.report))
        self.assertNotIn("direct_exits", run.report)
        a, b = sample(200), sample(201)
        for row in (a, b):
            row["state"]["map"].update(direct_status="observed", direct_count=1, direct_combat=[],
                                       direct_other=[dict(index=2, type=12, ready=True, reason="available")])
        with patch.object(run, "read", side_effect=[storage, b]), patch.object(run, "act", return_value=a), \
                patch.object(lab.time, "sleep"):
            run.depart()
        self.assertEqual(run.report["direct_exits"], [
            dict(index=2, type=12, combat=False, reason="available", stable=True)])
        b["state"]["map"]["direct_other"][0]["type"] = 13
        with patch.object(run, "read", side_effect=[storage, b]), patch.object(run, "act", return_value=a), \
                patch.object(lab.time, "sleep"), self.assertRaisesRegex(lab.Stop, "map_edges_changed"):
            run.depart()
        with patch.object(run, "read", return_value=storage), patch.object(run, "act", return_value=sample(101, 2)):
            with self.assertRaisesRegex(lab.Stop, "multiple_starts"):
                run.depart()

    def test_combat_nodes_require_clear_direct_evidence(self):
        rows = [dict(index=3, type=7, ready=True, reason="available"),
                dict(index=2, type=5, ready=True, reason="available"),
                dict(index=4, type=6, ready=False, reason="closed_node")]
        m = dict(direct_status="observed", at=1, count=5, direct_combat=rows)
        self.assertEqual(lab.combat_nodes(m), [(5, 2), (7, 3)])
        self.assertEqual(lab.combat_nodes(dict(m, direct_status="moving")), [])
        for change in (dict(type=3), dict(index=5), dict(index=True), dict(index=1), dict(index=3),
                       dict(ready=1), dict(reason="disabled"), dict(reason="private")):
            with self.assertRaisesRegex(lab.Stop, "invalid_map_edges"):
                lab.combat_nodes(dict(m, direct_combat=[rows[0], dict(rows[1], **change)]))

    def test_joint_exit_budget_and_non_combat_partition(self):
        row = dict(index=1, type=5, ready=True, reason="available")
        other = dict(row, index=2, type=12)
        m = dict(direct_status="observed", at=0, count=64, direct_count=2, direct_combat=[row], direct_other=[other])
        self.assertEqual(lab.combat_nodes(m), [(5, 1)])
        self.assertEqual(lab.map_edges(m), {(5, 1): "available", (12, 2): "available"})
        for change in (dict(index=1), dict(index=False), dict(type=6), dict(type=2**32),
                       dict(type=-1), dict(type=False), dict(ready=1), dict(reason='throttle')):
            with self.assertRaisesRegex(lab.Stop, "invalid_map_edges"):
                lab.combat_nodes(dict(m, direct_other=[dict(other, **change)]))
        over = [dict(other, index=i) for i in range(2, 18)]
        for change in (dict(direct_other=None), dict(direct_count=True), dict(direct_count=3),
                       dict(direct_other=over, direct_count=17)):
            with self.assertRaisesRegex(lab.Stop, "invalid_map_edges"):
                lab.map_edges(dict(m, **change))

    def test_preview_waits_for_stable_binding_and_checks_result_without_action_credit(self):
        attack = dict(kind="attack", index=0)
        move = dict(kind="move", index=0)
        slots = [dict(k, name="private") for k in (move, attack)]
        buttons = [dict(skill=k, ready=True, reason="available") for k in (move, attack)]
        target = dict(node=2, type=5, fingerprint="ef"*8)
        entry = dict(index=2, type=5, fingerprint=target["fingerprint"])

        def tick(n, **args):
            p = dict(poll_ms=n, actor=3, request=5, owner="solo", local_poll=True,
                     slots=slots, slots_read=True, preview_status="none", preview=None,
                     buttons=buttons, button_status="observed", can_select=True)
            p.update(args)
            b = dict(ordinal=1, turn=0, native_applies=0, observed=True, input=p, lockstep=False,
                     halted=False, diverged=False, waiting_input=True, queue_depth=2)
            return dict(state=dict(scene="Battle", role="solo", scene_controllable=True, connected=False,
                                   switching=False, map=dict(last_entry_request=entry), battle=b))

        for fault, error in [("", ""), ("stale", "missing_solo_preview"), ("wrong", "missing_solo_preview"),
                             ("queue", "preview_changed_checkpoint"), ("action", "preview_changed_checkpoint"),
                             ("receipt", "invalid_preview_receipt"), ("remote", "lost_preview_input")]:
            run = object.__new__(lab.Lab)
            run.keys, run.sequences = {"solo": "dummy"}, {}
            run.scenario = "preview"
            run.report = dict(checks=[], player_actions=12, dispatched_actions=12)
            result = dict(ok=True, result="success", reason="skill_preview_observed", dispatched=True,
                          confirmation_dispatched=fault == "receipt", replayed=False)
            after = tick(5 if fault == "stale" else 6, preview_status="observed", local_poll=fault != "remote",
                         preview=dict(skill=move if fault == "wrong" else attack, target=[0, 1], direction=[1, 0]))
            if fault == "queue":
                after["state"]["battle"]["queue_depth"] = 4
            if fault == "action":
                after["state"]["battle"]["native_applies"] = 1
            seq = [tick(1, button_status="unverified_binding"), tick(2, buttons=buttons*2),
                   tick(3, buttons=buttons[:1]), tick(4), tick(4), tick(5), after]
            with self.subTest(fault=fault), patch.object(run, "read", side_effect=seq) as read, \
                    patch.object(run, "check_control", return_value=(Path(), 42)), \
                    patch.object(run, "enter_combat", return_value=target), patch.object(lab.time, "sleep"), \
                    patch.object(lab, "control", return_value=result) as send:
                if error:
                    with self.assertRaisesRegex(lab.Stop, error):
                        run.first_turn(preview=True)
                    self.assertNotIn("skill_preview", run.report)
                else:
                    run.first_turn(preview=True)
                    self.assertEqual(run.report["skill_preview"], attack)
                    self.assertEqual(run.report["solo_battle_actions"], 0)
                self.assertEqual(read.call_count, 6 if fault == "receipt" else 7)
                send.assert_called_once_with(Path(), 42, "dummy", 1, "battle select", 10000,
                                             selection=dict(ordinal=1, turn=0, actor=3, request=5,
                                                            native_applies=0, skill="attack", index=0))
                self.assertEqual((run.report["player_actions"], run.report["dispatched_actions"]), (12, 12))
                self.assertNotIn("private", json.dumps(run.report))

        for name, skill in (("targets", attack), ("targets-move", move)):
            for missing in (False, True):
                run = object.__new__(lab.Lab)
                run.scenario = name
                run.report = dict(checks=[])

                def sample(n, values):
                    t = dict(skill=skill, mode=0, origin=[3, 5], values=values)
                    return tick(n, preview_status="observed", legal_targets=None if missing else t,
                                preview=dict(skill=skill, target=[1, 0], direction=[0, 1]))

                seq = [tick(1), tick(2), sample(4, []), sample(5, [[2, 3]])]+[sample(6, [[2, 3]])]*8
                with self.subTest(scenario=name, missing=missing), patch.object(run, "read", side_effect=seq), \
                        patch.object(run, "enter_combat", return_value=target), patch.object(lab.time, "sleep"), \
                        patch.object(run, "dispatch", return_value=sample(3, [])) as send:
                    if missing:
                        with self.assertRaisesRegex(lab.Stop, "no_stable_target_list"):
                            run.first_turn(preview=True)
                        self.assertNotIn("target_check", run.report)
                    else:
                        run.first_turn(preview=True)
                        self.assertEqual(run.report["target_check"], dict(mode=0, count=0))
                    self.assertEqual(run.report["skill_preview"], skill)
                    self.assertEqual(run.report["solo_battle_actions"], 0)
                    send.assert_called_once()

    def test_solo_target_requires_readiness_and_matching_native_receipt(self):
        run = object.__new__(lab.Lab)
        fields = dict(actor=3, request=5, turn=0, ordinal=1, native_applies=2)
        for kind, mode, pt in (("move", 0, [3, 4]), ("attack", 1, [1, 0]), ("spell", 2, [-1, 1])):
            skill = dict(kind=kind, index=int(kind == "spell"))
            data = dict(skill=skill, mode=mode, origin=[3, 5], values=[pt])
            bar = dict(local_poll=True, slots=[skill], slots_read=True, preview_status="observed",
                       preview=dict(skill=skill, target=[7, 5], direction=[1, 0]),
                       can_select=True, button_status="observed", legal_targets=data)
            def options(ready):
                btn = dict(skill=skill, ready=ready, reason="available" if ready else "cooldown")
                return lab.battle_sync.confirmed_options(dict(bar, buttons=[btn]), skill)
            goal = dict(mode=mode, x=pt[0], y=pt[1])
            self.assertEqual(options(False), [])
            self.assertEqual(options(True), [goal])
            receipt = dict(actor=3, request=5, turn=0, owner="solo", native_index=3, kind="ability",
                           skill=skill, target=data["origin"] if mode else pt, direction=pt if mode else [0, -1])
            for fault in ({}, dict(actor=4), dict(request=6), dict(target=[0, 0]), dict(direction=[2, 0]),
                          dict(native_index=4), dict(skill=dict(kind="bonus", index=0))):
                run.report = dict(checks=[], uncovered=["target_confirmation"])
                b = dict(ordinal=1, lockstep=False, halted=False, diverged=False, last_player=dict(receipt, **fault))
                with self.subTest(kind=kind, fault=fault), patch.object(
                        run, "dispatch", return_value=dict(state=dict(battle=b))) as send:
                    if fault:
                        with self.assertRaisesRegex(lab.Stop, "wrong_solo_receipt"):
                            run.confirm_target(fields, data, options(True))
                        self.assertNotIn("player_receipt", run.report)
                    else:
                        run.confirm_target(fields, data, options(True))
                        self.assertEqual(run.report["player_receipt"], receipt)
                        self.assertEqual(run.report["solo_battle_actions"], 1)
                    send.assert_called_once_with("solo", "battle confirm", selection=dict(
                        fields, skill=kind, index=skill["index"], **goal))

    def test_map_and_turn_require_distinct_polls_and_confirmed_receipt(self):
        run = object.__new__(lab.Lab)
        base = dict(role="solo", scene_controllable=True, connected=False, switching=False)
        target = dict(fingerprint="ab"*8, at=0, node=1, type=5)
        entry = dict(fingerprint=target["fingerprint"], index=1, type=5)
        edge = dict(index=1, type=5, ready=True, reason="available")
        nodes = [dict(index=0, type=2, combat=False), dict(index=1, type=5, combat=True)]

        def road(frame):
            m = dict(observed=True, marker_read=True, at=0, count=2, next=None, selected=None,
                     sample_ms=frame, fingerprint=target["fingerprint"],
                     direct_status="observed", direct_combat=[edge])
            return dict(state=dict(base, scene="Map", map=m), data=dict(nodes=nodes))

        def battle(frame):
            p = dict(poll_ms=frame, actor=3, request=5, owner="solo", local_poll=True,
                     end_turn=dict(ready=True, reason="available"), cat_id="private")
            b = dict(ordinal=2, native_applies=3, turn=3, observed=True, input=p, lockstep=False,
                     waiting_input=True, halted=False, diverged=False)
            return dict(state=dict(base, scene="Battle", battle=b, map=dict(last_entry_request=entry)))

        for correct in (True, False):
            run.report = dict(checks=[], launch_checkpoint="Map", map_nodes=2)
            sequence = [road(1), road(1), road(2), battle(2), battle(2), battle(3)]
            receipt = dict(actor=3, owner="solo", turn=3, kind="endturn",
                           request=5 if correct else 4, native_index=4)
            reply = dict(state=dict(battle=dict(ordinal=2, lockstep=False, last_player=receipt)))
            with patch.object(run, "read", side_effect=sequence) as read, patch.object(lab.time, "sleep"), \
                    patch.object(run, "dispatch", return_value=reply) as send:
                if correct:
                    run.first_turn()
                    self.assertIn("native_solo_end_turn", run.report["checks"])
                    self.assertEqual(run.report["solo_battle_actions"], 1)
                else:
                    with self.assertRaisesRegex(lab.Stop, "missing_solo_receipt"):
                        run.first_turn()
                self.assertEqual(read.call_count, 6)
                self.assertEqual([c.args[1] for c in send.call_args_list], ["map select", "battle end-turn"])
                self.assertEqual(send.call_args_list[0].kwargs["selection"], target)
                self.assertNotIn(target["fingerprint"], json.dumps(run.report))
                self.assertNotIn("private", json.dumps(run.report))

    def test_positive_preflight_only(self):
        good = b"LAB     12345678\nVERIFIED   4 files"
        lab.verify_preflight(0, good)
        for code, text in ((1, good), (0, good + b"\nSTOP   failure"), (0, b"VERIFIED   0"),
                           (0, b"LAB   yes\nUNVERIFIED   1"), (0, b"")):
            with self.assertRaises(lab.Stop):
                lab.verify_preflight(code, text)

    def test_known_launch_failures(self):
        with self.assertRaisesRegex(lab.Stop, "loader_rejected_duplicate"):
            lab.loader_result(1, b"[!] Game already running.")
        with self.assertRaisesRegex(lab.Stop, "access_violation_before_first_frame"):
            lab.loader_result(1, b"[*] first process exited before frame 1 (0xC0000005)")
        lab.loader_result(0, b"[*] first process exited before frame 1 (0x00000000)\n[+] mod loaded.")

    def test_late_steam_launch_evidence(self):
        with self.assertRaisesRegex(lab.Stop, "steam_launch_timeout"):
            lab.loader_result(1, b"[!] No new game ready at path")
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            (root / "logs").mkdir()
            console = root / "logs/console_log.txt"
            console.write_bytes(b"old session must not count\n")
            # First log entry ends in ":11]", just like the fixture ActionID.
            started_at = time.mktime((2026, 12, 31, 12, 44, 10, 0, 0, -1))
            with patch.object(steam_launch.time, "time", return_value=started_at):
                watch = steam_launch.Launch(root)
            started = int(watch.started)
            game = root / "Mewgenics.exe"
            proc = dict(pid=128, exe=str(game), mods=[],
                        birth=str(steam_launch.TICKS + (started + 45) * 10_000_000))

            def line(offset, detail):
                stamp = time.strftime("[%Y-%m-%d %H:%M:%S] ", time.localtime(started + offset))
                return (stamp + detail + "\n").encode()

            begin = "GameAction [AppID 686060, ActionID 11] : LaunchApp changed task to "
            added = 'Game process added : AppID 686060 "file", ProcID 128, IP local'
            event = (line(1, begin + "CheckShaderDepotManifest") + line(44, begin + "CreatingProcess")
                     + line(45, added) + line(46, begin + "Completed"))
            with console.open("ab") as stream:
                stream.write(event)
            self.assertTrue(watch.owns(proc, game))
            self.assertFalse(watch.owns(proc, root / "other.exe"))
            for wrong in (dict(pid=127), dict(mods=["mgmp.dll"]), dict(birth=str(steam_launch.TICKS))):
                self.assertFalse(watch.owns(dict(proc, **wrong), game))
            for bad in (event[:-8], event + event, event + line(46, added),
                        event.replace(b"686060", b"111111"),
                        event.replace(b"ActionID 11]", b"ActionID 12]", 1),
                        event.replace(b"CreatingProcess", b"Waiting")):
                self.assertFalse(steam_launch.attributed(bad, started, proc))
            self.assertFalse(steam_launch.attributed(event, started - 30, proc))
            console.write_bytes(b"")
            self.assertFalse(watch.owns(proc, game))

    def test_other_steam_session_is_evidence_only(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            (root / "logs").mkdir()
            path = root / "logs/console_log.txt"
            path.touch()
            watch = steam_launch.Launch(root)
            stamp = time.strftime("[%Y-%m-%d %H:%M:%S] ", time.localtime(watch.started))
            line = stamp + "GameAction [AppID 686060, ActionID 17] : LaunchApp "
            phase = line + "changed task to "
            start = phase + "CheckShaderDepotManifest\n"
            task = phase + "KickingOtherSession with private\n"
            wait = line + "waiting for user response to KickingOtherSession private\n"
            log = (start + task + wait).encode()
            for bad in (start + task, start + wait, start + wait + task, start + task + wait + start,
                        start + task + wait.replace("17]", "18]"), start + task + wait + phase + "Completed",
                        start + task + wait + phase + "CreatingProcess",
                        start + task + wait + stamp + 'Game process added : AppID 686060 "private", ProcID 73,'):
                self.assertFalse(steam_launch.session_conflict(bad.encode(), watch.started))
            self.assertFalse(steam_launch.session_conflict(log, watch.started+10))
            path.write_bytes(log)
            self.assertTrue(watch.conflict())
            run = object.__new__(lab.Lab)
            run.report = dict(checks=[])
            with patch.object(lab, "processes", return_value=[]) as calls, \
                    patch.object(lab.time, "monotonic", side_effect=[0, 1, 76]), patch.object(lab.time, "sleep"):
                with self.assertRaisesRegex(lab.Stop, "steam_other_session_prompt") as stopped:
                    run.retire_late_launch(watch)
                self.assertEqual(stopped.exception.status, "BLOCKED")
                calls.assert_called_once_with()
            self.assertEqual(run.report["checks"], ["steam_launch_timeout", "no_game_during_cleanup"])
            self.assertNotIn("private", json.dumps(run.report))
            # This launch may not reuse a previous attempt or a rotated file.
            self.assertFalse(steam_launch.Launch(root).conflict())
            path.rename(root / "old")
            path.write_bytes(log)
            self.assertFalse(watch.conflict())

    def test_late_close_is_bounded_and_requires_unique_match(self):
        run = object.__new__(lab.Lab)
        run.game = Path("Mewgenics.exe")
        run.report = dict(checks=[])
        proc = dict(pid=17, birth="19", exe=str(run.game), mods=[])
        watch = unittest.mock.Mock()
        watch.owns.return_value = True
        with patch.object(lab, "processes", side_effect=[[proc], [dict(late_close=True)], []]) as calls, \
                patch.object(lab.time, "sleep"):
            run.retire_late_launch(watch)
            watch.owns.assert_called_once_with(proc, run.game)
            self.assertEqual(calls.call_args_list[1].kwargs, dict(close=proc, steam_parent=watch.steam))
            self.assertIn("late_steam_game_closed", run.report["checks"])
        for ambiguous in ([proc, proc], [dict(proc, mods=["mgmp.dll"])], [dict(proc, exe="other.exe")]):
            with patch.object(lab, "processes", return_value=ambiguous) as calls:
                run.retire_late_launch(watch)
                calls.assert_called_once_with()
        with patch.object(lab, "processes", return_value=[proc]) as calls, \
                patch.object(lab.time, "monotonic", side_effect=[0, 1, 76]), patch.object(lab.time, "sleep"):
            watch.owns.return_value = False
            run.retire_late_launch(watch)
            calls.assert_called_once_with()
            self.assertIn("late_steam_close_unconfirmed", run.report["checks"])

    def test_only_recognize_exact_client(self):
        game = Path("game/Mewgenics.exe")
        folder = Path("unique/host")
        c = dict(pid=12, birth="17", exe=str(game), mods=[str(folder / "mgmp.dll")])
        self.assertTrue(lab.matching(c, game, folder))
        self.assertFalse(lab.matching(c, game, folder / "another"))
        self.assertFalse(lab.matching(dict(c, mods=[]), game, folder))
        self.assertFalse(lab.matching(dict(c, mods=c["mods"] * 2), game, folder))
        self.assertTrue(lab.processes_match([c], {"host": c}))
        self.assertFalse(lab.processes_match([dict(c, birth="18")], {"host": c}))
        self.assertFalse(lab.processes_match([c, dict(c, pid=13)], {"host": c}))

    def test_existing_process_never_launched_or_closed(self):
        with tempfile.TemporaryDirectory() as temp, patch.object(lab, "RESULTS", Path(temp)), \
                patch.object(lab.subprocess, "check_output", return_value=b"fixture"), \
                patch.object(lab, "processes", return_value=[dict(pid=9)]) as ps, \
                patch.object(lab, "run") as runner:
            lab_run = lab.Lab("pair", Path(temp))
            result = lab_run.execute()
            self.assertEqual(result["status"], "BLOCKED")
            self.assertEqual(result["battles"], 0)
            self.assertNotIn(temp, json.dumps(result))
            runner.assert_not_called()
            if lab.os.name == "nt":
                ps.assert_called_once_with()

    def test_loader_overrides_rejected(self):
        with patch.dict(lab.os.environ, MGMP_DLL="unexpected"):
            with self.assertRaisesRegex(lab.Stop, "loader_override"):
                lab.environment()


if __name__ == "__main__":
    unittest.main()
