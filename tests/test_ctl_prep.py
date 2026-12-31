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
    wait = live.LiveReader.wait
    control_ready_pair = live.LiveReader.control_ready_pair

    def map_fixture(self):
        p = self.prepared()
        self.control(p, 6, 'class select', cat=1, job='Fighter')
        self.control(p, 7, 'prep focus', cat=2)
        self.control(p, 8, 'class select', cat=2, job='Medic')
        self.control(p, 9, 'class confirm')
        self.control(p, 10, 'adventure launch')
        return p

    def test_other_exits_are_observation_only_even_with_a_ready_button(self):
        p = self.map_fixture()
        self.drive(p, 'scene path-branch')
        m = self.query(p, 'map inspect')['state']['map']
        self.assertEqual(m['direct_count'], 2)
        self.assertEqual(m['direct_other'], [dict(index=2, type=12, ready=False, reason='unbound_button')])
        self.assertEqual([v['index'] for v in m['direct_combat']], [1])
        self.drive(p, 'scene path-observe')
        m = self.query(p, 'map inspect')['state']['map']
        self.assertEqual((m['direct_count'], m['direct_combat']), (1, []))
        self.assertEqual(m['direct_other'], [dict(index=1, type=12, ready=True, reason='available')])
        args = dict(at=0, node=1, type=12, fingerprint=m['fingerprint'])
        invalid = self.control(p, 11, 'map select', 'refused', **args)
        self.assertEqual(invalid['reason'], 'invalid_map_choice')
        self.assertNotIn('dispatched', invalid)  # rejected by the CLI parser, before the pipe
        spoof = self.control(p, 12, 'map select', 'refused', **dict(args, type=5))
        self.assertFalse(spoof['dispatched'])
        self.assertEqual(self.query(p, 'map inspect')['state']['map']['entry_sequence'], 0)
        self.drive(p, 'scene path-overflow')
        m = self.query(p, 'map inspect')['state']['map']
        self.assertEqual((m['direct_status'], m['direct_count'], m['direct_other']), ('bad_outgoing', None, []))

    def test_select_only_a_direct_native_combat_node(self):
        p = self.map_fixture()
        initial = self.query(p, 'map inspect')['state']['map']
        self.assertEqual(initial['entry_sequence'], 0)
        fp = initial['fingerprint']
        args = dict(at=0, node=1, type=5, fingerprint=fp)
        for bad in [dict(at=True), dict(node=512), dict(node=0), dict(type=4), dict(type=9),
                    dict(type=2**32+5), dict(fingerprint='X'*16), dict(fingerprint='0'*16)]:
            self.assertEqual(self.control(p, 11, 'map select', 'refused', **dict(args, **bad))['reason'],
                             'invalid_map_choice')
        n = 11
        for mode, why in [('incomplete', 'source_incomplete'), ('overflow', 'bad_outgoing'),
                          ('move', 'moving'), ('wrong', 'not_adjacent'), ('complete', 'closed_node'),
                          ('locked', 'closed_node'), ('clip', 'wrong_clip'), ('dead', 'inactive'),
                          ('owner', 'unbound_button'), ('tag', 'unbound_button'), ('disabled', 'disabled'),
                          ('stale', 'available')]:
            self.drive(p, 'scene path-'+mode)
            m = self.query(p, 'map inspect')['state']['map']
            v = m['direct_combat']
            self.assertEqual(v[0]['reason'] if v else m['direct_status'], why, mode)
            reply = self.control(p, n, 'map select', 'refused', **args)
            self.assertFalse(reply['dispatched'])
            self.assertEqual(reply['reason'], 'map_choice_changed' if mode == 'stale'
                             else 'map_choice_unavailable')
            n += 1
        self.drive(p, 'scene path-race')
        blocked = self.control(p, n, 'map select', 'refused', **args)
        self.assertEqual((blocked['reason'], blocked['dispatched']), ('scene_or_profile_changed', False))
        n += 1
        self.drive(p, 'scene path-press')
        for bad in [dict(node=2), dict(at=2), dict(type=6), dict(fingerprint='a'*16)]:
            self.assertFalse(self.control(p, n, 'map select', 'refused', **dict(args, **bad))['dispatched'])
            n += 1
        r = self.control(p, n, 'map select', **args)
        self.assertTrue(r['dispatched'])
        self.assertEqual(r['reason'], 'node_entry_observed')
        self.assertTrue(self.control(p, n, 'map select', **args)['replayed'])
        entry = self.query(p, 'snapshot')['state']['map']['last_entry_request']
        self.assertEqual((entry['fingerprint'], entry['index'], entry['type']), (fp, 1, 5))
        self.assertEqual(entry['entry_sequence'], 1)
        self.drive(p, 'scene return-map')
        self.assertEqual(self.query(p, 'map inspect')['state']['map']['entry_sequence'], 1)

    def test_adventure_layers_require_the_underlying_live_scene(self):
        p = self.map_fixture()
        self.drive(p, 'scene path-layers')
        fp = self.query(p, 'map inspect')['state']['map']['fingerprint']
        params = dict(at=0, node=1, type=5, fingerprint=fp)
        n = 10
        for page, command in [('Map', 'map select'), ('Battle', 'battle end-turn')]:
            if page == 'Battle':
                b = self.query(p, 'battle status')['state']['battle']
                params = dict(ordinal=b['ordinal'], actor=0, turn=0, native_applies=0,
                              request=b['input']['request'])
            for issue in ('paused', 'blocked', 'closing', 'prompt', 'inventory', 'cutscene', 'unknown', 'duplicate'):
                self.drive(p, 'scene layers-'+issue)
                n += 1
                reply = self.control(p, n, command, 'refused', **params)
                self.assertFalse(reply['dispatched'], (page, issue))
            self.drive(p, 'scene layers-ready')
            state = self.query(p, 'snapshot')['state']
            self.assertEqual(state['scene'], page)
            active = {s['name'] for s in state['scenes'] if s['controllable']}
            self.assertTrue({page, 'Tutorial', 'PauseMenu'} <= active)
            n += 1
            self.assertTrue(self.control(p, n, command, **params)['dispatched'])

    def test_no_success_from_just_clicking_a_node(self):
        for mode, outcome in [('ignore', 'timeout'), ('other', 'failed')]:
            p = self.map_fixture()
            self.drive(p, 'scene path-'+mode)
            fp = self.query(p, 'map inspect')['state']['map']['fingerprint']
            args = dict(at=0, node=1, type=5, fingerprint=fp)
            r = self.control(p, 11, 'map select', outcome, timeout_ms=600, **args)
            self.assertTrue(r['dispatched'])
            if mode == 'ignore':
                self.assertEqual(self.control(p, 12, 'map select', 'refused', **args)['reason'],
                                 'map_choice_spent')
            else:
                self.assertEqual(r['reason'], 'map_entry_changed')

    def test_solo_end_only_accepts_native_decision_on_current_departure(self):
        for mode, result in [('solo-end', 'success'), ('solo-wrong', 'failed')]:
            with self.subTest(mode=mode):
                p = self.map_fixture()
                self.drive(p, 'scene '+mode)
                b = self.query(p, 'snapshot')['state']['battle']
                self.assertTrue(b['input']['end_turn']['ready'])
                self.assertIsNone(b['battle_id'])
                self.assertNotIn('actions', b)
                args = dict(ordinal=b['ordinal'], actor=0, turn=0, native_applies=0, request=b['input']['request'])
                for patch in (dict(ordinal=True), dict(ordinal=0), dict(applied=0),
                              dict(battle_id='a'*16), dict(native_applies=-1)):
                    self.control(p, 11, 'battle end-turn', 'refused', **dict(args, **patch))
                self.assertEqual(self.control(p, 11, 'battle end-turn', 'refused',
                                              **dict(args, ordinal=b['ordinal']+1))['reason'], 'stale_battle_input')
                self.control(p, 12, 'battle end-turn', 'refused', actor=0, turn=0, applied=0,
                             battle_id='0000000000000001', request=args['request'])
                r = self.control(p, 13, 'battle end-turn', result, **args)
                self.assertTrue(r['dispatched'])
                self.assertTrue(self.control(p, 13, 'battle end-turn', result, **args)['replayed'])
                b = self.query(p, 'battle status')['state']['battle']
                self.assertEqual(b['native_applies'], 2)
                self.assertEqual(b['last_apply']['actor'], 1)
                if mode == 'solo-end':
                    self.assertEqual(r['reason'], 'end_turn_observed')
                    self.assertEqual(b['last_player'], dict(actor=0, owner='solo', request=args['request'],
                                                             native_index=1, kind='endturn', turn=0))
                else:
                    self.assertEqual(r['reason'], 'battle_receipt_changed')
                    self.assertNotIn('last_player', b)

    def connected_adventure(self):
        host, guest = self.control_ready_pair()
        self.wait(host, lambda s: s['route']['phase'] == 'editing')
        self.drive(host, 'route propose alley normal')
        self.wait(guest, lambda s: s['route']['phase'] == 'proposed')
        self.drive(guest, 'route accept 1')
        for game in (host, guest):
            self.wait(game, lambda s: s['stage'] == 'prep')
            self.drive(game, 'launch')
        for game in (host, guest):
            self.wait(game, lambda s: s['stage'] == 'adventure')
        return host, guest

    def test_native_end_turn_does_not_retry_unconfirmed_click(self):
        host, guest = self.connected_adventure()
        for game in (host, guest):
            self.drive(game, 'scene owner-ignored')
        battle = self.query(host, 'snapshot')['state']['battle']
        params = dict(actor=0, turn=0, battle_id=battle['battle_id'],
                      request=battle['input']['request'], applied=0)
        for n, patch in enumerate((dict(actor=1), dict(turn=1), dict(battle_id='1'*16),
                                   dict(request=params['request']+1), dict(applied=1)), 10):
            r = self.control(host, n, 'battle end-turn', 'refused', **dict(params, **patch))
            self.assertEqual(r['reason'], 'stale_battle_input')
            self.assertFalse(r['dispatched'])
        r = self.control(host, 15, 'battle end-turn', 'timeout', timeout_ms=600, **params)
        self.assertTrue(r['dispatched'])
        self.assertTrue(self.control(host, 15, 'battle end-turn', 'timeout', **params)['replayed'])
        retry = self.control(host, 16, 'battle end-turn', 'refused', **params)
        self.assertEqual(retry['reason'], 'battle_input_spent')
        self.assertFalse(retry['dispatched'])
        self.assertEqual(self.query(host, 'status')['state']['battle']['actions']['sent'], 0)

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
