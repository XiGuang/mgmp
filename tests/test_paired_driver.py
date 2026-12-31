"""Negative checks for the paired scenario driver. No game, station, or credentials."""
import json
from pathlib import Path
import tempfile
import sys
import unittest
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from automation import lab, paired


def cats(*tags):
    return [dict(cat=n, tag=f'{t:032x}', boxed=False) for n, t in enumerate(tags, 1)]


class AttendedChecks(unittest.TestCase):
    def setUp(self):
        self.calls = []
        self.responses = []
        self.endpoint = Mock()
        self.endpoint.request.side_effect = self.reply
        self.driver = paired.Driver(self.endpoint, {})
        self.lease = paired.Lease(self.driver, 2, dict(serial=7, commit='a'*40))

    def reply(self, side, request):
        phase = request['command'].split(' ')[1]
        self.calls.append((side, phase, request['id']))
        info = dict(generation=2, serial=7, kit_commit='a'*40, remaining_ms=20000,
                    previous_clean=True, prepared=phase != 'status', committed=phase == 'commit',
                    target=request.get('serial', 0))
        r = dict(ok=True, id=request['id'], side=side, command=request['command'], station=info,
                 dispatched=False, replayed=False, frozen=phase != 'status', result='success',
                 reason=dict(status='observed', prepare='cycle_prepared', commit='cycle_accepted')[phase])
        if self.responses:
            self.responses.pop(0)(r)
        return r

    def test_matches_native_session_derivation(self):
        key = paired.driver_key('a'*32, 1, 7)
        self.assertEqual(key, 'f117fe9add5b3fcf4111ef22a619fb9a')
        for generation, serial in ((1, 8), (2, 7), (2, 8)):
            self.assertNotEqual(paired.driver_key('a'*32, generation, serial), key)

    def test_only_matched_commits_seal_once(self):
        self.driver.sequence.update(host=22, guest=35)
        self.assertIs(self.lease.switch(8), True)
        self.assertTrue(self.lease.sealed and self.driver.frozen)
        self.assertEqual(self.calls, [('host', 'status', 23), ('guest', 'status', 36),
                                      ('guest', 'prepare', 37), ('host', 'prepare', 24),
                                      ('guest', 'commit', 38), ('host', 'commit', 25)])
        self.assertFalse(self.driver.events)
        with self.assertRaisesRegex(lab.Stop, 'sealed'):
            self.lease.switch(8)
        with self.assertRaisesRegex(lab.Stop, 'writes_frozen'):
            self.driver.call('host', 'game play')
        self.assertEqual(len(self.calls), 6)

    def test_status_failure_at_normal_shutdown_is_not_an_administrative_freeze(self):
        for stop in ('previous', 'host', 'guest', 'none'):
            with self.subTest(stop=stop), tempfile.TemporaryDirectory() as tmp:
                self.setUp()
                run = object.__new__(paired.Run)
                run.out = Path(tmp)
                run.args = Mock(continuous=True)
                run.generation = 2
                run.commit = 'c'*40
                run.completed = []
                run.driver, run.lease = self.driver, self.lease
                run.report = dict(run.new_report('map'), status='PASS')
                run.station = Mock()
                run.station.stdout.readline.return_value = b'closed 2 0\n'
                run.before = None
                self.driver.diagnostics = Mock(return_value={})
                if stop == 'previous':
                    self.driver.frozen = True
                if stop in ('host', 'guest'):
                    self.responses = [lambda r: r.update(frozen=r['side'] == stop)]*2
                run.end_round(0)
                run.archive()
                record = json.loads((run.out/'round-002.json').read_bytes())
                self.assertIs(record['writes_frozen'], True)
                self.assertIs(record['gameplay_frozen_before_close'], stop != 'none')
                self.assertIs(record['local_clean_exit'], True)
                self.assertEqual(record['status'], 'PASS' if stop == 'none' else 'INCONCLUSIVE')
                self.assertTrue(self.lease.sealed)
                with self.assertRaisesRegex(lab.Stop, 'writes_frozen'):
                    run.driver.call('host', 'game play')

    def test_steam_resume_evidence_is_numeric_and_local_to_each_poll(self):
        detail = dict(hello_restarts=2, frame=1, result=35, state=5, reason=5003)
        self.responses.extend((lambda r: None, lambda r: r['station'].update(transport=detail)))
        snapshot = self.lease.check_pair()
        self.assertEqual(snapshot['transport'], dict(guest=detail))
        self.assertEqual(self.lease.check_pair()['transport'], {})
        self.assertEqual(snapshot['transport'], dict(guest=detail))
        self.responses.append(lambda r: r['station'].update(transport=dict(detail, peer='private')))
        with self.assertRaisesRegex(lab.Stop, 'invalid_pair_transport'):
            self.lease.check_pair()
        self.assertTrue(self.driver.frozen and self.lease.sealed)

    def test_invalid_or_lost_receipt_is_never_retried(self):
        for pos in range(6):
            for edit in (lambda r: r.update(ok=False), lambda r: r.update(replayed=True),
                         lambda r: r.update(dispatched=True), lambda r: r.update(id=0),
                         lambda r: r.update(side='other'), lambda r: r.update(result='failed'),
                         lambda r: r['station'].update(target=999),
                         Mock(side_effect=lab.Stop('lost'))):
                self.setUp()
                self.responses = [lambda r: None]*pos + [edit]
                with self.assertRaises(lab.Stop):
                    self.lease.switch(8)
                with self.assertRaisesRegex(lab.Stop, 'sealed'):
                    self.lease.switch(8)
                self.assertTrue(self.driver.frozen)
                self.assertEqual(len(self.calls), pos+1)

    def test_must_validate_both_versions_clean_exit_and_deadline(self):
        for change in (dict(serial=6), dict(generation=True), dict(generation=1),
                       dict(kit_commit='b'*40), dict(remaining_ms=0), dict(remaining_ms=5400001),
                       dict(target=False), dict(previous_clean=False), dict(prepared=True),
                       dict(committed=True)):
            self.setUp()
            self.responses = [lambda r: None, lambda r: r['station'].update(change)]
            with self.assertRaisesRegex(lab.Stop, 'cycle_identity_changed'):
                self.lease.switch(7)
            self.assertTrue(self.driver.frozen and self.lease.sealed)
            self.assertEqual(len(self.calls), 2)

    def test_lifecycle_not_a_gameplay_command(self):
        for value in (-1, True, 6, 2**31, '8', None):
            with self.assertRaisesRegex(lab.Stop, 'invalid_target'):
                self.lease.switch(value)
        for phase in ('status', 'prepare', 'commit'):
            with self.assertRaisesRegex(lab.Stop, 'unsupported_command'):
                self.driver.call('guest', 'station '+phase)
        self.endpoint.request.assert_not_called()

    def test_closure_must_match_generation_and_target(self):
        station = Mock()
        station.stdout.readline.side_effect = [b'closed 1 7\n', b'closed 2 8\n', b'', b'42\n', b'closed 2 7\n']
        for _ in range(4):
            with self.assertRaisesRegex(lab.Stop, 'host_close_unconfirmed'):
                paired.closed(station, 2, 7)
        paired.closed(station, 2, 7)

    def test_unconfirmed_exit_does_not_discard_launch_error(self):
        run = object.__new__(paired.Run)
        run.report = dict(status='NOT_RUN', reason=None)
        run.record_failure('BLOCKED', 'station_cancelled')
        run.record_failure('FAIL', 'station_close_unconfirmed')
        self.assertEqual(run.report['first_error'], 'station_cancelled')
        self.assertEqual(run.report['status'], 'FAIL')
        self.assertEqual(run.report['reason'], 'station_close_unconfirmed')

    def test_preserve_failed_round_after_success(self):
        with tempfile.TemporaryDirectory() as tmp:
            run = object.__new__(paired.Run)
            run.args = Mock(continuous=True)
            run.out = Path(tmp)
            run.commit = 'c'*40
            run.completed = []
            run.driver = self.driver
            run.generation = 1
            run.report = run.new_report('map')
            run.record_failure('FAIL', 'aborted')
            run.record_failure('INCONCLUSIVE', 'lost')
            run.archive()
            run.generation += 1
            run.report = run.new_report('menu')
            run.report['status'] = 'PASS'
            run.archive()
            self.assertEqual(run.aggregate(), 'FAIL')
            first = json.loads((run.out / 'round-001.json').read_bytes())
            self.assertEqual(first['reason'], 'aborted')
            self.assertEqual(first['subsequent_error'], 'lost')
            latest = json.loads((run.out / 'summary.json').read_bytes())
            self.assertEqual(latest['session_status'], 'FAIL')
            self.assertEqual([r['status'] for r in latest['rounds']], ['FAIL', 'PASS'])
            self.assertEqual(latest['status'], 'PASS')
            self.assertNotIn('key', first)


