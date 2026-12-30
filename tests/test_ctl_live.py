"""Read the lab observer via the public CLI. No game, account or real slots."""
import json
import os
from pathlib import Path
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
        self.assertEqual(first['local']['ids'], [1])
        self.assertEqual(len(self.query(p, 'cats list')['data']), 2)
        self.assertEqual(self.query(p, 'cat inspect 1')['data']['identity'], 101)
        self.assertEqual(self.query(p, 'party inspect')['data'][0]['owner'], 'solo')
        self.query(p, 'cat inspect 99', False)
        self.query(p, 'host route propose desert normal', False)
        self.assertEqual(self.query(p, 'status')['state']['local']['ids'], [1])
        self.drive(p, 'scene act')
        self.assertTrue(self.query(p, 'route status')['state']['act_active'])
        self.query(p, 'cats list', False)
        self.drive(p, 'scene start')
        trace = self.query(p, 'status')['state']['last_start']
        self.assertEqual(trace['before'][0]['name'], 'ActSelection')
        self.assertEqual(trace['after'][0]['name'], 'Map')
        self.drive(p, 'scene suspended')
        s = self.query(p, 'status')['state']
        self.assertFalse(s['act_active'])
        self.assertEqual(s['scenes'], [{'name': 'ActSelection', 'suspended': True}])
        self.assertGreater(s['tick_ms'], first['tick_ms'])
        samples = subprocess.check_output([CLI, '--live', '--json', '--pid', str(p.pid),
                                           '--watch', '3'], cwd=self.root, env=self.env, timeout=8)
        rows = [json.loads(line) for line in samples.splitlines()]
        self.assertEqual([r['id'] for r in rows], [1, 2, 3])
        self.assertEqual(len({r['state']['tick_ms'] for r in rows}), 3)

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
        self.assertEqual(b['last_apply'], dict(actor=0, turn=1, kind='ability', target=[2, 5]))
        self.drive(p, 'scene removed')
        rows = self.query(p, 'battle actors')['data']
        self.assertFalse(rows[0]['present'])
        self.assertNotIn('hp', rows[0])
        self.assertTrue(rows[1]['present'])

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
