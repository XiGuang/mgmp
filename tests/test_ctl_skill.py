"""The real control and observation pipes, with synthetic native combat UI."""
from pathlib import Path
import sys
import unittest

import test_ctl_live as live
import test_ctl_prep as prep

if __name__ == "__main__":
    live.CLI, live.SERVER = (Path(sys.argv.pop(1)).resolve() for _ in range(2))


@unittest.skipUnless(live.SERVER, "provide mgmp_ctl and the observer fixture")
class Skills(unittest.TestCase):
    setUp = live.LiveReader.setUp
    check_empty = live.LiveReader.check_empty
    server = live.LiveReader.server
    drive = live.LiveReader.drive
    query = live.LiveReader.query
    control = live.LiveReader.control
    pack = live.LiveReader.pack
    wait = live.LiveReader.wait
    control_ready_pair = live.LiveReader.control_ready_pair
    connected_adventure = prep.Preparation.connected_adventure
    prepared = prep.Preparation.prepared
    map_fixture = prep.Preparation.map_fixture

    def start(self, p, case, skill='attack', index=0):
        self.drive(p, 'scene skills-'+case)
        b = self.query(p, 'battle status')['state']['battle']
        return dict(ordinal=b['ordinal'], actor=0, turn=0, native_applies=0,
                    request=b['input']['request'], skill=skill, index=index)

    def test_select_slots_via_updated_button_and_require_a_new_poll(self):
        p = self.map_fixture()
        n = 11
        for mode, kind, index in [('active', 'spell', 1), ('active', 'move', 0), ('press', 'attack', 0),
                                  ('active', 'bonus', 0), ('switch', 'attack', 0), ('empty', 'attack', 0)]:
            with self.subTest(kind=kind, mode=mode):
                args = self.start(p, mode, kind, index)
                reply = self.control(p, n, 'battle select', **args)
                self.assertTrue(reply['dispatched'])
                self.assertEqual(reply['reason'], 'skill_preview_observed')
                self.assertTrue(self.control(p, n, 'battle select', **args)['replayed'])
                after = self.query(p, 'snapshot')['state']['battle']
                self.assertEqual(after['input']['preview']['skill'], dict(kind=kind, index=index))
                self.assertIsNone(after['input']['legal_targets'])
                self.assertEqual(after['input']['request'], args['request'])
                self.assertEqual((after['turn'], after['native_applies']), (0, 0))
                self.assertNotIn('last_player', after)
                retry = dict(args, skill='move' if kind != 'move' else 'attack', index=0)
                self.assertEqual(self.control(p, n+1, 'battle select', 'refused',
                                              **retry)['reason'], 'battle_input_spent')
                n += 2

    def test_confirm_is_one_shot_after_acknowledged_preview_with_exact_receipt(self):
        p = self.map_fixture()
        for n, (case, kind, index, mode, pt) in enumerate((
                ('commit', 'move', 0, 0, [3, 5]), ('commit', 'move', 0, 0, [0, 0]),
                ('commit', 'attack', 0, 1, [-1, 0]), ('commit-inverted', 'attack', 0, 1, [1, 0]),
                ('commit', 'spell', 1, 2, [1, -1])), 4):
            with self.subTest(kind=kind, point=pt):
                args = self.start(p, case, kind, index)
                self.control(p, n*3, 'battle select', **args)
                point = dict(args, mode=mode, x=pt[0], y=pt[1])
                r = self.control(p, n*3+1, 'battle confirm', **point)
                self.assertTrue(r['dispatched'])
                self.assertEqual(r['reason'], 'ability_applied')
                self.assertEqual(r['target'], [3, 4] if mode else pt)
                self.assertEqual(r['direction'], pt if mode else [0, 1])
                self.assertTrue(self.control(p, n*3+1, 'battle confirm', **point)['replayed'])
                self.assertFalse(self.control(p, n*3+2, 'battle confirm', 'refused', **point)['dispatched'])
                after = self.query(p, 'snapshot')['state']['battle']
                self.assertEqual(after['native_applies'], 1)
                self.assertEqual(after['last_player'], dict(kind='ability', skill=dict(kind=kind, index=index),
                    request=args['request'], turn=0, actor=0, owner='solo', native_index=1,
                    target=[3, 4] if mode else pt, direction=pt if mode else [0, 1]))

    def test_confirm_refuses_unbound_and_changed_targets_and_never_reissues(self):
        p = self.map_fixture()
        args = self.start(p, 'list-dir')
        r = self.control(p, 11, 'battle confirm', 'refused', **args, mode=1, x=1, y=0)
        self.assertFalse(r['dispatched'])
        self.assertEqual(r['reason'], 'battle_input_spent')
        for i, (case, expected, why) in enumerate((
                ('aim', 'refused', 'target_unavailable'), ('range', 'refused', 'target_unavailable'),
                ('input', 'failed', 'concurrent_input'), ('ignore', 'timeout', 'deadline'),
                ('tile', 'failed', 'battle_receipt_changed'), ('slot', 'failed', 'battle_receipt_changed'),
                ('direction', 'failed', 'battle_receipt_changed')), 4):
            with self.subTest(case=case):
                args = self.start(p, 'commit-'+case)
                self.control(p, 3*i, 'battle select', **args)
                point = dict(args, mode=1, x=1, y=0)
                r = self.control(p, 3*i+1, 'battle confirm', expected, timeout_ms=600, **point)
                self.assertEqual(r['reason'], why)
                self.assertIs(r['dispatched'], case not in ('input', 'aim', 'range'))
                if r['dispatched']:
                    self.assertFalse(self.control(p, 3*i+2, 'battle confirm', 'refused', **point)['dispatched'])

    def test_confirm_rejects_malformed_and_wrong_input(self):
        p = self.map_fixture()
        args = self.start(p, 'commit')
        self.control(p, 11, 'battle select', **args)
        point = dict(args, mode=1, x=-1, y=0)
        for n, diff in enumerate((dict(mode=True), dict(mode=3), dict(mode=-1), dict(mode=0),
                                  dict(x=None), dict(point=[0]), dict(x=0, y=0), dict(x=2),
                                  dict(y=False), dict(point=[-1, 0, 1]), dict(x=2**64-1),
                                  dict(y=1), dict(x=1.0), dict(mode=0, x=256),
                                  dict(target=[3, 4]), dict(direction=[1, 0]), dict(actor=1),
                                  dict(request=args['request']+1), dict(turn=1), dict(skill='move')), 12):
            r = self.control(p, n, 'battle confirm', 'refused', **dict(point, **diff))
            self.assertFalse(r.get('dispatched', False), diff)
        self.assertEqual(self.query(p, 'snapshot')['state']['battle']['native_applies'], 0)

    def test_fails_closed_on_unavailable_or_changed_bindings(self):
        p = self.map_fixture()
        for n, mode in enumerate(('disabled', 'instant', 'cooldown', 'existing', 'rebound', 'pending',
                                  'auto', 'queued', 'remote', 'duplicate', 'caster', 'tag', 'empty-press', 'missing-attack'), 11):
            with self.subTest(mode=mode):
                args = self.start(p, mode)
                r = self.control(p, n, 'battle select', 'refused', **args)
                self.assertFalse(r['dispatched'])
                self.assertEqual(r['reason'], dict(existing='skill_already_selected',
                    rebound='skill_binding_changed', pending='skill_binding_changed',
                    remote='stale_battle_input').get(mode, 'skill_unavailable'))

    def test_no_success_or_resubmission_from_ambiguous_click(self):
        p = self.map_fixture()
        for n, (mode, status) in enumerate((('ignore', 'timeout'), ('wrong', 'failed'),
                                            ('advanced', 'failed')), 11):
            args = self.start(p, mode)
            r = self.control(p, 2*n, 'battle select', status, timeout_ms=600, **args)
            self.assertTrue(r['dispatched'])
            self.assertEqual(r['reason'], 'deadline' if mode == 'ignore' else 'skill_preview_changed')
            reply = self.control(p, 2*n+1, 'battle select', 'refused', **args)
            self.assertFalse(reply['dispatched'])

    def test_loopback_confirm_requires_local_grant_and_pairs_exact_attacker_receipts(self):
        h, g = self.connected_adventure()
        for i, (side, owner, peer) in enumerate((('host', h, g), ('guest', g, h)), 4):
            orders = {}
            for game in (h, g):
                self.drive(game, 'scene skills-commit-'+side)
                b = self.query(game, 'battle status')['state']['battle']
                orders[game] = dict(battle_id=b['battle_id'], request=b['input']['request'], actor=0, turn=0,
                                    applied=0, skill='attack', index=0, mode=1, x=-1, y=0)
            args = orders[owner]
            self.control(owner, 3*i, 'battle select', **{k: v for k, v in args.items() if k not in ('mode', 'x', 'y')})
            self.assertFalse(self.control(peer, 3*i, 'battle confirm', 'refused', **orders[peer])['dispatched'])
            self.assertTrue(self.control(owner, 3*i+1, 'battle confirm', **args)['dispatched'])
            self.drive(peer, 'scene played-attack')
            for game in (h, g):
                after = self.query(game, 'battle status')['state']['battle']
                self.assertEqual(after['actions']['applied'], 1)
                self.assertEqual(after['actions']['sent'], int(game == owner))
                self.assertEqual(after['last_player'], dict(kind='ability', owner=side, applied=1, turn=0,
                    request=orders[game]['request'], actor=0, target=[3, 4], direction=[-1, 0],
                    skill=dict(kind='attack', index=0)))

    def test_loopback_selection_is_local_to_the_owner_and_does_not_send_an_action(self):
        h, g = self.connected_adventure()
        for n, (side, owner) in enumerate((('host', h), ('guest', g)), 12):
            for game in (h, g):
                self.drive(game, 'scene skills-'+side)
                b = self.query(game, 'battle status')['state']['battle']
                args = dict(battle_id=b['battle_id'], request=b['input']['request'], actor=0,
                            turn=0, applied=0, skill='spell', index=1)
                status = 'success' if game == owner else 'refused'
                r = self.control(game, n, 'battle select', status, **args)
                self.assertIs(r['dispatched'], game == owner)
                after = self.query(game, 'battle status')['state']['battle']
                self.assertEqual(after['actions'], b['actions'])
                self.assertEqual(after['native_applies'], 0)
                self.assertEqual(after['input']['preview_status'], 'observed' if game == owner else 'not_local')

    def test_exact_json_and_scene_and_input_bindings(self):
        p, _ = self.server('control')
        args = self.start(p, 'active')
        self.assertEqual(self.control(p, 1, 'battle select', 'refused', **args)['reason'], 'precondition')
        p = self.map_fixture()
        args = self.start(p, 'active')
        for n, diff in enumerate((dict(skill='endturn'), dict(skill='Attack'), dict(index=True),
                                  dict(index=1), dict(index=2**32), dict(skill='spell', index=64),
                                  dict(index=-1), dict(target=5), dict(button=1), dict(actor=256),
                                  dict(ordinal=0), dict(applied=0), dict(native_applies=True),
                                  dict(battle_id='0'*16), dict(request=args['request']+1),
                                  dict(ordinal=args['ordinal']+1), dict(turn=1), dict(actor=1),
                                  dict(native_applies=1), dict(skill='spell', index=0)), 11):
            r = self.control(p, n, 'battle select', 'refused', **dict(args, **diff))
            self.assertFalse(r.get('dispatched', False), diff)
        self.assertFalse(self.control(p, 33, 'battle end-turn', 'refused', **args).get('dispatched', False))


if __name__ == '__main__':
    unittest.main()
