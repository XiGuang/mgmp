"""Read the lab observer via the public CLI. No game, account or real slots."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import unittest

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

    def test_two_readers_private_to_joint(self):
        h, port = self.server('default')
        g, _ = self.server('default', port)
        for p in (h, g):
            self.wait(p, lambda s: s['stage']=='home')
            self.drive(p, 'box add 1 2')
        for p in (h, g):
            self.wait(p, lambda s: len(s['remote']['ids'])==2)
            self.drive(p, 'ready')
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


if __name__ == '__main__':
    unittest.main()
