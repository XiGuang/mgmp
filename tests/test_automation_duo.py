"""Script-level tests. No real client is ever launched by this test."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch, Mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from automation import duo, lab, mixed

BIN = PEER = None
if __name__ == "__main__" and len(sys.argv) == 3:
    BIN, PEER = (Path(sys.argv.pop(1)).resolve() for _ in range(2))


def private(*identities):
    return dict(state=dict(scene="House", home_source="last_lab_save", connected=False,
                           switching=False, scene_controllable=True, role="solo", local=dict(ids=[])),
                data=dict(cats=[dict(id=i, identity=u) for i, u in enumerate(identities, 1)]))


class DuoTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.enterContext(patch.object(lab, "RESULTS", self.root))
        self.enterContext(patch.object(lab.subprocess, "check_output", return_value=b"test"))

    def test_disjoint_selection_does_not_compare_local_keys(self):
        mirrored = private(30, 70, 1, 4)
        chosen = duo.choose(mirrored, mirrored)
        self.assertEqual(chosen["host"], [(1, 30), (2, 70)])
        self.assertEqual(chosen["guest"], [(3, 1), (4, 4)])
        chosen = duo.choose(mirrored, private(30, 70))
        self.assertEqual(chosen["host"], [(3, 1), (4, 4)])
        self.assertEqual(chosen["guest"], [(1, 30), (2, 70)])
        with self.assertRaisesRegex(lab.Stop, "need_four"):
            duo.choose(private(30, 70), private(30, 4))
        for ids in ((True, 70), (2, 2), (0, 1), (1,), (1, -7)):
            with self.assertRaisesRegex(lab.Stop, "ambiguous_residents"):
                duo.choose(mirrored, private(*ids))
        del mirrored["state"]["local"]
        with self.assertRaisesRegex(lab.Stop, "private_home_required"):
            duo.choose(mirrored, mirrored)
        mirrored["state"]["local"] = dict(ids=[1])
        with self.assertRaisesRegex(lab.Stop, "private_home_required"):
            duo.choose(mirrored, mirrored)

    def test_reject_ownership_change_even_when_ids_match(self):
        roster = duo.choose(private(10, 20), private(30, 40))
        view = dict(state=dict(role="guest", connected=True, stage="home", run="4",
                               local=dict(ids=[2, 1]), remote=dict(ids=[1, 2]), battle={}),
                    data=dict(party=[dict(id=i, identity=u, owner=k)
                                     for k in duo.SIDES for i, u in roster[k]]))
        duo.verify_party(view, "guest", roster)
        for side, run in (("host", "4"), ("guest", "2")):
            with self.assertRaisesRegex(lab.Stop, "session_changed"):
                duo.verify_session({side: view}, run)
        view["data"]["party"][0]["owner"] = "guest"
        with self.assertRaisesRegex(lab.Stop, "owner_or_identity"):
            duo.verify_party(view, "guest", roster)
        view["data"]["party"][0]["unavailable"] = True
        with self.assertRaisesRegex(lab.Stop, "unobserved_identity"):
            duo.verify_party(view, "guest", roster)

    def test_refuse_config_before_launch(self):
        bad = self.root / "bad.json"
        for raw in ('{}', '{"version":1,"version":2}', 'null', 'x' * 4097,
                    duo.DEFAULT.read_text().replace('"alley"', '"nonexistent"'),
                    duo.DEFAULT.read_text().replace('1,', 'true,'),
                    duo.DEFAULT.read_text().replace('{', '{"path":"private",')):
            bad.write_text(raw)
            with patch.object(duo.Duo, "start") as launch:
                result = duo.Duo("real", bad).execute()
                self.assertEqual(result["status"], "BLOCKED")
                self.assertNotIn("private", json.dumps(result))
                launch.assert_not_called()

    def test_real_never_falls_back_or_acts_before_second_launch(self):
        run = duo.Duo("real")
        run.port = 35210
        self.assertNotEqual(run.keys["host"], run.keys["guest"])
        for role in duo.SIDES:
            profile = run.profile(role)
            self.assertEqual(profile["net"]["role"], "off")
            self.assertTrue(profile["net"]["loopback_only"])
            self.assertTrue(profile["debug"]["desync_halt"])
            self.assertEqual(profile["debug"]["control_key"], run.keys[role])
        with patch.object(run, "prepare"), patch.object(run, "launch", side_effect=[
                None, lab.Stop("loader_rejected_duplicate")]), patch.object(lab, "control") as act, \
                patch.object(duo, "Fixture") as fixture:
            result = run.execute()
        self.assertEqual(result["status"], "BLOCKED")
        fixture.assert_not_called()
        act.assert_not_called()

    def test_source_is_not_interchangeable(self):
        r = dict(ok=True, mode="live", state=dict(schema=1, build=lab.BUILD, pid=7, source="fixture"))
        with patch.object(lab, "run", return_value=subprocess.CompletedProcess([], 0, json.dumps(r))):
            lab.snapshot(self.root, 7, source="fixture")
            with self.assertRaisesRegex(lab.Stop, "observer_mismatch"):
                lab.snapshot(self.root, 7)
            with self.assertRaisesRegex(lab.Stop, "observer_mismatch"):
                lab.snapshot(self.root, 8, source="fixture")

    def test_cleanup_on_partial_start_and_partial_cleanup_failure(self):
        for failed_close in (False, True):
            a, b = Mock(), Mock()
            a.start.return_value = 12345
            a.p.pid = 1
            b.start.side_effect = lab.Stop("fixture_start_timeout")
            if failed_close:
                b.close.side_effect = lab.Stop("fixture_cleanup_failed", "FAIL")
            with patch.object(duo, "Fixture", side_effect=[a, b]):
                result = duo.Duo("fixture").execute()
            self.assertEqual(result["status"], "FAIL" if failed_close else "BLOCKED")
            a.close.assert_called_once()
            b.close.assert_called_once()

    def test_mixed_requires_both_refusals_and_no_acceptance(self):
        local = "1 0000 SESSION   !! refusing peer 1: different Mewgenics build (0123456789abcdef vs 0123456789abcdee)"
        peer = local.replace("refusing peer 1:", "peer 1 refused us:") + " (dropping peer, host stays up)"
        mixed.refusal_evidence([local, peer])
        for lines in ([peer], [local, local], [local.replace("abcdee", "abcdef")], [],
                      [local, "3 0000 SESSION  handshake complete -- host"],
                      [local, "4 0000 SESSION peer 1 'private' accepted (proto 7)"],
                      [local, "4 0000 EXCEPTION test"], [local, "5 0000 LOCKSTEP !! HALT"]):
            with self.assertRaises(lab.Stop):
                mixed.refusal_evidence(lines)
        reply = dict(ok=False, result="failed", reason="build_incompatible", dispatched=True, replayed=False)
        mixed.refused(reply)
        for bad in (dict(ok=True), dict(reason="resources_incompatible"), dict(result="timeout"),
                    dict(replayed=True), dict(dispatched=False)):
            with self.assertRaises(lab.Stop):
                mixed.refused(dict(reply, **bad))

    @unittest.skipUnless(BIN, "provide both fixture binaries")
    def test_cli_only_loopback(self):
        build = BIN.parents[1]
        self.assertEqual(build / "tests/Release/test_ctl_observer.exe", PEER)
        for direct in (False, True):
            with self.subTest(direct=direct):
                run = duo.Duo("fixture", direct=direct, build=build)
                with patch.object(lab, "installed", side_effect=AssertionError), \
                        patch.object(lab, "profiles", side_effect=AssertionError):
                    result = run.execute()
                self.assertEqual(result["status"], "PASS", result)
                self.assertEqual(result["mode"], "simulated_pair")
                self.assertEqual(result["host_actions"], 5 if direct else 6)
                self.assertEqual(result["guest_actions"], result["host_actions"])
                self.assertEqual(result["dispatched_actions"], result["player_actions"])
                self.assertEqual(result["battles"], 0)
                self.assertIn("same_agreed_route", result["checks"])
                self.assertEqual("proposal_received" in result["checks"], not direct)
                self.assertEqual("direct_chapter" in result["checks"], direct)
                self.assertEqual(result, json.loads((run.root / "report.json").read_bytes()))
                for value in (*run.keys.values(), str(run.root), "Mochi", "Bean", '"pid"', '"run"', '"identity"'):
                    self.assertNotIn(value, json.dumps(result))
                self.assertTrue(all(f.p.poll() == 0 for f in run.fixtures.values()))


if __name__ == "__main__":
    unittest.main()
