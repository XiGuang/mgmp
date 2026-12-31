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
