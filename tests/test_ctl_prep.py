"""Exercise preparation through both public lab pipes, with fixture buttons."""
from pathlib import Path
import json
import subprocess
import sys
import unittest

import test_ctl_live as live

if __name__ == "__main__":
    live.CLI, live.SERVER = (Path(sys.argv.pop(1)).resolve() for _ in range(2))


@unittest.skipUnless(live.SERVER, "provide mgmp_ctl and the observer fixture executable")
class Preparation(unittest.TestCase):
    setUp = live.LiveReader.setUp
    check_empty = live.LiveReader.check_empty
    server = live.LiveReader.server
    drive = live.LiveReader.drive
    query = live.LiveReader.query
    control = live.LiveReader.control
    pack = live.LiveReader.pack

    def test_unwatched_box_requires_four_readable_empty_slots(self):
        # LAB-008. The first placement hook hasn't run in a fresh game.
        for variant in ("", "-missing", "-link", "-ambiguous", "-capacity", "-slots",
                        "-destroyed", "-occupied"):
            with self.subTest(variant=variant):
                p, _ = self.server("control-fresh" + variant)
                self.control(p, 1, "game play")
                self.control(p, 2, "game load-lab")
                snapshot = self.query(p, "snapshot")
                self.assertEqual(len(snapshot["data"]["cats"]), 2)
                if variant:
                    self.assertNotIn("local", snapshot["state"])
                    continue
                self.assertEqual(snapshot["state"].get("local"), {"ids": []})
                self.assertEqual(snapshot["data"]["party"], [])
                self.control(p, 3, "box add", cat=1)
                self.assertEqual(self.query(p, "snapshot")["state"]["local"]["ids"], [1])

    def prepared(self):
        p, _ = self.server("control")
        self.pack(p)
        self.control(p, 5, "adventure prepare")
        return p

    def test_duplicate_class_fields(self):
        p = self.prepared()
        raw = '{"id":6,"command":"class select","cat":1,"job":"Medic","job":"Fighter"}\n'
        r = subprocess.run([live.CLI, '--control', '--pid', str(p.pid), '--json', '--batch'],
                           cwd=self.root, input=raw, text=True, timeout=5, capture_output=True,
                           env=dict(self.env, MGMP_LAB_KEY=self.env['MGMP_FIXTURE_KEY']))
        self.assertEqual(r.returncode, 1)
        self.assertEqual(json.loads(r.stdout)['reason'], 'invalid_request')
        self.assertIsNone(self.query(p, "prep inspect")["data"]["entries"][0]["assigned_to"])

    def test_launch_requires_observed_class_confirmation_and_fresh_edge(self):
        for profile, result, reason in [
            ("control", "success", "native_start_returned"),
            ("control-launch-act", "success", "chapter_page_observed"),
            ("control-launch-repeat", "failed", "multiple_starts"),
            ("control-launch-prompt", "failed", "unexpected_prompt"),
            ("control-launch-ignore", "timeout", "deadline"),
        ]:
            with self.subTest(profile=profile):
                p, _ = self.server(profile)
                self.pack(p)
                self.control(p, 5, "adventure prepare")
                self.control(p, 6, "adventure launch", "refused")
                self.control(p, 7, "class select", cat=1, job="Fighter")
                self.control(p, 8, "prep focus", cat=2)
                self.control(p, 9, "class select", cat=2, job="Medic")
                self.control(p, 10, "class confirm")
                self.control(p, 11, "adventure launch", "refused", act="alley")
                r = self.control(p, 11, "adventure launch", result, timeout_ms=600)
                self.assertEqual(r["reason"], reason)
                self.assertTrue(r["dispatched"])
                self.assertTrue(self.control(p, 11, "adventure launch", result)["replayed"])
                self.control(p, 12, "adventure launch", "refused")
                state = self.query(p, "status")["state"]
                if profile == "control":
                    self.assertEqual(state["scene"], "Map")
                    self.assertEqual(state["last_start"]["sequence"], 1)
                    self.assertIn("after_ms", state["last_start"])
                if profile == "control-launch-act":
                    self.assertEqual(state["scene"], "ActSelection")
                    self.assertNotIn("last_start", state)

    def test_classes_and_focus(self):
        p = self.prepared()
        choose = dict(cat=1, job="Fighter")
        for bad in [dict(cat=1), dict(cat=1, job=True), dict(cat=1, job="Colorless"),
                    dict(cat=1, job="Cleric"), dict(cat=1, job="Fighter\0"),
                    dict(cat=1, job=1), dict(**choose, force=True)]:
            self.control(p, 6, "class select", "refused", **bad)
        self.control(p, 6, "prep focus", "refused", **choose)
        self.control(p, 6, "class confirm", "refused", cat=1)
        for n, (cmd, reason, args) in enumerate([
            ("class confirm", "unassigned_class", {}),
            ("class select", "wrong_focus", dict(cat=2, job="Medic")),
            ("class select", "class_unavailable", dict(cat=1, job="Mage")),
            ("prep focus", "not_local_cat", dict(cat=3)),
            ("prep focus", "already_focused", dict(cat=1)),
        ], 6):
            r = self.control(p, n, cmd, "refused", **args)
            self.assertEqual(r["reason"], reason)
            self.assertFalse(r["dispatched"])
        r = self.control(p, 11, "class select", **choose)
        self.assertEqual(r["reason"], "class_observed")
        self.assertTrue(self.control(p, 11, "class select", **choose)["replayed"])
        self.control(p, 11, "class select", "refused", cat=1, job="Medic")
        self.control(p, 12, "class select", "refused", **choose)
        self.assertEqual(self.control(p, 13, "prep focus", cat=2)["reason"], "focus_observed")
        self.assertEqual(self.query(p, "prep inspect")["state"]["prep"]["cat"], 2)
        self.control(p, 14, "class select", "refused", cat=2, job="Fighter")
        self.control(p, 15, "class select", cat=2, job="Medic")
        self.assertEqual(self.query(p, "prep inspect")["data"]["entries"], [
            dict(job="Fighter", assigned_to=1), dict(job="Medic", assigned_to=2)])
        self.assertEqual(self.control(p, 16, "class confirm")["reason"], "storage_observed")
        self.assertEqual(self.query(p, "status")["state"]["scene"], "StorageItems")
        self.control(p, 17, "class confirm", "refused")
        self.control(p, 18, "class select", "refused", **choose)
        self.control(p, 19, "prep focus", cat=2)

    def test_requires_own_departure_and_known_binding(self):
        p, _ = self.server("control")
        self.drive(p, "scene prep-control")
        self.control(p, 1, "class select", "refused", cat=1, job="Fighter")
        p = self.prepared()
        for n, variant in enumerate(("reverse", "callback", "block", "release", "wait", "missing",
                                     "misfocus", "double", "stranger"), 6):
            self.drive(p, "scene prep-control-" + variant)
            r = self.control(p, n, "class select", "refused", cat=1, job="Fighter")
            self.assertFalse(r["dispatched"], variant)
        self.drive(p, "scene prep-control-ignore")
        args = dict(cat=1, job="Fighter", timeout_ms=350)
        r = self.control(p, 15, "class select", "timeout", **args)
        self.assertTrue(r["dispatched"])
        self.assertTrue(self.control(p, 15, "class select", "timeout", **args)["replayed"])
        self.assertIsNone(self.query(p, "prep inspect")["data"]["entries"][0]["assigned_to"])


if __name__ == "__main__":
    unittest.main()
