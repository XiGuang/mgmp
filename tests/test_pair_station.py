"""Two station processes, two game fixtures, genuine pipe clients and a fake SDK."""
import ctypes
import json
import os
from pathlib import Path
import secrets
import subprocess
import sys
import tempfile
import time
import unittest

import test_ctl_live as live

RPC = None
if __name__ == '__main__':
    live.CLI, live.SERVER, RPC = (Path(sys.argv.pop(1)).resolve() for _ in range(3))


@unittest.skipUnless(RPC and os.name == 'nt', 'requires station fixture')
class Paired(unittest.TestCase):
    drive = live.LiveReader.drive
    wait = live.LiveReader.wait
    query = live.LiveReader.query
    control = live.LiveReader.control

    def setUp(self):
        temp = tempfile.TemporaryDirectory(prefix="mgmp-pair-")
        self.root = Path(temp.name)
        self.addCleanup(temp.cleanup)
        self.addCleanup(lambda: self.assertFalse(list(self.root.iterdir())))
        self.env = dict(os.environ, TEMP=temp.name, TMP=temp.name)
        kernel = ctypes.WinDLL('kernel32', use_last_error=True)
        create = kernel.CreateFileMappingW
        create.restype = ctypes.c_void_p
        create.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_uint32, ctypes.c_uint32,
                           ctypes.c_uint32, ctypes.c_wchar_p]
        self.handle = create(-1, None, 4, 0, 8*1024*1024, None)
        self.assertTrue(self.handle)
        self.addCleanup(kernel.CloseHandle, ctypes.c_void_p(self.handle))
        self.hostkey = secrets.token_hex(16)
        self.guestkey = secrets.token_hex(16)

    def start(self, mode, profile='control-pair'):
        guest = mode != '--host'
        key = self.guestkey if guest else self.hostkey
        env = dict(self.env, MGMP_LAB_KEY=key, MGMP_FIXTURE_KEY=key, MGMP_FIXTURE_MAPPING=str(self.handle))
        station = subprocess.Popen([RPC, mode], cwd=self.root, env=env, stdin=subprocess.PIPE,
                                   stdout=subprocess.PIPE, text=True)

        def close(p):
            p.stdin.close()
            p.stdout.close()
            try:
                self.assertEqual(p.wait(6), 0)
            finally:
                if p.poll() is None:
                    p.kill()
                    p.wait()

        info = subprocess.STARTUPINFO(lpAttributeList={'handle_list': [self.handle]})
        os.set_handle_inheritable(self.handle, True)
        try:
            args = [live.SERVER, profile] + (['27600'] if guest else [])
            game = subprocess.Popen(args, cwd=self.root, env=dict(env, MGMP_FIXTURE_STATION=str(station.pid)),
                                    startupinfo=info, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        except Exception:
            station.kill()
            station.wait()
            raise
        finally:
            os.set_handle_inheritable(self.handle, False)
        self.addCleanup(close, game)
        self.addCleanup(close, station)
        self.assertIn('port', json.loads(game.stdout.readline()))
        station.stdin.write(str(game.pid)+'\n')
        station.stdin.flush()
        self.assertEqual(station.stdout.readline(), 'ready\n')
        return game, station

    def run_cli(self, p, key, side=None, request=None, ok=True):
        cmd = [live.CLI, '--pair', '--pid', str(p.pid), '--json']
        if side:
            cmd.extend(['--side', side, '--batch'])
        else:
            cmd.append('--status')
        result = subprocess.run(cmd, env=dict(self.env, MGMP_LAB_KEY=key), cwd=self.root,
                                text=True, capture_output=True, timeout=9,
                                input=json.dumps(request)+'\n' if request else None)
        for value in (self.hostkey, self.guestkey, str(self.root), 'Mochi', 'Bean', '"pid"',
                      '"identity"', '"name"', '"run"', '"ids"', '"key"', '"ticket"'):
            self.assertNotIn(value, result.stdout+result.stderr)
        self.assertEqual(result.returncode, 0 if ok else 1, result.stdout+result.stderr)
        r = json.loads(result.stdout)
        self.assertEqual(r['mode'], 'pair')
        self.assertEqual(r['ok'], ok)
        return r

    def pair(self, profile='control-pair'):
        self.h, self.hs = self.start('--host')
        self.g, self.gs = self.start('--guest', profile)
        until = time.monotonic()+4
        while not self.run_cli(self.h, self.hostkey)['paired']:
            self.assertLess(time.monotonic(), until)
        self.assertTrue(self.run_cli(self.g, self.guestkey)['paired'])

    def request(self, side, n, command, ok=True, **params):
        return self.run_cli(self.h, self.hostkey, side, dict(id=n, command=command, **params), ok)

    def test_local_and_remote(self):
        self.pair()
        for p, key in ((self.h, self.hostkey), (self.g, self.guestkey)):
            self.assertEqual(self.control(p, 1, 'game play', 'refused', key=key)['reason'], 'invalid_request')
        guest = self.run_cli(self.g, self.guestkey, 'host', dict(id=1, command='game play'), False)
        self.assertEqual(guest['reason'], 'invalid_request')
        self.request('guest', 1, 'game play')
        self.assertTrue(self.request('guest', 1, 'game play')['replayed'])
        self.assertEqual(self.request('guest', 1, 'game load-lab', False)['reason'], 'stale_or_conflicting_id')
        self.assertEqual(self.drive(self.h, 'status')['plays'], 0)
        self.assertEqual(self.drive(self.g, 'status')['plays'], 1)
        self.request('host', 1, 'game play')
        for side in ('guest', 'host'):
            self.assertEqual(self.request(side, 2, 'game load-lab')['reason'], 'lab_home_observed')
            self.assertEqual(len(self.request(side, 3, 'cats list')['cats']), 2)
            self.request(side, 4, 'box add', cat=1)
            self.request(side, 5, 'box add', cat=2)
            self.assertEqual(self.request(side, 6, 'game status')['state']['local']['count'], 2)
            d = self.request(side, 7, 'diagnostic summary')['diagnostics']
            self.assertEqual(d['last_action']['id'], 5)
            self.assertFalse(d['frozen'])
        self.gs.stdin.close()
        self.assertEqual(self.gs.wait(5), 0)
        time.sleep(.08)
        self.assertEqual(self.run_cli(self.g, self.guestkey, ok=False)['reason'], 'link_stopped')

    def test_wrong_invitation_and_key(self):
        self.h, _ = self.start('--host')
        self.g, _ = self.start('--wrong')
        time.sleep(.35)
        self.assertFalse(self.run_cli(self.h, self.hostkey)['paired'])
        self.assertFalse(self.run_cli(self.g, self.guestkey)['paired'])
        self.assertEqual(self.run_cli(self.h, self.guestkey, ok=False)['reason'], 'invalid_request')
        self.assertEqual(self.request('guest', 1, 'game play', False)['reason'], 'not_paired')

    def test_remote_timeout_blocks_both_sides(self):
        self.pair('control-pair-disabled')
        r = self.request('guest', 1, 'game play', False, timeout_ms=1100)
        self.assertEqual(r['result'], 'timeout')
        self.assertEqual(self.request('host', 1, 'game play', False)['reason'], 'writes_frozen')
        self.assertEqual(self.request('guest', 2, 'game play', False)['reason'], 'writes_frozen')
        d = self.request('guest', 3, 'diagnostic summary')['diagnostics']
        self.assertTrue(d['frozen'])
        self.assertEqual(self.drive(self.g, 'status')['plays'], 0)


if __name__ == '__main__':
    unittest.main()