class Encounter(unittest.TestCase):
    @staticmethod
    def driver():
        return Mock(entry={'index': 1, 'type': 5}, policy=[], battle_returns=[])

    def test_bounded_opening_stops_on_first_return_or_failure(self):
        limit = dict(status='INCONCLUSIVE', reason='action_limit')
        success = dict(status='PASS', reason='common_map_return', returned=True)
        for outcomes in ([limit]*4, [success], [limit, success], [dict(status='FAIL', reason='mismatch')],
                         [limit, dict(status='INCONCLUSIVE', reason='policy_interrupted')]):
            stop = Mock(return_value=False)
            with patch.object(paired.battle_player, 'run', side_effect=outcomes) as play:
                result = paired.battle_player.encounter(self.driver(), stop)
            self.assertEqual(result, outcomes[-1])
            self.assertEqual([(e.args[1], e.kwargs['spells']) for e in play.call_args_list],
                             [(1, False), (3, True), (2, False), (58, True)][:len(outcomes)])
            for step in play.call_args_list:
                self.assertEqual(step.kwargs['seed'], 57)
                self.assertIs(step.kwargs['levelups'], True)
                self.assertIs(step.kwargs['interrupted'], stop)
        for change in (dict(entry=None), dict(policy=[{}]), dict(battle_returns=[{}])):
            driver = self.driver()
            driver.configure_mock(**change)
            with self.assertRaisesRegex(lab.Stop, 'first_encounter_required'):
                paired.battle_player.encounter(driver)

    def test_one_shot_requires_attended_station(self):
        for serial in (None, True, 10, '11'):
            with self.assertRaisesRegex(lab.Stop, 'level_kit_required'):
                paired.require_goal_version('encounter', dict(serial=serial))
        paired.require_goal_version('encounter', dict(serial=11))
        with patch.object(paired, 'Run') as launch, patch('sys.stderr'):
            for args in (['encounter'], ['map', '--continuous'], ['battle', '--continuous']):
                with patch.object(sys, 'argv', ['paired', '--kit', '.', '--goal', *args]):
                    with self.assertRaises(SystemExit) as error:
                        paired.main()
                    self.assertEqual(error.exception.code, 2)
            launch.assert_not_called()
            with patch.object(sys, 'argv', ['paired', '--kit', '.', '--goal', 'encounter', '--continuous']):
                paired.main()
            options = launch.call_args.args[1]
            self.assertTrue(options.continuous)
            self.assertFalse(options.interactive)
            launch.return_value.execute.assert_called_once_with()


