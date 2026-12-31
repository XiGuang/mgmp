"""Read the lab observer via the public CLI. No game, account or real slots."""
import hashlib
import json
import os
from pathlib import Path
import secrets
import subprocess
import sys
import tempfile
import time
import unittest

CHECK = Path(__file__).resolve().parents[1] / "tools" / "live_check.py"

CLI = SERVER = None
if __name__ == "__main__":
    CLI, SERVER = [Path(sys.argv.pop(1)).resolve() for _ in range(2)]


@unittest.skipUnless(SERVER, "provide mgmp_ctl and the observer fixture executable")
class LiveReader(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(prefix="mgmp-live-test-")
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.env = dict(os.environ, TEMP=temp.name, TMP=temp.name)
        self.env['MGMP_FIXTURE_KEY'] = secrets.token_hex(16)
        self.addCleanup(self.check_empty)

    def check_empty(self):
        self.assertEqual(list(self.root.iterdir()), [])

    def server(self, profile, *args):
        p = subprocess.Popen([SERVER, profile, *map(str, args)], cwd=self.root, env=self.env,
                             stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)

        def stop():
            p.stdin.close()
            p.stdout.close()
            try:
                self.assertEqual(p.wait(6), 0)
            finally:
                if p.poll() is None:
                    p.kill()
                    p.wait()
        self.addCleanup(stop)
        return p, json.loads(p.stdout.readline())['port']

    def drive(self, p, cmd):
        p.stdin.write(json.dumps(dict(cmd=cmd, check=False)) + "\n")
        p.stdin.flush()
        r = json.loads(p.stdout.readline())
        self.assertNotIn("error", r)
        self.assertTrue(r['state']['original_unchanged'])
        return r['state']

    def wait(self, p, predicate):
        until = time.monotonic()+6
        while True:
            s = self.drive(p, 'status')
            if predicate(s):
                return
            self.assertLess(time.monotonic(), until, s)
            time.sleep(.02)

    def query(self, p, cmd, ok=True):
        r = subprocess.run([CLI, '--live', '--pid', str(p.pid), '--json', *cmd.split()],
                           cwd=self.root, env=self.env, text=True, capture_output=True, timeout=7)
        self.assertEqual(r.returncode, 0 if ok else 1, r.stdout or r.stderr)
        reply = json.loads(r.stdout)
        self.assertEqual(reply['ok'], ok)
        if ok:
            self.assertEqual(reply['state']['pid'], p.pid)
            self.assertEqual(reply['state']['source'], 'fixture')
            self.assertNotIn(str(self.root), str(reply))
        return reply

    def check_report(self, *args, ok=True, fixture=True):
        cmd = [sys.executable, "-B", CHECK, "--ctl", CLI, "--timeout", "2"]
        if fixture:
            cmd.append("--fixture")
        r = subprocess.run([*cmd, *map(str, args)], cwd=self.root, env=self.env,
                           text=True, capture_output=True, timeout=7)
        self.assertEqual(r.returncode, 0 if ok else 1, r.stdout or r.stderr)
        report = json.loads(r.stdout)
        self.assertIs(report['ok'], ok)
        for key in ('pid', 'identity', 'ids', 'tick_ms', 'name', 'run', 'launch_hash'):
            self.assertNotIn(f'"{key}"', r.stdout)
        self.assertNotIn(str(self.root), r.stdout)
        self.assertNotIn('Mochi', r.stdout)
        return report

    def test_live_check_source_and_checkpoints(self):
        p, _ = self.server('solo')
        target = ['--pid', p.pid]
        self.assertIn('source', self.check_report('home', *target, ok=False, fixture=False)['error'])
        for goal in ('home', 'boxed'):
            report = self.check_report(goal, *target)
            self.assertEqual(report['events'][0]['home'], 2)
            self.assertEqual(report['events'][0]['boxed'], 1)
        self.drive(p, 'scene act')
        self.assertNotIn('cats', self.query(p, 'snapshot')['data'])
        self.assertEqual(self.check_report('act', *target)['act'], 'observed')
        self.drive(p, 'scene start')
        stale = self.check_report('map', *target, ok=False)
        self.assertEqual(stale['error'], 'timeout')
        self.assertEqual(stale['starts'], 0)
        self.assertEqual(stale['act'], 'unobserved')

    def test_gates(self):
        for profile in ('ordinary', 'disabled'):
            p, _ = self.server(profile)
            self.assertIn('unavailable', self.query(p, 'status', False)['error'])

    def test_solo_and_scene_lifetime(self):
        p, _ = self.server('solo')
        with self.assertRaises(PermissionError):
            with open(rf'\\.\pipe\mgmp-inspect-v1-{p.pid}', 'r+b', buffering=0):
                self.fail('observer allowed a duplex client')
        first = self.query(p, 'status')['state']
        self.assertEqual(first['scene'], 'House')
        self.assertEqual(first['home_source'], 'last_lab_save')
        slot, = self.root.glob('mgmp-link-*/mgmp-lab/*/campaign01.sav')
        before = slot.read_bytes()
        self.assertEqual(first['committed_home'],
                         dict(gold=100, food=109, sha256=hashlib.sha256(before).hexdigest()))
        self.assertEqual(first['local']['ids'], [1])
        self.assertEqual(len(self.query(p, 'cats list')['data']), 2)
        self.assertEqual(self.query(p, 'cat inspect 1')['data']['identity'], 101)
        self.assertEqual(self.query(p, 'party inspect')['data'][0]['owner'], 'solo')
        self.query(p, 'cat inspect 99', False)
        self.query(p, 'host route propose desert normal', False)
        again = self.query(p, 'status')['state']
        self.assertEqual(again['local']['ids'], [1])
        self.assertEqual(again['committed_home'], first['committed_home'])
        self.assertEqual(before, slot.read_bytes())
        self.drive(p, 'scene act')
        self.assertNotIn('committed_home', self.query(p, 'status')['state'])
        self.assertTrue(self.query(p, 'route status')['state']['act_active'])
        self.query(p, 'cats list', False)
        self.drive(p, 'scene start')
        trace = self.query(p, 'status')['state']['last_start']
        self.assertEqual(trace['before'][0]['name'], 'ActSelection')
        self.assertEqual(trace['after'][0]['name'], 'Map')
        self.drive(p, 'scene suspended')
        s = self.query(p, 'status')['state']
        self.assertFalse(s['act_active'])
        self.assertEqual(s['scenes'], [{'name': 'ActSelection', 'suspended': True, 'controllable': False}])
        self.assertGreater(s['tick_ms'], first['tick_ms'])
        samples = subprocess.check_output([CLI, '--live', '--json', '--pid', str(p.pid),
                                           '--watch', '3'], cwd=self.root, env=self.env, timeout=8)
        rows = [json.loads(line) for line in samples.splitlines()]
        self.assertEqual([r['id'] for r in rows], [1, 2, 3])
        self.assertEqual(len({r['state']['tick_ms'] for r in rows}), 3)

    def control(self, p, n, cmd, expected='success', key=None, **kwargs):
        token = self.env['MGMP_FIXTURE_KEY'] if key is None else key
        payload = json.dumps(dict(id=n, command=cmd, **kwargs)) + '\n'
        r = subprocess.run([CLI, '--control', '--pid', str(p.pid), '--json', '--batch'],
                           cwd=self.root, env=dict(self.env, MGMP_LAB_KEY=token),
                           input=payload, text=True, capture_output=True, timeout=13)
        self.assertNotIn(token, r.stdout + r.stderr)
        self.assertNotIn(str(self.root), r.stdout + r.stderr)
        self.assertEqual(r.returncode, int(expected != 'success'), r.stdout or r.stderr)
        reply = json.loads(r.stdout)
        self.assertEqual((reply['mode'], reply['result']), ('control', expected), reply)
        self.assertEqual(reply['ok'], expected == 'success')
        return reply

    def test_control_opt_in_and_deadlines(self):
        for profile in ('control-paused', 'control-blocked'):
            p, _ = self.server(profile)
            self.assertFalse(self.query(p, 'status')['state']['scene_controllable'])
            self.control(p, 1, 'game play', 'refused')
            self.assertEqual(self.drive(p, 'status')['plays'], 0)
        for profile in ('solo', 'control-off', 'control-nohalt'):
            p, _ = self.server(profile)
            self.assertEqual(self.control(p, 1, 'game play', 'refused')['reason'], 'control_unavailable')
        p, _ = self.server('control-disabled')
        r = self.control(p, 1, 'game play', 'timeout', timeout_ms=350)
        self.assertFalse(r['dispatched'])
        self.assertTrue(self.control(p, 1, 'game play', 'timeout')['replayed'])
        self.assertEqual(self.drive(p, 'status')['plays'], 0)

    def test_control_end_turn_requires_bound_input(self):
        p, _ = self.server('control')
        valid = dict(battle_id='000000000000000b', actor=0, turn=0, request=1, applied=0)
        for change in [dict(actor=254), dict(actor=False), dict(request=0), dict(request=2**32),
                       dict(applied=-1), dict(turn=2**32-1), dict(battle_id='0'*16),
                       dict(battle_id='B'*16), dict(battle_id='1'), dict(battle_id=None)]:
            result = self.control(p, 1, 'battle end-turn', 'refused', **dict(valid, **change))
            self.assertEqual(result['reason'], 'invalid_battle_input')
        for field in valid:
            params = dict(valid)
            del params[field]
            self.assertEqual(self.control(p, 1, 'battle end-turn', 'refused', **params)['reason'],
                             'invalid_battle_input')
        result = self.control(p, 1, 'battle end-turn', 'refused', **valid)
        self.assertEqual(result['reason'], 'precondition')
        self.assertFalse(result['dispatched'])

    def test_control_rejections_and_idempotence(self):
        p, _ = self.server('control')
        self.query(p, 'game play', False)
        for n, cmd in ((0, 'game play'), (1, 'game load-lab 2'), (1, 'session join localhost'),
                       (1, 'game play\nsession host'), (1, 'battle cast'), ('a', 'game play')):
            self.control(p, n, cmd, 'refused')
        self.control(p, 1, 'game play', 'refused', arbitrary=True)
        self.control(p, 1, 'game play', 'refused', timeout_ms=0)
        bad = self.control(p, 99, 'game play', 'refused', key=secrets.token_hex(16))
        self.assertEqual(bad['reason'], 'invalid_request')
        for n, cmd in enumerate(('game load-lab', 'session host', 'session join'), 1):
            self.assertEqual(self.control(p, n, cmd, 'refused')['reason'], 'precondition')
        self.assertFalse(self.control(p, 4, 'game play')['replayed'])
        self.assertTrue(self.control(p, 4, 'game play')['replayed'])
        for n in (3, 4):
            self.assertEqual(self.control(p, n, 'game load-lab', 'refused')['reason'], 'stale_or_conflicting_id')
        self.assertEqual(self.query(p, 'status')['state']['scene'], 'SaveSelectionScreen')
        self.assertEqual(self.control(p, 5, 'game load-lab')['reason'], 'lab_home_observed')
        self.assertTrue(self.control(p, 5, 'game load-lab')['replayed'])
        self.control(p, 6, 'game load-lab', 'refused')
        state = self.drive(p, 'status')
        self.assertEqual((state['plays'], state['loads']), (1, 1))
        self.assertEqual(self.control(p, 7, 'session host')['reason'], 'loopback_listener')
        self.control(p, 8, 'session host', 'refused')
        self.assertEqual(self.control(p, 9, 'session disconnect')['reason'], 'disconnected')

    def test_saved_outdoor_and_live_assignment_are_independent(self):
        for profile, outside, area in [('fresh-outdoor', True, 'unassigned'),
                                       ('fresh-missing-location', False, 'unassigned'),
                                       ('fresh-outdoor-pipe', True, 'assigned')]:
            with self.subTest(profile=profile):
                p, _ = self.server('control-' + profile)
                self.control(p, 1, 'game play')
                self.control(p, 2, 'game load-lab')
                residents = self.query(p, 'cats list')['data']
                self.assertEqual([(c['saved_outdoor'], c['live_location']) for c in residents],
                                 [(False, 'assigned'), (outside, area)])
                self.assertEqual(self.query(p, 'cats list')['data'], residents)
                self.assertEqual(self.query(p, 'snapshot')['state']['local']['ids'], [])

    def test_adult_outdoor_add_requires_a_matching_unassigned_actor(self):
        p, _ = self.server('control-fresh-outdoor')
        self.control(p, 1, 'game play')
        self.control(p, 2, 'game load-lab')
        self.control(p, 3, 'box add', cat=1)
        self.assertTrue(self.control(p, 4, 'box add', cat=2)['dispatched'])
        self.assertTrue(self.control(p, 4, 'box add', cat=2)['replayed'])
        self.assertEqual(self.query(p, 'snapshot')['state']['local']['ids'], [1, 2])
        refused = self.control(p, 5, 'box remove', 'refused', cat=2)
        self.assertEqual((refused['reason'], refused['dispatched']), ('unknown_origin', False))
        self.control(p, 6, 'box remove', cat=1)
        self.control(p, 7, 'box add', cat=1)
        self.assertEqual(set(self.query(p, 'snapshot')['state']['local']['ids']), {1, 2})
        for profile in ('fresh-missing-location', 'fresh-outdoor-pipe', 'fresh-outdoor-inactive'):
            with self.subTest(profile=profile):
                p, _ = self.server('control-' + profile)
                self.control(p, 1, 'game play')
                self.control(p, 2, 'game load-lab')
                refused = self.control(p, 3, 'box add', 'refused', cat=2)
                self.assertEqual((refused['reason'], refused['dispatched']), ('room_unavailable', False))
                self.assertEqual(self.query(p, 'snapshot')['state']['local']['ids'], [])

    def test_control_box_roundtrip_and_arguments(self):
        p, _ = self.server('control')
        for bad in (None, True, '1', -1, 0, 1.5, 2**63):
            self.assertEqual(self.control(p, 1, 'box add', 'refused', cat=bad)['reason'], 'invalid_cat')
        self.control(p, 1, 'box add', 'refused')
        self.control(p, 1, 'game play', 'refused', cat=1)
        self.control(p, 1, 'box add', 'refused', cat=1)
        self.control(p, 2, 'game play')
        self.control(p, 3, 'game load-lab')
        for i, (op, cat, reason) in enumerate((('box add', 57, 'ineligible_cat'),
                                              ('box remove', 1, 'not_boxed')), 4):
            result = self.control(p, i, op, 'refused', cat=cat)
            self.assertEqual(result['reason'], reason)
            self.assertFalse(result['dispatched'])
        self.control(p, 6, 'box add', cat=1)
        self.assertTrue(self.control(p, 6, 'box add', cat=1)['replayed'])
        self.assertEqual(self.control(p, 6, 'box add', 'refused', cat=2)['reason'], 'stale_or_conflicting_id')
        self.assertEqual(self.control(p, 7, 'box add', 'refused', cat=1)['reason'], 'already_boxed')
        for n, op, cat, ids in ((8, 'box add', 2, [1, 2]), (9, 'box remove', 1, [2]),
                                (10, 'box remove', 2, [])):
            self.control(p, n, op, cat=cat)
            self.assertEqual(self.query(p, 'snapshot')['state']['local']['ids'], ids)
        self.control(p, 11, 'session host')
        self.control(p, 12, 'box add', 'refused', cat=1)
        self.control(p, 13, 'session disconnect')

    def test_control_box_stops_on_unsafe_and_unconfirmed_outcomes(self):
        for profile, reason in (('drag', 'drag_in_progress'), ('departed', 'actor_unavailable'),
                                ('duplicate', 'ambiguous_actor'), ('boxed', 'unknown_origin'),
                                ('pipe', 'room_unavailable'), ('reject', 'native_placement_rejected'),
                                ('mismatch', 'box_mismatch')):
            with self.subTest(profile=profile):
                p, _ = self.server('control-' + profile)
                self.control(p, 1, 'game play')
                self.control(p, 2, 'game load-lab')
                op = 'box remove' if profile == 'boxed' else 'box add'
                dispatched = profile in ('reject', 'mismatch')
                result = self.control(p, 3, op, 'failed' if dispatched else 'refused', cat=1)
                self.assertEqual(result['reason'], reason)
                self.assertEqual(result['dispatched'], dispatched)

    def pack(self, p):
        self.control(p, 1, 'game play')
        self.control(p, 2, 'game load-lab')
        self.control(p, 3, 'box add', cat=1)
        self.control(p, 4, 'box add', cat=2)

    def test_control_adventure_preparation(self):
        p, _ = self.server('control')
        self.control(p, 1, 'game play')
        self.control(p, 2, 'game load-lab')
        self.control(p, 3, 'box add', cat=1)
        self.control(p, 4, 'adventure prepare', 'refused')
        self.control(p, 5, 'box add', cat=2)
        self.control(p, 6, 'box ready', 'refused')
        self.assertEqual(self.control(p, 7, 'adventure prepare')['reason'], 'prep_observed')
        self.assertTrue(self.control(p, 7, 'adventure prepare')['replayed'])
        self.assertEqual(self.query(p, 'status')['state']['scene'], 'ClassChooser')
        self.control(p, 8, 'adventure prepare', 'refused')
        self.control(p, 9, 'box remove', 'refused', cat=2)
        blocked, _ = self.server('control-no-depart')
        self.pack(blocked)
        r = self.control(blocked, 5, 'adventure prepare', 'timeout', timeout_ms=300)
        self.assertFalse(r['dispatched'])
        self.assertEqual(self.query(blocked, 'status')['state']['scene'], 'House')

    def test_control_departure_confirms_only_matching_roster_and_callback(self):
        for profile, expected in [('control-prompt', 'prep_observed'),
                                  ('control-prompt-intro', 'prep_observed'),
                                  ('control-prompt-wrong', 'unexpected_prompt'),
                                  ('control-prompt-roster', 'prompt_roster')]:
            with self.subTest(profile=profile):
                p, _ = self.server(profile)
                self.pack(p)
                ok = expected == 'prep_observed'
                r = self.control(p, 5, 'adventure prepare', 'success' if ok else 'failed', timeout_ms=1500)
                self.assertEqual(r['reason'], expected)
                self.assertTrue(r['dispatched'])
                self.assertEqual(r['confirmation_dispatched'], ok)
                self.assertEqual(self.query(p, 'status')['state']['scene'],
                                 'ClassChooser' if ok else 'YesNoPrompt')

        for profile in ('control-prompt-no', 'control-prompt-delay', 'control-prompt-playing'):
            p, _ = self.server(profile)
            self.pack(p)
            r = self.control(p, 5, 'adventure prepare', 'timeout', timeout_ms=400)
            self.assertFalse(r['confirmation_dispatched'])

    def test_unpaired_steam_controls_rejected(self):
        p, _ = self.server('control')
        self.pack(p)
        for n, cmd in enumerate(('session steam-host', 'session steam-join', 'session steam-approve'), 5):
            r = self.control(p, n, cmd, 'refused', code='not-a-room')
            self.assertEqual(r['reason'], 'unexpected_field')
            r = self.control(p, n, cmd, 'refused')
            self.assertFalse(r['dispatched'])
            self.assertEqual(r['reason'], 'precondition')

    def control_ready_pair(self):
        h, port = self.server('control')
        g, _ = self.server('control', port)
        for p in (h, g):
            self.pack(p)
        self.control(h, 5, 'session host')
        self.control(h, 6, 'box ready', 'refused')
        self.control(g, 5, 'session join')
        for p in (h, g):
            self.wait(p, lambda s: s['stage'] == 'home' and len(s['remote']['ids']) == 2)
        self.control(g, 6, 'adventure prepare', 'refused')
        self.assertEqual(self.control(h, 7, 'box ready')['reason'], 'ready_observed')
        self.wait(g, lambda s: s['remote']['ready'])
        self.control(h, 8, 'box ready', 'refused')
        self.assertEqual(self.control(g, 7, 'box ready')['reason'], 'ready_observed')
        return h, g

    def test_control_box_ready_over_loopback(self):
        for p in self.control_ready_pair():
            self.wait(p, lambda s: s['stage'] == 'route' and s['route']['phase'] == 'editing')
            s = self.query(p, 'snapshot')['state']
            self.assertTrue(s['connected'] and s['remote']['ready'] and s['local']['ready'])
            self.assertEqual(len(self.query(p, 'party inspect')['data']), 4)

    def test_control_route_parameters_roles_and_stale_round(self):
        h, g = self.control_ready_pair()
        for p in (h, g):
            self.wait(p, lambda s: s['route']['phase'] == 'editing')
        s = self.query(h, 'status')['state']
        self.assertEqual(s['route']['available'], ['alley', 'desert'])
        first = dict(run=s['run'], round=s['route']['round'], act='alley', preference='normal')
        for patch in [dict(round=-1), dict(round=True), dict(round=2**64-1),
                      dict(run='012'), dict(run='1x'), dict(run=123), dict(run='0'),
                      dict(act='other'), dict(preference=1), dict(cat=2)]:
            self.control(h, 9, 'route propose', 'refused', **dict(first, **patch))
        self.assertEqual(self.control(g, 8, 'route propose', 'refused', **first)['reason'], 'wrong_role')
        for n, (change, reason) in enumerate(((dict(run='1' if s['run'] != '1' else '2'), 'stale_route'),
                                              (dict(act='lab'), 'route_unavailable')), 9):
            response = self.control(h, n, 'route propose', 'refused', **dict(first, **change))
            self.assertEqual(response['reason'], reason)
            self.assertFalse(response['dispatched'])
        self.assertEqual(self.control(h, 11, 'route propose', **first)['reason'], 'proposal_observed')
        self.assertTrue(self.control(h, 11, 'route propose', **first)['replayed'])
        self.control(h, 11, 'route propose', 'refused', **dict(first, act='desert'))
        self.wait(g, lambda s: s['route']['phase'] == 'proposed')
        proposed = dict(first, round=first['round']+1)
        self.control(h, 12, 'route accept', 'refused', **proposed)
        self.control(h, 13, 'route propose', 'refused', **proposed)
        change = dict(proposed, act='desert', preference='hard')
        self.control(h, 14, 'route propose', **change)
        final = dict(change, round=change['round']+1)
        self.wait(g, lambda s: s['route']['round'] == final['round'])
        for n, bad in enumerate((proposed, dict(final, act='alley'), dict(final, preference='normal')), 9):
            result = self.control(g, n, 'route accept', 'refused', **bad)
            self.assertEqual(result['reason'], 'stale_route')
            self.assertFalse(result['dispatched'])
        self.assertEqual(self.control(g, 12, 'route accept', **final)['reason'], 'route_agreed')
        self.assertTrue(self.control(g, 12, 'route accept', **final)['replayed'])
        for p in (h, g):
            self.wait(p, lambda s: s['stage'] == 'prep' and s['route']['phase'] == 'agreed')
            s = self.query(p, 'snapshot')['state']
            self.assertEqual(s['scene'], 'ClassChooser')
            self.assertEqual(s['run'], final['run'])
            self.assertEqual({k: s['route'][k] for k in ('act', 'preference', 'round')},
                             {k: final[k] for k in ('act', 'preference', 'round')})
        self.control(g, 13, 'route accept', 'refused', **final)

    def test_control_refusal_is_classified_and_private(self):
        h, port = self.server('control')
        g, _ = self.server('control-resources', port)
        for p in (h, g):
            self.control(p, 1, 'game play')
            self.control(p, 2, 'game load-lab')
        self.control(h, 3, 'session host')
        refusal = self.control(g, 3, 'session join', 'failed')
        self.assertEqual(refusal['reason'], 'resources_incompatible')
        self.assertTrue(refusal['dispatched'])
        self.assertNotRegex(json.dumps(refusal), r'[0-9a-f]{16}|resources\.gpak')
        self.assertFalse(self.query(g, 'snapshot')['state']['connected'])
        self.assertEqual(self.query(h, 'snapshot')['state']['role'], 'host')
        self.control(h, 4, 'session disconnect')

    def test_control_real_loopback_fixture(self):
        h, port = self.server('control')
        g, _ = self.server('control', port)
        for p in (h, g):
            self.control(p, 1, 'game play')
            self.control(p, 2, 'game load-lab')
            self.assertEqual(len(self.query(p, 'cats list')['data']), 2)
        self.control(h, 3, 'session host')
        self.control(g, 3, 'session join')
        for p in (h, g):
            self.wait(p, lambda s: s['connected'] and s['stage']=='home')
        states = [self.query(p, 'snapshot')['state'] for p in (h, g)]
        self.assertEqual([s['role'] for s in states], ['host', 'guest'])
        self.assertTrue(states[0]['run'] and states[0]['run']==states[1]['run'])
        self.control(h, 4, 'session disconnect', 'refused')

    def test_prep_observations(self):
        p, _ = self.server('solo')
        self.query(p, 'prep inspect', False)
        self.assertEqual(self.query(p, 'status')['state']['prep']['reason'], 'outside_prep')
        self.drive(p, 'scene prep-classes')
        r = self.query(p, 'prep inspect')
        self.assertEqual(r['state']['prep'], dict(
            observed=True, page='ClassChooser', cat=1, selector_cat=1, selector_index=-2, ids=[1, 2],
            count=2, focus_matches=True))
        self.assertEqual(r['data']['entries'], [
            dict(job='Fighter', assigned_to=None), dict(job='Cleric', assigned_to=2)])
        self.assertEqual(r['data']['buttons'], [
            dict(kind='class_tag', entry=0, ready=True, trigger='press', on_press=False),
            dict(kind='class_tag', entry=1, ready=False, blocked='disabled', trigger='press', on_press=False),
            dict(kind='selector_1', ready=True, trigger='release', on_press=False),
            dict(kind='chooser_1', ready=True, trigger='release', on_press=False)])
        self.assertEqual(self.query(p, 'snapshot')['data']['prep'], r['data'])
        self.drive(p, 'scene prep-switching')
        self.assertFalse(self.query(p, 'status')['state']['prep']['focus_matches'])
        for mode, why in [('delay', 'cooldown'), ('input-blocked', 'blocked'), ('mode', 'mode'),
                          ('trigger', 'unknown_trigger')]:
            self.drive(p, 'scene prep-' + mode)
            b = self.query(p, 'prep inspect')['data']['buttons'][0]
            self.assertFalse(b['ready'])
            self.assertEqual(b['blocked'], why)
        self.drive(p, 'scene prep-press')
        self.assertIs(self.query(p, 'prep inspect')['data']['buttons'][0]['on_press'], True)
        self.drive(p, 'scene prep-wrong-binding')
        self.assertEqual(len(self.query(p, 'prep inspect')['data']['buttons']), 3)
        self.drive(p, 'scene prep-items')
        r = self.query(p, 'snapshot')
        self.assertEqual(r['state']['prep']['page'], 'StorageItems')
        self.assertEqual(r['data']['prep']['entries'], [dict(item='9007199254740993')])
        self.assertEqual(r['data']['prep']['buttons'][0], dict(
            kind='item_box', entry=0, ready=True, trigger='press', on_press=False))
        self.drive(p, 'scene prep-empty')
        self.assertEqual(self.query(p, 'prep inspect')['data']['entries'], [])
        for mode in ('suspended', 'bad', 'limit', 'duplicate', 'owner', 'wrong-page', 'focus', 'roster'):
            self.drive(p, 'scene prep-' + mode)
            r = self.query(p, 'snapshot')
            self.assertFalse(r['state']['prep']['observed'], mode)
            self.assertNotIn('prep', r['data'])
            self.query(p, 'prep inspect', False)

    def test_map_observations(self):
        p, _ = self.server('solo')
        self.query(p, 'map inspect', False)
        self.drive(p, 'scene map')
        r = self.query(p, 'map inspect')
        m = r['state']['map']
        self.assertEqual((m['at'], m['selected'], m['next'], m['count']), (0, 1, None, 3))
        self.assertTrue(m['marker_read'])
        self.assertIsNone(m['reachable'])
        self.assertEqual([n['type'] for n in r['data']], [2, 5, 12])
        self.assertEqual([n['index'] for n in r['data'] if n['combat']], [1])
        self.assertNotIn('seed', json.dumps(r))
        self.drive(p, 'scene seed')
        s = self.query(p, 'snapshot')
        self.assertEqual(s['data']['nodes'], r['data'])
        self.assertNotEqual(s['state']['map']['fingerprint'], m['fingerprint'])
        self.drive(p, 'scene entry')
        s = self.query(p, 'status')['state']
        self.assertEqual(s['scene'], 'Battle')
        self.assertFalse(s['map']['observed'])
        self.assertEqual(s['map']['last_entry_request']['index'], 1)
        self.query(p, 'map inspect', False)
        self.drive(p, 'scene wrongmarker')
        m = self.query(p, 'map inspect')['state']['map']
        self.assertFalse(m['marker_read'])
        self.assertIsNone(m['at'])
        self.drive(p, 'scene mapstale')
        time.sleep(.27)
        self.query(p, 'map inspect', False)
        self.drive(p, 'scene manynodes')
        self.query(p, 'map inspect', False)

    def test_battle_boundary_input_and_apply(self):
        p, _ = self.server('solo')
        outside = self.query(p, 'game status')['state']['battle']
        self.assertEqual(outside, dict(observed=False, reason='outside_battle'))
        self.query(p, 'battle actors', False)
        self.query(p, 'battle end-turn', False)
        self.drive(p, 'scene battle')
        r = self.query(p, 'snapshot')
        b = r['state']['battle']
        self.assertTrue(b['observed'] and b['waiting_input'])
        self.assertEqual((b['turn'], b['queue_depth'], b['lockstep']), (0, 3, False))
        for key in ('rng_hash', 'state_hash', 'battle_id'):
            self.assertIsNone(b[key])
        cat = r['data']['actors'][0]
        self.assertEqual((cat['slot'], cat['owner'], cat['tile'], cat['facing']), (0, 'solo', [3, 4], [-1, 0]))
        self.assertEqual((cat['hp'], cat['max_hp'], cat['shield'], cat['divine_shield']), (7, 10, 1, 2))
        choices = self.query(p, 'battle actions')['data']
        self.assertEqual(choices['request'], b['input']['request'])
        self.assertEqual((choices['actor'], choices['cat_id'], choices['local_poll']), (0, '12', True))
        self.assertIsNone(choices['legal_targets'])
        self.assertEqual([(a['kind'], a['index'], a['name']) for a in choices['slots']],
                         [('move', 0, 'test'), ('attack', 0, 'test'), ('spell', 1, 'test')])
        self.drive(p, 'scene reordered')
        r = self.query(p, 'battle actors')
        self.assertEqual((r['data'][0]['hp'], r['data'][0]['slot']), (5, 0))
        self.assertEqual(r['state']['battle']['turn'], 1)
        self.assertGreater(r['state']['battle']['input']['request'], choices['request'])
        self.drive(p, 'scene applied')
        self.query(p, 'battle actions', False)
        b = self.query(p, 'battle status')['state']['battle']
        self.assertEqual(b['native_applies'], 1)
        self.assertEqual(b['last_apply'], dict(actor=0, turn=1, kind='ability', target=[2, 5], direction=[-1, 0]))
        self.drive(p, 'scene removed')
        rows = self.query(p, 'battle actors')['data']
        self.assertFalse(rows[0]['present'])
        self.assertNotIn('hp', rows[0])
        self.assertTrue(rows[1]['present'])

    def test_preview_changes_inside_one_request_and_never_becomes_a_decision(self):
        p, _ = self.server('solo')
        self.drive(p, 'scene battle')
        first = self.query(p, 'battle actions')['data']
        self.assertEqual(first['preview_status'], 'none')
        self.assertIsNone(first['preview'])
        for kind, index, y in [('attack', 0, 4), ('move', 0, 5), ('spell', 1, 4)]:
            self.drive(p, 'scene preview-'+kind)
            r = self.query(p, 'battle actions')
            preview = r['data']
            self.assertEqual(preview['request'], first['request'])
            self.assertEqual(preview['preview_status'], 'observed')
            self.assertEqual(preview['preview'], dict(skill=dict(kind=kind, index=index),
                                                     target=[3, y], direction=[-1, 0]))
            self.assertIsNone(preview['legal_targets'])
            self.assertEqual(r['state']['battle']['native_applies'], 0)
            self.assertNotIn('last_player', r['state']['battle'])
        for mode, why in [('clear', 'none'), ('foreign', 'unverified_slot'), ('caster', 'unverified_slot'),
                          ('stale', 'unreadable'), ('remote', 'not_local')]:
            self.drive(p, 'scene preview-'+mode)
            v = self.query(p, 'battle actions')['data']
            self.assertIsNone(v['preview'])
            self.assertEqual(v['preview_status'], why)
            self.assertIsNone(v['legal_targets'])

    def test_native_target_lists_require_a_fresh_matching_bound_owner_poll(self):
        p, _ = self.server('solo')
        for name, mode, values in [('tiles', 0, [[2, 4], [3, 5]]), ('dir', 1, [[1, 0], [0, 1]]),
                                   ('diag', 2, [[-1, 1], [0, 1]]), ('empty', 1, [])]:
            with self.subTest(name=name):
                self.drive(p, 'scene skills-list-'+name)
                r = self.query(p, 'battle actions')
                self.assertEqual(r['data']['legal_targets'], dict(skill=dict(kind='attack', index=0),
                                                                 mode=mode, origin=[3, 4], values=values))
                self.assertEqual(r['state']['battle']['native_applies'], 0)
        for name in ('mismatch', 'mode', 'origin', 'null', 'overflow', 'count', 'repeat', 'zero', 'invalid', 'missing'):
            with self.subTest(name=name):
                self.drive(p, 'scene skills-list-'+name)
                poll = self.query(p, 'battle actions')['data']
                self.assertEqual(poll['preview_status'], 'observed')
                self.assertIsNone(poll['legal_targets'])

    def test_combat_buttons_bind_by_captured_skill_and_expire_without_the_menu(self):
        p, _ = self.server('solo')
        kinds = [('move', 0), ('attack', 0), ('bonus', 0), ('spell', 1)]
        for mode, reason in [('active', 'available'), ('cooldown', 'cooldown'), ('mode', 'blocked'),
                             ('trigger', 'unsupported_trigger'), ('disabled', 'disabled'),
                             ('instant', 'unsupported_target_mode'), ('skip', 'available'),
                             ('hidden', 'available'), ('dead', 'available'), ('empty', 'available')]:
            with self.subTest(mode=mode):
                self.drive(p, 'scene skills-'+mode)
                r = self.query(p, 'battle actions')
                poll = r['data']
                self.assertEqual(poll['button_status'], 'observed')
                want = []
                for kind, index in kinds:
                    if (mode == 'hidden' and kind == 'move') or (mode in ('skip', 'dead', 'empty') and kind == 'bonus'):
                        continue
                    why = reason if kind == 'attack' else 'available'
                    want.append(dict(skill=dict(kind=kind, index=index), reason=why, ready=why == 'available'))
                self.assertEqual(poll['buttons'], want)
                self.assertIsNone(poll['legal_targets'])
                self.assertIsNone(poll['preview'])
                self.assertEqual(r['state']['battle']['native_applies'], 0)
        self.drive(p, 'scene skills-expire')
        time.sleep(.8)
        stale = self.query(p, 'battle actions')['data']
        self.assertEqual(stale['request'], poll['request'])
        self.assertEqual((stale['button_status'], stale['buttons']), ('unobserved', []))

    def test_skill_button_fails_closed_on_ambiguous_binding(self):
        p, _ = self.server('solo')
        self.drive(p, 'scene skills-active')
        start = self.query(p, 'battle actions')['data']
        for mode in ('invalidate', 'owner', 'caster', 'name', 'tag', 'alias', 'duplicate', 'double',
                     'overflow', 'unbound', 'empty-press', 'missing-attack', 'remote', 'stale'):
            with self.subTest(mode=mode):
                self.drive(p, 'scene skills-'+mode)
                v = self.query(p, 'battle actions')['data']
                if mode == 'invalidate':
                    self.assertEqual(v['request'], start['request'])
                self.assertEqual(v['buttons'], [])
                expected = dict(stale='stale_subject', remote='not_local', duplicate='ambiguous_button',
                                double='ambiguous_button').get(mode, 'unverified_binding')
                self.assertEqual(v['button_status'], expected)
                self.assertIsNone(v['legal_targets'])

    def test_battle_poll_lifetime(self):
        p, _ = self.server('solo')
        for event in ('frozen', 'stale', 'reused', 'start', 'invalid'):
            self.drive(p, 'scene battle')
            self.query(p, 'battle actions')
            self.drive(p, 'scene ' + event)
            if event == 'stale':
                time.sleep(.8)
            self.query(p, 'battle actions', False)
            if event in ('start', 'invalid'):
                self.query(p, 'battle actors', False)

    def test_choice_requires_the_actual_native_application(self):
        p, _ = self.server('solo')
        for kind in ('changedchoice', 'uncounted', 'replayedend', 'applied'):
            self.drive(p, 'scene network')
            self.drive(p, 'scene '+kind)
            v = self.query(p, 'snapshot')['state']['battle']
            self.assertNotIn('last_player', v)
        self.drive(p, 'scene network')
        self.drive(p, 'scene peerchoice')
        b = self.query(p, 'snapshot')['state']['battle']
        record = b['last_player']
        self.assertGreater(record['request'], 0)
        self.assertEqual(record, dict(actor=0, owner='guest', turn=2, applied=8, kind='ability',
                                     request=record['request'], skill=dict(kind='move', index=0),
                                     target=[3, 2], direction=[-1, 0]))
        self.drive(p, 'scene reaction')
        self.drive(p, 'scene nextinput')
        b = self.query(p, 'snapshot')['state']['battle']
        self.assertEqual(b['last_apply']['target'], [9, 1])
        self.assertEqual(b['last_player'], record)
        self.assertEqual((b['turn'], b['native_applies']), (3, 2))
        self.drive(p, 'scene localend')
        b = self.query(p, 'snapshot')['state']['battle']
        self.assertEqual(b['last_player']['kind'], 'endturn')
        self.assertNotIn('skill', b['last_player'])
        self.assertEqual(b['last_player']['applied'], 9)
        self.assertGreater(b['last_player']['request'], record['request'])
        self.drive(p, 'scene halted')
        self.assertNotIn('last_player', self.query(p, 'snapshot')['state']['battle'])

    def test_map_retains_only_confirmed_previous_battle_values(self):
        p, _ = self.server('solo')
        for initial in ('network', 'battle'):
            self.drive(p, 'scene '+initial)
            self.drive(p, 'scene return-map')
            self.assertNotIn('previous', self.query(p, 'snapshot')['state']['battle'])
        self.drive(p, 'scene network')
        self.drive(p, 'scene firstturn')
        self.drive(p, 'scene peerchoice')
        self.drive(p, 'scene reaction')
        active = self.query(p, 'snapshot')['state']['battle']
        self.drive(p, 'scene return-level')
        level = self.query(p, 'snapshot')['state']
        self.assertEqual((level['scene'], level['scene_controllable']), ('LevelUp', True))
        self.assertFalse(level['map']['observed'])
        self.assertFalse(level['battle']['observed'])
        self.assertEqual(level['battle']['previous']['last_player'], active['last_player'])
        self.query(p, 'battle actions', False)
        self.drive(p, 'scene blocked-level')
        blocked = self.query(p, 'game status')['state']
        self.assertFalse(blocked['scene_controllable'])
        self.assertNotIn('previous', blocked['battle'])
        self.drive(p, 'scene return-map')
        v = self.query(p, 'map inspect')['state']['battle']
        self.assertEqual(v, level['battle'])
        self.assertFalse(v['observed'])
        previous = v['previous']
        self.assertEqual(set(previous), {'battle_id', 'turn', 'count', 'actions', 'native_applies',
                                         'player_base', 'last_apply', 'last_player'})
        self.assertEqual(previous['last_player'], active['last_player'])
        self.assertEqual(previous['last_apply']['target'], [9, 1])
        self.assertEqual(previous['last_player']['target'], [3, 2])
        self.assertEqual(self.query(p, 'game status')['state']['battle'], v)
        self.query(p, 'battle actions', False)
        self.drive(p, 'scene newnode')
        self.assertNotIn('previous', self.query(p, 'game status')['state']['battle'])

    def test_bad_or_partial_battle_cannot_be_recovered_as_complete(self):
        p, _ = self.server('solo')
        for bad in ('halted', 'changedchoice', 'unmeasured', 'newnode'):
            with self.subTest(case=bad):
                self.drive(p, 'scene network')
                self.drive(p, 'scene firstturn')
                self.drive(p, 'scene '+bad)
                self.drive(p, 'scene return-map')
                self.assertNotIn('previous', self.query(p, 'snapshot')['state']['battle'])

    def test_network_observer_fixture(self):
        p, _ = self.server('solo')
        self.drive(p, 'scene network')
        r = self.query(p, 'snapshot')
        b = r['state']['battle']
        self.assertTrue(b['lockstep'] and b['control_checked'] and b['barrier_open'])
        self.assertEqual((b['turn'], b['agreements'], b['queue_depth']), (2, 3, 2))
        self.assertEqual((b['battle_id'], b['rng_hash'], b['state_hash']),
                         tuple(f'{n:016x}' for n in (11, 15, 12)))
        self.assertEqual(b['actions'], dict(sent=4, applied=7, pending=1, outstanding=False))
        self.assertEqual((b['input']['owner'], b['input']['local_poll']), ('guest', False))
        self.assertEqual(r['data']['actors'][0]['passives']['count'], 2)
        self.assertEqual(r['data']['actors'][1]['owner'], 'host')
        self.drive(p, 'scene unmeasured')
        r = self.query(p, 'battle actors')
        self.assertFalse(r['state']['battle']['membership_read'])
        self.assertFalse(r['state']['battle']['waiting_input'])
        self.assertIsNone(r['data'][0]['present'])
        self.assertNotIn('hp', r['data'][0])
        self.drive(p, 'scene halted')
        b = self.query(p, 'battle status')['state']['battle']
        self.assertTrue(b['halted'])
        self.assertEqual(b['desyncs'], 1)
        self.assertFalse(b['waiting_input'])
        self.drive(p, 'scene newnode')
        self.query(p, 'battle actors', False)

    def ready_pair(self, profile):
        h, port = self.server(profile)
        g, _ = self.server(profile, port)
        for p in (h, g):
            self.wait(p, lambda s: s['stage']=='home')
            self.drive(p, 'box add 1 2')
        for p in (h, g):
            self.wait(p, lambda s: len(s['remote']['ids'])==2)
            self.drive(p, 'ready')
        return h, g

    def test_direct_joint(self):
        peers = self.ready_pair('direct')
        for p in peers:
            self.wait(p, lambda s: s['stage']=='prep')
            self.drive(p, 'launch')
        for p in peers:
            self.wait(p, lambda s: s['stage']=='adventure')
            state = self.query(p, 'snapshot')['state']
            self.assertEqual(state['last_start']['before'][0]['name'], 'StorageItems')
            self.assertFalse(state['act_seen'])
            report = self.check_report('joint', '--pid', p.pid)
            self.assertEqual(report['chapter'], 'alley')

    def test_two_readers_private_to_joint(self):
        h, g = self.ready_pair('default')
        self.wait(h, lambda s: s['route']['phase']=='editing')
        self.drive(h, 'route propose desert hard')
        self.wait(g, lambda s: s['route']['phase']=='proposed')
        self.assertEqual(self.query(g, 'route status')['state']['route']['act'], 'desert')
        self.drive(g, 'route accept 1')
        for p in (h, g):
            self.wait(p, lambda s: s['stage']=='prep')
            self.drive(p, 'scene act')
        self.assertEqual(len(self.query(h, 'party inspect')['data']), 4)
        for p in (h, g):
            self.drive(p, 'launch')
        reports = []
        for p, role in ((h, 'host'), (g, 'guest')):
            self.wait(p, lambda s: s['stage']=='adventure')
            reply = self.query(p, 'party inspect')
            s = reply['state']
            self.assertEqual(s['role'], role)
            self.assertTrue(s['act_seen'])
            self.assertEqual(s['start_callbacks'], 1)
            self.assertEqual(s['last_start']['before'][0]['name'], 'ActSelection')
            self.assertEqual(s['last_start']['after'][0]['name'], 'Map')
            self.assertEqual(s['stage'], 'adventure')
            self.assertEqual(s['route']['preference'], 'hard')
            self.assertEqual(s['actual'], 'desert.gon')
            self.assertEqual(s['peer_chapter'], 'desert.gon')
            team = {c['identity']: c for c in reply['data']}
            self.assertEqual(len(team), 4)
            self.assertEqual(team[101]['gear'][2], 'Hat')
            self.assertEqual(team[201]['gear'][2], 'Boots')
            reports.append(self.check_report('joint', '--pid', p.pid))
        with tempfile.TemporaryDirectory(dir=self.root) as tmp:
            files = [Path(tmp) / name for name in ('host.json', 'guest.json')]
            for path, report in zip(files, reports):
                path.write_text(json.dumps(report), encoding='utf-8-sig')
            self.assertEqual(self.check_report('pair', *files)['chapter'], 'desert')
            self.check_report('pair', *files, fixture=False, ok=False)
            self.check_report('pair', files[0], files[0], ok=False)
            files[1].write_text(json.dumps(dict(reports[1], receipt='0'*64)))
            self.assertIn('mismatch', self.check_report('pair', *files, ok=False)['error'])
            for path, p in zip(files, (h, g)):
                self.drive(p, 'scene stationary')
                r = self.check_report('shared-map', '--pid', p.pid)
                self.assertEqual((r['node_index'], r['node_count'], r['node_type']), (0, 3, 2))
                self.assertNotIn('fingerprint', r)
                path.write_text(json.dumps(r))
            self.assertEqual(self.check_report('pair', *files)['verified'], 'shared-map')
            self.drive(g, 'scene different')
            files[1].write_text(json.dumps(self.check_report('shared-map', '--pid', g.pid)))
            self.assertIn('mismatch', self.check_report('pair', *files, ok=False)['error'])


if __name__ == '__main__':
    unittest.main()
