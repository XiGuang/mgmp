"""Synthetic observer frames. No game or files required."""
import json
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from live_check import Failure, Timeline, joint, shared_map


def scene(name, suspended=False):
    return dict(name=name, suspended=suspended)


def frame(ms, *rows, **extra):
    return dict(tick_ms=ms, scenes=rows, stage="off", switching=False, **extra)


class TimelineTests(unittest.TestCase):
    def setUp(self):
        self.report = dict(goal="map", starts=0, act="unobserved", events=[])
        self.sample = Timeline(self.report).sample

    def test_delayed_map_and_between_sample_selection(self):
        data = dict(party=[])
        self.assertFalse(self.sample(frame(100, scene("StorageItems")), data))
        edge = dict(sequence=1, before_ms=110, before=[scene("ActSelection")],
                    after_ms=140, after=[])
        self.assertFalse(self.sample(frame(150, last_start=edge), data))
        self.assertTrue(self.sample(frame(200, scene("Map"), last_start=edge), data))
        self.assertEqual(self.report["act"], "observed")
        self.assertEqual(self.report["starts"], 1)
        events = self.report["events"]
        self.assertEqual([e["ms"] for e in events], [0, 10, 40, 50, 100])
        self.assertEqual([e["callback"] for e in events if "callback" in e], ["before", "after"])

    def test_suspended_is_not_active_and_missing_does_not_prove_direct(self):
        data = dict(party=[])
        self.sample(frame(100, scene("ActSelection", True)), data)
        self.assertTrue(self.report["events"][0]["act_suspended"])
        edge = dict(sequence=1, before_ms=101, before=[scene("StorageItems")],
                    after_ms=102, after=[scene("Map")])
        self.assertTrue(self.sample(frame(103, scene("Map"), last_start=edge), data))
        self.assertEqual(self.report["act"], "unobserved")

    def test_unavailable_box_and_same_count_refresh(self):
        self.report["goal"] = "boxed"
        first = dict(cats=[dict(name="private")], party=[])
        self.assertFalse(self.sample(frame(1, scene("House")), first))
        self.assertFalse(self.sample(frame(2, scene("House"), local=dict(ids=[])), first))
        second = dict(cats=[dict(name="changed cat")], party=[dict(preview_stage="ClassChooser")])
        self.assertTrue(self.sample(frame(3, scene("House"), local=dict(ids=[1729])), second))
        events = self.report["events"]
        self.assertEqual([e["boxed"] for e in events], [None, 0, 1])
        self.assertEqual(events[-1]["changed"], ["home", "party"])
        self.assertEqual(events[-1]["preview"], ["ClassChooser"])
        for value in ("private", "changed cat", "1729"):
            self.assertNotIn(value, json.dumps(self.report))

    def test_lost_callback_and_abort(self):
        self.sample(frame(10), dict(party=[]))
        with self.assertRaises(Failure):
            self.sample(frame(20, last_start=dict(sequence=2)), dict(party=[]))
        with self.assertRaises(Failure):
            self.sample(dict(frame(30), stage="aborted"), dict(party=[]))


class JointTests(unittest.TestCase):
    def test_stationary_map_needs_two_updates_and_valid_nodes(self):
        report = dict(goal="shared-map", starts=0, act="unobserved", events=[])
        sample = Timeline(report).sample
        m = dict(at=0, count=1, next=None, selected=None, sample_ms=10, observed=True,
                 marker_read=True, fingerprint="0123456789abcdef")
        state = dict(frame(10, scene("Map")), scene="Map", stage="adventure", map=m, role="guest",
                     connected=True, run="1", launch_hash="2", actual="alley.gon", peer_chapter="alley.gon",
                     route=dict(phase="agreed", act="alley", preference="normal", round=1))
        data = dict(nodes=[dict(index=0, type=2, combat=False)],
                    party=[dict(identity=n, source="verified_launch", owner="host" if n<3 else "guest")
                           for n in range(1, 5)])
        for change in (dict(selected=0), dict(next=0), dict(at=None), dict(marker_read=False)):
            self.assertIsNone(shared_map(dict(state, map=dict(m, **change)), data))
        for change in (dict(at=1), dict(sample_ms=11), dict(fingerprint="x"), dict(count=0)):
            with self.assertRaises(Failure):
                shared_map(dict(state, map=dict(m, **change)), data)
        for change in (dict(index=1), dict(type=5), dict(combat=0)):
            with self.assertRaises(Failure):
                shared_map(state, dict(data, nodes=[dict(data['nodes'][0], **change)]))
        self.assertFalse(sample(state, data))
        self.assertFalse(sample(dict(state, tick_ms=15), data))
        self.assertFalse(sample(dict(state, tick_ms=20, switching=True), data))
        self.assertFalse(sample(dict(state, tick_ms=25, map=dict(m, sample_ms=25)), data))
        self.assertTrue(sample(dict(state, tick_ms=30, map=dict(m, sample_ms=30)), data))
        self.assertNotIn(m["fingerprint"], json.dumps(report))

    def test_receipt_binds_run_map_agreement_and_ownership(self):
        route = dict(phase="agreed", act="alley", preference="normal", round=1)
        state = dict(role="host", connected=True, route=route, actual="data/maps/alley.gon",
                     peer_chapter="data/maps/alley.gon", run="12", launch_hash="34")
        cats = [dict(owner="host" if i < 3 else "guest", identity=i, source="verified_launch")
                for i in range(1, 5)]
        receipt = joint(state, cats)["receipt"]
        self.assertEqual(joint(dict(state, role="guest"), cats[::-1])["receipt"], receipt)
        for change in (dict(run="13"), dict(launch_hash="35"), dict(route=dict(route, round=2)),
                       dict(route=dict(route, preference="hard"))):
            self.assertNotEqual(joint(dict(state, **change), cats)["receipt"], receipt)
        for change in (dict(run=""), dict(launch_hash="0"), dict(connected=False),
                       dict(peer_chapter="lab.gon"), dict(route=dict(route, act="lab"))):
            with self.assertRaises(Failure):
                joint(dict(state, **change), cats)
        for change in (dict(identity=2), dict(source="preview"), dict(owner="guest")):
            with self.assertRaises(Failure):
                joint(state, [dict(cats[0], **change), *cats[1:]])


if __name__ == "__main__":
    unittest.main()