class PairSummary(unittest.TestCase):
    def test_same_id_on_other_side_and_unconfirmed_dispatch(self):
        click = dict(side='host', id=1, command='class select', dispatched=True, result='timeout',
                     confirmation_dispatched=True)
        rows = [click, dict(click), dict(click, side='guest', result='success')]
        commands, error = paired.pair_summary.unique_requests(rows)
        self.assertIsNone(error)
        totals = paired.pair_summary.command_totals(commands)
        self.assertEqual(totals['confirmed_commands'], dict(host=0, guest=1))
        self.assertEqual((totals['player_actions'], totals['dispatched_actions']), (2, 4))
        self.assertEqual(paired.pair_summary.session_status(['INCONCLUSIVE', 'BLOCKED', 'PASS']), 'BLOCKED')


class ReportPublication(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.runlog = r = object.__new__(paired.Run)
        r.out = Path(folder.name)
        r.args = Mock(continuous=True, interactive=False, goal='battle')
        r.commit = 'c'*40
        r.generation = 1
        r.completed = []
        r.driver = paired.Driver(Mock(), {}, r.save)
        r.report = r.new_report('battle')
        r.save()
        self.path = r.out / 'summary.json'

    def test_conflicting_request_never_wins_by_order(self):
        r = self.runlog
        first = dict(side='host', id=1, command='game play', result='success', dispatched=True)
        peer = dict(first, side='guest')
        r.driver.events = [first, dict(first), peer]
        r.report['status'] = 'PASS'
        r.save(r.driver)
        self.assertEqual((r.report['status'], r.report['player_actions']), ('PASS', 2))
        for other in (dict(first, command='session steam-host'), dict(first, result='timeout'),
                      dict(first, dispatched=1)):
            for rows in ([first, other, first], [other, first, first]):
                r.driver = paired.Driver(Mock(), {}, r.save)
                r.driver.events = rows + [peer]
                r.report = dict(r.new_report('battle'), status='PASS')
                r.save(r.driver)
                saved = json.loads(self.path.read_bytes())
                self.assertEqual((saved['host_actions'], saved['guest_actions']), (0, 1))
                self.assertEqual(saved['commands'], rows + [peer])
                self.assertEqual((saved['status'], saved['reason']), ('FAIL', 'conflicting_request'))
                self.assertTrue(r.driver.frozen)

    def test_conflict_detected_before_dispatch(self):
        r = self.runlog
        r.driver.events = [dict(side='host', id=1, command='box ready', result='success', dispatched=True)]
        with self.assertRaises(lab.Stop):
            r.driver.call('host', 'game play')
        r.driver.endpoint.request.assert_not_called()

    def test_encounter_never_passes_on_limit_or_missing_final_evidence(self):
        r = self.runlog
        r.index = dict(serial=11)
        r.driver.probe = Mock()
        r.driver.diagnostics = Mock(return_value={})
        for outcome, expected in (
                (dict(status='INCONCLUSIVE', reason='action_limit'), 'action_limit'),
                (dict(status='PASS', reason='input_wait'), 'incomplete_encounter'),
                (dict(status='PASS', reason='common_map_return', returned=True), 'missing_policy')):
            r.driver.frozen = False
            with patch.object(paired.battle_player, 'encounter', return_value=outcome), patch.object(paired, 'emit'):
                r.scenario('encounter')
            self.assertEqual((r.report['status'], r.report['reason']), ('INCONCLUSIVE', expected))
            self.assertTrue(r.driver.frozen)
        r.report.update(status='FAIL', reason='host_cleanup_unconfirmed')
        r.archive()
        self.assertEqual(r.report['reason'], 'host_cleanup_unconfirmed')
        self.assertNotEqual(r.report['policy_audit']['status'], 'PASS')

    def test_rename_retries_never_repeat_a_dispatch(self):
        r = self.runlog
        previous = self.path.read_bytes()
        r.driver.endpoint.request.return_value = dict(ok=True, result='success', dispatched=True,
                                                      reason='observed')
        real = Path.replace
        submitted = []
        def replace(staged, path):
            submitted.append(staged.read_bytes())
            if len(submitted) <= 2:
                self.assertEqual(path.read_bytes(), previous)
                error = PermissionError(13, 'private')
                error.winerror = 32
                raise error
            return real(staged, path)
        with patch.object(Path, 'replace', replace), patch.object(paired.time, 'sleep') as wait:
            r.driver.call('guest', 'box ready')
        self.assertEqual(wait.call_count, 2)
        self.assertEqual(len(submitted), 4)
        self.assertEqual(submitted[:3], [submitted[0]]*3)
        self.assertEqual(r.driver.endpoint.request.call_count, 1)
        self.assertEqual(json.loads(self.path.read_bytes())['guest_actions'], 1)

    @unittest.skipUnless(sys.platform == 'win32', 'Windows sharing rules')
    def test_real_reader_sees_old_or_new_complete_document(self):
        r = self.runlog
        with self.path.open('rb') as reader:
            def release(delay):
                self.assertEqual(json.load(reader)['status'], 'NOT_RUN')
                reader.close()
            r.report['status'] = 'PASS'
            with patch.object(paired.time, 'sleep', side_effect=release) as wait:
                r.save()
            wait.assert_called_once()
        self.assertEqual(json.loads(self.path.read_bytes())['status'], 'PASS')

    def test_persistent_lock_after_success_stops_and_preserves_receipt(self):
        r = self.runlog
        real = Path.replace
        def replace(staged, path):
            if r.driver.endpoint.request.called:
                error = PermissionError(13, 'sensitive local path')
                error.winerror = 5
                raise error
            return real(staged, path)
        r.driver.endpoint.request.return_value = dict(ok=True, result='success', dispatched=True,
                                                      reason='observed')
        r.launch = Mock()
        r.scenario = Mock(side_effect=lambda _: r.driver.call('host', 'box ready'))
        r.finish = Mock(side_effect=lambda: r.save(r.driver))
        with patch.object(Path, 'replace', replace), patch.object(paired.time, 'sleep') as wait, \
                patch.object(paired, 'emit'):
            self.assertEqual(r.execute(), paired.duo.CODES['BLOCKED'])
        self.assertEqual(wait.call_count, 5)
        self.assertEqual(r.driver.endpoint.request.call_count, 1)
        r.finish.assert_called_once()
        data = (r.out / 'summary-recovery.json').read_bytes()
        self.assertNotIn(b'sensitive', data)
        s = json.loads(data)
        self.assertEqual((s['status'], s['reason']), ('BLOCKED', 'summary_replace_failed'))
        self.assertEqual(s['evidence_error']['winerror'], 5)
        self.assertEqual(s['host_actions'], 1)
        self.assertEqual(s['rounds'][0]['status'], 'BLOCKED')
        self.assertEqual(json.loads(self.path.read_bytes())['commands'][0]['result'], 'unknown')

    def test_missing_destination_and_other_errors_do_not_retry(self):
        staged = Mock()
        for code, dest in ((5, self.runlog.out/'missing'), (87, self.path), (None, self.path)):
            err = PermissionError(13, 'private')
            err.winerror = code
            staged.replace.side_effect = err
            with patch.object(paired.time, 'sleep') as wait, self.assertRaises(PermissionError):
                paired.publish_snapshot(staged, dest)
            wait.assert_not_called()


class EntryChecks(unittest.TestCase):
    def setUp(self):
        self.driver = paired.Driver(Mock(), dict(act='alley', preference='normal'))
        self.driver.selected = dict(host=cats(1, 2), guest=cats(3, 4))
        self.driver.mark('joint_map_verified')
        self.driver.joint_key = (4, 0, 'alley', 1, 'a'*16, 'b'*32)
        self.expected = dict(index=2, type=5, count=4, fingerprint='a'*16)

    def sample(self, frame=2):
        out = {}
        for side in paired.SIDES:
            members = [dict(tag=r['tag'], owner=s, source='verified_launch')
                       for s in paired.SIDES for r in self.driver.selected[s]]
            pair = dict(matched=True, ready=True, frozen=False, hosting=side == 'host')
            s = dict(role=side, connected=True, pair=pair, stage='adventure', scene='Map',
                     controllable=True, switching=False, starts=1, diverged=False, halted=False)
            edges = [dict(index=i, type=t, ready=side == 'host',
                          reason='available' if side == 'host' else 'disabled') for i, t in ((1, 8), (2, 5))]
            m = dict(observed=True, frame=frame, count=4, at=0, act='alley', round=1, preference='normal',
                     fingerprint='a'*16, receipt='b'*32, party=dict(members=members, four=True),
                     direct_status='observed', direct_combat=edges)
            out[side] = dict(state=s, map=m)
        return out

    def test_older_station_is_observation_only_in_combat(self):
        paired.require_goal_version('map', dict(serial=7))
        for goal in ('battle', 'turn'):
            paired.require_goal_version(goal, dict(serial=8))
            for value in (7, None, '8', True):
                with self.assertRaisesRegex(lab.Stop, 'battle_kit_required'):
                    paired.require_goal_version(goal, dict(serial=value))

    def test_host_only_stable_sorted_selection(self):
        views = self.sample()
        self.assertEqual(paired.direct_target(views), dict(node=2, at=0, type=5))
        for side in paired.SIDES:
            with self.assertRaisesRegex(lab.Stop, 'stable_map_point_required'):
                self.driver.call(side, 'map select', node=2, at=0, type=5, frame=2)
        self.driver.endpoint.request.assert_not_called()
        views['guest']['map']['direct_combat'].pop()
        with self.assertRaisesRegex(lab.Stop, 'joint_map_edges_mismatch'):
            paired.direct_target(views)
        views['guest']['map']['direct_status'] = 'unobserved'
        self.assertIsNone(paired.direct_target(views))

    def test_other_exits_are_compared_but_can_never_win_a_combat_selection(self):
        views = self.sample()
        for side in paired.SIDES:
            views[side]['map'].update(direct_count=3, direct_other=[
                dict(index=3, type=2, ready=side == 'host', reason='available' if side == 'host' else 'disabled')])
        self.assertEqual(paired.direct_target(views), dict(node=2, at=0, type=5))
        for side in paired.SIDES:
            views[side]['map'].update(direct_count=1, direct_combat=[])
        self.assertIsNone(paired.direct_target(views))
        guest = views['guest']['map']
        guest['direct_other'][0]['type'] = 12
        with self.assertRaisesRegex(lab.Stop, 'joint_map_edges_mismatch'):
            paired.direct_target(views)
        del guest['direct_count'], guest['direct_other']
        with self.assertRaisesRegex(lab.Stop, 'mixed_map_evidence'):
            paired.direct_target(views)

    def test_changed_or_invalid_guest_stops_before_dispatch(self):
        for change in (dict(index=False), dict(type=9), dict(reason='closed_node'),
                       dict(reason='bad_incoming'), dict(reason='not_adjacent'), dict(ready=True)):
            self.setUp()
            views = self.sample(3)
            views['guest']['map']['direct_combat'][1].update(change)
            self.driver.both = Mock(side_effect=[self.sample(), views])
            self.driver.diagnostics = Mock()
            with self.assertRaises(lab.Stop):
                self.driver.enter_battle()
            self.assertTrue(self.driver.frozen)
            self.driver.diagnostics.assert_called_once()
            self.driver.endpoint.request.assert_not_called()

    def test_new_checkpoint_must_match_prior_map(self):
        views = self.sample()
        for row in views.values():
            row['map']['receipt'] = 'c'*32
        self.driver.both = Mock(return_value=views)
        self.driver.diagnostics = Mock()
        with self.assertRaisesRegex(lab.Stop, 'map_changed_before_entry'):
            self.driver.enter_battle()
        self.driver.endpoint.request.assert_not_called()

    def test_guest_entry_cannot_be_inferred_from_host_or_battle_id(self):
        for entry, status in [(None, 'INCONCLUSIVE'), (dict(self.expected, index=True), 'INCONCLUSIVE'),
                              (dict(self.expected, index=1), 'FAIL'), (dict(self.expected, type=7), 'FAIL'),
                              (dict(self.expected, fingerprint='f'*16), 'FAIL')]:
            self.setUp()
            after = self.sample(4)
            for role, row in after.items():
                row['state'].update(scene='Battle', battle_id='c'*16, waiting_input=True,
                                    entry=self.expected if role == 'host' else entry)
            self.driver.both = Mock(side_effect=[self.sample(), self.sample(), self.sample(3), after])
            self.driver.endpoint.request.return_value = dict(ok=True, result='success',
                                                             dispatched=True, reason='node_entry_observed')
            self.driver.diagnostics = Mock()
            with self.assertRaises(lab.Stop) as e:
                self.driver.enter_battle()
            self.assertEqual(e.exception.status, status)
            self.assertTrue(self.driver.frozen)
            self.assertFalse(self.driver.events[-1]['joint_entry'])
            self.driver.endpoint.request.assert_called_once_with(
                'host', dict(id=1, command='map select', at=0, node=2, type=5, frame=3))
            with self.assertRaises(lab.Stop):
                self.driver.enter_battle()
            self.driver.endpoint.request.assert_called_once()


class DriverChecks(unittest.TestCase):
    def test_distinct_parties_and_explicit_order(self):
        pools = dict(host=cats(3, 10, 1, 4), guest=cats(3, 10))
        chosen = paired.select(pools)
        self.assertEqual([r['cat'] for r in chosen['host']], [3, 4])
        chosen = paired.select(pools, dict(guest=[2, 1], host=[4, 3]))
        self.assertEqual([r['cat'] for r in chosen['guest']], [2, 1])
        self.assertEqual([r['cat'] for r in chosen['host']], [4, 3])
        with self.assertRaisesRegex(lab.Stop, 'need_four'):
            paired.select(pools, dict(host=[2, 3]))
        for handles in ([3, 3], [0, 1], [True, 2], [5, 2]):
            with self.assertRaisesRegex(lab.Stop, 'unknown_resident'):
                paired.select(pools, dict(host=handles))

    def test_required_identity_and_empty_box(self):
        for overrides in ({'tag': 'private'}, {'tag': None}, {'cat': 0}, {'cat': True}, {'boxed': True}):
            pools = dict(host=cats(1, 2), guest=cats(3, 4))
            pools['guest'][0].update(overrides)
            with self.assertRaisesRegex(lab.Stop, 'unverified_residents'):
                paired.select(pools)
        with self.assertRaisesRegex(lab.Stop, 'ambiguous_residents'):
            paired.select(dict(host=cats(2, 2), guest=cats(1, 3)))

    def test_lock_after_failure_preserves_diagnostics(self):
        endpoint = Mock()
        endpoint.request.side_effect = [
            dict(ok=False, result='timeout', reason='deadline'),
            dict(ok=True, result='success', reason='observed', frozen=True, diagnostics=dict(frozen=True)),
            lab.Stop('link_stopped', 'FAIL')]
        driver = paired.Driver(endpoint, {})
        with self.assertRaisesRegex(lab.Stop, 'deadline'):
            driver.call('guest', 'game play')
        with self.assertRaisesRegex(lab.Stop, 'writes_frozen'):
            driver.call('host', 'game play')
        d = driver.diagnostics()
        self.assertTrue(d['host']['frozen'])
        self.assertTrue(d['guest']['unavailable'])
        self.assertEqual(endpoint.request.call_count, 3)
        self.assertEqual(len(driver.events), 1)
        self.assertEqual(driver.events[0]['result'], 'timeout')

    def test_station_error_preserves_last_remote_evidence(self):
        endpoint = Mock()
        success = dict(ok=True, result='success', reason='observed',
                       diagnostics=dict(latest=dict(scene='House')))
        detail = dict(frozen=True, trace=dict(first_fault=dict(seq=88, event='partner_cancelled')),
                      latest=dict(stage='aborted'))
        endpoint.request.side_effect = [
            success, dict(ok=False, result='failed', reason='observer_unavailable', diagnostics=detail),
            success, lab.Stop('link_stopped', 'FAIL')]
        driver = paired.Driver(endpoint, {})
        for _ in range(2):
            report = driver.diagnostics()
            self.assertTrue(report['guest']['unavailable'])
            self.assertFalse(report['host']['unavailable'])
            self.assertEqual(report['guest']['trace']['first_fault']['seq'], 88)
            self.assertEqual(driver.latest['guest']['stage'], 'aborted')
            self.assertTrue(driver.frozen)
        self.assertEqual(endpoint.request.call_count, 4)
        self.assertFalse(driver.events)

    def test_missing_diagnostics_cannot_pass(self):
        endpoint = Mock()
        driver = paired.Driver(endpoint, {})
        endpoint.request.return_value = dict(ok=True, result='success', reason='observed')
        self.assertTrue(all(r['unavailable'] for r in driver.diagnostics().values()))
        self.assertTrue(driver.frozen)

    def test_untrusted_commands_and_malformed_receipts(self):
        endpoint = Mock()
        driver = paired.Driver(endpoint, {})
        for cmd in ('shell', 'session join', 'game load-lab 2', 'log read'):
            with self.assertRaisesRegex(lab.Stop, 'unsupported'):
                driver.call('guest', cmd)
        endpoint.request.assert_not_called()
        for corrupt in (dict(replayed=True, dispatched=True), dict(dispatched=False)):
            driver = paired.Driver(endpoint, {})
            endpoint.request.return_value = dict(ok=True, result='success', reason='observed', **corrupt)
            with self.assertRaises(lab.Stop):
                driver.call('host', 'game play')
            self.assertTrue(driver.frozen)

    def test_truncated_or_inconsistent_receipt_stops_even_interactive_writes(self):
        for broken in [None, {}, dict(ok=True, result='failed', reason='native_start_returned'),
                       dict(ok=True, result='success', reason='a path or name', dispatched=True)]:
            endpoint = Mock()
            endpoint.request.return_value = broken
            driver = paired.Driver(endpoint, {})
            with self.assertRaisesRegex(lab.Stop, 'invalid_receipt'):
                driver.call('guest', 'adventure launch')
            with self.assertRaisesRegex(lab.Stop, 'writes_frozen'):
                driver.call('host', 'adventure launch')
            self.assertNotIn('a path or name', str(driver.events))
            self.assertEqual(endpoint.request.call_count, 1)

    def test_class_selection_preserves_original_job_and_checks_result(self):
        driver = paired.Driver(Mock(), {})
        driver.selected = dict(host=[dict(cat=1, job='Hunter'), dict(cat=2, job='Colorless')])
        driver.call = Mock()
        driver.prep_view = Mock(return_value=dict(focus=2, jobs=[
            dict(job='Fighter', assigned_to=None, selectable=True)]))
        with self.assertRaisesRegex(lab.Stop, 'class_assignment_mismatch'):
            driver.classes()
        driver.call.assert_called_once_with('host', 'class select', cat=2, job='Fighter')
        driver.call.reset_mock()
        driver.prep_view.return_value['jobs'][0]['assigned_to'] = 1
        with self.assertRaisesRegex(lab.Stop, 'class_assignment_mismatch'):
            driver.classes()
        driver.call.assert_not_called()

    def test_class_selection_shares_the_party_but_respects_each_home(self):
        # The starting saves may have identical or different collar unlocks.
        for guest, expected in ((4, ['Fighter', 'Medic', 'Hunter', 'Mage']),
                                (2, ['Hunter', 'Mage', 'Fighter', 'Medic']),
                                (3, ['Mage', 'Fighter', 'Medic', 'Hunter'])):
            with self.subTest(guest=guest):
                driver = paired.Driver(Mock(), {})
                driver.selected = {s: [dict(cat=i, job='Colorless') for i in (1, 2)] for s in paired.SIDES}
                choices = []
                screens = {s: dict(focus=1, jobs=[dict(job=j, assigned_to=None, selectable=True)
                                                  for j in paired.JOBS[:n]])
                           for s, n in [('host', 4), ('guest', guest)]}

                def dispatch(side, name, **args):
                    page = screens[side]
                    if name == 'class select':
                        choices.append(args['job'])
                        self.assertEqual(page['focus'], args['cat'])
                        entry, = [e for e in page['jobs'] if e['job'] == args['job']]
                        self.assertTrue(entry['selectable'] and entry['assigned_to'] is None)
                        entry.update(assigned_to=args['cat'], selectable=False)
                    elif name == 'prep focus':
                        page['focus'] = args['cat']
                    else:
                        self.assertEqual(name, 'class confirm')

                driver.call = dispatch
                driver.wait = Mock()
                driver.prep_view = lambda s, page: screens[s]
                driver.classes()
                self.assertEqual(choices, expected)

    def test_refuse_wrong_prep_roster(self):
        driver = paired.Driver(Mock(), {})
        driver.selected = dict(guest=cats(7, 8))
        state = dict(role='guest', stage='prep', scene='ClassChooser', controllable=True,
                     switching=False, connected=True, pair=dict(ready=True, matched=True, frozen=False))
        driver.call = Mock(return_value=dict(state=state, prep=dict(observed=True, handles=[2, 3], focus=2)))
        with self.assertRaisesRegex(lab.Stop, 'prep_roster_changed'):
            driver.prep_view('guest', 'ClassChooser')
        driver.call.assert_called_once_with('guest', 'prep inspect')

    def test_report_counts_only_confirmed_player_actions(self):
        driver = paired.Driver(Mock(), {})
        driver.events = [
            dict(side='host', id=1, command='game play', result='success', dispatched=True),
            dict(side='host', id=2, command='session steam-host', result='success', dispatched=True),
            dict(side='guest', id=1, command='box ready', result='success', dispatched=True,
                 confirmation_dispatched=True),
            dict(side='guest', id=2, command='class select', result='timeout', dispatched=True),
            dict(side='host', id=3, command='prep focus', result='refused', dispatched=False),
        ]
        with tempfile.TemporaryDirectory() as tmp:
            run = object.__new__(paired.Run)
            run.report = dict(uncovered=['map', 'battle'])
            run.out = Path(tmp)
            run.save(driver)
            self.assertEqual(run.report['confirmed_commands'], dict(host=2, guest=1))
            self.assertEqual(run.report['dispatched_actions'], 4)
            self.assertEqual(run.report['player_actions'], 3)
            self.assertEqual(run.report['host_actions'], 1)
            self.assertEqual(run.report['guest_actions'], 2)
            self.assertIn('map', run.report['uncovered'])
            driver.map_summary = dict(count=9, at=1)
            run.save(driver)
            self.assertEqual(run.report['uncovered'], ['battle'])

    def test_owner_swap_is_a_failure(self):
        chosen = dict(host=cats(1, 2), guest=cats(3, 4))
        views = {}
        for role in paired.SIDES:
            party = [dict(owner=side, tag=r['tag']) for side in paired.SIDES for r in chosen[side]]
            views[role] = dict(state=dict(role=role, stage='home', connected=True, pair=dict(matched=True),
                                          local=dict(count=2, ready=False), remote=dict(count=2, ready=False)),
                               party=dict(four=True, members=party))
        paired.verify_party(views, chosen)
        rows = views['guest']['party']['members']
        rows[0]['owner'], rows[2]['owner'] = rows[2]['owner'], rows[0]['owner']
        with self.assertRaisesRegex(lab.Stop, 'party_changed'):
            paired.verify_party(views, chosen)


if __name__ == '__main__':
    unittest.main()
