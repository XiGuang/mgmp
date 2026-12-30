"""Run the station against real ctl pipes backed by two isolated game fixtures."""
import json
from pathlib import Path
import secrets
import subprocess
import sys
import unittest

import test_ctl_live as live

RPC = None
if __name__ == '__main__':
    live.CLI, live.SERVER, RPC = (Path(sys.argv.pop(1)).resolve() for _ in range(3))


@unittest.skipUnless(RPC, 'provide ctl, observer and station fixture')
class StationRPC(unittest.TestCase):
    setUp = live.LiveReader.setUp
    server = live.LiveReader.server
    drive = live.LiveReader.drive
    wait = live.LiveReader.wait
    control = live.LiveReader.control
    check_empty = live.LiveReader.check_empty
    control_ready_pair = live.LiveReader.control_ready_pair
    pack = live.LiveReader.pack

    def station(self, p, wrong_key=False):
        secret = secrets.token_hex(16) if wrong_key else self.env['MGMP_FIXTURE_KEY']
        proc = subprocess.Popen([RPC, str(p.pid)], cwd=self.root, stdin=subprocess.PIPE, text=True,
                                stdout=subprocess.PIPE, env=dict(self.env, MGMP_LAB_KEY=secret))

        def stop():
            proc.stdin.close()
            proc.stdout.close()
            try:
                self.assertEqual(proc.wait(5), 0)
            finally:
                if proc.poll() is None:
                    proc.kill()
                    proc.wait()
        self.addCleanup(stop)

        def call(n, name='', expected='success', **args):
            line = n if isinstance(n, str) else json.dumps(dict(id=n, command=name, **args))
            proc.stdin.write(line + '\n')
            proc.stdin.flush()
            raw = proc.stdout.readline()
            self.assertLessEqual(len(raw), 16385)
            for private in (secret, self.env['MGMP_FIXTURE_KEY'], 'Mochi', str(self.root),
                            '"id_key"', '"ids"', '"name"', '"identity"', '"run"', '"pid"',
                            '"tick_ms"', '"launch_hash"', '"cat_id"', '"key"', '"preview_equipment"'):
                self.assertNotIn(private, raw)
            ans = json.loads(raw)
            self.assertEqual(ans['result'], expected, ans)
            self.assertIs(ans['ok'], expected == 'success')
            return ans
        return call

    def test_reject_noncanonical_and_unknown(self):
        p, _ = self.server('control')
        call = self.station(p)
        for text in ('{}', 'not-json', '[]', '{"id":1,"id":1,"command":"game play"}',
                     '{"id":1,"command":"game play","command":"game play"}',
                     '{"id":1.0,"command":"game play"}', 'x'*513):
            self.assertEqual(call(text, expected='refused')['reason'], 'invalid_request')
        for cmd, args in [('session join', {}), ('game load-lab 2', {}), ('adventure prepare', {}),
                          ('game play\nsession host', {}), ('box add', {}), ('box add', dict(cat=0)),
                          ('box add', dict(cat=True)), ('box remove', dict(cat=129)),
                          ('box remove', dict(cat=2**32+1)), ('game play', dict(timeout_ms=249)),
                          ('game play', dict(timeout_ms=20001)), ('game play', dict(cat=1)),
                          ('diagnostic summary', dict(path='x')), ('game status', dict(data={})),
                          ('route accept', dict(round=0, act='alley', preference='normal'))]:
            self.assertEqual(call(1, cmd, 'refused', **args)['reason'], 'invalid_request')
        for n in (0, -1, True, 2**53, 2**64):
            call(n, 'game play', 'refused')
        self.assertEqual(self.drive(p, 'status')['plays'], 0)
        self.assertEqual(call(1, 'game status')['state']['scene'], 'MainMenu')

    def test_pid_bound_actions_and_receipts(self):
        p, _ = self.server('control')
        other, _ = self.server('control')
        call = self.station(p)
        self.assertEqual(self.station(other, True)(1, 'game play', 'refused')['reason'], 'invalid_request')
        self.assertEqual(call(1, 'game load-lab', 'refused')['reason'], 'precondition')
        self.assertEqual(call(2, 'game play')['reason'], 'picker_observed')
        self.assertTrue(call(2, 'game play')['replayed'])
        for n in (1, 2):
            self.assertEqual(call(n, 'game load-lab', 'refused')['reason'], 'stale_or_conflicting_id')
        self.assertEqual(call(3, 'game load-lab')['reason'], 'lab_home_observed')
        self.assertEqual(call(4, 'box add', 'refused', cat=1)['reason'], 'unknown_cat_handle')
        self.assertEqual([c['cat'] for c in call(5, 'cats list')['cats']], [1, 2])
        self.assertEqual(call(6, 'box add', cat=2)['reason'], 'box_add_observed')
        self.assertTrue(call(6, 'box add', cat=2)['replayed'])
        call(6, 'box add', 'refused', cat=1)
        self.assertEqual([c['boxed'] for c in call(7, 'cats list')['cats']], [False, True])
        self.assertEqual(call(8, 'box remove', cat=2)['reason'], 'box_remove_observed')
        self.assertEqual(call(9, 'game status')['state']['local']['count'], 0)
        self.assertEqual(self.drive(p, 'status')['plays'], 1)
        self.assertEqual(self.drive(other, 'status')['plays'], 0)

    def test_freeze_after_timeout_and_action_failure(self):
        for mode, expected in (('control-disabled', 'timeout'), ('control-reject', 'failed')):
            p, _ = self.server(mode)
            call = self.station(p)
            if expected == 'timeout':
                result = call(4, 'game play', expected, timeout_ms=450)
            else:
                call(1, 'game play')
                call(2, 'game load-lab')
                call(3, 'cats list')
                result = call(4, 'box add', expected, cat=1)
            self.assertTrue(result['frozen'])
            self.assertEqual(call(5, 'game play', 'refused')['reason'], 'writes_frozen')
            d = call(6, 'diagnostic summary')['diagnostics']
            self.assertEqual(d['last_action'], result)
            self.assertTrue(d['frozen'])

    def test_disconnected_observer(self):
        p, _ = self.server('ordinary')
        call = self.station(p)
        self.assertTrue(call(1, 'game play', 'failed')['frozen'])
        d = call(2, 'diagnostic summary', 'failed')
        self.assertTrue(d['diagnostics']['frozen'])
        self.assertIsNone(d['diagnostics']['latest'])

    def test_both_endpoints_and_route(self):
        host, guest = self.control_ready_pair()
        h, g = self.station(host), self.station(guest)
        choice = dict(act='alley', preference='normal')
        for p, call, role in ((host, h, 'host'), (guest, g, 'guest')):
            self.wait(p, lambda x: x['stage'] == 'route')
            r = call(11, 'party inspect')
            self.assertEqual(r['state']['role'], role)
            self.assertTrue(r['party']['four'])
            self.assertEqual(call(12, 'route propose', 'refused', round=0, **choice)['reason'],
                             'route_not_observed')
            vote = call(13, 'route status')['route']
            self.assertIn(choice['act'], vote['available'])
        self.assertEqual(g(14, 'route propose', 'refused', round=vote['round'], **choice)['reason'],
                         'wrong_role')
        h(14, 'route propose', round=vote['round'], **choice)
        self.wait(guest, lambda x: x['route']['phase'] == 'proposed')
        g(15, 'route accept', round=vote['round']+1, **choice)
        for p, call in ((host, h), (guest, g)):
            self.wait(p, lambda x: x['stage'] == 'prep')
            self.assertEqual(call(16, 'diagnostic summary')['diagnostics']['last_connected']['scene'],
                             'ClassChooser')


if __name__ == '__main__':
    unittest.main()
