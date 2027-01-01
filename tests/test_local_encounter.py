"""Two local TCP game fixtures, two real batch controllers, no station or game."""
import json
import copy
from pathlib import Path
import secrets
import shutil
import sys
import tempfile
import unittest
from types import SimpleNamespace
from unittest.mock import patch

import test_ctl_live as live
import test_pair_station as station
from automation import duo, lab, local_adventure, local_menu, paired, policy_replay
from automation import local_agent, local_journey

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

    def rejoined_trace(self):  # Separate TCP session registered as test_local_reconnect.
        # Only the log preamble differs. Exercise the same two controllers,
        # upgrades, return, suspension, and truncated-log rejection.
        original = self.history

        def rejoined(host):
            return original(host).replace(
                b'checkpoint confirmed gen=1 id=1111222233334444 target=1',
                b'both maps ready gen=1 attempt=0 auto_entry=1').replace(
                b'000006 0000 LOCKSTEP turn 0 hash',
                b'000005 0000 RESUME opening verified gen=1 hash=123456789abcdef0\n000006 0000 LOCKSTEP turn 0 hash')

        self.history = rejoined
        self.exercise('encounter')

    def test_agent_uses_only_bound_inputs(self):
        console = local_agent.Console()
        console.auto = 5
        console.lines.put('takeover')
        queue = console.lines.get
        state = dict.fromkeys(('battle_id', 'turn', 'owner', 'actor', 'rng_hash', 'state_hash',
                               'queue_depth', 'actions'))
        driver = SimpleNamespace(last_agreed=dict(readings=[dict(host=state)]), policy=[])
        for kind in ('move', 'attack', 'spell'):
            skill = dict(kind=kind, index=0)
            point = dict(owner='host', skills=[skill], action_point='one')
            target = dict(mode=1, x=-1, y=0)
            preview = dict(confirm_point='two', targets=[target], confirm_skill=skill)
            lines = iter(['{"at":"old","use":0}', '{"at":"one","use":true}', '{"at":"one","use":1,"use":0}',
                          '{"at":"one","use":"end"}', '{"at":"one","inspect":true}', '{"at":"one","use":0}',
                          '{"at":"one","target":0}', '{"at":"two","auto":1}', '{"at":"two","target":-1}',
                          '{"at":"two","target":0}'])
            with patch.object(console.lines, 'get', side_effect=lambda **kw: next(lines) if 'timeout' in kw
                              else queue(**kw)), patch.object(paired, 'emit') as emit:
                plan = console.choose(driver, point, [], 'attack', {})
                self.assertEqual(console.auto, 0)
                self.assertEqual(plan, dict(reason='agent', skill=skill))
                self.assertEqual(console.target(driver, preview, [3, 4]), (preview, target))
                self.assertEqual(sum(c.args[0].get('event') == 'rejected' for c in emit.call_args_list), 7)
        console.lines.put('quit')
        with patch.object(paired, 'emit'), self.assertRaisesRegex(lab.Stop, 'agent_stopped'):
            console.choose(driver, point, [], 'attack', {})

    def test_agent_continuation_needs_fresh_manual_commands(self):
        from automation import local_reconnect
        console = local_agent.Console()
        console.auto = 9
        state = dict(battle_id='same', owner='guest')
        driver = SimpleNamespace(agent=console, kit=None, last_agreed=dict(readings=[dict(guest=state)]),
                                 policy=[dict(battle_id='same', synchronized=True)] * 64)
        limit = dict(status='INCONCLUSIVE', reason='action_limit', battle_id='same', actions=64)
        prompt = dict(battle_id='same', at='new', skills=[], end=True, step=64)
        lines = ['{"at":"new","auto":1}', '{"at":"old","use":"end"}', '{"at":"new","use":"end"}']
        with patch.object(paired, 'emit') as emit, patch.object(console.lines, 'get', side_effect=lines):
            self.assertEqual(console.ask(driver, prompt, []), dict(reason='agent', skill=None))
            self.assertEqual(sum(c.args[0].get('event') == 'rejected' for c in emit.call_args_list), 2)
        with patch.object(local_reconnect.battle_player, 'play_node', return_value=limit) as first, \
                patch.object(local_reconnect.battle_player, 'run', return_value=limit) as more:
            self.assertIs(local_reconnect.play_attended(driver), limit)
            self.assertEqual(console.auto, 0)
            more.assert_called_once_with(driver, 64, levelups=True)
            more.reset_mock()
            for rejected in (dict(limit, status='FAIL'), dict(limit, reason='point_changed'),
                             dict(limit, battle_id='other'), dict(limit, returned=True)):
                first.return_value = rejected
                self.assertIs(local_reconnect.play_attended(driver), rejected)
            first.return_value = limit
            driver.policy[-1] = dict(battle_id='same', synchronized=False)
            self.assertIs(local_reconnect.play_attended(driver), limit)
            driver.policy[-1]['synchronized'] = True
            driver.agent = None
            self.assertIs(local_reconnect.play_attended(driver), limit)
            more.assert_not_called()

    def test_agent_timeout_preserves_failure_during_read_only_inspection(self):
        from automation import local_reconnect
        from unittest.mock import Mock
        probe = Mock(interactive=True, report=dict(operations=[]))
        probe.wait_pair.return_value = {s: dict(scene='Battle') for s in duo.SIDES}
        recovery = object.__new__(local_reconnect.Recovery)
        recovery.probe = probe
        recovery.expected = ('1', 'a'*16, 'b'*16)
        failure = lab.Stop('ability_sync_timeout', 'INCONCLUSIVE')
        with patch.object(local_adventure, 'run', side_effect=failure):
            with self.assertRaises(lab.Stop) as stopped:
                recovery.run(1)
            self.assertIs(stopped.exception, failure)
            probe.agent.frontier.assert_called_once()
            self.assertEqual(probe.agent.frontier.call_args.kwargs['stop'], 'stop')
            probe.wait_pair.assert_called_once()
            self.assertTrue(probe.wait_pair.call_args.args[1]({}))
            probe.dispatch.assert_not_called()
        probe.agent.frontier.reset_mock()
        probe.report.update(writes_frozen=True, pending_level=dict(readings=[]))
        probe.wait_pair.return_value = {s: dict(scene='LevelUp') for s in duo.SIDES}
        failure = lab.Stop('missing_level_offer', 'INCONCLUSIVE')
        with patch.object(local_adventure, 'run', side_effect=failure):
            with self.assertRaises(lab.Stop) as stopped:
                recovery.run(1)
            self.assertIs(stopped.exception, failure)
            probe.agent.frontier.assert_called_once()
            self.assertEqual(probe.agent.frontier.call_args.args[1],
                             [dict(side=s, scene='LevelUp') for s in duo.SIDES])
            probe.dispatch.assert_not_called()
        probe.agent.frontier.reset_mock()
        with patch.object(local_adventure, 'run', side_effect=lab.Stop('unexpected_action_count', 'FAIL')):
            with self.assertRaisesRegex(lab.Stop, 'unexpected_action_count'):
                recovery.run(1)
            probe.agent.frontier.assert_not_called()

    def test_late_ai_receipt(self):
        peer, _ = self.server('solo')

        def sample(scene):
            self.drive(peer, 'scene '+scene)
            return live.LiveReader.query(self, peer, 'battle actors')

        self.drive(peer, 'scene network')
        player = sample('peerchoice')['state']['battle']['last_player']
        result = sample('late-ai')
        battle = result['state']['battle']
        self.assertEqual(battle['last_apply'], dict(actor=2, turn=3, kind='endturn'))
        self.assertEqual(battle['last_player'], player)
        row = result['data'][2]
        self.assertEqual((row['owner'], row['controller'], row['tile']), ('ai', 'generic', [5, 7]))
        removed = sample('late-removed')
        self.assertFalse(removed['data'][2]['present'])
        self.assertEqual(removed['state']['battle']['last_apply'], battle['last_apply'])
        for mode in ('late-player', 'late-reuse'):
            self.drive(peer, 'scene network')
            self.assertIsNone(sample(mode)['state']['battle']['last_apply']['actor'])

    def test_suspend_on_first_stable_map(self):
        self.exercise('map')

    def direct_result_after_upgrades(self):  # Separate TCP session, like rejoined_trace.
        self.run_events(direct=True)

    def test_local_event_after_upgrades(self):
        self.run_events(direct=False)

    def run_events(self, direct):
        console = local_agent.Console()
        responses = []

        def answer(msg):
            if 'receipt' in msg:
                responses.append(msg['agent'])
            elif msg.get('event') == 'route_frontier':
                console.lines.put_nowait(json.dumps(dict(at=msg['at'], action='suspend')))
            elif 'skills' in msg:
                item = dict(use='end') if msg['step'] == 0 else dict(auto=1)
                console.lines.put(json.dumps(dict(at=msg['at'], **item)))

        with patch.object(paired, 'emit', answer):
            self.exercise('run', console, direct=direct)
        self.assertEqual(responses, [True, False])

    def event_transition(self, probe, peers, logs, dispatch, direct):
        def append(side, msg, tag='RESUME'):
            with logs[side].open('ab') as stream:
                stream.write(f'000033 0000 {tag} {msg}\n'.encode('ascii'))

        def send(side, command, **args):
            if command == 'event select':
                self.assertEqual(side, 'guest')
                params = args['selection']
                self.assertEqual((params['node'], params['index'], params['count']), (2, 0, 2))

                def refuse(role, choice, reason):
                    seq = probe.sequences[role] = probe.sequences.get(role, 0)+1
                    r = lab.control(*probe.controller(role), probe.keys[role], seq, command, selection=choice)
                    self.assertEqual((r['result'], r['dispatched'], r['reason']), ('refused', False, reason))

                refuse('host', params, 'not_event_owner')
                for role in peers:
                    seq = probe.sequences[role] = probe.sequences.get(role, 0)+1
                    reply = lab.control(*probe.controller(role), probe.keys[role], seq, 'event finish', selection=params)
                    self.assertEqual((reply['dispatched'], reply['reason']), (False, 'event_offer_changed'))
                refuse('guest', dict(params, sequence=params['sequence']+1), 'event_offer_changed')
                refuse('guest', dict(params, offer='ffffffffffffffff'), 'event_offer_changed')
            if command == 'treasure open':
                params = args['selection']
                seq = probe.sequences[side] = probe.sequences.get(side, 0)+1
                reply = lab.control(*probe.controller(side), probe.keys[side], seq, command,
                                    selection=dict(params, sequence=params['sequence']+1))
                self.assertEqual((reply['dispatched'], reply['reason']), (False, 'treasure_entry_changed'))
            if command == 'shop exit':
                self.assertEqual(side, 'host')
                params = args['selection']
                for role, choice, reason in [('guest', params, 'not_shop_host'),
                                             ('host', dict(params, node=3), 'shop_entry_changed')]:
                    seq = probe.sequences[role] = probe.sequences.get(role, 0)+1
                    reply = lab.control(*probe.controller(role), probe.keys[role], seq, command, selection=choice)
                    self.assertEqual((reply['result'], reply['dispatched'], reply['reason']), ('refused', False, reason))
            result = dispatch(side, command, **args)
            if command == 'map select' and args['selection']['type'] == 12:
                self.assertEqual((side, args['selection']['node']), ('host', 4))
                for mode in ('wrong', 'house', 'stolen', 'double', 'chest'):
                    self.drive(self.g, 'scene shop-'+mode)
                    self.assertFalse(probe.read('guest')['state']['shop_exit']['ready'])
                self.drive(self.g, 'scene shop-ready')
                for s in peers:
                    append(s, 'checkpoint confirmed gen=7 id=000000000000abd1 target=1')
                    append(s, 'entry verified gen=7 type=12 node=4 rng=000000000000abcd attempt=0')
                    append(s, 'node 0000000000003456 at node entry AGREES with peer '+str(int(s == 'host'))+
                           ' (rng+history+cats+inventory)', 'NODEHASH')
                return result
            if command == 'shop exit':
                self.assertEqual(probe.report['operations'][-1]['reason'], 'shop_returned')
                append(side, '-> shop exit', 'CHOICE')
                self.drive(self.g, 'scene after-shop')
                for s in peers:
                    append(s, 'checkpoint confirmed gen=8 id=000000000000abd2 target=0')
            if command == 'map select' and args['selection']['type'] == 13:
                self.assertEqual((side, args['selection']['node']), ('host', 3))
                for mode in ('shop', 'house', 'stolen', 'double', 'wrong', 'opened'):
                    self.drive(self.g, 'scene treasure-'+mode)
                    self.assertFalse(probe.read('guest')['state']['treasure']['ready'])
                self.drive(self.g, 'scene treasure-ready')
                for s in peers:
                    append(s, 'checkpoint confirmed gen=5 id=000000000000abcf target=1')
                    append(s, 'entry verified gen=5 type=13 node=3 rng=000000000000abcd attempt=0')
                    append(s, 'node 0000000000002345 at node entry AGREES with peer '+str(int(s == 'host'))+
                           ' (rng+history+cats+inventory)', 'NODEHASH')
                return result
            if command == 'treasure open':
                self.assertEqual(probe.report['operations'][-1]['reason'], 'treasure_returned')
                if side == 'guest':
                    append(side, 'suppressed local shop purchase -- the host owns the run', 'CHOICE')
                append(side, 'checkpoint confirmed gen=6 id=000000000000abd0 target=0')
            if command == 'map select':
                self.assertEqual(side, 'host')
                self.assertEqual(args['selection']['type'], 9)
                for mode, reason in [('title', 'event_title'), ('unbound', 'incomplete_event_bindings'),
                                     ('unknown', 'unknown_event_subject'), ('wrong-scene', 'wrong_event_scene'),
                                     ('duplicate', 'duplicate_event_button'), ('short', 'bad_event_options'),
                                     ('bad-end', 'wrong_event_binding'), ('double-end', 'multiple_event_buttons')]:
                    self.drive(self.g, 'scene event-'+mode)
                    state = probe.read('guest')['state']
                    self.assertIn('PauseMenu', [p['name'] for p in state['scenes'] if p['controllable']])
                    self.assertIn('Map', [p['name'] for p in state['scenes'] if p['suspended']])
                    self.assertEqual(state['scene'], 'Event')
                    self.assertEqual(state['event'], dict(observed=False, reason=reason))
                self.drive(self.g, 'scene event-home')
                self.assertEqual(probe.read('guest')['state']['event']['available'], [1])
                if direct:
                    for game in peers.values():
                        self.drive(game, 'scene event-direct')
                else:
                    self.drive(self.g, 'scene event-guest')
                for s in peers:
                    append(s, 'checkpoint confirmed gen=3 id=000000000000abcd target=1')
                    append(s, 'entry verified gen=3 type=9 node=2 rng=000000000000abcd attempt=0')
                    for point in ('node entry', 'the event screen'):
                        append(s, 'node 0000000000001234 at '+point+' AGREES with peer '+str(int(s == 'host'))+
                               ' (rng+history+cats+inventory)', 'NODEHASH')
            if command == 'event select':
                refuse('guest', params, 'event_spent')
                for s, game in peers.items():
                    self.drive(game, 'scene event-end')
                    prefix = '-> event option' if s == 'guest' else "applied the host's event choice: option"
                    append(s, prefix+" 0/2 ('a')", 'CHOICE')
            if command == 'event finish':
                self.assertEqual(probe.report['operations'][-1]['reason'], 'event_closed')
                append(side, 'checkpoint confirmed gen=4 id=000000000000abce target=0')
            return result

        return send

    def exercise(self, goal, console=None, *, direct=False):
        self.h, port = self.server('control-pair-local')
        key = self.env['MGMP_FIXTURE_KEY']
        self.env['MGMP_FIXTURE_KEY'] = secrets.token_hex(16)
        self.g, peer_port = self.server('control-pair-local', port)
        self.assertEqual(port, peer_port)
        probe = object.__new__(local_menu.LocalBox)
        probe.goal = goal
        probe.agent = console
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
        if goal == 'run':
            probe.dispatch = self.event_transition(probe, peers, logs, probe.dispatch, direct)
        original = paired.Driver.enter_battle
        send = local_adventure.LocalEndpoint.request

        def enter(driver):
            self.assertIsNone(driver.kit)
            self.drive(self.h, 'scene path-paired')
            self.drive(self.g, 'scene path-disabled')
            return original(driver)

        def request(endpoint, side, packet):
            route = self.upgrade_chain(logs, lambda s, p: send(endpoint, s, p))
            reply = route(side, packet)
            if packet['command'] == 'battle actors':
                prior = reply['state']
                self.assertEqual(endpoint.skill_names(prior), ('test', {1: 'test'}))
                stale = json.loads(json.dumps(prior))
                stale['battle']['input']['request'] += 1
                with self.assertRaisesRegex(lab.Stop, 'skill_input_changed'):
                    endpoint.skill_names(stale)
            return reply

        with patch.object(paired.Driver, 'enter_battle', enter), patch.object(
                local_adventure.LocalEndpoint, 'request', request):
            result = local_adventure.run(probe)
        if goal == 'run':
            self.assertEqual((result['status'], result['reason']), ('INCONCLUSIVE', 'unhandled_route_node'))
            self.assertEqual(probe.report['frontier_stop'], 'agent')
            self.assertEqual(probe.report['joint_map']['at'], 4)
            self.assertEqual(probe.report['checks'].count('joint_event_return'), 1)
            self.assertEqual(probe.report['checks'].count('joint_treasure_return'), 1)
            self.assertEqual(len(probe.report['journey']), 4)
            self.assertEqual(probe.report['confirmed_upgrades'], dict(host=1, guest=1))
            self.assertEqual(probe.report['synchronized_battle_actions'], dict(host=1, guest=1))
        elif goal == 'encounter':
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
                gen = 8 if goal == 'run' else 2
                outlog.write(f'000050 0000 RESUME joint suspend ticket=1 gen={gen}\n'
                             '000051 0000 RESUME returned to menu via native quit\n'
                             '000052 0000 LOCKSTEP done: 1 sent, 2 applied, 0 still pending, 0 desync(s)\n'
                             '000053 0000 LOCKSTEP 3 turn hash(es) compared and agreed\n')
        row = probe.report
        row['status'] = result['status']
        if goal == 'run':
            local_journey.verify_route(probe)
            self.assertEqual(row['verified_route']['agent_actions'], 1)
            self.assertEqual(policy_replay.audit(row)['reason'], 'attended_run')
            probe.report = tampered = copy.deepcopy(row)
            del next(c for c in tampered['commands'] if c.get('agent'))['agent']
            with self.assertRaisesRegex(lab.Stop, 'decision_source_mismatch'):
                local_journey.verify_route(probe)
            self.assertEqual(row['status'], 'INCONCLUSIVE')
            self.assertEqual(row['verified_route']['treasures'], 1)
            self.assertEqual(row['verified_route']['shops'], 1)
            shop = row['journey'][3]
            window = logs['host'].read_bytes()[shop['offsets']['host']:shop['ends']['host']].decode('ascii')
            marker = next(line for line in window.splitlines() if '-> shop exit' in line)
            for change in ('', marker+'\n'+marker, marker.replace('exit', 'purchase')):
                with self.subTest(change=change), self.assertRaises(lab.Stop):
                    local_journey.event_trace(window.replace(marker, change).splitlines(), 'host', shop['entry'])
            self.assertEqual((row['two_raw_logs'], row['verified_route']['battles'],
                              row['verified_route']['events'], row['verified_route']['verified_actions']),
                             ('PASS', 1, 1, 2))
            # A real double read can straddle a turn. It grants no action and
            # cannot add an agreed turn to the two raw traces.
            probe.report = transient = copy.deepcopy(row)
            transient['battle_checks'].insert(0, dict(status='INCONCLUSIVE', reason='point_changed',
                                                       scope='battle_input', compared_turns=0))
            transient['journey'][0]['check_end'] += 1
            local_journey.verify_route(probe)
            self.assertEqual(transient['verified_route']['compared_turns'], 3)
            transient['battle_checks'][0]['status'] = 'PASS'
            with self.assertRaisesRegex(lab.Stop, 'mixed_battle_window'):
                local_journey.verify_route(probe)
            if direct:
                self.assertNotIn('event_id', row['journey'][1])
                self.assertEqual([v['command'] for v in row['commands'] if v['command'].startswith('event ')],
                                 ['event finish', 'event finish'])
                probe.report = bad = copy.deepcopy(row)
                bad['journey'][1]['event_id'] = 1
                with self.assertRaises(lab.Stop):
                    local_journey.verify_route(probe)
                return
            for fault in ('gap', 'stale', 'wrong_owner', 'missing_command', 'broken_receipt', 'wrong_result',
                          'missing_end', 'shop', 'missing_exit', 'wrong_node', 'truncated_treasure', 'guest_exit', 'missing_shop', 'bad_shop_node'):
                probe.report = bad = copy.deepcopy(row)
                if fault == 'gap':
                    del bad['journey'][0]
                elif fault == 'stale':
                    offer = bad['journey'][1]['offers']
                    offer[1] = offer[0]
                elif fault == 'wrong_owner':
                    bad['commands'][-8]['side'] = 'host'
                elif fault == 'missing_end':
                    bad['commands'][-6]['side'] = 'host'
                elif fault == 'shop':
                    bad['journey'][2]['offers'][0]['host']['treasure']['ready'] = False
                elif fault == 'guest_exit':
                    bad['commands'][-1]['side'] = 'guest'
                elif fault == 'missing_shop':
                    del bad['commands'][-1]
                elif fault == 'bad_shop_node':
                    bad['commands'][-1]['parameters']['node'] -= 1
                elif fault == 'missing_exit':
                    del bad['commands'][-3]
                elif fault == 'wrong_node':
                    bad['commands'][-3]['parameters']['node'] -= 1
                elif fault == 'truncated_treasure':
                    bad['journey'][2]['ends']['guest'] -= 40
                elif fault == 'wrong_result':
                    bad['journey'][1]['results'][1]['guest']['event']['available'] = [1]
                elif fault == 'broken_receipt':
                    bad['journey'][1]['ends']['guest'] -= 96
                else:
                    del bad['commands'][-6]
                with self.subTest(fault=fault), self.assertRaises(lab.Stop):
                    local_journey.verify_route(probe)
            probe.report = failed = copy.deepcopy(row)
            failed.update(reason='no_shared_event_choice', status='INCONCLUSIVE')
            logs['guest'].write_bytes(logs['guest'].read_bytes().split(b'000053')[0])
            local_adventure.verify_closed(probe)
            self.assertEqual(failed['reason'], 'no_shared_event_choice')
            self.assertEqual(failed['two_raw_logs'], 'INCONCLUSIVE')
            self.assertNotIn('policy_audit', failed)
            with logs['guest'].open('ab') as stream:
                stream.write(b'000054 0000 LOCKSTEP HALT\n')
            with self.assertRaisesRegex(lab.Stop, 'halt'):
                local_adventure.verify_closed(probe)
            return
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
