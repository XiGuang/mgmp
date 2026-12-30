"""Synthetic paired input checkpoints, offline CLI and driver stop conditions."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import Mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from automation import battle_sync as sync, paired, lab


def samples(frame=1):
    views = {}
    for side in sync.SIDES:
        host = side == 'host'
        actor = dict(actor=22, owner='guest', local_poll=not host)
        p = dict(actor, frame=frame+(10 if host else 0), request=11 if host else 19,
                 slots_read=True, slots=[dict(kind='move', index=0)], legal_targets=None)
        b = dict(input=p, roster_read=True, count=24, roster_tag='a'*32, control_checked=True,
                 agreements=6, desyncs=0, native_applies=15,
                 last_apply=dict(actor=22, turn=5, kind='ability', target=[5, 1], direction=[0, -1]))
        a = dict(applied=8, sent=3 if host else 5, pending=0, outstanding=False)
        pair = dict(ready=True, matched=True, hosting=host, frozen=False)
        views[side] = dict(actor, role=side, scene='Battle', stage='adventure', pair=pair,
                           connected=True, controllable=True, lockstep=True, barrier_open=True,
                           waiting_input=True, switching=False, halted=False, diverged=False,
                           turn=5, battle_id='1'*16, rng_hash='2'*16, state_hash='3'*16, queue_depth=0,
                           battle=b, actions=a)
    return views


def change(views, path, value):
    target = views['guest']
    parts = path.split('.')
    for k in parts[:-1]:
        target = target[k]
    target[parts[-1]] = value
    return views


class Checks(unittest.TestCase):
    def test_cumulative_counts_not_remote_only(self):
        r = sync.stable(samples(), samples(2))
        self.assertEqual((r['status'], r['compared_turns'], r['turn']), ('PASS', 1, 5))
        self.assertEqual((r['host_sent'], r['guest_sent'], r['applied'], r['native_applies']), (3, 5, 8, 15))
        self.assertEqual(r['scope'], 'battle_input')
        self.assertNotIn('roster_tag', str(r))
        for s in samples(), samples(2):
            for row in s.values():
                row['battle'].update(native_applies=0, last_apply=None)
            self.assertEqual(sync.compare(s)['status'], 'PASS')
            for row in s.values():
                row['battle'].update(native_applies=1, last_apply=dict(actor=18, turn=4, kind='endturn'))
            self.assertEqual(sync.compare(s)['status'], 'PASS')

    def test_player_and_reaction_remain_distinct(self):
        pair = samples()
        for n, row in enumerate(pair.values()):
            record = dict(actor=20, turn=0, applied=8, request=2+n, owner='host', kind='ability',
                          skill=dict(kind='attack', index=0), target=[3, 2], direction=[1, 0])
            row['battle'].update(player_base=7, last_player=record)
        v = sync.compare(pair)
        self.assertEqual(v['status'], 'PASS')
        self.assertEqual(v['last_player']['actor'], 20)
        self.assertNotIn('request', v['last_player'])
        record['direction'][0] = -1
        self.assertEqual(sync.compare(pair)['status'], 'FAIL')
        record['skill']['index'] = 1
        self.assertEqual(sync.compare(pair)['status'], 'INCONCLUSIVE')
        for row in pair.values():
            row['battle'].update(player_base=8, last_player=None)
        self.assertEqual(sync.compare(pair)['status'], 'PASS')
        del row['battle']['player_base']
        self.assertEqual(sync.compare(pair)['status'], 'INCONCLUSIVE')

    def test_different_or_invalid_inputs_are_not_desyncs(self):
        for path, value in (('role', 'host'), ('pair.matched', False), ('connected', False), ('stage', 'prep'),
                            ('scene', 'Map'), ('turn', 6), ('turn', False), ('switching', 1),
                            ('battle_id', 'b'*16), ('battle_id', '0'*16), ('lockstep', False),
                            ('barrier_open', False), ('waiting_input', False), ('actions.applied', 7),
                            ('actions.pending', True), ('actions.pending', 1), ('actions.sent', 9),
                            ('actions.outstanding', True), ('queue_depth', False), ('rng_hash', None),
                            ('state_hash', '0'*16), ('battle.control_checked', False), ('battle.agreements', 5),
                            ('battle.roster_read', False), ('battle.roster_tag', None), ('battle.count', 255),
                            ('battle.last_apply.direction', [True, 1]), ('battle.last_apply.actor', None),
                            ('battle.native_applies', False), ('battle.input.actor', 254),
                            ('battle.input.request', 0), ('battle.input.frame', False), ('battle.input', None)):
            with self.subTest(path=path, value=value):
                v = change(samples(), path, value)
                if path in ('turn', 'battle_id', 'actions.applied', 'actions.pending'):
                    v['guest']['state_hash'] = '8'*16
                self.assertEqual(sync.compare(v)['status'], 'INCONCLUSIVE')
        for v in (None, [], {}, dict(guest='bad'), dict(host=None, guest=[])):
            self.assertEqual(sync.compare(v)['status'], 'INCONCLUSIVE')

    def test_fatal_conditions_and_same_point_differences(self):
        for path, value in (('halted', True), ('diverged', True), ('battle.desyncs', 1),
                            ('stage', 'aborted'), ('rng_hash', 'f'*16), ('state_hash', 'f'*16),
                            ('queue_depth', 2), ('local_poll', False), ('actor', 20),
                            ('battle.count', 26), ('battle.roster_tag', 'c'*32), ('battle.native_applies', 9),
                            ('battle.last_apply.direction', [1, 0]), ('battle.last_apply.target', [0, 1])):
            with self.subTest(path=path):
                self.assertEqual(sync.compare(change(samples(), path, value))['status'], 'FAIL')
        self.assertEqual(sync.compare(dict(guest=dict(halted=True)))['status'], 'FAIL')

    def test_repeats_are_fresh_and_stable(self):
        for current, reason in ((samples(), 'stale_poll'), (change(samples(2), 'battle.input.frame', 1), 'stale_poll'),
                                (change(samples(2), 'battle.input.request', 20), 'point_changed')):
            self.assertEqual(sync.stable(samples(), current)['reason'], reason)
        self.assertEqual(sync.stable(samples(), change(samples(2), 'halted', True))['status'], 'FAIL')

    def test_cli_rejects_mixed_generations_stale_and_invalid_json(self):
        with tempfile.TemporaryDirectory() as tmp:
            a, b = Path(tmp)/'a', Path(tmp)/'b'

            def write(path, frame, **kwargs):
                report = dict(last_sample=samples(frame), generation=1, started='a', kit_commit='b'*40,
                              mode='fixture', writes_frozen=False)
                path.write_text(json.dumps(dict(report, **kwargs)), encoding='utf8')

            def check(code, *args):
                r = subprocess.run([sys.executable, '-B', sync.__file__, *args], capture_output=True, text=True)
                self.assertEqual((r.returncode, r.stderr), (code, ''))
                self.assertEqual(json.loads(r.stdout)['status'], ('PASS', 'FAIL', 'INCONCLUSIVE')[code])
                self.assertNotIn('private', r.stdout)

            write(a, 1)
            write(b, 2)
            check(0, a)
            check(0, a, b)
            check(2, a, a)
            write(b, 2, generation=2)
            check(2, a, b)
            write(b, 2, last_sample=change(samples(2), 'rng_hash', 'f'*16))
            check(1, a, b)
            write(b, 2, writes_frozen=True)
            check(2, a, b)
            for event in ('exception', 'crash', 'peer_halt', 'mismatch', 'private'):
                write(b, 2, writes_frozen=True,
                      diagnostics=dict(guest=dict(trace=dict(first_fault=dict(event=event)))))
                check(1, a, b)
            for bad in ('{"private":1,"private":2}', '{"x":NaN}', '[]', 'private'):
                b.write_text(bad, encoding='utf8')
                check(2, b)

    def test_driver_preserves_last_good_and_stops_after_fault(self):
        with tempfile.TemporaryDirectory() as tmp:
            run = object.__new__(paired.Run)
            run.out = Path(tmp)
            run.report = dict(status='PASS', uncovered=['battle'])
            endpoint = Mock()
            driver = paired.Driver(endpoint, {}, run.save)
            rows = [samples(), samples(2), samples(3), samples(4), change(samples(5), 'state_hash', 'd'*16)]
            endpoint.request.side_effect = [dict(ok=True, reason='observed', result='success', dispatched=False,
                                                  state=state) for pair in rows for state in pair.values()] + [
                dict(ok=True, reason='observed', result='success', dispatched=False,
                     diagnostics=dict(frozen=True)) for _ in sync.SIDES]
            for _ in range(2):
                self.assertEqual(driver.sync_check()['status'], 'PASS')
            self.assertEqual((run.report['compared_turns'], run.report['battles']), (1, 1))
            self.assertIn('battle', run.report['uncovered'])
            self.assertEqual(driver.sync_check()['status'], 'FAIL')
            self.assertTrue(driver.frozen)
            self.assertEqual(run.report['status'], 'FAIL')
            self.assertEqual(run.report['first_divergence']['event']['reason'], 'state_hash_mismatch')
            self.assertEqual(run.report['last_agreed']['readings'], rows[2:4])
            self.assertEqual(run.report['player_actions'], 0)
            with self.assertRaisesRegex(lab.Stop, 'writes_frozen'):
                driver.call('guest', 'box ready')
            self.assertEqual([c.args[1]['command'] for c in endpoint.request.call_args_list],
                             ['battle status']*10 + ['diagnostic summary']*2)


if __name__ == '__main__':
    unittest.main()
