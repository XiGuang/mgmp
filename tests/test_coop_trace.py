"""Small, synthetic traces only. No access to a real account, log or save."""
from contextlib import redirect_stdout
import io
import json
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from coop_trace import analyze, report


def parse(*messages):
    entries = [f"{i:06} 0000 {message}\n" for i, message in enumerate(messages, start=1)]
    return analyze(["version: P47-R1\n", *entries])["sessions"]


class TraceTests(unittest.TestCase):
    def test_departure_evidence_is_bounded_and_scoped(self):
        detail = ("BOX gear reject cause=fields dest=2 slot=31 sources=15 remaining=2 "
                  "diff=4 also=32 grants=2 used=1 fresh=1")
        a, b = parse(detail, detail.replace("diff=4", "diff=8"),
                     "BOX local gear check failed before publication: private",
                     "NET closed: ok", "SESSION handshake complete -- guest")
        self.assertEqual(a["gear_rejection"], dict(cause="fields", dest=2, slot=31, sources=15,
                         remaining=2, diff=4, also=32, grants=2, used=1, fresh=True))
        self.assertIs(a["gear_rejection"]["fresh"], True)
        self.assertEqual(a["issues"], {"departure_gear_rejected": 1})
        self.assertIsNone(b["gear_rejection"])
        with redirect_stdout(io.StringIO()) as stream:
            report(dict(version="test", entries=5, sessions=[a, b]))
        self.assertIn("gear rejected (fields)", stream.getvalue())
        self.assertNotIn("private", stream.getvalue())
        for invalid in (detail + " name=private", detail.replace("fields", "private"),
                        detail.replace("dest=2", "dest=0"), detail.replace("31", "32"),
                        detail.replace("15", "16"), detail.replace("remaining=2", "remaining=4294967296"),
                        detail.replace("4 ", "256 "), detail.replace("also=32", "also=256"),
                        detail.replace("grants=2", "grants=57"), detail.replace("used=1", "used=3"),
                        detail.replace("fresh=1", "fresh=2")):
            with self.subTest(invalid=invalid):
                s, = parse(invalid)
                self.assertIsNone(s["gear_rejection"])
                self.assertIn("departure_gear_rejected", s["issues"])
                self.assertNotIn("private", json.dumps(s))

    def test_departure_wear_evidence(self):
        line = ("BOX gear reject cause=condition dest=0 slot=0 sources=4 remaining=1 "
                "diff=128 also=0 grants=0 used=0 fresh=0")
        complete = line + " wear_from=255 wear_to=0 same_slot=1"
        old, = parse(line)
        self.assertNotIn("wear_from", old["gear_rejection"])
        current, = parse(complete)
        self.assertEqual(current["gear_rejection"],
                         dict(old["gear_rejection"], wear_from=255, wear_to=0, same_slot=True))
        with redirect_stdout(io.StringIO()) as stream:
            report(dict(version="test", entries=1, sessions=[current]))
        self.assertIn("condition 255 -> 0 same_slot=True", stream.getvalue())
        bag, = parse(complete.replace("dest=0", "dest=2").replace("same_slot=1", "same_slot=0"))
        self.assertIs(bag["gear_rejection"]["same_slot"], False)
        for invalid in (complete + " name=private", complete.split(" same_slot")[0],
                        complete.replace("dest=0", "dest=2"), complete.replace("sources=4", "sources=2"),
                        complete.replace("remaining=1", "remaining=2"), complete.replace("255", "256"),
                        complete.replace("to=0", "to=255"), complete.replace("slot=1", "slot=2"),
                        complete.replace("condition", "fields"), complete.replace("128", "4")):
            with self.subTest(invalid=invalid):
                result, = parse(invalid)
                self.assertIsNone(result["gear_rejection"])
                self.assertIn("departure_gear_rejected", result["issues"])

    def test_suspension_and_retry(self):
        a, b = parse(
            "SESSION handshake complete -- host",
            "RESUME joint start secured slot=1 gen=1",
            "RESUME checkpoint confirmed gen=2 id=abcd target=1",
            "RESUME opening observed gen=2 hash=abc123",
            "RESUME vote cancelled ticket=1 reason=declined or expired",
            "RESUME joint retry ticket=2 gen=2",
            "RESUME opening verified gen=2 hash=abc123",
            "RESUME joint suspend ticket=3 gen=2",
            "STEAM peer closed the current session (Bye)",
            "NET closed: 7 sent / 6 received / 0 dropped",
            "SESSION Steam join requested",
            "RESUME selected gen=1 fallback=1 image=abcdef",
            "RESUME both maps ready gen=1 attempt=0 auto_entry=0",
            "RESUME reopened review picks=4 approvals=3 applied=2, no campaign writes",
            "RESUME both settlements verified, slot unlocked")
        self.assertEqual((a["checkpoints"], a["generation"], a["suspends"], a["retries"],
                          a["cancelled_votes"], a["opening_samples"], a["opening_checks"]), (2, 2, 1, 1, 1, 1, 1))
        self.assertEqual((b["generation"], b["continuations"], b["fallbacks"], b["resumed_reviews"],
                          b["prior_picks"], b["prior_payments"]), (1, 1, 1, 1, 4, 1))
        self.assertTrue(b["unlocked"] and b["returned"])
        self.assertFalse(a["issues"] or b["issues"])
        self.assertNotIn("abc", json.dumps([a, b]))

    def test_resume_issues_and_privacy(self):
        s, = parse("RESUME !! opening mismatch gen=3 expected=abcd observed=1337",
                   "RESUME suspended stage=7 reason=Partner disconnected. private-name",
                   "RESUME suspended stage=9 reason=Checkpoint timed out. 76561199999999999",
                   "RESUME suspended stage=9 reason=Invalid adventure. C:/private/user.sav",
                   "RESUME !! opening mismatch gen=3 expected=abcd observed=1111")
        self.assertEqual(s["issues"], {"opening_mismatch": 1, "resume_disconnect": 2,
                                        "resume_timeout": 3, "resume_interrupted": 4})
        for private in ("private", "abcd", "1337", "7656119", "user.sav"):
            self.assertNotIn(private, json.dumps(s))

    def test_solo_to_lobby(self):
        s, = parse("SOLO lab checkpoint saved with verified backup",
                   "SOLO attached current home slot=2 test=1 without reload",
                   "PROGRESS shared clear alley", "PROGRESS shared visit caves",
                   "PROGRESS local unlock Thief", "SOLO !! private account data")
        self.assertEqual((s["solo_checkpoints"], s["attached_homes"], s["shared_clears"], s["shared_visits"]),
                         (1, 1, 1, 1))
        self.assertEqual(s["issues"]["solo_save_warning"], 6)
        for private in ("slot=2", "private account", "Thief", "alley"):
            self.assertNotIn(private, json.dumps(s))

    def test_private_home(self):
        s, = parse("BOX local revision=3 count=2 day=12",
                   "EXPEDITION <- Loadout hash=abcdef",
                   "BOX both maps loaded; shared simulation enabled",
                   "BOX carried serial=2 owner=1 absent at node boundary",
                   "EXPEDITION Own house ready. Put two cats in the adventure box.")
        self.assertEqual(s["transfers"], {"<-Loadout": 1})
        self.assertEqual((s["box_updates"], s["joint_maps"], s["exhausted"], s["home_returns"]), (1, 1, 1, 1))
        self.assertNotIn("abcdef", json.dumps(s))

    def test_multiple_departures_and_short_picker(self):
        first = "run=1234abcd1234abcd side=guest tick=3"
        second = "run=80000000badc0ffe side=guest tick=6"
        s, = parse(
            f"ROUTE preview {first} stage=StorageItems",
            f"ROUTE before-start {first} callback=1 preview=StorageItems@3 act=attached map=unobserved",
            f"ROUTE after-start {first} callback=1 preview=StorageItems@3 act=unobserved map=attached",
            f"ROUTE verified {first} callbacks=1 last=StorageItems act_seen=observed route=desert.gon",
            f"ROUTE after-start {second} callback=1 preview=StorageItems@4 act=unobserved map=attached",
            f"ROUTE verified {second} callbacks=1 last=StorageItems act_seen=unobserved route=data/maps/alley.gon")
        a, b = s["departures"]
        self.assertEqual((a["last_preview"], a["act_seen"], a["entries"], a["callbacks"], a["verified_route"]),
                         ("StorageItems", "observed", 1, 1, "desert.gon"))
        self.assertEqual((b["act_seen"], b["callbacks"], b["verified_route"]), ("unobserved", 1, "alley.gon"))
        self.assertEqual((b["agreed_route"], b["difficulty_preference"]), ("", None))
        self.assertFalse(s["issues"])
        self.assertNotIn("1234abcd", json.dumps(s))

    def test_route_agreement_and_native_verification(self):
        first = "run=1234abcd1234abcd side=guest tick=3"
        second = "run=80000000badc0ffe side=guest tick=6"
        s, = parse(
            f"ROUTE agreed {first} round=2 act=2 preference=3",
            f"ROUTE preview {first} stage=ActSelection",
            f"ROUTE verified {first} callbacks=1 last=ActSelection act_seen=observed route=data/maps/desert.gon",
            f"ROUTE agreed {second} round=1 act=1 preference=0")
        a, b = s["departures"]
        self.assertEqual((a["agreed_route"], a["difficulty_preference"], a["verified_route"]),
                         ("desert.gon", 3, "desert.gon"))
        self.assertEqual((b["agreed_route"], b["difficulty_preference"], b["verified_route"]),
                         ("alley.gon", 0, ""))
        self.assertEqual((b["last_preview"], b["act_seen"], b["callbacks"]), ("unobserved", "unobserved", 0))
        self.assertFalse(s["issues"])
        output = io.StringIO()
        with redirect_stdout(output):
            report({"version": "P57-R1", "entries": 4, "sessions": [s]})
        self.assertIn("agreed route=desert.gon difficulty preference=3 verified route=desert.gon", output.getvalue())
        self.assertIn("agreed route=alley.gon difficulty preference=0 verified route=-", output.getvalue())
        for private in ("1234abcd", "badc0ffe", "data/maps"):
            self.assertNotIn(private, json.dumps(s) + output.getvalue())

    def test_unverified_agreement_and_route_mismatch(self):
        header = "run=aaaabbbbccccdddd side=host tick=12"
        s, = parse(
            f"ROUTE agreed {header} round=0 act=1 preference=0",
            f"ROUTE agreed {header} round=1 act=4 preference=1",
            f"ROUTE agreed {header} round=1 act=3 preference=4",
            f"ROUTE agreed {header} round=1 act=3 preference=1",
            f"ROUTE agreed {header} round=2 act=1 preference=2 room=private",
            "ROUTE actual chapter rejected act=3 actual=private/custom.gon",
            "EXPEDITION Chosen chapter differs from the agreed route. Originals preserved.")
        run, = s["departures"]
        self.assertEqual((run["first"], run["agreed_route"], run["difficulty_preference"], run["verified_route"]),
                         (4, "lab.gon", 1, ""))
        self.assertTrue(s["preserved"])
        self.assertEqual(s["issues"], {"route_mismatch": 7})
        self.assertNotIn("private", json.dumps(s))
        legacy, = parse("EXPEDITION Select the same starting route.")
        self.assertEqual(legacy["issues"], {"route_mismatch": 1})

    def test_departure_evidence_only(self):
        header = "run=aaaabbbbccccdddd side=host tick=12"
        s, = parse(
            f"ROUTE preview {header} stage=ActSelection",
            f"ROUTE before-start {header} callback=1 preview=ActSelection@11 act=suspended map=unobserved",
            f"ROUTE after-start {header} callback=2 preview=ActSelection@11 act=unobserved map=attached",
            f"ROUTE verified {header} callbacks=2 last=ActSelection act_seen=observed route=private-user/custom.gon",
            f"ROUTE verified {header} callbacks=9 last=secret act_seen=observed route=lab.gon")
        run, = s["departures"]
        self.assertEqual((run["verified_route"], run["callbacks"]), ("other", 2))
        self.assertEqual(s["issues"], {"multiple_start_callbacks": 3})
        output = io.StringIO()
        with redirect_stdout(output):
            report({"version": "P56-R6", "entries": 5, "sessions": [s]})
        self.assertIn("ActSelection=observed", output.getvalue())
        self.assertIn("callbacks returned=2", output.getvalue())
        for private in ("aaaabbbb", "private-user", "custom.gon", "secret"):
            self.assertNotIn(private, json.dumps(s) + output.getvalue())

    def test_departure_before_interruption(self):
        s, = parse("ROUTE before-start run=eeeeffff11112222 side=host tick=2 callback=1 "
                   "preview=unobserved@0 act=unobserved map=unobserved")
        run, = s["departures"]
        self.assertEqual((run["entries"], run["callbacks"], run["act_seen"], run["verified_route"]),
                         (1, 0, "unobserved", ""))
        self.assertFalse(s["issues"])

    def test_lab007_rejection_and_peer_cancel(self):
        header = "run=aaaabbbbccccdddd side=host tick=12"
        host, guest = parse(
            f"ROUTE agreed {header} round=1 act=1 preference=0",
            f"ROUTE preview {header} stage=StorageItems",
            "EXPEDITION <- Preview hash=private",
            "EXPEDITION Partner cancelled. Original preserved.",
            "NET closed: 45 sent / 45 received / 0 dropped",
            "SESSION Steam join requested",
            "BOX local gear check failed before publication: Cannot verify departure gear against private",
            "EXPEDITION Cannot verify departure gear against your home inventory. Original preserved.")
        self.assertEqual(host["issues"], {"cancelled_during_departure": 4})
        self.assertEqual(guest["issues"], {"departure_gear_rejected": 7})
        self.assertTrue(host["preserved"] and guest["preserved"])
        self.assertNotIn("private", json.dumps([host, guest]))
        only, = parse("EXPEDITION Cannot verify departure gear against your home inventory. Original preserved.")
        self.assertEqual(only["issues"], {"departure_gear_rejected": 1})

    def test_departure_cancel_boundaries(self):
        preview = "ROUTE preview run=aaaabbbbccccdddd side=guest tick=5 stage=StorageItems"
        cancel = "EXPEDITION Partner cancelled. Original preserved."
        for end in ("BOX both maps loaded", "EXPEDITION Own house ready.", "EXPEDITION Party verified."):
            s, = parse(preview, end, cancel)
            self.assertNotIn("cancelled_during_departure", s["issues"])
        a, b = parse(preview, "NET closed:", "SESSION Steam join requested", cancel)
        self.assertFalse(a["issues"] or b["issues"])
        start, = parse("BOX private start rejected bytes=100 reason=personal-data")
        self.assertEqual(start["issues"], {"private_start_rejected": 1})
        self.assertNotIn("personal-data", json.dumps(start))

    def test_return_delivery(self):
        s, = parse(
            "EXPEDITION Party verified.",
            "INVSYNC -> inventory 77 (event preview)",
            "INVSYNC <- inventory 77 3/3 buckets applied (post-event map refresh)",
            "EXPEDITION Checking the final checkpoint with the other player.",
            "EXPEDITION -> Return hash=abc pick=0",
            "EXPEDITION -> Return hash=abc pick=0",
            "EXPEDITION <- Prepared hash=fff pick=0",
            "EXPEDITION local reward gold=5 food=7 progress=8 partial=1",
            "EXPEDITION Partner cancelled. Original preserved.",
        )
        self.assertEqual(s["transfers"], {"->Return": 2, "<-Prepared": 1})
        self.assertEqual((s["review_start"], s["event_pushes"], s["map_applies"], s["progress"]), (4, 1, 1, 8))
        self.assertEqual(s["issues"], {"partial_progress": 8, "cancelled_before_review": 9})

    def test_menu_disconnect(self):
        first, second = parse(
            "CRASH handler armed -- first-chance ring",
            "EXCEPT first-chance throw code E06D7363",
            "SESSION handshake complete -- host",
            "STEAM peer closed the current session (Bye)",
            "EXPEDITION Disconnected or out of sync. Originals preserved.",
            "SESSION !! Partner disconnected. Original preserved. Start a new session.",
            "LOCKSTEP done: 0 sent, 0 applied, 0 still pending, 0 desync(s) and NO TURN HASH WAS EVER COMPARED",
            "NODEHASH done: 0 sent and NOTHING WAS EVER COMPARED",
            "NET closed: 3 sent / 3 received / 0 dropped",
            "SESSION Steam join requested",
            "NET closed: 0 sent / 0 received / 0 dropped",
            "SESSION !! failed: The host declined your request.",
        )
        self.assertTrue(first["preserved"] and first["bye"] and second["declined"])
        self.assertFalse(first["issues"] or second["issues"] or first["agreed"] or second["ready"])

    def test_game(self):
        s, = parse(
            "STEAM opening session unavailable mode=friend role=guest result=35 state=5 end=5003",
            "STEAM opening packet queued after Steam session restart",
            "SESSION handshake complete -- client",
            "EXPEDITION selection queued attempt=2 records=400+480 bytes",
            "EXPEDITION Host received your cats. Waiting for party assembly.",
            "EXPEDITION Temporary house ready. Send these four cats together on one adventure.",
            "EXPEDITION Party verified. Return home together to review the result.",
            "NODEHASH first node 0: checking 256-bit map seed abcd",
            "NODEHASH node abc at node entry AGREES with peer 0 (rng+history+cats+inventory)",
            "LOCKSTEP turn 0 hash rng=123 state=987 queue=0 chars=12/12 battle=abcd",
            "LOCKSTEP turn 0 AGREES with peer 0 (rng+queue+state)",
            "EXPEDITION Return verified. Review equipment and rewards.",
            "EXPEDITION Test copy saved once. Backup in mgmp-lab/<account>/mgmp_backups.",
            "NET closed: 42 sent / 52 received / 0 dropped",
        )
        self.assertEqual(s["sdk_retries"], 1)
        self.assertTrue(s["acknowledged"] and s["house"] and s["departed"] and s["map_seed"])
        self.assertEqual(s["offers"], 2)
        self.assertEqual(s["saved"], "lab")
        self.assertTrue(s["returned"] and not s["issues"])
        for k in ("battles", "turns", "agreed", "full_state", "node_checks"):
            self.assertEqual(s[k], 1)

    def test_review_first_anomaly(self):
        s, = parse(
            "NODEHASH !! MISMATCH at node entry of node 0",
            "NODEHASH !! MISMATCH at node entry of node 4",
            "LOCKSTEP !! HALT at turn 1: hash mismatch",
            "INVSYNC <- inventory 123 2/3 buckets applied -- INCOMPLETE",
            "EXPEDITION No pre-return outfit for party member 1",
            "EXPEDITION Settlement verification failed. No slot changed.",
            "STEAM send failed mode=friend role=host result=35 state=5 end=5003",
            "LOCKSTEP done: 1 sent, 0 applied, 2 still pending, 1 desync(s)",
            "NET closed: 3 sent / 3 received / 10 dropped",
            "CRASH ==== unhandled exception -- the process is going down ====",
        )
        self.assertEqual(s["node_disagreements"], 2)
        self.assertEqual(s["issues"]["node_mismatch"], 1)
        self.assertEqual(s["pending"], 2)
        self.assertEqual(s["dropped"], 10)
        for code in ("battle_halt", "invsync_warning", "missing_gear_hint", "expedition_warning",
                     "steam_failure_35_5_5003", "unhandled_exception", "summary_desync(s)"):
            self.assertIn(code, s["issues"])

    def test_wait_and_privacy(self):
        s, = parse(
            "EXPEDITION Selection locked. Waiting for the other player.",
            "EXPEDITION Selection delivery timed out. Original preserved.",
            "NET closed: 1 sent / 0 received / 0 dropped",
            "SAVEFILE !! path C:/private/76561199999999999/slot.sav",
            "SESSION !! failed: 127.0.0.1 name=PrivatePlayer room=secret_code",
        )
        self.assertIn("closed_before_house", s["issues"])
        self.assertIn("expedition_timeout", s["issues"])
        for private in ("private", "765611", "127.0.0", "PrivatePlayer", "secret_code", "slot.sav"):
            self.assertNotIn(private, json.dumps(s))
        self.assertFalse(analyze(["unrelated text"])["sessions"])


if __name__ == "__main__":
    unittest.main()
