"""Negative checks for the paired scenario driver. No game, station, or credentials."""
from pathlib import Path
import tempfile
import sys
import unittest
from unittest.mock import Mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from automation import lab, paired


def cats(*tags):
    return [dict(cat=n, tag=f'{t:032x}', boxed=False) for n, t in enumerate(tags, 1)]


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
            dict(side='host', command='game play', result='success', dispatched=True),
            dict(side='host', command='session steam-host', result='success', dispatched=True),
            dict(side='guest', command='box ready', result='success', dispatched=True,
                 confirmation_dispatched=True),
            dict(side='guest', command='class select', result='timeout', dispatched=True),
            dict(side='host', command='prep focus', result='refused', dispatched=False),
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
