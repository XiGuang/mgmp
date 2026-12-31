"""Two local TCP game fixtures, two real batch controllers, no station or game."""
import json
from pathlib import Path
import secrets
import shutil
import sys
import tempfile
import unittest
from unittest.mock import patch

import test_ctl_live as live
import test_pair_station as station
from automation import duo, lab, local_adventure, local_menu, paired, policy_replay

if __name__ == '__main__':
    live.CLI, live.SERVER = (Path(sys.argv.pop(1)).resolve() for _ in range(2))


@unittest.skipUnless(live.SERVER, 'requires local TCP fixtures')
class LocalEncounter(unittest.TestCase):
    setUp = live.LiveReader.setUp
    check_empty = live.LiveReader.check_empty
    server = live.LiveReader.server
    drive = live.LiveReader.drive
    wait = live.LiveReader.wait
    upgrade_chain = station.UpgradeJourney.upgrade_chain

    @staticmethod
    def history(host):
        lines = station.ReturnBase.history(host).decode('ascii').splitlines()
        roster = ['000002 0000 LOCKSTEP battle roster: 2 cats, 2 human, 1 local (auto split)']
        for slot in range(2):
            role = 'LOCAL' if (slot == 0) == host else 'peer'
            roster.append(f'000002 0000 LOCKSTEP cat {slot} {role} hp=8/10 tile=({slot+2},1) brain=fixture')
        lines[3:3] = roster
        direction = '<-' if host else '->'
        lines = [s.replace(direction+' cat 0 endturn', direction+' cat 1 endturn') for s in lines]
        return ('version: '+lab.BUILD+'\n'+'\n'.join(lines)+'\n').encode('ascii')

    def test_local_batch_without_station_version(self):
        self.exercise('encounter')

    def test_suspend_on_first_stable_map(self):
        self.exercise('map')

    def exercise(self, goal):
        self.h, port = self.server('control-pair-local')
        key = self.env['MGMP_FIXTURE_KEY']
        self.env['MGMP_FIXTURE_KEY'] = secrets.token_hex(16)
        self.g, peer_port = self.server('control-pair-local', port)
        self.assertEqual(port, peer_port)
        probe = object.__new__(local_menu.LocalBox)
        probe.goal = goal
        probe.keys = dict(host=key, guest=self.env['MGMP_FIXTURE_KEY'])
        probe.sequences = {}
        probe.report = dict(mode='fixture', started=lab.utc(), commit='c'*40, checks=[], box_counts={},
                            player_actions=0, status='NOT_RUN',
                            intro={s: {'hold': 'released'} for s in duo.SIDES})
        out = tempfile.TemporaryDirectory()
        self.addCleanup(out.cleanup)
        probe.root = Path(out.name)
        logs = {}
        peers = dict(host=self.h, guest=self.g)
        for side, game in peers.items():
            self.wait(game, lambda s: s['stage'] == 'home')
            folder = probe.root / side
            folder.mkdir()
            shutil.copyfile(live.CLI, folder / 'mgmp_ctl.exe')
            logs[side] = folder / 'mgmp_trace_20260101-000005.log'
            logs[side].touch()
        probe.controller = lambda side: (probe.root / side, peers[side].pid)
        probe.read = lambda side: lab.snapshot(*probe.controller(side), source='fixture')
        probe.connected_run = probe.read('host')['state']['run']

        def refused(side, run, reason):
            number = probe.sequences[side] = probe.sequences.get(side, 0) + 1
            row = lab.control(*probe.controller(side), probe.keys[side], number, 'session suspend',
                              selection=dict(run=f'{run:016x}'))
            self.assertEqual((row['result'], row['reason'], row['dispatched']), ('refused', reason, False))

        refused('host', int(probe.connected_run), 'precondition')
        probe.roster = probe.pack()
        original = paired.Driver.enter_battle
        send = local_adventure.LocalEndpoint.request

        def enter(driver):
            self.assertIsNone(driver.kit)
            self.drive(self.h, 'scene path-paired')
            self.drive(self.g, 'scene path-disabled')
            return original(driver)

        def request(endpoint, side, packet):
            route = self.upgrade_chain(logs, lambda s, p: send(endpoint, s, p))
            return route(side, packet)

        with patch.object(paired.Driver, 'enter_battle', enter), patch.object(
                local_adventure.LocalEndpoint, 'request', request):
            result = local_adventure.run(probe)
        if goal == 'encounter':
            self.assertTrue(result['returned'])
            self.assertEqual(probe.report['synchronized_battle_actions'], dict(host=1, guest=1))
            self.assertEqual(probe.report['confirmed_upgrades'], dict(host=1, guest=1))
            self.assertEqual([row['ranking'] for row in probe.report['battle_policy']],
                             [dict(boundary=[x, 1], basis='poll', tile=[3, 4]) for x in (2, 3)])
            self.assertTrue(json.loads((probe.root / 'last-agreed.json').read_bytes())['last_agreed'])
        else:
            self.assertIn('joint_map_verified', probe.report['checks'])
            self.assertNotIn('host_native_entry', probe.report['checks'])
        self.assertNotIn('station_serial', probe.report)
        refused('guest', int(probe.connected_run), 'precondition')
        refused('host', 1 if int(probe.connected_run) != 1 else 2, 'stale_run')
        # The two hidden fixture windows receive real PostMessage calls. Model
        # the foreground restriction without touching the developer's desktop.
        windows = {s: local_menu.game_window(game.pid) for s, game in peers.items()}
        active = windows['guest']
        requests, ignored = [], []
        send_key = local_menu.window_key

        def key(window, *args, **kwargs):
            if window != active:
                ignored.append(window)
                return True  # Queued does not mean the game accepted the input.
            return send_key(window, *args, **kwargs)

        def foreground():
            nonlocal active
            if active == windows['guest'] and 'guest_native_menu' in probe.report['checks']:
                active = windows['host']
                requests.append(active)
            return active

        try:
            with patch.object(lab, 'foreground_window', foreground), \
                    patch.object(local_menu, 'window_key', key):
                local_adventure.suspend(probe)
        except lab.Stop as exc:
            self.fail((str(exc), len(ignored), len(requests)))
        self.assertFalse(ignored)
        self.assertEqual(requests, [windows['host']])
        for side in duo.SIDES:
            self.assertEqual(probe.report['checks'].count(side+'_pause_key'), 1)
            self.assertEqual(probe.report['checks'].count(side+'_native_menu'), 1)
            self.assertTrue(any('Cutscene' in row for row in probe.report['exit_scenes'][side]))
            self.assertEqual(probe.report['exit_intro'][side]['hold'], 'released')
            self.assertIn('SaveSelectionScreen', probe.report['exit_scenes'][side][-1])
        for game in peers.values():
            game.stdin.close()
            self.assertEqual(game.wait(6), 0)
        probe.mark('closed')
        if goal == 'map':
            return
        for path in logs.values():
            with path.open('a', encoding='ascii') as outlog:
                outlog.write('000050 0000 RESUME joint suspend ticket=1 gen=2\n'
                             '000051 0000 RESUME returned to menu via native quit\n'
                             '000052 0000 LOCKSTEP done: 1 sent, 2 applied, 0 still pending, 0 desync(s)\n'
                             '000053 0000 LOCKSTEP 3 turn hash(es) compared and agreed\n')
        row = probe.report
        row['status'] = result['status']
        local_adventure.verify_closed(probe)
        self.assertEqual((row['policy_audit']['verified_actions'], row['two_raw_logs']), (2, 'PASS'))
        self.assertEqual(row['verified_encounter']['compared_turns'], 3)
        self.assertEqual(policy_replay.audit(row)['mode'], 'fixture')
        logs['host'].write_bytes(logs['host'].read_bytes().split(b'000053')[0])
        with self.assertRaisesRegex(lab.Stop, 'missing_agreement_total'):
            local_adventure.verify_closed(probe)
        row.update(status='INCONCLUSIVE', reason='native_quit_unconfirmed')
        local_adventure.verify_closed(probe)
        self.assertEqual(row['reason'], 'native_quit_unconfirmed')
        self.assertEqual(row['two_raw_logs'], 'INCONCLUSIVE')
        self.assertEqual(row['trace_issues'][0]['code'], 'missing_agreement_total')


if __name__ == '__main__':
    unittest.main()
