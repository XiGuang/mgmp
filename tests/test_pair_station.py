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
from types import SimpleNamespace
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from automation import lab, paired

import test_ctl_live as live

RPC = None
if __name__ == '__main__':
    live.CLI, live.SERVER, RPC = (Path(sys.argv.pop(1)).resolve() for _ in range(3))


@unittest.skipUnless(RPC and os.name == 'nt', 'requires station fixture')
class PairFixture(unittest.TestCase):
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
        folder = getattr(self, 'station_dirs', {}).get(mode, self.root)
        station = subprocess.Popen([RPC, mode], cwd=folder, env=env, stdin=subprocess.PIPE,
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
        self.await_pair()

    def await_pair(self):
        until = time.monotonic()+4
        while not self.run_cli(self.h, self.hostkey)['paired']:
            self.assertLess(time.monotonic(), until)
        self.assertTrue(self.run_cli(self.g, self.guestkey)['paired'])

    def request(self, side, n, command, ok=True, **params):
        return self.run_cli(self.h, self.hostkey, side, dict(id=n, command=command, **params), ok)


class Cycles(PairFixture):
    def test_opt_in_only(self):
        self.pair()
        self.assertEqual(self.request('guest', 1, 'station status', False)['reason'], 'continuous_mode_required')
        self.assertEqual(self.request('host', 1, 'station prepare', False,
                                      generation=1, serial=7)['reason'], 'continuous_mode_required')
        self.request('guest', 2, 'station commit', False, generation=1, serial=7)
        self.assertFalse(self.request('guest', 3, 'game status')['frozen'])

    def test_attended_driver_can_stop_after_gameplay_freezes(self):
        self.env['MGMP_FIXTURE_CYCLE'] = '1'
        self.pair()
        driver = paired.Driver(paired.Endpoint(live.CLI, self.h.pid, self.hostkey), {})
        lease = paired.Lease(driver, 1, dict(serial=7, commit='a'*40))
        self.assertEqual(lease.check_pair()['generation'], 1)
        driver.probe('menu')
        self.assertFalse(driver.frozen)
        driver.frozen = True
        lease.switch(0)
        self.assertTrue(lease.sealed)
        self.assertFalse(driver.events)
        for game in (self.g, self.h):
            self.assertEqual(self.drive(game, 'status')['plays'], 0)
        with self.assertRaisesRegex(lab.Stop, 'sealed'):
            lease.switch(7)
        self.confirmed(0)

    def test_two_phase_commit(self):
        self.env['MGMP_FIXTURE_CYCLE'] = '1'
        self.pair()
        params = dict(generation=1, serial=8)
        for side in ('guest', 'host'):
            station = self.request(side, 1, 'station status')['station']
            self.assertEqual(station['generation'], 1)
            self.assertFalse(station['previous_clean'])
            self.assertEqual(station['transport'], dict(hello_restarts=0, frame=0, result=0, state=0, reason=0))
            self.assertGreater(station['remaining_ms'], 0)
            self.assertLessEqual(station['remaining_ms'], 5400000)
            self.request(side, 2, 'station commit', False, **params)
            self.request(side, 3, 'station prepare', False, generation=2, serial=8)
            self.request(side, 4, 'station prepare', False, generation=1, serial=6)
            self.request(side, 5, 'station prepare', False, generation=1, serial=8, path='private')
            self.request(side, 6, 'station prepare', False, generation=1, serial=2**32)
            r = self.request(side, 7, 'station prepare', **params)
            self.assertTrue(r['frozen'])
            self.assertFalse(r['dispatched'])
            self.assertTrue(self.request(side, 7, 'station prepare', **params)['replayed'])
            self.request(side, 8, 'station commit', False, generation=1, serial=9)
            self.assertEqual(self.request(side, 9, 'game play', False)['reason'], 'writes_frozen')
            self.assertIsNone(self.request(side, 10, 'diagnostic summary')['diagnostics']['last_action'])
        self.request('guest', 11, 'station commit', **params)
        self.assertFalse(self.request('host', 11, 'station status')['station']['committed'])
        self.request('host', 12, 'station commit', **params)
        self.confirmed(8)

    def confirmed(self, serial):
        # Only the test worker prints this line after the peer pulse exchange.
        import threading
        results = []
        readers = [threading.Thread(target=lambda s=s: results.append(s.stdout.readline()), daemon=True)
                   for s in (self.hs, self.gs)]
        for t in readers:
            t.start()
        for t in readers:
            t.join(4)
        self.assertEqual(results, [f'confirmed {serial}\n']*2)
        for game in (self.g, self.h):
            self.assertEqual(self.drive(game, 'status')['plays'], 0)


class Paired(PairFixture):
    def test_local_and_remote(self):
        # The host has already bound its deployment. Only the guest should
        # ever report this fixture, even when both cwd values are identical.
        self.h, self.hs = self.start('--host')
        log = self.root / 'mgmp_trace_20260101-185901.log'
        log.write_bytes(b'000023 0000 SESSION handshake complete -- Mochi\n')
        self.addCleanup(log.unlink)
        self.g, self.gs = self.start('--guest')
        self.await_pair()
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
            loaded = self.request(side, 2, 'game load-lab')
            self.assertEqual(loaded['reason'], 'lab_home_observed')
            game = self.h if side == 'host' else self.g
            self.assertNotIn('committed_home', self.query(game, 'snapshot')['state'])
            residents = self.request(side, 3, 'cats list')
            for field in ('committed_home', 'saved_outdoor', 'live_location'):
                self.assertNotIn(field, json.dumps([loaded, residents]))
            self.assertEqual(len(residents['cats']), 2)
            self.request(side, 4, 'box add', cat=1)
            self.request(side, 5, 'box add', cat=2)
            self.assertEqual(self.request(side, 6, 'game status')['state']['local']['count'], 2)
            d = self.request(side, 7, 'diagnostic summary')['diagnostics']
            self.assertEqual(d['last_action']['id'], 5)
            expected = [dict(seq=23, turn=0, event='handshake')] if side == 'guest' else []
            self.assertEqual(d['trace']['recent'], expected)
            self.assertFalse(d['frozen'])
        self.gs.stdin.close()
        self.assertEqual(self.gs.wait(5), 0)
        time.sleep(.08)
        self.assertEqual(self.run_cli(self.g, self.guestkey, ok=False)['reason'], 'link_stopped')

    def test_paired_room_and_departure(self):
        self.pair()
        self.request('guest', 1, 'session steam-join', False)
        self.request('host', 1, 'session steam-host', False, port=27600)
        tags = {}
        for side in ('host', 'guest'):
            self.request(side, 2, 'game play')
            self.request(side, 3, 'game load-lab')
            for c in self.request(side, 4, 'cats list')['cats']:
                self.assertRegex(c['tag'], '^[0-9a-f]{32}$')
                tags[c['tag']] = side
            self.request(side, 5, 'box add', cat=1)
            self.request(side, 6, 'session steam-host', False)
            self.request(side, 7, 'box add', cat=2)
        self.request('guest', 8, 'session steam-host', False)
        self.request('host', 8, 'session steam-join', False)
        self.assertEqual(self.request('guest', 9, 'session steam-join', False)['reason'],
                         'room_unavailable_for_pair')
        self.assertEqual(self.request('host', 9, 'session steam-host')['reason'], 'room_created')
        self.assertEqual(self.request('host', 10, 'session steam-approve', False)['reason'],
                         'paired_request_missing')
        self.wait_offer()
        self.assertEqual(self.request('guest', 20, 'session steam-join')['reason'], 'request_delivered')
        self.assertFalse(self.request('guest', 21, 'game status')['state']['connected'])
        self.assertTrue(self.request('host', 20, 'game status')['state']['pair']['applicant'])
        self.assertEqual(self.request('host', 21, 'session steam-approve')['reason'], 'paired_connected')
        for p, side in ((self.h, 'host'), (self.g, 'guest')):
            self.wait(p, lambda s: s['stage']=='home' and len(s['remote']['ids'])==2)
            r = self.request(side, 22, 'party inspect')
            self.assertTrue(r['party']['four'])
            self.assertEqual(len(tags), 4)
            self.assertEqual({a['tag']: a['owner'] for a in r['party']['members']}, tags)
            self.assertTrue(r['state']['connected'] and r['state']['pair']['matched'])
            self.assertEqual(r['state']['role'], side)
            self.request(side, 23, 'session steam-approve', False)
        self.request('guest', 24, 'box ready')
        self.request('host', 24, 'box ready')
        self.wait(self.h, lambda s: s['stage']=='route')
        vote = self.request('host', 25, 'route status')['route']
        choice = dict(act='alley', preference='normal')
        self.request('host', 26, 'route propose', round=vote['round'], **choice)
        self.wait(self.g, lambda s: s['route']['phase']=='proposed')
        offered = self.request('guest', 25, 'route status')['route']
        self.request('guest', 26, 'route accept', round=offered['round'], **choice)
        for p, side in ((self.h, 'host'), (self.g, 'guest')):
            self.wait(p, lambda s: s['stage']=='prep')
            self.assertEqual(self.request(side, 27, 'game status')['state']['scene'], 'ClassChooser')

    def wait_offer(self):
        for n in range(10,20):
            if self.request('guest', n, 'game status')['state']['pair']['offer']:
                return
            time.sleep(.05)
        self.fail('room offer missing')

    def test_scripted_scenario(self):
        self.pair()
        endpoint = paired.Endpoint(live.CLI, self.h.pid, self.hostkey)
        driver = paired.Driver(endpoint, dict(act='alley', preference='normal'))
        driver.probe('menu')
        driver.probe('home')
        driver.probe('prep', dict(host=[1, 2], guest=[2, 1]))
        self.assertIn('four_matching_owners', driver.marks)
        self.assertIn('same_agreed_route', driver.marks)
        self.assertFalse(driver.frozen)
        self.assertEqual(len(driver.events), 15)
        self.assertEqual({r['latest']['scene'] for r in driver.diagnostics().values()}, {'ClassChooser'})
        views = driver.both('party inspect')
        for v in views.values():
            v['state']['stage'] = 'home'
            for side in ('local', 'remote'):
                v['state'][side]['ready'] = False
        views['guest']['party']['members'][0]['owner'] = 'host'
        views['guest']['party']['members'][0]['tag'] = '0'*32
        with self.assertRaisesRegex(lab.Stop, 'party_changed'):
            paired.verify_party(views, driver.selected)

    def test_paired_battle_evidence(self):
        self.pair()
        for game in (self.h, self.g):
            self.drive(game, 'scene network')
        views = [self.request(side, 1, 'battle actors')['state']['battle'] for side in paired.SIDES]
        self.assertEqual(views[0]['roster_tag'], views[1]['roster_tag'])
        self.assertRegex(views[0]['roster_tag'], r'^[a-f0-9]{32}$')
        p = self.request('guest', 2, 'battle actions')['state']['battle']['input']
        self.assertEqual(p['actor'], 0)
        self.assertGreater(p['frame'], views[1]['input']['frame'])
        self.assertNotIn('poll_ms', p)
        repeat = self.request('guest', 2, 'battle actions')
        self.assertTrue(repeat['replayed'])
        self.assertEqual(repeat['state']['battle']['input'], p)
        self.drive(self.g, 'scene facing')
        page = self.request('guest', 3, 'battle actors')
        self.assertEqual(page['actors'][0]['facing'], [-1, 0])
        self.assertEqual(page['state']['battle']['roster_tag'], views[0]['roster_tag'])
        self.drive(self.g, 'scene hpchange')
        changed = self.request('guest', 4, 'battle status')['state']['battle']
        self.assertNotEqual(changed['roster_tag'], views[0]['roster_tag'])
        self.assertIsNotNone(changed['roster_tag'])
        self.drive(self.g, 'scene crowd')
        self.assertEqual(self.request('guest', 5, 'battle actors', page=10)['actors'][-1]['slot'], 253)
        self.drive(self.g, 'scene unmeasured')
        self.assertIsNone(self.request('guest', 6, 'battle status')['state']['battle']['roster_tag'])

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


class Preparation(PairFixture):
    def test_prep_on_both_stations(self):
        self.pair()
        driver = paired.Driver(paired.Endpoint(live.CLI, self.h.pid, self.hostkey),
                               dict(act='alley', preference='normal'))
        driver.probe('classes', dict(host=[1, 2], guest=[2, 1]))
        self.assertIn('both_storage_pages', driver.marks)
        for side in paired.SIDES:
            self.assertEqual([e['command'] for e in driver.events if e['side'] == side
                              and e['command'].startswith('class ')],
                             ['class select', 'class select', 'class confirm'])
            view = self.request(side, 150, 'prep inspect')
            self.assertEqual(view['state']['scene'], 'StorageItems')
            self.assertEqual(view['prep'], dict(observed=True, handles=[1, 2], focus=1, jobs=[], items=1))
            self.assertNotIn('9007199254740993', json.dumps(view))
            self.request(side, 151, 'class confirm', False)
            self.request(side, 152, 'prep focus', False, cat=3)
            self.request(side, 153, 'prep focus', cat=2)
            self.assertTrue(self.request(side, 153, 'prep focus', cat=2)['replayed'])
            self.assertEqual(self.request(side, 154, 'prep inspect')['prep']['focus'], 2)


class Combat(PairFixture):
    def test_turn_requests_both_directions(self):
        self.pair()
        driver = paired.Driver(paired.Endpoint(live.CLI, self.h.pid, self.hostkey),
                               dict(act='alley', preference='normal'))
        driver.probe('map')
        for game in (self.h, self.g):
            self.drive(game, 'scene owner-host')
        endpoint = driver.endpoint.request
        forwarded = []

        def request(side, packet):
            result = endpoint(side, packet)
            if packet['command'] == 'battle end-turn' and result['ok']:
                self.assertTrue(result['dispatched'])
                self.assertEqual(result['reason'], 'end_turn_observed')
                self.assertTrue(endpoint(side, packet)['replayed'])
                forwarded.append(side)
                self.drive(self.g if side == 'host' else self.h, 'scene receive-end')
            return result

        driver.endpoint.request = request
        checkpoint = driver.sync_check()
        for i, owner in enumerate(paired.SIDES):
            other = paired.SIDES[1-i]
            self.assertEqual(checkpoint['status'], 'PASS', (checkpoint, driver.latest))
            self.assertEqual(checkpoint['owner'], owner)
            poll = driver.latest[owner]['battle']['input']
            self.assertTrue(poll['end_turn']['ready'])
            self.assertFalse(driver.latest[other]['battle']['input']['end_turn']['ready'])
            params = dict(actor=0, turn=i, request=poll['request'], applied=i)

            def refuse(side, **fields):
                driver.sequence[side] += 1
                response = self.request(side, driver.sequence[side], 'battle end-turn', False, **fields)
                self.assertEqual(response['reason'], 'stale_battle_input')
                self.assertFalse(response['dispatched'])

            refuse(other, **params)
            refuse(owner, **dict(params, actor=1))
            refuse(owner, **params)  # station already consumed the observation
            point = checkpoint['end_point']
            checkpoint = driver.end_turn(point)
            self.assertEqual(checkpoint['reason'], 'end_turn_synchronized')
            self.assertEqual(checkpoint['applied'], i+1)
            self.assertEqual(checkpoint['last_player'], dict(kind='endturn', owner=owner, actor=0,
                                                            applied=i+1, turn=i))
            refuse(owner, **params)
            with self.assertRaisesRegex(lab.Stop, 'stable_battle_point_required'):
                driver.end_turn(point)
        self.assertEqual(forwarded, ['host', 'guest'])
        self.assertEqual([e['side'] for e in driver.events if e.get('synchronized')], forwarded)


class ConfirmTarget(PairFixture):
    def test_target_confirmation_uses_fresh_owner_list_and_matching_native_receipts(self):
        self.pair()
        driver = paired.Driver(paired.Endpoint(live.CLI, self.h.pid, self.hostkey),
                               dict(act='alley', preference='normal'))
        driver.probe('map')
        for n, side in enumerate(paired.SIDES):
            other = paired.SIDES[1-n]
            for game in (self.h, self.g):
                self.drive(game, 'scene skills-commit-'+side)
            point = driver.sync_check()
            self.assertEqual((point['status'], point['owner']), ('PASS', side))
            skill = dict(kind='attack', index=0)
            selected = driver.select_skill(point['select_point'], skill)
            poll = driver.latest[side]['battle']['input']
            self.assertEqual(poll['legal_targets'], dict(skill=skill, mode=1, origin=[3, 4],
                                                        values=[[1, 0], [-1, 0]]))
            self.assertIsNone(driver.latest[other]['battle']['input']['legal_targets'])
            params = dict(skill='attack', index=0, actor=0, turn=0, request=poll['request'],
                          applied=0, mode=1, x=-1, y=0)

            def invoke(who, ok=False, **changes):
                driver.sequence[who] += 1
                return self.request(who, driver.sequence[who], 'battle confirm', ok, **dict(params, **changes))

            self.assertEqual(invoke(other)['reason'], 'stale_battle_input')
            self.assertEqual(invoke(side, x=0, y=1)['reason'], 'target_unavailable')
            self.assertEqual(invoke(side)['reason'], 'stale_battle_input')
            driver.call(side, 'battle status')
            self.assertEqual(invoke(side, skill='move')['reason'], 'skill_unavailable')
            driver.call(side, 'battle status')
            self.assertEqual(invoke(side, mode=2)['reason'], 'target_unavailable')
            driver.call(side, 'battle status')
            result = invoke(side, True)
            self.assertEqual(result['reason'], 'ability_applied')
            self.assertEqual(result['ability'], dict(kind='ability', skill=skill, target=[3, 4], direction=[-1, 0]))
            self.assertTrue(result['dispatched'])
            self.assertTrue(self.request(side, driver.sequence[side], 'battle confirm', True, **params)['replayed'])
            self.assertEqual(invoke(side)['reason'], 'stale_battle_input')
            self.drive(self.g if side == 'host' else self.h, 'scene played-attack')
            for who in paired.SIDES:
                state = driver.call(who, 'battle status')['state']
                self.assertEqual(state['actions']['applied'], 1)
                self.assertEqual(state['actions']['sent'], int(who == side))
                player = state['battle']['last_player']
                self.assertEqual((player['owner'], player['skill'], player['target'], player['direction']),
                                 (side, skill, [3, 4], [-1, 0]))
            self.assertEqual(selected['applied'], 0)


class SelectSkill(PairFixture):
    def test_select_on_each_owner_and_never_on_peer(self):
        self.pair()
        driver = paired.Driver(paired.Endpoint(live.CLI, self.h.pid, self.hostkey),
                               dict(act='alley', preference='normal'))
        driver.probe('map')
        for n, side in enumerate(paired.SIDES):
            other = paired.SIDES[1-n]
            for game in (self.h, self.g):
                self.drive(game, 'scene skills-'+side)
            point = driver.sync_check()
            self.assertEqual((point['status'], point['owner']), ('PASS', side))
            poll = driver.latest[side]['battle']['input']
            self.assertTrue(poll['can_select'])
            self.assertFalse(driver.latest[other]['battle']['input']['can_select'])
            skill = dict(skill='spell', index=1) if n else dict(skill='attack', index=0)
            params = dict(skill, actor=0, turn=0, request=poll['request'], applied=0)

            def invoke(who, command='battle select', ok=False, **fields):
                driver.sequence[who] += 1
                return self.request(who, driver.sequence[who], command, ok, **fields)

            self.assertEqual(invoke(other, **params)['reason'], 'stale_battle_input')
            self.assertEqual(invoke(side, **dict(params, skill='spell', index=0))['reason'], 'skill_unavailable')
            self.assertEqual(invoke(side, **params)['reason'], 'stale_battle_input')
            driver.call(side, 'battle status')
            self.assertEqual(invoke(side, **dict(params, actor=1))['reason'], 'stale_battle_input')
            desired = dict(kind=skill['skill'], index=skill['index'])
            self.assertIn(desired, point['skills'])
            current = driver.select_skill(point['select_point'], desired)
            self.assertEqual(current['reason'], 'skill_preview_confirmed')
            self.assertNotIn('select_point', current)
            self.assertNotIn('end_point', current)
            receipt = driver.events[-1]
            self.assertTrue(receipt['preview_confirmed'])
            self.assertEqual((receipt['side'], receipt['parameters']), (side, params))
            self.assertEqual(receipt['reason'], 'skill_preview_observed')
            self.assertEqual(current['status'], 'PASS')
            self.assertEqual((current['applied'], current['native_applies']), (0, 0))
            self.assertIsNone(current['last_player'])
            observed = driver.latest[side]['battle']['input']
            self.assertEqual(observed['preview']['skill'], dict(kind=skill['skill'], index=skill['index']))
            self.assertEqual(observed['request'], poll['request'])
            self.assertIsNone(driver.latest[other]['battle']['input']['preview'])
            self.assertEqual(invoke(side, **dict(params, skill='move', index=0))['reason'], 'battle_input_spent')
            self.assertTrue(self.request(side, driver.sequence[side], 'battle select', False,
                                         **dict(params, skill='move', index=0))['replayed'])
            self.assertEqual(invoke(side, **params)['reason'], 'stale_battle_input')


class ReturnBase(PairFixture):
    @staticmethod
    def history(host):
        # Independent fixture traces. They are deliberately never requested
        # or sent as free-form text over the station protocol.
        lines = ['LOCKSTEP armed ('+('host' if host else 'client')+')',
                 'RESUME checkpoint confirmed gen=1 id=1111222233334444 target=1',
                 'RESUME entry verified gen=1 type=5 node=1 rng=88889999aaaabbbb attempt=0',
                 'LOCKSTEP control split agreed across 2 player(s)',
                 'LOCKSTEP join barrier OPEN']
        for turn in range(3):
            lines.extend([f'LOCKSTEP turn {turn} hash rng=000000000000000f state=000000000000000c '
                          'queue=2 chars=2/2 battle=000000000000000b membership_read=1',
                          f'LOCKSTEP turn {turn} AGREES with peer {int(host)} (rng+queue+state)'])
            if turn < 2:
                direction = '->' if host == (turn == 0) else '<-'
                lines.extend([f'LOCKSTEP {direction} cat 0 endturn slot=0:0 target=(0,0) gon=-',
                              'APPLY type=3(endturn) abil=none target=(0,0) dir=(0,0) '
                              'actor=private_test rng=0000000000000456'])
        lines.append('RESUME checkpoint confirmed gen=2 id=2222333344445555 target=0')
        return ''.join(f'{n:06} 0000 {line}\n' for n, line in enumerate(lines, 1)).encode('ascii')

    def prepare_end(self, *, at_map=True):
        self.station_dirs = {}
        logs = {}
        for side in paired.SIDES:
            folder = self.station_dirs['--'+side] = self.root / side
            folder.mkdir()
            self.addCleanup(folder.rmdir)
            logs[side] = folder / 'mgmp_trace_20260101-000005.log'
            logs[side].touch()
            self.addCleanup(logs[side].unlink)
        self.pair()
        driver = paired.Driver(paired.Endpoint(live.CLI, self.h.pid, self.hostkey),
                               dict(act='alley', preference='normal'))
        if at_map:
            driver.probe('map')
        enter = driver.enter_battle

        def ready():
            self.drive(self.h, 'scene path-paired')
            self.drive(self.g, 'scene path-disabled')
            return enter()

        driver.enter_battle = ready
        return driver, logs


class Return(ReturnBase):
    def test_terminal_end_turn(self):
        driver, logs = self.prepare_end()
        origin = driver.joint_key
        endpoint = driver.endpoint.request
        snapshots = []

        def request(side, packet):
            result = endpoint(side, packet)
            if result['ok'] and packet['command'] == 'map select':
                self.drive(self.g, 'scene entry')
                self.drive(self.g, 'scene owner-host')
            if result['ok'] and packet['command'] == 'battle end-turn':
                self.drive(self.g if side == 'host' else self.h, 'scene receive-end')
                if side == 'guest':
                    for role, game in zip(paired.SIDES, (self.h, self.g), strict=True):
                        self.drive(game, 'scene return-level')
                        with logs[role].open('ab') as out:
                            out.write(b''.join(self.history(role == 'host').splitlines(keepends=True)[:-1]))
                    # The two stations may now certify the same combat log.
                    # Neither station has observed the return checkpoint yet.
                    reports = driver.diagnostics()
                    states = {k: v['latest']['previous'] for k, v in reports.items()}
                    for report in reports.values():
                        self.assertNotIn('receipt', report['trace']['combat'])
                    snapshots.append(paired.battle_return.verify(driver.last_agreed['readings'][-1],
                        driver.entry, states, reports, dict(kind='endturn'), upgrading=True))
                    for role, game in zip(paired.SIDES, (self.h, self.g), strict=True):
                        self.drive(game, 'scene return-map')
                        with logs[role].open('ab') as out:
                            out.write(self.history(role == 'host').splitlines(keepends=True)[-1])
            return result

        driver.endpoint.request = request
        point = driver.enter_battle()
        guest = driver.end_turn(point['end_point'])
        proof = driver.end_turn(guest['end_point'])
        self.assertEqual((proof['status'], proof['reason']), ('PASS', 'common_map_return'))
        self.assertEqual(proof['direct_exits'], [dict(index=2, type=12, combat=False, host='unbound_button',
                                                    guest='unbound_button', stable=True)])
        self.assertEqual((proof['host_actions'], proof['guest_actions'], proof['compared_turns']), (1, 1, 3))
        self.assertEqual((proof['last_player']['owner'], proof['turn']), ('guest', 2))
        self.assertEqual(len(snapshots), 1)
        self.assertFalse(snapshots[0]['returned'])
        self.assertEqual(snapshots[0]['last_player'], proof['last_player'])
        for role in paired.SIDES:
            combat = driver.last_return_evidence['diagnostics'][role]['trace']['combat']
            self.assertEqual(combat['action_receipt'], snapshots[0]['action_receipt'])
            self.assertNotEqual(combat['receipt'], combat['action_receipt'])
        self.assertEqual([e['side'] for e in driver.events if e.get('synchronized')], ['host', 'guest'])
        self.assertIsNone(driver.entry)
        self.assertTrue(driver.events[-1]['returned'])
        self.assertEqual(driver.joint_key[1], 1)
        self.assertEqual(origin[6], driver.joint_key[6])
        self.assertNotEqual(origin[5], driver.joint_key[5])
        self.assertNotIn('private_test', json.dumps(driver.last_return_evidence))
        run = object.__new__(paired.Run)
        run.out = self.root
        run.report = dict(status='PASS', uncovered=['battle'], mode='fixture', generation=1,
                          started='fixture', kit_commit='c'*40)
        run.save(driver)
        summary = run.out / 'summary.json'
        self.addCleanup(summary.unlink)
        command = [sys.executable, '-B', paired.battle_sync.__file__, summary, '--last-return']
        replay = subprocess.run(command, text=True, capture_output=True)
        self.assertEqual((replay.returncode, replay.stderr), (0, ''), replay.stdout)
        self.assertEqual(json.loads(replay.stdout), dict({k: v for k, v in proof.items() if k != 'utc'},
                                                       mode='fixture', source='offline_replay'))
        changed = json.loads(summary.read_bytes())
        changed['commands'][-1]['parameters']['request'] += 1
        self.assertEqual(paired.battle_return.audit(changed)['reason'], 'missing_final_command')
        for action, marker in ((driver.end_turn, guest['end_point']),
                               (lambda p: driver.verify_action(p, dict(kind='ability', target=[1, 1],
                                direction=[1, 0], skill=dict(kind='move', index=0))), guest['action_point'])):
            with self.assertRaisesRegex(lab.Stop, 'stable_battle_point_required'):
                action(marker)
        with self.assertRaisesRegex(lab.Stop, 'joint_battle_required'):
            driver.return_check()
        self.assertFalse(driver.frozen)


class UpgradeJourney(ReturnBase):
    def upgrade_chain(self, logs, endpoint):
        def transition(upgrade):
            for role, game in zip(paired.SIDES, (self.h, self.g), strict=True):
                self.drive(game, 'scene '+('level-'+upgrade if upgrade else 'return-map'))
                lines = self.history(role == 'host').splitlines(keepends=True)
                if upgrade != 'guest':
                    with logs[role].open('ab') as out:
                        out.write(b''.join(lines[:-1]) if upgrade else lines[-1])

        def request(side, packet):
            result = endpoint(side, packet)
            if not result['ok']:
                return result
            if packet['command'] == 'map select':
                self.drive(self.g, 'scene entry')
                self.drive(self.g, 'scene owner-host')
            if packet['command'] == 'battle end-turn':
                self.drive(self.g if side == 'host' else self.h, 'scene receive-end')
                if side == 'guest':
                    transition('host')
            if packet['command'] == 'level select':
                self.assertEqual((packet['sequence'], packet['index']), (int(side == 'guest'), 0))
                self.drive(self.g if side == 'host' else self.h, 'scene level-first')
                transition('guest' if side == 'host' else None)
            return result

        return request

    def test_automatic_upgrades_and_full_policy_return(self):
        driver, logs = self.prepare_end(at_map=False)
        driver.kit = dict(serial=11)
        driver.endpoint.request = self.upgrade_chain(logs, driver.endpoint.request)
        with self.assertRaisesRegex(lab.Stop, 'stable_level_point_required'):
            driver.call('host', 'level select', frame=4, request=1, index=0, sequence=0)
        run = object.__new__(paired.Run)
        run.out = self.root
        run.completed = []
        run.index = driver.kit
        run.commit = 'a'*40
        run.generation = 1
        run.driver = driver
        driver.save = run.save
        run.station = self.hs
        run.args = SimpleNamespace(host_cats=None, guest_cats=None, continuous=True)
        run.report = run.new_report('encounter')
        run.report.update(mode='fixture', kit_commit='c'*40)
        summary = self.root / 'summary.json'
        self.addCleanup(summary.unlink, missing_ok=True)
        self.addCleanup((self.root / 'round-001.json').unlink, missing_ok=True)
        run.scenario('encounter')
        self.assertEqual((run.report['status'], run.report['reason']), ('PASS', None), run.report.get('policy_audit'))
        run.archive()
        proof = run.report['policy_audit']
        self.assertEqual((proof['status'], proof['reason'], proof['level_choices']),
                         ('PASS', 'autonomous_map_return', 2))
        self.assertEqual(proof['mode'], 'fixture')
        self.assertEqual(run.report['uncovered'], ['gear', 'outcome', 'settlement'])
        self.assertEqual([(e['command'], e['side']) for e in driver.events[-4:]],
                         [('battle end-turn', 'host'), ('battle end-turn', 'guest'),
                          ('level select', 'host'), ('level select', 'guest')])
        report = json.loads(summary.read_bytes())
        self.assertEqual(report['session_status'], 'PASS')
        self.assertEqual(json.loads((self.root/'round-001.json').read_bytes())['policy_audit'], proof)
        for key in ('synchronized_battle_actions', 'confirmed_upgrades', 'traced_player_actions'):
            self.assertEqual(report[key], dict(host=1, guest=1))
        self.assertNotIn('private_option', json.dumps(report))
        self.assertNotIn('private_test', json.dumps(report))
        for option in ('--last-policy', '--last-return'):
            replay = subprocess.run([sys.executable, '-B', paired.battle_sync.__file__, summary, option],
                                    text=True, capture_output=True)
            self.assertEqual((replay.returncode, replay.stderr), (0, ''), replay.stdout)
            result = json.loads(replay.stdout)
            self.assertEqual((result['level_choices'], result['mode']), (2, 'fixture'))
        report['commands'][-1]['parameters']['sequence'] = 0
        self.assertEqual(paired.battle_return.audit(report)['reason'], 'wrong_level_command')


class LevelBase(PairFixture):
    def setUp(self):
        super().setUp()
        self.pair()
        self.d = paired.Driver(paired.Endpoint(live.CLI, self.h.pid, self.hostkey),
                               dict(act='alley', preference='normal'))
        self.d.probe('map')
        for game in (self.h, self.g):
            self.drive(game, 'scene owner-host')
        self.assertEqual(self.d.sync_check()['status'], 'PASS')
        for game in (self.h, self.g):
            self.drive(game, 'scene played-attack')
            self.drive(game, 'scene return-level')
        self.d.both()

    def read(self, who, mode, reason='observed'):
        game = self.h if who == 'host' else self.g
        self.drive(game, 'scene level-'+mode)
        result = self.d.call(who, 'game status')
        self.assertIs(result['dispatched'], False)
        self.assertNotIn('private_option', json.dumps(result))
        state = result['state']
        self.assertEqual(state['scene'], 'LevelUp')
        self.assertNotIn('identity', json.dumps(state))
        value = state['level']
        self.assertEqual(value['reason'], reason, value)
        self.assertIs(value['observed'], reason == 'observed')
        self.assertEqual(value['battle_id'], state['previous']['battle_id'])
        return value


class LevelChoice(LevelBase):
    def test_original_callback_and_cross_machine_privacy(self):
        writes = list(self.d.events)
        a = self.read('host', 'host')
        b = self.read('guest', 'host')
        raw = self.query(self.g, 'level inspect')['data']
        self.assertTrue(raw['offer']['options'][0]['name'].startswith('private_option'))
        self.assertGreater(raw['frame'], b['frame'])
        self.assertIsNone(a['last'])
        self.assertEqual(a['offer']['offer_tag'], b['offer']['offer_tag'])
        self.assertIn(a['offer']['subject'], [c['tag'] for c in self.d.selected['host']])
        self.assertTrue(all(c['ready'] for c in a['offer']['choices']))
        self.assertEqual(len(a['offer']['choices']), 4)
        swapped = self.read('guest', 'reordered')
        self.assertNotEqual(swapped['offer']['offer_tag'], a['offer']['offer_tag'])
        changed = self.read('guest', 'other')
        self.assertNotEqual(changed['offer']['offer_tag'], a['offer']['offer_tag'])
        self.assertGreater(changed['offer']['request'], b['offer']['request'])
        for mode, why in [('unknown', 'unknown_owner'), ('short', 'missing_options'),
                          ('duplicate', 'ambiguous_option'), ('wrong', 'wrong_binding'),
                          ('repeat', 'duplicate_button'), ('absent', 'missing_binding'),
                          ('unbound', 'missing_binding'), ('committed', 'already_chosen')]:
            self.assertNotIn('offer', self.read('guest', mode, why))
        self.query(self.g, 'level inspect', False)
        for mode, index, why in [('disabled', 1, 'disabled'), ('pending', 2, 'cooldown')]:
            choice = self.read('guest', mode)['offer']['choices'][index]
            self.assertEqual((choice['ready'], choice['reason']), (False, why))
        a = self.read('host', 'guest')['offer']
        b = self.read('guest', 'guest')['offer']
        self.assertEqual(a['owner'], 'guest')
        self.assertEqual(a['offer_tag'], b['offer_tag'])
        self.assertIn(a['subject'], [c['tag'] for c in self.d.selected['guest']])
        for game in (self.h, self.g):
            self.drive(game, 'scene level-applied')
            self.drive(game, 'scene return-map')
        results = self.d.both()
        for side, offer in (('host', a), ('guest', b)):
            level = results[side]['state']['level']
            self.assertFalse(level['observed'])
            self.assertEqual(level['last'], dict(owner='guest', request=offer['request'],
                             subject=offer['subject'], offer_tag=offer['offer_tag'], sequence=1, index=1))
        self.assertEqual(self.d.events, writes)


class LevelControl(LevelBase):
    def send(self, who, view, index, success=False, *, sequence=0, retry=False):
        if not retry:
            self.d.sequence[who] += 1
        return self.request(who, self.d.sequence[who], 'level select', success, index=index,
                            frame=view['frame'], sequence=sequence, request=view['offer']['request'])

    def test_only_owner_can_click_once_and_only_on_current_page(self):
        wrong = self.read('guest', 'host')
        self.assertEqual(self.send('guest', wrong, 1)['reason'], 'wrong_level_owner')
        self.assertEqual(self.send('guest', wrong, 1)['reason'], 'stale_level_choice')
        disabled = self.read('host', 'disabled')
        self.assertEqual(self.send('host', disabled, 1)['reason'], 'level_choice_unavailable')
        old = self.read('host', 'host')
        self.drive(self.h, 'scene level-reordered')
        self.assertEqual(self.send('host', old, 1)['reason'], 'stale_level_choice')
        view = self.read('host', 'host')
        self.assertEqual(self.send('host', view, 4)['reason'], 'level_choice_unavailable')
        self.assertEqual(self.send('host', self.read('host', 'host'), 1, sequence=1)['reason'],
                         'stale_level_choice')
        for seq, owner in enumerate(('host', 'guest')):
            views = {s: self.read(s, owner) for s in paired.SIDES}
            peer = 'guest' if owner == 'host' else 'host'
            result = self.send(owner, views[owner], 1, True, sequence=seq)
            self.assertIs(result['dispatched'], True)
            self.assertEqual(result['reason'], 'level_choice_observed')
            self.assertTrue(self.send(owner, views[owner], 1, True, sequence=seq, retry=True)['replayed'])
            self.assertFalse(self.send(owner, views[owner], 1, sequence=seq)['dispatched'])
            self.drive(self.h if peer == 'host' else self.g, 'scene level-applied')
            for s, r in self.d.both().items():
                v = r['state']['level']
                self.assertFalse(v['observed'])
                self.assertEqual(v['last'], dict(owner=owner, sequence=seq+1, index=1,
                    request=views[s]['offer']['request'], offer_tag=views[s]['offer']['offer_tag'],
                    subject=views[s]['offer']['subject']))
        ignored = self.read('host', 'ignored')
        result = self.send('host', ignored, 0, sequence=2)
        self.assertTrue(result['dispatched'])
        self.assertEqual((result['result'], result['reason']), ('failed', 'level_choice_changed'))
        self.assertTrue(result['frozen'])
        self.assertFalse(self.send('host', ignored, 1, sequence=2)['dispatched'])


class Receipts(PairFixture):
    def check_abilities(self, owner):
        self.pair()
        driver = paired.Driver(paired.Endpoint(live.CLI, self.h.pid, self.hostkey),
                               dict(act='alley', preference='normal'))
        driver.probe('map')
        for game in (self.h, self.g):
            self.drive(game, 'scene owner-'+owner)
        writes = len(driver.events)
        current = driver.sync_check()
        self.assertEqual(current['status'], 'PASS', current)
        for index, (kind, slot) in enumerate((('move', 0), ('attack', 0), ('spell', 1)), 1):
            self.assertEqual(current['owner'], owner)
            marker = current['action_point']
            expected = dict(kind='ability', skill=dict(kind=kind, index=slot),
                            target=[3, 5 if kind == 'move' else 4], direction=[-1, 0])
            # Simulate the game's decision and the other game's receipt
            # independently, outside the station and its read-only check.
            for game in (self.h, self.g):
                self.drive(game, 'scene played-'+kind)
            current = driver.verify_action(marker, expected)
            self.assertEqual(current['status'], 'PASS', (current, driver.latest))
            self.assertEqual(current['last_player'], dict(expected, turn=0, actor=0, owner=owner, applied=index))
            self.assertEqual(current['next_boundary'], 'not_observed')
            self.assertEqual(current['compared_turns'], 0)
            self.assertEqual(len(driver.events), writes)
            with self.assertRaisesRegex(lab.Stop, 'stable_battle_point_required'):
                driver.verify_action(marker, expected)
        self.assertEqual(len(driver.battle_checks), 4)
        self.assertFalse(driver.frozen)
        for game in (self.h, self.g):
            self.drive(game, 'scene return-level')
        levels = driver.both('game status')
        for game in (self.h, self.g):
            self.drive(game, 'scene return-map')
        points = driver.both('map inspect')
        for side in paired.SIDES:
            previous = points[side]['map']['previous']
            state = levels[side]['state']
            self.assertEqual((state['scene'], state['controllable']), ('LevelUp', True))
            self.assertNotIn('map', state)
            self.assertFalse(levels[side]['dispatched'])
            self.assertEqual(state['previous'], previous)
            self.assertEqual(previous['native_applies'], 3)
            self.assertEqual(previous['actions']['applied'], 3)
            self.assertEqual(previous['actions']['sent'], 3 if side == owner else 0)
            self.assertEqual(previous['last_player']['skill'], dict(kind='spell', index=1))
            self.assertEqual(previous['last_player']['owner'], owner)
            self.assertNotIn('input', previous)
            self.assertNotIn('poll_ms', json.dumps(previous))
            self.assertNotIn('end_turn', json.dumps(previous))

    def test_host_receipts(self):
        self.check_abilities('host')

    def test_guest_receipts(self):
        self.check_abilities('guest')


class Journey(PairFixture):
    def test_both_departures_and_map(self):
        self.pair()
        driver = paired.Driver(paired.Endpoint(live.CLI, self.h.pid, self.hostkey),
                               dict(act='alley', preference='normal'))
        driver.probe('map')
        self.assertIn('joint_map_verified', driver.marks)
        self.assertEqual(driver.map_summary, dict(count=3, at=0, act='alley', samples=2))
        for side in paired.SIDES:
            self.assertEqual(sum(e['command'] == 'adventure launch' and e['side'] == side
                                 for e in driver.events), 1)
            r = self.request(side, 150, 'map inspect')
            self.assertTrue(r['map']['observed'])
            self.assertNotIn('"sample_ms"', json.dumps(r))
            self.assertNotIn('"launch_hash"', json.dumps(r))
            self.assertNotIn('"tick_ms"', json.dumps(r))
        self.drive(self.g, 'scene wrongmarker')
        self.assertFalse(self.request('guest', 151, 'map inspect')['map']['observed'])
        self.drive(self.g, 'scene different')
        samples = {side: self.request(side, 152, 'map inspect') for side in paired.SIDES}
        with self.assertRaisesRegex(lab.Stop, 'joint_map_mismatch'):
            paired.map_checkpoint(samples, driver.selected, driver.choice)
        self.drive(self.h, 'scene path-paired')
        self.drive(self.g, 'scene path-disabled')
        for side in paired.SIDES:
            m = self.request(side, 153, 'map inspect')['map']
            self.assertEqual(m['direct_status'], 'observed')
            edge, = m['direct_combat']
            self.assertEqual(m['direct_count'], 2)
            self.assertEqual(m['direct_other'], [dict(index=2, type=12, ready=False, reason='unbound_button')])
            self.assertIs(edge['ready'], side == 'host')
            params = dict(node=1, at=0, type=5, frame=m['frame'])
            if side == 'host':
                stale = self.request(side, 154, 'map select', False, **dict(params, frame=params['frame']+1))
                self.assertEqual(stale['reason'], 'stale_map_choice')
            res = self.request(side, 155, 'map select', False, **params)
            self.assertEqual(res['reason'], 'stale_map_choice' if side == 'host' else 'wrong_role')
            self.assertFalse(res['dispatched'])
            driver.sequence[side] = 155
        endpoint = driver.endpoint.request

        def request(side, packet):
            result = endpoint(side, packet)
            if packet['command'] == 'map select' and result['ok']:
                self.assertEqual(side, 'host')
                self.assertTrue(endpoint(side, packet)['replayed'])
                # A synthetic guest EnterNode is independent of the host receipt.
                self.drive(self.g, 'scene entry')
                self.drive(self.g, 'scene owner-host')
            return result

        driver.endpoint.request = request
        point = driver.enter_battle()
        self.assertEqual(point['status'], 'PASS')
        self.assertIn('joint_battle_input', driver.marks)
        self.assertEqual(driver.entry['index'], 1)
        self.assertEqual([e['side'] for e in driver.events if e.get('joint_entry')], ['host'])
        for side in paired.SIDES:
            self.assertEqual(driver.latest[side]['entry'], driver.entry)
            self.assertNotIn('sample_ms', json.dumps(driver.latest[side]))
        with self.assertRaisesRegex(lab.Stop, 'joint_map_required'):
            driver.enter_battle()


if __name__ == '__main__':
    unittest.main()
