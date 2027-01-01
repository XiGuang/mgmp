"""Synthetic paired input checkpoints, offline CLI and driver stop conditions."""
import copy
import queue
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from automation import local_agent, battle_player, battle_return, battle_sync as sync, encounter_report, paired, lab, policy_replay


def samples(frame=1):
    views = {}
    for side in sync.SIDES:
        host = side == 'host'
        actor = dict(actor=22, owner='guest', local_poll=not host)
        p = dict(actor, frame=frame+(10 if host else 0), request=11 if host else 19,
                 slots_read=True, slots=[dict(kind='move', index=0)], legal_targets=None)
        b = dict(input=p, roster_read=True, count=24, roster_tag='a'*32, control_checked=True,
                 agreements=6, desyncs=0, native_applies=15,
                 last_apply=dict(actor=22, turn=5, kind='ability', target=[5, 1], direction=[0, -1]))
        a = dict(applied=8, sent=3 if host else 5, pending=0, outstanding=False)
        pair = dict(ready=True, matched=True, hosting=host, frozen=False)
        views[side] = dict(actor, role=side, scene='Battle', stage='adventure', pair=pair,
                           connected=True, controllable=True, lockstep=True, barrier_open=True,
                           waiting_input=True, switching=False, halted=False, diverged=False,
                           turn=5, battle_id='1'*16, rng_hash='2'*16, state_hash='3'*16, queue_depth=0,
                           battle=b, actions=a)
    return views


def change(views, path, value):
    target = views['guest']
    parts = path.split('.')
    for k in parts[:-1]:
        target = target[k]
    target[parts[-1]] = value
    return views


def ready(frame=1):
    pair = samples(frame)
    for side, v in pair.items():
        owner = side == 'guest'
        v['battle'].update(player_base=8, last_player=None)
        v['battle']['input']['end_turn'] = dict(ready=owner, reason='available' if owner else 'not_local')
    return pair


def settled(frame=5):
    pair = ready(frame)
    for side, v in pair.items():
        v.update(turn=9)
        v['actions']['applied'] += 1
        v['actions']['sent'] += int(side == 'guest')
        p = v['battle']['input']
        v['battle'].update(agreements=10, native_applies=27,
                           last_apply=dict(actor=13, turn=8, kind='endturn'),
                           last_player=dict(kind='endturn', turn=5, applied=9, actor=22, owner='guest',
                                            request=p['request']))
        p['request'] += 1
    return pair


def ability(kind='move', index=0):
    return dict(kind='ability', skill=dict(kind=kind, index=index), target=[5, 2], direction=[1, 0])


def action_views(frame, expected, owner='guest', applied=False, reactions=False):
    views = ready(frame)
    for side, state in views.items():
        poll = state['battle']['input']
        poll['slots'] = [dict(expected['skill'])]
        poll.update(owner=owner, local_poll=side == owner)
        state.update(owner=owner, local_poll=side == owner)
        if not applied:
            continue
        state['actions']['applied'] += 1
        state['actions']['sent'] += int(side == owner)
        record = dict(expected, actor=22, turn=5, owner=owner, request=poll['request'], applied=9)
        poll['request'] += 1
        last = {k: v for k, v in record.items() if k not in ('owner', 'applied', 'skill', 'request')}
        state['battle'].update(last_player=record, last_apply=last, native_applies=16)
        if reactions:
            state.update(turn=7, state_hash='4'*16)
            state['battle'].update(agreements=8, native_applies=18, last_apply=dict(kind='endturn', turn=6, actor=4))
    return views


def snapshot(a, b):
    event = sync.stable(a, b)
    return dict(last_agreed=dict(readings=[a, b], event=event), battle_checks=[event], mode='fixture',
                generation=1, started='a', kit_commit='b'*40, writes_frozen=False)


class Actions(unittest.TestCase):
    def test_late_ai_never_substitutes_for_the_player_receipt(self):
        after = settled()
        for v in after.values():
            v['battle'].update(count=25, roster_tag='b'*32, last_apply=dict(actor=24, turn=8, kind='endturn'))
        self.assertEqual(sync.end_confirmed(ready(), after)['reason'], 'end_turn_synchronized')
        for key, value, status in [('last_apply.actor', None, 'INCONCLUSIVE'),
                                    ('last_apply.actor', 13, 'FAIL'),
                                    ('roster_tag', 'c'*32, 'FAIL'),
                                    ('last_player.actor', 24, 'FAIL')]:
            with self.subTest(key=key, value=value):
                altered = change(copy.deepcopy(after), 'battle.'+key, value)
                self.assertEqual(sync.end_confirmed(ready(), altered)['status'], status)

    def test_same_turn_is_a_receipt_and_not_a_new_boundary(self):
        for owner in sync.SIDES:
            for action in (ability(), ability('attack'), ability('spell', 4), ability('bonus')):
                with self.subTest(owner=owner, skill=action['skill']):
                    first = action_views(1, action, owner)
                    last = action_views(3, action, owner, applied=True)
                    result = sync.ability_confirmed(first, last, action)
                    self.assertEqual((result['status'], result['compared_turns']), ('PASS', 0))
                    self.assertEqual(result['next_boundary'], 'not_observed')
                    self.assertEqual(result['last_player']['owner'], owner)
                    self.assertNotIn('request', result['last_player'])
                    later = action_views(7, action, owner, applied=True, reactions=True)
                    result = sync.ability_confirmed(first, later, action)
                    self.assertEqual((result['status'], result['compared_turns']), ('PASS', 1))
                    self.assertEqual(result['next_boundary'], 'agreed')

    def test_exact_skill_target_direction_and_native_confirmation(self):
        order = ability('spell', 2)
        first, last = action_views(1, order), action_views(4, order, applied=True)
        for wrong in (ability('spell', 3), ability('attack'), dict(order, target=[5, 1]),
                      dict(order, direction=[0, -1])):
            self.assertEqual(sync.ability_confirmed(first, last, wrong)['reason'], 'unexpected_player_action')
        for side in sync.SIDES:
            last[side]['battle']['last_apply']['target'] = [0, 1]
        self.assertEqual(sync.ability_confirmed(first, last, order)['reason'], 'unexpected_native_application')
        final = settled()
        for state in final.values():
            state['battle']['native_applies'] = 16
        self.assertEqual(sync.end_confirmed(ready(), final)['reason'], 'unexpected_native_application')

    def test_no_evidence_from_preview_alone(self):
        order = ability()
        first = action_views(1, order)
        first['guest']['battle']['input'].update(preview=order, preview_status='observed')
        self.assertEqual(sync.ability_confirmed(first, action_views(3, order), order)['status'], 'INCONCLUSIVE')
        for field, value in [('slots_read', False), ('slots', []), ('slots', [order['skill']]*2),
                             ('slots', [dict(kind='move', index=False)])]:
            first = change(action_views(1, order), 'battle.input.'+field, value)
            self.assertEqual(sync.ability_confirmed(first, action_views(3, order, applied=True),
                                                    order)['reason'], 'unconfirmed_ability_slot')

    def test_no_false_receipts_from_coercion(self):
        for order in (dict(ability(), target=[True, 1]), dict(ability(), direction=[-2**31-1, 1]),
                      dict(ability(), target=[0, 2**31]), dict(ability(), extra=1), {}, None, [],
                      ability('attack', 1), ability('spell', 64), ability('spell', True)):
            self.assertEqual(sync.ability_confirmed(None, None, order)['reason'], 'invalid_expectation')

    def test_current_and_ordered_polls_only(self):
        order = ability()
        first = action_views(2, order)
        for path, value, reason in [('battle.last_player.request', 99, 'unexpected_player_request'),
                                    ('battle.input.frame', 1, 'stale_poll'),
                                    ('battle.input.request', 19, 'no_new_player_request')]:
            last = change(action_views(3, order, applied=True), path, value)
            self.assertEqual(sync.ability_confirmed(first, last, order)['reason'], reason)
        last = action_views(4, order, applied=True)
        for state in last.values():
            state['rng_hash'] = 'f'*16
        self.assertEqual(sync.ability_confirmed(first, last, order)['reason'], 'changed_turn_boundary')

    def test_full_reports_require_both_stable_points(self):
        action = ability('attack')
        first = snapshot(action_views(1, action), action_views(2, action))

        def finish(n=3):
            return snapshot(action_views(n, action, applied=True), action_views(n+1, action, applied=True))

        self.assertEqual(sync.audit(first, finish(), action)['status'], 'PASS')
        self.assertEqual(sync.audit(first, finish(2), action)['reason'], 'stale_poll')
        for key, value in [('generation', True), ('mode', 'two_real_steam'), ('kit_commit', 'a'*40),
                           ('started', 'different'), ('generation', 2), ('battle_checks', [dict(status='FAIL')]),
                           ('last_agreed', None)]:
            with self.subTest(field=key), self.assertRaises(ValueError):
                sync.audit(first, dict(finish(), **{key: value}), action)
        last = finish()
        last['last_agreed']['event']['actor'] = 0
        with self.assertRaises(ValueError):
            sync.audit(first, last, action)
        for key in ('action_error', 'writes_frozen'):
            self.assertEqual(sync.audit(first, dict(finish(), **{key: True}), action)['status'], 'INCONCLUSIVE')
        self.assertEqual(sync.audit(first, dict(finish(), first_divergence={'private': 1}), action)['status'], 'FAIL')
        normal = dict(finish(), continuous=True, ended='end', status='PASS', writes_frozen=True,
                      gameplay_frozen_before_close=False, local_clean_exit=True, local_campaign_bytes_unchanged=True,
                      diagnostics={s: dict(frozen=False, unavailable=False, mismatch=False, aborted=False,
                                           halted=False) for s in sync.SIDES})
        self.assertEqual(sync.audit(first, normal, action)['status'], 'PASS')
        normal['gameplay_frozen_before_close'] = True
        self.assertEqual(sync.audit(first, normal, action)['reason'], 'station_frozen')

    def test_expect_cli(self):
        with tempfile.TemporaryDirectory() as tmp:
            a, b, cmd = (Path(tmp)/k for k in ('a', 'b', 'cmd'))
            a.write_text(json.dumps(snapshot(ready(1), ready(2))), encoding='utf8')
            b.write_text(json.dumps(snapshot(settled(4), settled(5))), encoding='utf8')
            for order, status in [({'kind': 'endturn'}, 0), (ability(), 1), ({'private': 1}, 2)]:
                cmd.write_text(json.dumps(order), encoding='utf8')
                r = subprocess.run([sys.executable, '-B', sync.__file__, a, b, '--expect', cmd],
                                   text=True, capture_output=True)
                self.assertEqual((r.returncode, r.stderr), (status, ''))
                self.assertNotIn('private', r.stdout)
                self.assertEqual(json.loads(r.stdout)['status'], ('PASS', 'FAIL', 'INCONCLUSIVE')[status])


def bar(frame=1, selected=False):
    views = ready(frame)
    skill = dict(kind='move', index=0)
    for side, row in views.items():
        local = side == 'guest'
        p = row['battle']['input']
        p.update(can_select=local, button_status='observed' if local else 'not_local',
                 buttons=[dict(skill=skill, ready=True, reason='available')] if local else [],
                 preview_status='none' if local else 'not_local', preview=None)
        if local and selected:
            p.update(preview_status='observed', preview=dict(skill=skill, target=[3, 4], direction=[0, 1]))
    return views


class Policy(unittest.TestCase):
    def setUp(self):
        self.point = dict(guest='guest', actor=0, owner='guest', turn=7,
                          skills=[dict(kind=k, index=0) for k in ('attack', 'move', 'spell')])
        self.rows = [dict(slot=i, present=True, readable=True, dead=False, hp=5, tile=tile,
                          owner='guest' if i==0 else 'host' if i==1 else 'ai', controller=brain)
                     for i, (tile, brain) in enumerate([([0, 0], 'player'), ([1, 0], 'player'),
                         ([0, 1], 'inert'), ([0, 3], 'generic'), ([2, 0], 'unknown'), ([4, 0], 'pattern')])]

    def test_exclude_inert_missing_and_dead_slots_keep_strategy_rng_separate(self):
        plan = battle_player.choose(self.point, self.rows)
        self.assertEqual([e['slot'] for e in plan['opponents']], [3, 5])
        self.assertEqual(plan['skill']['kind'], 'move')
        self.assertEqual(battle_player.choose(self.point, self.rows, spell=True)['skill']['kind'], 'spell')
        self.rows[3]['tile'] = [0, 1]
        self.assertEqual(battle_player.choose(self.point, self.rows, spell=True)['skill']['kind'], 'attack')
        self.rows[5]['dead'] = True
        self.rows[3]['present'] = False
        self.assertIsNone(battle_player.choose(self.point, self.rows)['skill'])
        self.assertEqual(battle_player.choose(self.point, self.rows)['reason'], 'no_mobile_ai')

    def test_upgrades_are_opt_in_and_require_a_paired_capable_kit(self):
        driver = Mock(kit=dict(serial=10))
        for value in (1, 'yes', None):
            with self.assertRaisesRegex(lab.Stop, 'invalid_policy'):
                battle_player.run(driver, 1, levelups=value)
        with self.assertRaisesRegex(lab.Stop, 'level_kit_required'):
            battle_player.run(driver, 1, levelups=True)
        driver.latest = {side: dict(pair=dict(local_levels=True)) for side in sync.SIDES}
        with self.assertRaisesRegex(lab.Stop, 'level_kit_required'):
            battle_player.run(driver, 1, levelups=True)
        driver.kit = None
        for side in sync.SIDES:
            for missing in (False, None, 1):
                with patch.dict(driver.latest[side]['pair'], local_levels=missing), \
                        self.assertRaisesRegex(lab.Stop, 'local_level_controls_required'):
                    battle_player.run(driver, 1, levelups=True)
        driver.call.assert_not_called()

    def test_no_basic_attack_at_empty_adjacent_tiles(self):
        self.point['skills'] = [dict(kind='attack', index=0)]
        for tile in ([1, 1], [0, 6], [3, 0]):
            self.rows[3]['tile'] = tile
            plan = battle_player.choose(self.point, self.rows)
            self.assertIsNone(plan['skill'])
            self.assertEqual(plan['reason'], 'no_attack_or_move')
        self.rows[3]['tile'] = [0, 1]
        attack = battle_player.choose(self.point, self.rows)
        self.assertEqual(attack['reason'], 'adjacent_ai')
        # A legal direction may point at an empty tile, even on a row with an AI.
        for origin, option in [([0, 0], dict(mode=1, x=0, y=-1)),
                               ([0, 0], dict(mode=0, x=0, y=2)),
                               ([2, 0], dict(mode=2, x=1, y=0))]:
            with self.subTest(origin=origin, option=option), self.assertRaisesRegex(lab.Stop, 'no_safe_native_target'):
                battle_player.target(attack, dict(origin=origin), [option], 57)
        # Preserve the original tie-break for archived pre-fix actions only.
        old = dict(attack, reason='available_attack')
        self.assertEqual(battle_player.target(old, dict(origin=origin), [option], 57), option)

    def test_hunter_keeps_native_minimum_range(self):
        # Second battle, turn 23. Both nearby actors were inside the blind spot.
        for row in self.rows:
            row['current'] = dict(tile=row['tile'], hp=row['hp'])
        self.rows[0]['current']['tile'] = [3, 2]
        self.rows[3]['current']['tile'] = [4, 2]
        self.rows[5]['current']['tile'] = [5, 2]
        self.point['skills'] = [dict(kind='attack', index=0)]

        def choose():
            return battle_player.choose(self.point, self.rows, attack_name='BasicRanged_Hunter')

        self.assertIsNone(choose()['skill'])
        self.point['skills'].append(dict(kind='move', index=0))
        plan = choose()
        self.assertEqual(plan['skill']['kind'], 'move')
        data = dict(origin=[3, 2])
        retreat = dict(mode=0, x=1, y=2)
        self.assertEqual(battle_player.target(plan, data, [dict(mode=0, x=4, y=1), retreat], 57), retreat)
        for x in (6, 8, 9):
            self.rows[5]['current']['tile'] = [x, 2]
            attack = choose()
            if x == 9:
                self.assertEqual(attack['skill']['kind'], 'move')
                continue
            self.assertEqual(attack['skill']['kind'], 'attack')
            with self.assertRaisesRegex(lab.Stop, 'no_safe_native_target'):
                battle_player.target(attack, data, [dict(mode=0, x=3, y=5)], 57)
            goal = dict(mode=0, x=x, y=2)
            self.assertEqual(battle_player.target(attack, data, [goal], 57), goal)

    def test_after_a_kill_or_displacement_only_target_current_occupants(self):
        self.point['skills'] = [dict(kind='spell', index=0)]
        self.rows[3]['tile'] = [0, 1]
        for row in self.rows:
            row['current'] = dict(tile=row['tile'], hp=row['hp'])
        # The turn hash still contains the victim at [0,1]. A legal direction
        # at the next poll would hit its corpse or an empty square.
        self.rows[3]['current'] = None
        after = battle_player.choose(self.point, self.rows, spell=True, names={0: 'Shatter'})
        self.assertIsNone(after['skill'])
        self.assertEqual([r['slot'] for r in after['opponents']], [5])
        self.rows[0]['current']['tile'] = [2, 1]
        self.rows[5]['current'] = dict(tile=[2, 2], hp=1)
        self.rows[1]['current']['tile'] = [1, 1]
        now = battle_player.choose(self.point, self.rows, spell=True, names={0: 'Swat'})
        self.assertEqual(now['opponents'], [dict(slot=5, tile=[2, 2], hp=1)])
        self.assertEqual(now['allies'], [[1, 1]])
        self.assertEqual(now['ranking'], dict(boundary=[0, 0], tile=[2, 1], basis='poll'))
        self.assertEqual(now['skill']['kind'], 'spell')
        self.assertEqual(self.rows[3]['tile'], [0, 1])
        with self.assertRaisesRegex(lab.Stop, 'no_safe_native_target'):
            battle_player.target(now, dict(origin=[2, 1]), [dict(mode=0, x=0, y=1)], 57)

    def test_local_board_does_not_fall_back_to_turn_hash_rows(self):
        state = samples()['guest']
        state['battle'].update(count=1, page=0, more=False, last_player=None)
        state['actor'] = 0
        driver = Mock(last_agreed=dict(readings=[dict(guest=state)]))
        row = self.rows[0]
        driver.call.return_value = dict(dispatched=False, state=state, actors=[row])
        for invalid in ({}, dict(current=None), dict(current=dict(tile=[0, 0], hp=0)),
                        dict(current=dict(hp=True, tile=[0, 0])), dict(current=dict(hp=1, tile=[0, -1])),
                        dict(current=dict(hp=1, tile=[0, 0], owner='host'))):
            row.update(invalid)
            with self.assertRaisesRegex(lab.Stop, 'missing_current'):
                battle_player.actors(driver, self.point, local=True)

    def test_medic_adjacent_to_injured_enemy_does_not_preview_empty_tile_spell(self):
        for row in self.rows:
            row['current'] = dict(tile=row['tile'], hp=row['hp'])
        self.rows[0]['current']['tile'] = [9, 5]
        self.rows[3]['current'] = dict(tile=[9, 6], hp=1)
        self.point['skills'] = [dict(kind='spell', index=0)]
        # The three real preview cells excluded the adjacent victim. A
        # preview already spends this request, so exclude it before clicking.
        self.assertIsNone(battle_player.choose(self.point, self.rows, spell=True)['skill'])
        for name in ('', 'Other', 'SwatExtra', 'FighterTaunt'):
            self.assertIsNone(battle_player.choose(self.point, self.rows, spell=True, names={0: name})['skill'])
        self.point['skills'].append(dict(kind='move', index=0))
        self.assertIsNone(battle_player.choose(self.point, self.rows, spell=True, names={0: 'Unknown'})['skill'])
        self.point['skills'].append(dict(kind='spell', index=1))
        plan = battle_player.choose(self.point, self.rows, spell=True, names={0: 'Unknown', 1: 'Swat'})
        self.assertEqual((plan['skill']['index'], plan['spell_name']), (1, 'Swat'))
        with self.assertRaisesRegex(lab.Stop, 'no_safe_native_target'):
            battle_player.target(plan, dict(origin=[9, 5]), [dict(mode=0, x=9, y=n) for n in (3, 4, 7)], 57)

    def test_move_attack_end_distinguishes_boundary_from_native_origin(self):
        self.point['last_player'] = dict(ability(), target=[0, 2], turn=7, actor=0)
        attack = battle_player.choose(self.point, self.rows)
        self.assertEqual(attack['ranking'], dict(boundary=[0, 0], basis='last_move', tile=[0, 2]))
        self.assertNotIn('origin', attack)
        self.point.update(last_player=dict(ability('attack'), target=[0, 2], turn=7, actor=0), skills=[])
        end = battle_player.choose(self.point, self.rows)
        self.assertIsNone(end['skill'])
        self.assertNotIn('origin', end)
        self.assertEqual(end['ranking'], dict(boundary=[0, 0], basis='boundary', tile=[0, 0]))
        for change in (dict(actor=2), dict(turn=6)):
            self.point['last_player'] = dict(dict(ability(), target=[0, 2], turn=7, actor=0), **change)
            self.assertEqual(battle_player.choose(self.point, self.rows)['ranking'], end['ranking'])

    def test_exact_observed_options_and_new_origin_after_move(self):
        plan = battle_player.choose(self.point, self.rows)
        choices = [dict(mode=0, x=1, y=0), dict(mode=0, x=0, y=2), dict(mode=0, x=2, y=1)]
        data = dict(origin=[0, 0])
        self.assertEqual(battle_player.target(plan, data, choices, 57), choices[1])
        self.point['last_player'] = dict(ability(), target=[0, 2], turn=7, actor=0)
        plan = battle_player.choose(self.point, self.rows)
        self.assertEqual(plan['skill']['kind'], 'attack')
        options = [dict(mode=1, x=1, y=0), dict(mode=1, x=0, y=1)]
        self.assertEqual(battle_player.target(plan, dict(origin=[0, 2]), options, 57), options[1])
        with self.assertRaisesRegex(lab.Stop, 'no_safe_native_target'):
            battle_player.target(plan, data, options[:1], 57)
        with self.assertRaisesRegex(lab.Stop, 'invalid_policy'):
            battle_player.run(None, True)

    def test_quit_or_limit_never_enters_a_second_battle(self):
        d = Mock(frozen=False, entry={'index': 3}, marks=['joint_battle_input'], policy=[],
                 last_agreed=dict(event=dict(battle_id='a'*16)))
        self.assertEqual(battle_player.run(d, 2, interrupted=lambda: True)['reason'], 'policy_interrupted')
        d.sync_check.assert_not_called()
        for limit in (0, 65, 3.0, False):
            with self.assertRaisesRegex(lab.Stop, 'invalid_policy'):
                battle_player.run(d, limit)


class Previews(unittest.TestCase):
    skill = dict(kind='move', index=0)

    def test_native_list_is_not_implied_by_preview_or_a_peer(self):
        p = bar(selected=True)['guest']['battle']['input']
        self.assertIsNone(sync.local_targets(p, self.skill))
        t = dict(skill=self.skill, mode=0, origin=[3, 5], values=[[0, 0], [3, 4]])
        for good in (t, dict(t, values=[]), dict(t, mode=1, values=[[0, -1]]),
                     dict(t, mode=2, values=[[1, 1], [-1, -1]])):
            self.assertEqual(sync.local_targets(dict(p, legal_targets=good), self.skill), good)
        for bad in (None, [], dict(t, name='private'), dict(t, mode=True), dict(t, mode=3),
                    dict(t, origin=[True, 0]), dict(t, values=[[0, -1]]), dict(t, values=[[1, 1]]*2),
                    dict(t, values=[[1, False]]), dict(t, mode=2, values=[[0, 0]]),
                    dict(t, mode=1, values=[[2, 1]]), dict(t, values=[[x, 1] for x in range(257)]),
                    dict(t, skill=dict(self.skill, index=False))):
            self.assertIsNone(sync.local_targets(dict(p, legal_targets=bad), self.skill))
        for diff in (dict(local_poll=False), dict(buttons=p['buttons']*2), dict(buttons=[]),
                     dict(preview_status='none'), dict(can_select=False), dict(slots_read=False)):
            self.assertIsNone(sync.local_targets(dict(p, legal_targets=t, **diff), self.skill))

    def test_grant_requires_available_unique_owner_button_and_peer_slot(self):
        self.assertEqual(sync.selection_request(bar(), self.skill),
                         dict(actor=22, turn=5, request=19, applied=8, skill='move', index=0))
        for invalid in (None, [], dict(kind='attack', index=0), dict(kind='move', index=False),
                        dict(self.skill, direction=[1, 0]), dict(kind='spell', index=64)):
            self.assertIsNone(sync.selection_request(bar(), invalid))
        for key, value in (('can_select', 1), ('button_status', 'ambiguous_button'),
                           ('preview_status', 'unverified_slot'), ('slots_read', False),
                           ('buttons', [dict(skill=self.skill, ready=False, reason='cooldown')]),
                           ('buttons', [dict(skill=self.skill, ready=True, reason='available')]*2)):
            self.assertFalse(sync.selection_options(change(bar(), 'battle.input.'+key, value)))
        for key, value in (('slots', []), ('can_select', True), ('preview_status', 'none')):
            pair = bar()
            pair['host']['battle']['input'][key] = value
            self.assertFalse(sync.selection_options(pair))
        self.assertFalse(sync.selection_options(bar(2, True)))

    def test_preview_is_not_an_action_or_a_boundary(self):
        def verify(after):
            return sync.selection_confirmed(bar(), after, self.skill)
        result = verify(bar(2, True))
        self.assertEqual((result['status'], result['compared_turns']), ('PASS', 0))
        self.assertEqual(verify(bar(1, True))['reason'], 'stale_poll')
        self.assertEqual(verify(settled())['status'], 'FAIL')
        for k, value in (('rng_hash', '5'*16), ('state_hash', '6'*16), ('queue_depth', 1)):
            after = bar(2, True)
            for state in after.values():
                state[k] = value
            self.assertEqual(verify(after)['reason'], 'preview_changed_checkpoint')
        for key, value in (('preview.direction', [True, 0]), ('preview.target', [0]),
                           ('preview.skill', dict(kind='spell', index=0)), ('request', 21)):
            self.assertEqual(verify(change(bar(2, True), 'battle.input.'+key, value))['status'], 'FAIL')
        after = bar(2, True)
        after['host']['battle']['input']['preview'] = after['guest']['battle']['input']['preview']
        self.assertEqual(verify(after)['reason'], 'peer_preview_changed')

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.report = object.__new__(paired.Run)
        self.report.out = Path(self.tmp.name)
        self.report.report = dict(status='PASS', uncovered=['battle'])
        self.driver = paired.Driver(Mock(), {}, self.report.save)
        self.driver.marks = ['joint_map_verified']
        self.readings = [bar(i, i > 4) for i in range(1, 9)]
        self.writes = []
        self.reply = dict(ok=True, result='success', reason='skill_preview_observed', dispatched=True)
        self.confirm = dict(ok=True, result='success', reason='ability_applied', dispatched=True, ability=ability())

        def request(side, item):
            if item['command'] in ('battle select', 'battle confirm'):
                self.writes.append((side, item))
                return self.reply if item['command'] == 'battle select' else self.confirm
            base = dict(ok=True, result='success', reason='observed', dispatched=False)
            if item['command'] == 'diagnostic summary':
                return dict(base, diagnostics=dict(frozen=True))
            self.assertIn(item['command'], ('battle status', 'game status'))
            row = self.readings[0][side]
            if side == 'guest':
                self.readings.pop(0)
            return dict(base, state=row)

        self.driver.endpoint.request.side_effect = request
        self.start = self.driver.sync_check()
        self.point = self.start['select_point']

    def select_target(self):
        for pair in self.readings[2:]:
            p = pair['guest']['battle']['input']
            p['legal_targets'] = dict(skill=self.skill, origin=[3, 4], mode=0, values=[[5, 2], [4, 3]])
        self.readings.extend(action_views(i, ability(), applied=True) for i in range(9, 12))
        event = self.driver.select_skill(self.point, self.skill)
        self.assertEqual(event['targets'], [dict(mode=0, x=5, y=2), dict(mode=0, x=4, y=3)])
        self.assertNotIn('end_point', event)
        return event['confirm_point']

    def test_hover_invalidates_prompt_and_requires_fresh_consent(self):
        self.check_hover([0, 1])

    def test_rotated_hover_still_requires_fresh_consent(self):
        self.check_hover([-1, 0])

    def check_hover(self, direction):
        old = self.select_target()
        console = local_agent.Console()
        # Three polls for the changed cursor and new grant before the usual preflight.
        self.readings[:0] = [copy.deepcopy(self.readings[0]) for _ in range(3)]
        for frame, pair in enumerate(self.readings, 17):
            for row in pair.values():
                row['battle']['input']['frame'] = frame
            if frame < 22:
                pair['guest']['battle']['input']['preview'].update(target=[4, 4], direction=direction)

        def answer(timeout):
            token = next(tokens)
            if token is None:
                raise queue.Empty
            return json.dumps(dict(at=token or self.driver.last_agreed['event']['confirm_point'], target=0))

        tokens = iter([None, old, ''])
        with patch.object(console.lines, 'get', side_effect=answer), patch.object(paired, 'emit') as emit:
            fresh, goal = console.target(self.driver, self.driver.last_agreed['event'], [3, 4])
        self.assertNotEqual(fresh['confirm_point'], old)
        emit.assert_called_with(dict(event='rejected', at=fresh['confirm_point']))
        self.assertEqual(len(self.writes), 1)
        self.driver.confirm_target(fresh['confirm_point'], goal)
        self.assertEqual(len(self.writes), 2)
        self.assertEqual(sync.target_audit(self.report.report)['reason'], 'ability_applied_both')

    def test_rotated_hover_rejects_invalid_direction_or_changed_skill(self):
        self.select_target()
        prior = self.driver.last_agreed['readings'][-1]
        current = self.readings[0]
        poll = current['guest']['battle']['input']
        poll['preview'].update(target=[-6, 4], direction=[True, 0])
        self.assertFalse(local_agent.hover_only(prior, current))
        poll['preview'].update(direction=[2, 0])
        self.assertFalse(local_agent.hover_only(prior, current))
        poll['preview'].update(direction=[-1, 0], skill=dict(kind='attack', index=0))
        self.assertFalse(local_agent.hover_only(prior, current))

    def test_hover_cannot_hide_new_legal_list(self):
        self.select_target()
        poll = self.readings[0]['guest']['battle']['input']
        poll['preview']['target'] = [4, 4]
        poll['legal_targets']['values'].pop()
        console = local_agent.Console()
        with patch.object(console.lines, 'get', side_effect=queue.Empty), patch.object(paired, 'emit'):
            with self.assertRaisesRegex(lab.Stop, 'point_changed'):
                console.target(self.driver, self.driver.last_agreed['event'], [3, 4])
        self.assertEqual(len(self.writes), 1)

    def test_dispatched_ability_is_not_a_second_external_action(self):
        self.report.report.update(generation=1, started='unit', kit_commit='c'*40, mode='fixture')
        self.driver.confirm_target(self.select_target(), dict(mode=0, x=5, y=2))
        report = self.report.report
        self.assertEqual(report['observed_abilities'], dict(host=0, guest=0))
        self.assertEqual(sync.observation(report)['observation_source'], 'driver')
        # Old stations had no source label. Only a bound command establishes origin.
        report['last_observation']['after']['event'].pop('observation_source')
        self.assertEqual(sync.observation(report)['observation_source'], 'driver')
        saved = report['commands'].pop()
        self.assertEqual(sync.observation(report)['observation_source'], 'unknown')
        report['commands'].extend([saved, saved])
        self.assertEqual(sync.observation(report)['observation_source'], 'unknown')
        self.report.save(self.driver)
        self.assertEqual(report['synchronized_battle_actions'], dict(host=0, guest=1))
        self.assertEqual(report['player_actions'], 1)

    def test_confirm_native_target_both_and_replay(self):
        point = self.select_target()
        result = self.driver.confirm_target(point, dict(mode=0, x=5, y=2))
        self.assertEqual(result['reason'], 'ability_applied_both')
        self.assertNotIn('confirm_point', result)
        self.assertEqual([item['command'] for _, item in self.writes], ['battle select', 'battle confirm'])
        report = self.report.report
        self.assertEqual(report['player_actions'], 1)
        self.assertEqual(report['synchronized_battle_actions'], dict(host=0, guest=1))
        self.assertEqual(sync.target_audit(report)['reason'], 'ability_applied_both')
        with self.assertRaisesRegex(lab.Stop, 'stable_battle_point_required'):
            self.driver.confirm_target(point, dict(mode=0, x=5, y=2))
        with self.assertRaisesRegex(lab.Stop, 'stable_battle_point_required'):
            self.driver.call('guest', 'battle confirm', **self.driver.events[-1]['parameters'])
        self.assertEqual(len(self.writes), 2)
        for tamper in ('point', 'receipt', 'role', 'grant', 'goal', 'duplicate', 'preview', 'native'):
            data = json.loads(json.dumps(report))
            cmd = data['commands'][-1]
            if tamper == 'point':
                cmd['parameters']['x'] += 1
            elif tamper == 'receipt':
                cmd['receipt']['target'] = [4, 3]
            elif tamper == 'role':
                cmd['side'] = 'host'
            elif tamper == 'grant':
                cmd['confirm_from'] = 'a'*16
            elif tamper == 'goal':
                cmd['expected']['target'] = [4, 3]
            elif tamper == 'duplicate':
                data['commands'].append(dict(cmd))
            elif tamper == 'preview':
                data['commands'].pop(0)
            else:
                cmd['action_evidence']['after']['readings'][1]['guest']['battle']['last_player']['target'] = [4, 3]
            with self.subTest(tamper=tamper):
                try:
                    result = sync.target_audit(data)
                except ValueError:
                    continue
                self.assertNotEqual(result['status'], 'PASS')

    def test_bounded_policy_uses_existing_select_and_confirm_with_real_checkpoint_validation(self):
        d = self.driver
        d.entry = dict(index=1, type=5, count=4, fingerprint='d'*16)
        d.marks.append('joint_battle_input')
        self.readings = [bar(i, i > 6) for i in range(3, 11)]
        for pair in self.readings[4:]:
            pair['guest']['battle']['input']['legal_targets'] = dict(
                skill=self.skill, mode=0, origin=[3, 4], values=[[0, 0], [5, 2]])
        self.readings.extend(action_views(i, ability(), applied=True) for i in range(11, 14))
        for pair in self.readings:
            for state in pair.values():
                state['entry'] = d.entry
        source = d.endpoint.request.side_effect

        def read(side, item):
            if item['command'] != 'battle actors':
                return source(side, item)
            self.assertEqual((side, item['page']), ('guest', 0))
            roster = [dict(slot=i, present=False) for i in range(24)]
            for i, owner, label, tile in [(22, 'guest', 'player', [3, 4]), (5, 'ai', 'generic', [6, 2])]:
                roster[i].update(present=True, readable=True, dead=False, owner=owner, controller=label, tile=tile, hp=5)
            s = json.loads(json.dumps(d.last_agreed['readings'][-1][side]))
            s['battle'].update(page=0, more=False)
            return dict(ok=True, result='success', reason='observed', dispatched=False, state=s, actors=roster)

        d.endpoint.request.side_effect = read
        outcome = battle_player.run(d, 1, seed=11)
        self.assertEqual((outcome['reason'], outcome['status']), ('action_limit', 'INCONCLUSIVE'))
        self.assertEqual([e[1]['command'] for e in self.writes], ['battle select', 'battle confirm'])
        self.assertEqual(d.policy[0]['goal'], dict(mode=0, x=5, y=2))
        self.assertEqual(d.policy[0]['ranking'], dict(boundary=[3, 4], basis='boundary', tile=[3, 4]))
        self.assertEqual(d.policy[0]['origin'], [3, 4])
        proof = policy_replay.audit(self.report.report)
        self.assertEqual((proof['status'], proof['verified_actions'], proof['reason']),
                         ('INCONCLUSIVE', 1, 'missing_policy_return'), proof)
        self.assertEqual(sync.target_audit(self.report.report)['reason'], 'ability_applied_both')

    def test_bad_target_never_reaches_station(self):
        point = self.select_target()
        with self.assertRaisesRegex(lab.Stop, 'target_unavailable'):
            self.driver.confirm_target(point, dict(mode=0, x=True, y=2))
        self.assertEqual(len(self.writes), 1)

    def test_wrong_native_target_freezes_after_single_dispatch(self):
        point = self.select_target()
        self.confirm['ability']['target'] = [4, 3]
        with self.assertRaisesRegex(lab.Stop, 'unconfirmed_ability'):
            self.driver.confirm_target(point, dict(mode=0, x=5, y=2))
        self.assertTrue(self.driver.frozen)
        self.assertEqual(len(self.writes), 2)
        self.assertFalse(self.driver.events[-1]['synchronized'])

    def test_single_owner_preview_replay_and_spent_request(self):
        check = self.driver.select_skill(self.point, self.skill)
        self.assertEqual(check['reason'], 'skill_preview_confirmed')
        self.assertEqual([s for s, _ in self.writes], ['guest'])
        report = self.report.report
        self.assertEqual(report['confirmed_previews'], dict(host=0, guest=1))
        self.assertEqual(report['confirmed_commands']['guest'], 1)
        self.assertEqual((report['player_actions'], report['dispatched_actions'], report['compared_turns']),
                         (0, 0, 1))
        self.assertEqual(report['synchronized_battle_actions']['guest'], 0)
        self.assertEqual(sync.selection_audit(report)['status'], 'PASS')
        for point in (check, self.driver.sync_check()):
            self.assertIn('action_point', point)
            self.assertNotIn('select_point', point)
            self.assertNotIn('end_point', point)
        with self.assertRaisesRegex(lab.Stop, 'stable_battle_point_required'):
            self.driver.end_turn(self.start['end_point'])
        with self.assertRaisesRegex(lab.Stop, 'stable_battle_point_required'):
            self.driver.select_skill(self.point, self.skill)
        self.assertEqual(len(self.writes), 1)
        for kind in ('ok', 'no dispatch', 'wrong slot', 'stale frame', 'unexpected peer preview'):
            data = json.loads(json.dumps(report))
            cmd = data['commands'][-1]
            sample = cmd['preview_evidence']['after']['readings'][0]
            if kind == 'no dispatch':
                cmd['dispatched'] = False
            if kind == 'wrong slot':
                cmd['parameters']['index'] = False
            if kind == 'stale frame':
                sample['guest']['battle']['input']['frame'] = 4
            if kind == 'unexpected peer preview':
                sample['host']['battle']['input']['preview_status'] = 'observed'
            path = self.report.out / 'sample.json'
            path.write_text(json.dumps(data), encoding='utf8')
            proc = subprocess.run([sys.executable, '-B', sync.__file__, path, '--last-selection'],
                                  stdout=subprocess.PIPE, check=False)
            self.assertEqual(proc.returncode == 0, kind == 'ok', kind)
            self.assertEqual(json.loads(proc.stdout)['status'] == 'PASS', kind == 'ok')

    def test_one_cooldown_transition_requires_a_third_fresh_pair(self):
        # LAB-017. Only the clicked button changed between the two polls.
        self.readings[2]['guest']['battle']['input']['buttons'][0].update(ready=False, reason='cooldown')
        self.assertEqual(sync.stable(*self.readings[2:4])['reason'], 'point_changed')
        check = self.driver.select_skill(self.point, self.skill)
        self.assertEqual(check['reason'], 'skill_preview_confirmed')
        self.assertIs(check['cooldown_rechecked'], True)
        self.assertEqual((len(self.writes), len(self.readings)), (1, 1))
        self.assertEqual(self.driver.last_agreed['readings'], [bar(6, True), bar(7, True)])
        report = self.report.report
        self.assertEqual(sync.selection_audit(report)['status'], 'PASS')
        self.assertEqual(report['player_actions'], 0)
        for bad in ('missing', 'other_field', 'stale', 'wrong_reason', 'peer'):
            data = json.loads(json.dumps(report))
            window = data['commands'][0]['preview_evidence']
            poll = window['cooldown']['guest']['battle']['input']
            if bad == 'missing':
                del window['cooldown']
            if bad == 'other_field':
                poll['preview']['target'] = [2, 3]
            if bad == 'stale':
                poll['frame'] = 6
            if bad == 'wrong_reason':
                poll['buttons'][0]['reason'] = 'disabled'
            if bad == 'peer':
                window['cooldown']['host']['battle']['input']['request'] += 1
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                sync.selection_audit(data)

    def test_unrelated_change_never_grants_a_cooldown_recheck(self):
        first = self.readings[2]['guest']['battle']['input']
        first['buttons'][0].update(ready=False, reason='cooldown')
        first['preview']['direction'] = [-1, 0]
        with self.assertRaisesRegex(lab.Stop, 'point_changed'):
            self.driver.select_skill(self.point, self.skill)
        self.assertTrue(self.driver.frozen)
        self.assertEqual((len(self.writes), len(self.readings)), (1, 2))

    def test_no_fourth_sample_or_retry_after_cooldown(self):
        self.readings[2]['guest']['battle']['input']['buttons'][0].update(ready=False, reason='cooldown')
        self.readings[4]['guest']['battle']['input']['preview']['target'] = [1, 5]
        with self.assertRaisesRegex(lab.Stop, 'point_changed'):
            self.driver.select_skill(self.point, self.skill)
        self.assertTrue(self.driver.frozen)
        self.assertEqual((len(self.writes), len(self.readings)), (1, 1))
        self.assertEqual(self.report.report['confirmed_previews']['guest'], 0)

    def test_no_direct_or_changed_write(self):
        with self.assertRaisesRegex(lab.Stop, 'stable_battle_point_required'):
            self.driver.call('guest', 'battle select', **sync.selection_request(bar(), self.skill))
        for pair in self.readings[:2]:
            pair['guest']['battle']['input']['request'] += 1
        with self.assertRaisesRegex(lab.Stop, 'battle_point_changed'):
            self.driver.select_skill(self.point, self.skill)
        self.assertFalse(self.writes)

    def test_unconfirmed_preview_freezes_and_preserves_prior(self):
        self.readings[2:4] = [bar(5), bar(6)]
        with self.assertRaisesRegex(lab.Stop, 'unconfirmed_skill_preview'):
            self.driver.select_skill(self.point, self.skill)
        self.assertTrue(self.driver.frozen)
        self.assertEqual(len(self.writes), 1)
        self.assertEqual(self.driver.last_agreed['readings'][-1], bar(4))
        self.assertEqual(self.report.report['confirmed_previews']['guest'], 0)
        self.assertTrue(self.report.report['first_divergence'])

    def test_timeout_does_not_repeat_click(self):
        self.reply.update(result='timeout', ok=False, reason='timeout')
        with self.assertRaisesRegex(lab.Stop, 'rpc_timeout'):
            self.driver.select_skill(self.point, self.skill)
        with self.assertRaisesRegex(lab.Stop, 'writes_frozen'):
            self.driver.select_skill(self.point, self.skill)
        self.assertEqual(len(self.writes), 1)
        self.assertEqual(self.report.report['player_actions'], 0)


class Turns(unittest.TestCase):
    def test_end_requires_new_schema_and_both_sides(self):
        self.assertIsNone(sync.end_request(samples()))
        self.assertEqual(sync.end_request(ready()), dict(actor=22, turn=5, request=19, applied=8))
        for side in sync.SIDES:
            for patch in (None, {}, dict(ready=False, reason='disabled'), dict(ready=1, reason='available')):
                views = ready()
                views[side]['battle']['input']['end_turn'] = patch
                self.assertIsNone(sync.end_request(views))
        self.assertEqual(sync.end_confirmed(ready(), settled())['status'], 'PASS')
        self.assertEqual(sync.end_confirmed(ready(), ready(5))['status'], 'INCONCLUSIVE')
        self.assertEqual(sync.end_confirmed(ready(), change(settled(), 'turn', 8))['status'], 'INCONCLUSIVE')

    def test_confirmation_requires_exact_decision_not_just_counts(self):
        for field, value, reason in [
            ('battle.last_player.request', 11, 'unexpected_player_request'),
            ('battle.last_player.actor', 2, 'unexpected_player_action'),
            ('battle.last_player.owner', 'host', 'unexpected_player_action'),
            ('battle.last_player.turn', 6, 'unexpected_player_action'),
            ('battle.native_applies', 15, 'unexpected_action_count'),
            ('battle.player_base', 7, 'unexpected_action_count')]:
            with self.subTest(field=field):
                pair = change(settled(), field, value)
                if field != 'battle.last_player.request':
                    change(dict(guest=pair['host']), field, value)
                result = sync.end_confirmed(ready(), pair)
                self.assertEqual((result['status'], result['reason']), ('FAIL', reason))
        pair = settled()
        pair['host']['actions']['sent'] += 1
        pair['guest']['actions']['sent'] -= 1
        self.assertEqual(sync.end_confirmed(ready(), pair)['reason'], 'unexpected_sender')

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.report = object.__new__(paired.Run)
        self.report.out = Path(self.tmp.name)
        self.report.report = dict(status='PASS', uncovered=['battle'])
        self.endpoint = Mock()
        self.driver = paired.Driver(self.endpoint, {}, self.report.save)
        self.driver.marks = ['joint_map_verified']
        self.reads = [ready(n) for n in range(1, 5)]
        self.writes = []
        self.states = [settled(), settled(6)]
        self.busy = 0

        def request(side, item):
            cmd = item['command']
            if cmd == 'battle end-turn':
                self.writes.append((side, item))
                return dict(ok=True, result='success', reason='end_turn_observed', dispatched=True)
            reply = dict(ok=True, result='success', reason='observed', dispatched=False)
            if cmd == 'diagnostic summary':
                return dict(reply, diagnostics=dict(frozen=True))
            if cmd == 'game status':
                row = settled()[side]
                if self.busy:
                    row.update(turn=6 if side == 'guest' else 7, waiting_input=False, state_hash=side[0]*16)
                    self.busy -= 1
                return dict(reply, state=row)
            self.assertEqual(cmd, 'battle status')
            rows = self.states if self.writes else self.reads
            row = rows[0][side]
            if side == 'guest':
                rows.pop(0)
            return dict(reply, state=row)

        self.endpoint.request.side_effect = request
        self.point = self.driver.sync_check()['end_point']

    def test_observation_replays_without_any_command_dispatched(self):
        self.report.report.update(generation=3, started='unit', kit_commit='c'*40, mode='fixture')
        order = ability()
        marker = self.driver.last_agreed['event']['action_point']
        with self.assertRaisesRegex(lab.Stop, 'invalid_ability'):
            self.driver.verify_action(marker, dict(order, raw='invalid'))
        self.assertEqual(len(self.reads), 2)
        self.assertEqual(self.driver.verify_action(marker, order)['status'], 'INCONCLUSIVE')
        self.reads = [action_views(n, order, applied=True) for n in (5, 6)]
        event = self.driver.verify_action(marker, order)
        self.assertEqual(event['reason'], 'ability_applied_both')
        self.assertNotEqual(marker, event['action_point'])
        self.assertEqual(self.report.report['observed_abilities'], dict(host=0, guest=1))
        self.assertEqual(self.report.report['player_actions'], 0)
        self.assertEqual(self.report.report['synchronized_battle_actions'], dict(host=0, guest=0))
        self.assertEqual(self.report.report['compared_turns'], 1)
        self.assertEqual(self.writes, [])
        self.assertTrue(all(c.args[1]['command'] == 'battle status'
                            for c in self.endpoint.request.call_args_list))
        with self.assertRaisesRegex(lab.Stop, 'stable_battle_point_required'):
            self.driver.verify_action(marker, order)
        saved = self.report.out/'summary.json'
        r = subprocess.run([sys.executable, '-B', sync.__file__, saved, '--last-observation'],
                           text=True, capture_output=True)
        self.assertEqual((r.returncode, r.stderr), (0, ''), r.stdout)
        self.assertEqual(json.loads(r.stdout)['compared_turns'], 0)
        self.assertEqual(json.loads(r.stdout)['observation_source'], 'external')
        self.driver.battle_checks.append(dict(event))
        self.report.save(self.driver)
        self.assertEqual(self.report.report['observed_abilities'], dict(host=0, guest=1))
        with self.assertRaises(ValueError):
            sync.observation(self.report.report)
        self.driver.battle_checks.pop()
        self.report.save(self.driver)
        report = json.loads(saved.read_text(encoding='ascii'))
        report['last_observation']['before']['event']['action_point'] = 'f'*16
        with self.assertRaises(ValueError):
            sync.observation(report)

    def test_observed_wrong_target_freezes_without_faking_a_command(self):
        marker = self.driver.last_agreed['event']['action_point']
        self.reads = [action_views(n, dict(ability(), target=[5, 6]), applied=True) for n in (3, 4)]
        result = self.driver.verify_action(marker, ability())
        self.assertEqual((result['status'], result['reason']), ('FAIL', 'unexpected_player_action'))
        self.assertTrue(self.driver.frozen)
        self.assertEqual(self.report.report['first_divergence']['event'], result)
        self.assertEqual(set(self.report.report['diagnostics']), set(sync.SIDES))
        self.assertEqual(self.report.report['observed_abilities'], dict(host=0, guest=0))
        self.assertEqual(self.writes, [])

    def test_driver_waits_for_ai_and_counts_only_verified_receipts(self):
        self.busy = 2
        v = self.driver.end_turn(self.point)
        self.assertEqual(v['status'], 'PASS')
        self.assertEqual((v['turn'], v['applied']), (9, 9))
        self.assertEqual(len(self.writes), 1)
        self.assertEqual(self.writes[0][0], 'guest')
        self.assertEqual(self.writes[0][1]['request'], 19)
        self.assertEqual(self.report.report['synchronized_battle_actions'], dict(host=0, guest=1))
        self.assertEqual(self.report.report['compared_turns'], 2)
        self.assertIn('battle', self.report.report['uncovered'])
        with self.assertRaisesRegex(lab.Stop, 'stable_battle_point_required'):
            self.driver.end_turn(self.point)
        self.assertEqual(len(self.writes), 1)

    def test_upgrade_is_a_separate_decision_not_a_return(self):
        original = self.endpoint.request.side_effect

        def level(side, item):
            result = original(side, item)
            if item['command'] == 'game status':
                result['state'].update(scene='LevelUp', controllable=True, switching=False)
            return result

        self.endpoint.request.side_effect = level
        with self.assertRaisesRegex(lab.Stop, 'level_choice_required') as error:
            self.driver.end_turn(self.point)
        self.assertEqual(error.exception.status, 'INCONCLUSIVE')
        self.assertTrue(self.driver.frozen)
        self.assertEqual(len(self.writes), 1)
        self.assertNotIn('returned', self.driver.events[-1])
        self.assertNotIn('last_return_evidence', self.report.report)

    def test_no_unbound_write_or_stale_action(self):
        with self.assertRaisesRegex(lab.Stop, 'stable_battle_point_required'):
            self.driver.call('guest', 'battle end-turn', **sync.end_request(ready()))
        for read in self.reads:
            change(read, 'battle.input.request', 20)
        with self.assertRaisesRegex(lab.Stop, 'battle_point_changed'):
            self.driver.end_turn(self.point)
        self.assertFalse(self.writes)

    def test_misattributed_receipt_stops_and_preserves_previous_agreement(self):
        for read in self.states:
            change(read, 'battle.last_player.request', 88)
        with self.assertRaisesRegex(lab.Stop, 'unexpected_player_request'):
            self.driver.end_turn(self.point)
        self.assertTrue(self.driver.frozen)
        report = self.report.report
        self.assertEqual(report['status'], 'FAIL')
        self.assertEqual(report['last_agreed']['event']['turn'], 5)
        self.assertEqual(report['first_divergence']['event']['turn'], 9)
        self.assertEqual(report['action_error']['event']['parameters']['actor'], 22)
        self.assertEqual(report['synchronized_battle_actions']['guest'], 0)
        self.assertEqual(set(report['diagnostics']), set(sync.SIDES))
        self.assertEqual(len(self.writes), 1)

    @staticmethod
    def advancing(turn):
        pair = settled()
        for side, s in pair.items():
            s.update(turn=turn, waiting_input=False)
            s['battle'].update(input=None, agreements=turn+1, native_applies=17+int(side == 'guest'),
                               last_apply=dict(actor=5, turn=turn, kind='endturn'))
        return pair

    def test_resolution_requires_a_matched_native_turn_and_exact_player(self):
        def verify(pair):
            return sync.resolution(ready(), pair, dict(kind='endturn'))
        self.assertEqual(verify(self.advancing(6))['status'], 'PASS')
        for path, value, status in [
            ('turn', 5, 'INCONCLUSIVE'), ('waiting_input', True, 'INCONCLUSIVE'),
            ('battle.input', {}, 'INCONCLUSIVE'), ('battle.agreements', 6, 'INCONCLUSIVE'),
            ('pair.matched', False, 'INCONCLUSIVE'), ('actions.pending', 1, 'INCONCLUSIVE'),
            ('actions.applied', 8, 'INCONCLUSIVE'), ('actions.sent', 5, 'FAIL'),
            ('battle.last_player.request', 2, 'FAIL'), ('battle.last_player.actor', 3, 'FAIL'),
            ('battle.native_applies', 15, 'INCONCLUSIVE'), ('battle.roster_tag', 'd'*32, 'FAIL'),
            ('battle.desyncs', 1, 'FAIL'), ('rng_hash', '5'*16, 'FAIL'),
            ('state_hash', '4'*16, 'FAIL'), ('queue_depth', 1, 'FAIL')]:
            with self.subTest(path=path):
                self.assertEqual(verify(change(self.advancing(6), path, value))['status'], status)
        mixed = self.advancing(6)
        mixed['guest'] = self.advancing(7)['guest']
        mixed['guest']['state_hash'] = 'b'*16
        self.assertEqual(verify(mixed)['reason'], 'different_checkpoints')
        after = action_views(6, ability(), applied=True, reactions=True)
        for s in after.values():
            s['waiting_input'] = False
            s['battle']['input'] = None
        self.assertEqual(sync.resolution(ready(), after, ability())['status'], 'PASS')
        self.assertEqual(sync.resolution(ready(), after, ability('attack'))['status'], 'FAIL')

    def simulate_ai(self, turns, seconds, wrong=False):
        clock = [0]
        rows = iter(turns)
        current = None
        def poll(command='game status'):
            nonlocal current
            if command == 'game status':
                clock[0] += seconds
                turn = next(rows)
                current = self.advancing(turn) if turn else settled()
            elif wrong:
                change(current, 'rng_hash', '9'*16)
            return {s: dict(dispatched=False, state=r) for s, r in current.items()}

        with patch.object(self.driver, 'both', side_effect=poll), \
                patch.object(paired.time, 'monotonic', side_effect=lambda: clock[0]), \
                patch.object(paired.time, 'sleep'):
            return self.driver.end_turn(self.point)

    def test_three_independently_acknowledged_ai_turns_before_next_input(self):
        v = self.simulate_ai([6, 7, 8, None], 4)
        self.assertEqual((v['status'], v['turn']), ('PASS', 9))
        self.assertEqual(len(self.writes), 1)
        packets = self.driver.events[-1]['action_evidence']['resolutions']
        self.assertEqual([x['event']['turn'] for x in packets], [6, 7, 8])
        battle_return.replay_resolutions(self.driver.events[-1])
        bad = json.loads(json.dumps(self.driver.events[-1]))
        bad['action_evidence']['resolutions'][1]['readings']['host']['state_hash'] = '4'*16
        with self.assertRaisesRegex(lab.Stop, 'state_hash_mismatch'):
            battle_return.replay_resolutions(bad)
        bad = json.loads(json.dumps(self.driver.events[-1]))
        bad['action_evidence']['resolutions'].reverse()
        with self.assertRaisesRegex(lab.Stop, 'resolution_record_mismatch'):
            battle_return.replay_resolutions(bad)
        self.assertEqual(self.report.report['compared_turns'], 5)
        self.assertEqual(self.report.report['synchronized_battle_actions']['guest'], 1)
        self.assertEqual(self.report.report['player_actions'], 1)
        self.assertNotIn('observed_abilities', self.report.report)

    def test_same_ai_turn_cannot_postpone_timeout_or_resend(self):
        with self.assertRaisesRegex(lab.Stop, 'end_turn_sync_timeout'):
            self.simulate_ai([6]*4, 4)
        self.assertTrue(self.driver.frozen)
        self.assertEqual(len(self.writes), 1)
        self.assertEqual(len(self.driver.events[-1]['action_evidence']['resolutions']), 1)

    def test_late_ai_evidence_does_not_revive_a_timed_out_request(self):
        with self.assertRaisesRegex(lab.Stop, 'end_turn_sync_timeout'):
            self.simulate_ai([6], 11)
        self.assertEqual(len(self.writes), 1)
        self.assertNotIn('resolutions', self.driver.events[-1]['action_evidence'])

    def test_ai_hash_mismatch_is_an_immediate_fault(self):
        with self.assertRaisesRegex(lab.Stop, 'rng_hash_mismatch'):
            self.simulate_ai([6], 2, wrong=True)
        self.assertTrue(self.driver.frozen)
        self.assertEqual(len(self.writes), 1)
        self.assertEqual(self.report.report['status'], 'FAIL')
        self.assertEqual(self.report.report['first_divergence']['event']['turn'], 6)
        self.assertEqual(set(self.report.report['diagnostics']), set(sync.SIDES))

    def test_timeout_is_inconclusive_and_never_replays(self):
        with patch.object(paired.time, 'monotonic', side_effect=[0, 11]):
            with self.assertRaisesRegex(lab.Stop, 'end_turn_sync_timeout'):
                self.driver.end_turn(self.point)
        self.assertTrue(self.driver.frozen)
        self.assertEqual(self.report.report['status'], 'INCONCLUSIVE')
        self.assertNotIn('first_divergence', self.report.report)
        self.assertEqual(self.report.report['synchronized_battle_actions']['guest'], 0)
        self.assertEqual(len(self.writes), 1)


class ReturnChecks(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.out = object.__new__(paired.Run)
        self.out.out = Path(self.tmp.name)
        self.out.report = dict(status='PASS', uncovered=['battle'])
        self.driver = d = paired.Driver(Mock(), dict(act='alley', preference='normal'), self.out.save)
        d.marks = ['joint_map_verified', 'joint_battle_input']
        d.selected = {s: [dict(tag=f'{i:032x}') for i in ids]
                      for s, ids in zip(sync.SIDES, ((1, 2), (3, 4)), strict=True)}
        d.entry = dict(index=1, type=5, count=4, fingerprint='d'*16)
        d.joint_key = (4, 0, 'alley', 1, 'd'*16, 'e'*32, 'f'*32)
        self.expected = ability('spell', 2)
        self.dest, self.diagnostics = {}, {}
        for side, s in action_views(8, self.expected, applied=True, reactions=True).items():
            host = side == 'host'
            state = dict(role=side, connected=True, pair=s['pair'], stage='adventure', scene='Map',
                         controllable=True, switching=False, starts=1, halted=False, diverged=False)
            previous = {k: s['battle'][k] for k in ('count', 'native_applies', 'last_apply', 'last_player')}
            previous.update(player_base=7, battle_id=s['battle_id'], turn=s['turn'], actions=s['actions'])
            party = dict(four=True, members=[dict(c, owner=k, source='verified_launch')
                                           for k in sync.SIDES for c in d.selected[k]])
            m = dict(observed=True, frame=1, at=1, count=4, round=1, act='alley', preference='normal',
                     party=party, fingerprint='d'*16, receipt='c'*32, journey='f'*32, previous=previous,
                     direct_status='observed', direct_combat=[])
            self.dest[side] = dict(map=m, state=state)
            combat = dict(host=host, entered=True, node=1, type=5, turns=8, agreed=8, sent=1, received=1,
                          native_applies=18, generation=1, battle_id=s['battle_id'], issue=None, complete=True,
                          returned=True, control_checked=True, barrier_open=True, pending=False, receipt='9'*32)
            trace = dict(source='open', partial=False, backlog=False, oversized=0, first_fault=None, combat=combat)
            self.diagnostics[side] = dict(halted=False, mismatch=False, aborted=False, frozen=False, trace=trace)

        self.poll = 1

        def request(side, item):
            reply = dict(ok=True, result='success', reason='observed', dispatched=False)
            cmd = item['command']
            if cmd == 'battle status':
                row = action_views(self.poll, self.expected)[side]
                self.poll += 1
                row['entry'] = d.entry
                row['battle'].update(player_base=7, last_player=dict(ability(), actor=2, turn=3, owner='host',
                                                                     applied=8, request=1))
                return dict(reply, state=row)
            if cmd == 'diagnostic summary':
                return dict(reply, diagnostics=self.diagnostics[side])
            if cmd == 'game status':
                return dict(reply, state=self.dest[side]['state'])
            self.assertEqual(cmd, 'map inspect')
            self.dest[side]['map']['frame'] += 1
            return dict(reply, **json.loads(json.dumps(self.dest[side])))

        d.endpoint.request.side_effect = request
        self.marker = d.sync_check()['action_point']

    def test_upgrade_trace_is_an_independent_gate_and_never_authorizes_return(self):
        states = {s: self.dest[s]['map']['previous'] for s in sync.SIDES}
        before = self.driver.last_agreed['readings'][-1]
        for d in self.diagnostics.values():
            c = d['trace']['combat']
            c.update(returned=False, complete=False, action_receipt='b'*32)
            del c['receipt']

        def check(upgrading=True, expected=self.expected):
            return battle_return.verify(before, self.driver.entry, states, self.diagnostics, expected,
                                        upgrading=upgrading)

        proof = check()
        self.assertEqual((proof['scope'], proof['turn'], proof['returned']), ('before_upgrade', 7, False))
        self.assertNotIn('status', proof)
        with self.assertRaisesRegex(lab.Stop, 'unconfirmed_return_checkpoint'):
            check(False)
        with self.assertRaisesRegex(lab.Stop, 'unbound_level_action'):
            check(expected=None)
        guest = self.diagnostics['guest']['trace']['combat']
        for key, value, why in [
                ('returned', True, 'unconfirmed_level_checkpoint'),
                ('complete', True, 'unconfirmed_level_checkpoint'),
                ('action_receipt', None, 'unconfirmed_level_checkpoint'),
                ('agreed', 7, 'unconfirmed_level_checkpoint'),
                ('pending', True, 'unconfirmed_level_checkpoint'),
                ('sent', 0, 'trace_action_mismatch'),
                ('action_receipt', 'e'*32, 'action_trace_mismatch')]:
            old = guest[key]
            guest[key] = value
            with self.assertRaisesRegex(lab.Stop, why):
                check()
            guest[key] = old
        states['guest']['last_player']['request'] += 1
        with self.assertRaisesRegex(lab.Stop, 'unexpected_player_request'):
            check()

    def test_checked_return_is_read_only_and_consumes_last_marker(self):
        d = self.driver
        with self.assertRaisesRegex(lab.Stop, 'stable_battle_point_required'):
            d.return_check(point='bad', expected=self.expected)
        proof = d.return_check(point=self.marker, expected=self.expected)
        self.assertTrue(proof['confirmed_expected'])
        self.assertEqual((proof['status'], proof['reason']), ('PASS', 'common_map_return'))
        self.assertEqual((proof['outcome'], proof['settlement']), ('unknown', 'NOT_RUN'))
        self.assertEqual(proof['last_player']['skill'], self.expected['skill'])
        report = self.out.report
        self.assertEqual((report['completed_battles'], report['bidirectional_battles']), (1, 1))
        self.assertEqual((report['compared_turns'], report['player_actions']), (8, 0))
        self.assertEqual(report['traced_player_actions'], dict(host=1, guest=1))
        self.assertFalse(d.events)
        self.assertFalse(d.frozen)
        with self.assertRaisesRegex(lab.Stop, 'stable_battle_point_required'):
            d.verify_action(self.marker, self.expected)
        with self.assertRaisesRegex(lab.Stop, 'joint_battle_required'):
            d.return_check()

    def replay_packet(self, preview=False, confirm=False, upgrades=None):
        d = self.driver
        self.out.report.update(started='case', mode='fixture', kit_commit='c'*40, generation=3)
        for f in (1, 2):
            window = json.loads(json.dumps(self.dest))
            for s, reply in window.items():
                reply['dispatched'] = False
                reply['map'].pop('previous')
                reply['map'].update(frame=f, at=0, receipt=d.joint_key[5],
                                    direct_combat=[dict(index=1, type=5, ready=s == 'host',
                                                        reason='available' if s == 'host' else 'disabled')])
                self.dest[s]['map']['frame'] = f
            d.entry_maps.append(window)
        d.events.append(dict(side='host', id=1, command='map select', battle_id='1'*16, joint_entry=True,
                             dispatched=True, result='success', parameters=dict(at=0, node=1, type=5, frame=2)))
        if preview:
            original = d.endpoint.request.side_effect
            skill = self.expected['skill']
            selected = False

            def request(side, item):
                nonlocal selected
                if item['command'] == 'battle select':
                    self.assertEqual(side, 'guest')
                    selected = True
                    return dict(ok=True, result='success', reason='skill_preview_observed', dispatched=True)
                if item['command'] == 'battle confirm':
                    self.assertEqual(side, 'guest')
                    return dict(ok=True, result='success', reason='ability_applied', dispatched=True,
                                ability=self.expected)
                reply = original(side, item)
                if item['command'] == 'battle status':
                    p = reply['state']['battle']['input']
                    p.update(bar(p['frame'], selected)[side]['battle']['input'], slots=[skill])
                    if side == 'guest':
                        p['buttons'][0]['skill'] = skill
                        if selected:
                            p['preview']['skill'] = skill
                            if confirm:
                                p['legal_targets'] = dict(skill=skill, origin=[3, 4], mode=0, values=[[5, 2]])
                return reply

            d.endpoint.request.side_effect = request
            marker = d.sync_check()['select_point']
            verified = d.select_skill(marker, skill)
            self.marker = verified['action_point']
        if confirm:
            d.confirm_target(verified['confirm_point'], dict(mode=0, x=5, y=2), upgrades=upgrades)
        else:
            d.return_check(point=self.marker, expected=self.expected)
        return json.loads((self.out.out/'summary.json').read_bytes())

    def upgrade(self, fault=None):
        d = self.driver
        original = d.endpoint.request.side_effect
        last = {s: None for s in sync.SIDES}
        sent = False
        frames = dict(host=14, guest=23)
        self.upgrades = []
        for t in self.diagnostics.values():
            t['trace']['combat']['action_receipt'] = '3'*32

        def view(s):
            dest = self.dest[s]
            offer = dict(request=4 if s == 'host' else 5, owner='host', subject=d.selected['host'][0]['tag'],
                         offer_tag='7'*32, choices=[dict(ready=False, reason='disabled', type=1),
                                                    dict(ready=True, reason='available', type=2)])
            level = dict(observed=True, battle_id='1'*16, frame=frames[s], offer=offer,
                         reason='observed', last=None)
            frames[s] += 1
            state = dict(dest['state'], scene='LevelUp', entry=d.entry, previous=dest['map']['previous'], level=level)
            if fault:
                fault(s, state)
            return state

        def request(side, item):
            nonlocal sent
            if item['command'] == 'level select':
                self.assertEqual((side, item['index'], item['sequence']), ('host', 1, 0))
                self.upgrades.append(item)
                self.assertFalse(sent)
                sent = True
                for s in sync.SIDES:
                    offer = view(s)['level']['offer']
                    last[s] = {k: v for k, v in offer.items() if k != 'choices'}
                    last[s].update(index=1, sequence=1)
                    self.dest[s]['state']['level'] = dict(observed=False, battle_id='1'*16, last=last[s])
                return dict(ok=True, result='success', reason='level_choice_observed', dispatched=True)
            if not sent and item['command'] == 'game status':
                return dict(ok=True, result='success', reason='observed', dispatched=False, state=view(side))
            result = original(side, item)
            if not sent and item['command'] == 'diagnostic summary':
                diag = result['diagnostics'] = json.loads(json.dumps(result['diagnostics']))
                diag['latest'] = view(side)
                c = diag['trace']['combat']
                c.update(complete=False, returned=False)
                del c['receipt']
            return result

        d.endpoint.request.side_effect = request

    def test_upgrade_controller_and_terminal_target_replay(self):
        self.upgrade()
        report = self.policy_packet(upgrades=lambda: False)
        self.assertEqual(len(self.upgrades), 1)
        self.assertEqual(self.upgrades[0]['request'], 4)
        self.assertEqual(report['confirmed_upgrades'], dict(host=1, guest=0))
        self.assertEqual(report['synchronized_battle_actions'], dict(host=0, guest=1))
        self.assertEqual(report['battle_returns'][-1]['level_choices'], 1)
        proof = policy_replay.audit(report)
        self.assertEqual((proof['status'], proof['level_choices'], proof['verified_actions']), ('PASS', 1, 2))
        for field, invalid in [
                ('battle_policy.1.levelups', False), ('commands.4.parameters.index', 0),
                ('commands.4.side', 'guest'), ('commands.4.level_receipts.host.index', True),
                ('commands.4.level_confirmed', 1), ('commands.4.level_receipts.guest.request', 4),
                ('commands.4.level_evidence.readings.1.host.level.frame', 2),
                ('commands.4.level_evidence.readings.0.guest.level.offer.choices.1.ready', False),
                ('commands.4.level_evidence.readings.1.guest.level.offer.subject', '4'*32),
                ('commands.4.level_evidence.diagnostics.guest.trace.combat.action_receipt', 'f'*32),
                ('commands.4.level_evidence.diagnostics.host.trace.combat.agreed', 7),
                ('commands.4.level_evidence.checkpoint.last_player.actor', 21),
                ('commands.4.level_evidence.readings.0.guest.previous.actions.pending', 1),
                ('commands.4.level_evidence.diagnostics.host.latest.level.offer.request', 7),
                ('last_return_evidence.readings.1.guest.state.level.last', None),
                ('last_return_evidence.diagnostics.guest.trace.combat.action_receipt', '4'*32),
                ('last_return_evidence.level_count', 0)]:
            copy = json.loads(json.dumps(report))
            obj = copy
            *keys, name = field.split('.')
            for key in keys:
                obj = obj[int(key) if key.isdigit() else key]
            obj[name] = invalid
            self.assertNotEqual(policy_replay.audit(copy)['status'], 'PASS', field)
        report['commands'].pop()
        self.assertNotEqual(policy_replay.audit(report)['status'], 'PASS')

    def test_upgrade_owner_conflict_stops_before_dispatch(self):
        self.upgrade(lambda s, v: v['level']['offer'].update(owner='guest') if s == 'guest' else None)
        with self.assertRaisesRegex(lab.Stop, 'level_offer_mismatch'):
            self.policy_packet(upgrades=lambda: False)
        self.assertTrue(self.driver.frozen)
        self.assertFalse(self.upgrades)
        self.assertEqual(len(self.out.report['pending_level']['readings']), 2)

    def test_upgrade_unavailable_choices_stop_before_dispatch(self):
        def conflict(s, v):
            for item in v['level']['offer']['choices']:
                item.update(ready=False, reason='disabled')
        self.upgrade(conflict)
        with self.assertRaisesRegex(lab.Stop, 'no_ready_level_choice'):
            self.policy_packet(upgrades=lambda: False)
        self.assertTrue(self.driver.frozen)
        self.assertFalse(self.upgrades)

    def test_upgrade_rejects_a_member_of_the_other_party(self):
        self.upgrade(lambda s, v: v['level']['offer'].update(subject=self.driver.selected['guest'][1]['tag']))
        with self.assertRaisesRegex(lab.Stop, 'wrong_level_subject'):
            self.policy_packet(upgrades=lambda: False)
        self.assertFalse(self.upgrades)

    def test_upgrade_interrupt_cancels_before_dispatch(self):
        self.upgrade()
        with self.assertRaisesRegex(lab.Stop, 'policy_interrupted'):
            self.policy_packet(upgrades=lambda: True)
        self.assertTrue(self.driver.frozen)
        self.assertFalse(self.upgrades)

    def policy_packet(self, upgrades=None):
        # Start at a known player base. A host end turn, AI, then a guest
        # target which returns directly to a verified joint map.
        d = self.driver
        original = d.endpoint.request.side_effect

        def host_ended(side, item):
            result = original(side, item)
            if item['command'] == 'battle status':
                result['state']['battle']['last_player'] = dict(
                    kind='endturn', actor=2, turn=3, owner='host', applied=8, request=1)
            return result

        d.endpoint.request.side_effect = host_ended
        self.poll = 10
        d.battle_checks.clear()
        report = self.replay_packet(preview=True, confirm=True, upgrades=upgrades)
        checks = report['battle_checks']
        first = report['commands'][1]['preview_evidence']['before']['readings'][-1]
        before = [ready(1), ready(2)]
        for sample in before:
            for side, state in sample.items():
                host = side == 'host'
                state.update(actor=2, owner='host', local_poll=host, turn=3)
                state['actions'].update(applied=7, sent=2 if host else 5)
                state['battle'].update(native_applies=12, agreements=4, player_base=7,
                                       last_apply=dict(kind='endturn', turn=2, actor=6))
                state['battle']['input'].update(actor=2, owner='host', local_poll=host, request=1,
                    end_turn=dict(ready=host, reason='available' if host else 'not_local'))
        after = [json.loads(json.dumps(first)) for _ in range(2)]
        for i, sample in enumerate(after):
            for side, state in sample.items():
                state['battle']['input']['frame'] = i+4+(10 if side == 'host' else 0)
        initial = dict(sync.stable(*before), end_point='9'*16)
        result = sync.end_confirmed(before[-1], after[-1])
        self.assertEqual(result['status'], 'PASS', result)
        checks[:0] = [initial, result]
        battle = initial['battle_id']
        report['commands'].insert(1, dict(command='battle end-turn', side='host', id=2, result='success',
            dispatched=True, confirmation_dispatched=False, reason='end_turn_observed',
            battle_id=battle, parameters=sync.end_request(before[-1]), synchronized=True, next_turn=5,
            receipt=result['last_player'], action_evidence=dict(before=dict(event=initial, readings=before),
                after=dict(event=result, readings=after))))
        report['battle_policy'] = [
            dict(step=0, seed=57, battle_id=battle, actor=2, owner='host', applied=7, turn=3,
                 skill=None, reason='no_attack_or_move', synchronized=True, result='end_turn_synchronized', receipt=result['last_player']),
            dict(step=1, seed=57, battle_id=battle, actor=22, owner='guest', applied=8, turn=5,
                 skill=self.expected['skill'], reason='scenario_spell', origin=[3, 4], goal=dict(mode=0, x=5, y=2), candidates=1,
                 allies=[], opponents=[dict(slot=6, hp=5, tile=[5, 2])], synchronized=True,
                 result='common_map_return', receipt=report['commands'][3]['receipt'], levelups=upgrades is not None)]
        return json.loads(json.dumps(report))

    def final_packet(self):
        row = self.policy_packet()
        row.update(scenario='encounter', started='2026-12-01T02:00:00+00:00', ended='2026-12-01T02:01:00+00:00',
                   mod=lab.BUILD, game_build=lab.STEAM_BUILD, commit='e'*40, station_serial=11, generation=1,
                   binding=dict(generation=1, serial=11, kit_commit=row['kit_commit'], previous_clean=False),
                   continuous=True, writes_frozen=True, local_clean_exit=True, gameplay_frozen_before_close=False,
                   local_campaign_bytes_unchanged=True, requested_serial=0, reason=None)
        row['last_return_evidence']['binding'].update(generation=1, started=row['started'])
        for step in row['battle_policy']:
            step.update(levelups=True, ranking=dict(boundary=[3, 1], basis='boundary', tile=[3, 1]))
        row.update(paired.pair_summary.command_totals(row['commands']))
        row['policy_audit'] = policy_replay.audit(row)
        return row

    def write_session(self, *rows):
        run = self.out
        run.completed = []
        for i, row in enumerate(rows, 1):
            name = f'round-{i:03d}.json'
            (run.out/name).write_text(json.dumps(row), encoding='ascii')
            run.completed.append(dict(file=name, generation=i, status=row['status'], reason=row['reason']))
        run.report = rows[-1]
        (run.out/'summary.json').write_text(run.snapshot(), encoding='ascii')
        return encounter_report.review(run.out)

    def test_local_encounter_rechecks_pair_closure_version_and_complete_map_edges(self):
        row = self.final_packet()
        row.update(mode='real_pair', game_build='legacy-c3a41e', commit=row['kit_commit'],
                   checks=['loopback_endpoints_verified', 'both_live_homes', 'four_paired_identities',
                           'joint_map_verified', 'closed', 'campaign_bytes_unchanged', 'fixture_bytes_unchanged',
                           'separate_profile_writes', 'control_config_retired', 'control_config_retired'])
        packet = row['last_return_evidence']
        packet['binding']['mode'] = row['mode']
        self.assertEqual(policy_replay.audit(row)['reason'], 'missing_map_edges')
        for pair in packet['entry_maps'] + packet['readings']:
            for reply in pair.values():
                m = reply['map']
                m.update(direct_count=len(m['direct_combat']), direct_other=[])
        packet['event']['direct_exits'] = row['battle_returns'][-1]['direct_exits'] = []
        proof = policy_replay.audit(row)
        self.assertEqual((proof['status'], proof['verified_actions']), ('PASS', 2), proof)
        for i in range(len(row['checks'])):
            change = dict(row, checks=row['checks'][:i] + row['checks'][i+1:])
            self.assertEqual(policy_replay.audit(change)['reason'], 'invalid_local_round')
        for change in (dict(game_build=lab.STEAM_BUILD), dict(commit='b'*40), dict(scenario='map')):
            self.assertNotEqual(policy_replay.audit(dict(row, **change))['status'], 'PASS')
        del row['commands'][1]
        self.assertNotEqual(policy_replay.audit(row)['status'], 'PASS')

    def test_closed_report_is_recomputed_and_allowlisted(self):
        row = self.final_packet()
        row['private'] = 'PRIVATE_PATH'
        row['battle_policy'][1]['secret'] = 'PRIVATE_NAME'
        original = json.dumps(row)
        report = self.write_session(row)
        self.assertEqual(report['status'], 'PASS', report)
        self.assertEqual((report['mode'], report['verified_actions'], report['compared_turns']), ('fixture', 2, 8))
        self.assertEqual(report['battle_actions'], dict(host=1, guest=1))
        self.assertEqual(report['replay']['route_round'], row['last_return_evidence']['choice']['round'])
        self.assertEqual(report['two_raw_logs'], 'NOT_RUN')
        cmd = [sys.executable, '-B', encounter_report.__file__, self.out.out]
        result = subprocess.run(cmd, text=True, capture_output=True)
        self.assertEqual((result.returncode, result.stderr, json.loads(result.stdout)), (0, '', report))
        for secret in ('PRIVATE', str(self.out.out), 'battle_id', 'fingerprint', 'receipt', '1'*16):
            self.assertNotIn(secret, result.stdout)
        self.assertEqual(json.dumps(row), original)
        row['battle_policy'][1]['goal']['x'] += 1
        broken = self.write_session(row)
        self.assertNotEqual(broken['status'], 'PASS')
        self.assertEqual(broken['replay']['first_unverified_step'], 1)
        self.assertNotEqual(broken['replay']['canonical_sha256'], report['replay']['canonical_sha256'])

    def test_final_report_rejects_unsealed_forged_and_misbound_evidence(self):
        row = self.final_packet()
        for key, value in (('writes_frozen', False), ('gameplay_frozen_before_close', True),
                           ('local_campaign_bytes_unchanged', False), ('local_clean_exit', None),
                           ('ended', 'PRIVATE'), ('requested_serial', 11), ('requested_serial', False),
                           ('continuous', False), ('player_actions', 42), ('completed_battles', True),
                           ('policy_audit', {'status': 'PASS'}),
                           ('evidence_error', {}), ('reason', 'PRIVATE'), ('scenario', 'menu'),
                           ('binding', dict(row['binding'], generation=True)), ('mode', 'PRIVATE')):
            with self.subTest(key=key):
                result = self.write_session(dict(row, **{key: value}))
                self.assertNotEqual(result['status'], 'PASS', result)
                self.assertNotIn('PRIVATE', json.dumps(result))
        row['commands'].pop(1)
        self.assertNotEqual(self.write_session(row)['status'], 'PASS')

    def test_final_report_needs_the_matching_index_and_every_archive(self):
        row = self.final_packet()
        self.write_session(row)
        root = self.out.out
        for filename, value in [('summary.json', '{}'), ('round-001.json', '{"status":"PASS","status":"PASS"}'),
                                ('round-001.json', json.dumps(dict(row, commit='a'*40)))]:
            path = root/filename
            content = path.read_bytes()
            path.write_text(value, encoding='ascii')
            self.assertNotEqual(encounter_report.review(root)['status'], 'PASS')
            path.write_bytes(content)
        (root/'round-001.json').unlink()
        self.assertNotEqual(encounter_report.review(root)['status'], 'PASS')

    def test_final_report_binds_optional_logs_to_actual_inputs(self):
        row = self.final_packet()
        packet = row['commands'][1]['action_evidence']
        ai = json.loads(json.dumps(packet['after']['readings'][0]))
        for state in ai.values():
            state.update(waiting_input=False, turn=4, rng_hash='a'*16, state_hash='b'*16, queue_depth=2)
            state['battle']['input'] = None
            state['battle']['last_apply']['turn'] = 4
        event = sync.resolution(packet['before']['readings'][-1], ai, {'kind': 'endturn'})
        self.assertEqual(event['status'], 'PASS')
        packet['resolutions'] = [dict(event=event, readings=ai)]
        self.assertEqual(self.write_session(row)['status'], 'PASS')
        root = self.out.out
        logs = [root/'host.log', root/'guest.log']
        self.assertEqual(encounter_report.review(root, logs)['status'], 'BLOCKED')
        for host, path in zip((True, False), logs):
            lines = ['version: P57-R1']

            def emit(msg, tag='LOCKSTEP'):
                lines.append(f'{len(lines)} 0000 {tag} {msg}')

            emit('armed (host)' if host else 'armed (client)')
            emit('battle roster: 24 cats, 2 human, 1 local (auto split)')
            for actor in range(24):
                role = 'ai' if actor not in (2, 22) else 'LOCAL' if host == (actor == 2) else 'peer'
                emit(f'cat {actor} {role} hp=9/10 tile=(1,2) brain=PRIVATE')
            emit('control split agreed across 2 player(s)')
            emit('join barrier OPEN')
            for turn in range(8):
                boundary = 'rng=2222222222222222 state=3333333333333333 queue=0'
                if turn == 4:
                    boundary = 'rng=aaaaaaaaaaaaaaaa state=bbbbbbbbbbbbbbbb queue=2'
                emit(f'turn {turn} hash {boundary} chars=24/24 battle=1111111111111111 membership_read=1')
                emit(f'turn {turn} AGREES with peer {int(host)} (rng+queue+state)')
                if turn == 3:
                    emit(('->' if host else '<-') + ' cat 2 endturn slot=0:0 target=(0,0) gon=-')
                    emit('type=3(endturn) abil=none target=(0,0) dir=(0,0) actor=cat rng=abc', 'APPLY')
                if turn == 5:
                    emit(('<-' if host else '->') + ' cat 22 ability slot=4:2 target=(5,2) gon=PRIVATE')
                    emit('type=2(ability) abil=spell target=(5,2) dir=(1,0) actor=cat rng=123', 'APPLY')
            emit('checkpoint confirmed gen=2 id=888 target=0', 'RESUME')
            emit('done: 1 sent, 2 applied, 0 still pending, 0 desync(s)')
            path.write_text('\n'.join(lines), encoding='ascii')
        report = encounter_report.review(root, logs)
        self.assertEqual((report['status'], report['two_raw_logs']), ('PASS', 'PASS'), report)
        self.assertNotIn('PRIVATE', json.dumps(report))
        self.assertEqual((report['sampled_turns'], report['compared_turns']), (3, 8))
        # The two logs still agree with each other, but contradict the archived AI turn.
        originals = [p.read_text() for p in logs]
        for path, original in zip(logs, originals):
            path.write_text(original.replace('b'*16, 'f'*16), encoding='ascii')
        result = encounter_report.review(root, logs)
        self.assertEqual((result['status'], result['reason']), ('FAIL', 'archive_turn_hash'))
        self.assertEqual((result['replay']['trace_turn'], result['replay']['trace_fields']), (4, ['state']))
        for secret in ('b'*16, 'f'*16, 'PRIVATE'):
            self.assertNotIn(secret, json.dumps(result))
        for path, original in zip(logs, originals):
            path.write_text(original.replace('(5,2)', '(4,2)'), encoding='ascii')
        mismatched = encounter_report.review(root, logs)
        self.assertEqual((mismatched['status'], mismatched['reason']), ('INCONCLUSIVE', 'unbound_inputs'))
        logs[0].write_text(logs[0].read_text().replace('(4,2)', '(5,2)'), encoding='ascii')
        logs[1].write_text('\n'.join(lines[:-1]), encoding='ascii')
        self.assertEqual(encounter_report.review(root, logs)['status'], 'INCONCLUSIVE')

    def test_same_turn_cannot_change_hash_between_end_and_preview(self):
        row = self.final_packet()
        for sample in row['commands'][1]['action_evidence']['after']['readings']:
            for state in sample.values():
                state['state_hash'] = 'd'*16
        result = self.write_session(row)
        self.assertEqual((result['status'], result['reason']), ('FAIL', 'conflicting_turn_samples'))
        self.assertEqual(result['replay']['turn'], 5)

    def test_previous_failure_cannot_be_hidden_by_the_last_round(self):
        first = self.final_packet()
        last = json.loads(json.dumps(first))
        first['requested_serial'] = 11
        last.update(generation=2, started=first['ended'], ended='2026-12-01T02:02:00+00:00')
        last['binding'].update(generation=2, previous_clean=True)
        last['last_return_evidence']['binding'].update(generation=2, started=last['started'])
        self.assertEqual(self.write_session(first, last)['status'], 'PASS')
        other = dict(last, kit_commit='a'*40, binding=dict(last['binding'], kit_commit='a'*40))
        self.assertEqual(self.write_session(first, other)['reason'], 'invalid_station_binding')
        first['battle_policy'][1]['goal']['x'] += 1
        result = self.write_session(first, last)
        self.assertEqual((result['status'], result['replay']['first_unverified_step']), ('FAIL', 1))
        first.update(status='FAIL', reason='PRIVATE', first_divergence=dict(event=dict(turn=7)))
        first['battle_policy'][1]['synchronized'] = False
        del first['requested_serial']
        result = self.write_session(first, last)
        self.assertEqual((result['status'], result['replay']['generation']), ('FAIL', 1))
        self.assertEqual(result['commit'], first['commit'])
        self.assertEqual(result['replay']['reported_divergence_turn'], 7)
        self.assertEqual(result['replay']['reported_unconfirmed_step'], 1)
        self.assertNotIn('PRIVATE', json.dumps(result))

    def test_encounter_schedule_is_rechecked_only_for_the_one_shot_goal(self):
        report = dict(self.policy_packet(), scenario='encounter')
        end, spell = report['battle_policy']
        for row in (end, spell):
            row.update(levelups=True, ranking=dict(boundary=[3, 1], basis='boundary', tile=[3, 1]))
        self.assertEqual(policy_replay.audit(report)['status'], 'PASS')
        different = '1'*16 if end['battle_id'] != '1'*16 else '2'*16
        for change in (dict(seed=58), dict(levelups=False), dict(battle_id=different)):
            other = dict(report, battle_policy=[dict(end, **change), spell])
            self.assertEqual(policy_replay.audit(other)['reason'], 'encounter_plan_mismatch')
        for history in ([spell], [end, spell, spell], [end]*4+[spell], [end]*5+[spell], [end]*65):
            result = policy_replay.audit(dict(report, battle_policy=history))
            self.assertEqual(result['reason'], 'encounter_action_limit' if len(history) > 64
                             else 'unexpected_encounter_spell')
        policy_replay.encounter_schedule([end, spell, dict(spell, owner='host')]+[end]*61, end['battle_id'])
        del end['ranking']
        self.assertEqual(policy_replay.audit(report)['reason'], 'encounter_plan_mismatch')
        self.assertEqual(policy_replay.audit(dict(report, scenario='battle'))['status'], 'PASS')

    def test_policy_does_not_accept_an_invented_position_or_move(self):
        report = self.policy_packet()
        end, spell = report['battle_policy']
        for row in (end, spell):
            row['ranking'] = dict(boundary=[3, 1], basis='boundary', tile=[3, 1])
        self.assertEqual(policy_replay.audit(report)['status'], 'PASS')
        end['origin'] = [3, 1]
        self.assertEqual(policy_replay.audit(report)['reason'], 'decision_position_mismatch')
        del end['origin']
        spell['ranking']['basis'] = 'last_move'
        self.assertEqual(policy_replay.audit(report)['reason'], 'decision_position_mismatch')
        spell['ranking'].update(basis='boundary', tile=[3, True])
        self.assertEqual(policy_replay.audit(report)['reason'], 'decision_position_mismatch')

    def test_round_rejects_reused_request_even_outside_combat(self):
        report = self.policy_packet()
        report['commands'].insert(0, dict(side='host', id=1, command='game play', result='success', dispatched=True))
        for audit in (battle_return.audit, policy_replay.audit):
            proof = audit(report)
            self.assertEqual((proof['status'], proof['reason']), ('FAIL', 'conflicting_request'))

    def test_manual_return_cannot_certify_a_missing_policy_command(self):
        report = self.policy_packet()
        report['commands'].pop(1)
        self.assertNotEqual(policy_replay.audit(report)['status'], 'PASS')
        self.assertEqual(battle_return.audit(report)['status'], 'INCONCLUSIVE')
        del report['battle_policy']
        self.assertEqual(battle_return.audit(report)['status'], 'PASS')
        self.assertNotEqual(policy_replay.audit(report)['status'], 'PASS')
        report['scenario'] = 'encounter'
        self.assertNotEqual(battle_return.audit(report)['status'], 'PASS')

    def test_return_and_policy_reject_duplicate_or_incomplete_receipts(self):
        report = self.policy_packet()
        for change in ('duplicate', 'missing', 'tampered', 'stale'):
            data = json.loads(json.dumps(report))
            command = data['commands'][1]
            if change == 'duplicate':
                data['commands'].insert(1, dict(command))
            elif change == 'missing':
                del command['action_evidence']['after']
            elif change == 'tampered':
                command['receipt']['applied'] = True
            else:
                command['action_evidence']['after']['readings'][0]['host']['battle']['input']['frame'] = 1
            for audit in (battle_return.audit, policy_replay.audit):
                with self.subTest(change=change, audit=audit.__module__):
                    self.assertNotEqual(audit(data)['status'], 'PASS')

    def test_each_replay_recomputes_each_action_once(self):
        report = self.policy_packet()
        for audit in (policy_replay.audit, battle_return.audit):
            with patch.object(sync, 'selection_audit', wraps=sync.selection_audit) as select, \
                    patch.object(sync, 'target_audit', wraps=sync.target_audit) as target, \
                    patch.object(battle_return, 'replay_resolutions',
                                 wraps=battle_return.replay_resolutions) as resolve:
                self.assertEqual(audit(report)['status'], 'PASS')
                self.assertEqual((select.call_count, target.call_count, resolve.call_count), (1, 1, 2))
        report['policy_audit'] = policy_replay.audit(report)
        report['commands'][2]['preview_evidence']['after']['readings'][0]['guest']['battle']['input']['request'] += 1
        proof = policy_replay.audit(report)
        self.assertNotEqual(proof['status'], 'PASS')
        self.assertEqual(proof['verified_actions'], 1)
        self.assertNotEqual(battle_return.audit(report)['status'], 'PASS')

    def test_policy_recomputes_both_directions_and_requires_return(self):
        report = self.policy_packet()
        proof = policy_replay.audit(report)
        self.assertEqual((proof['status'], proof['verified_actions'], proof['compared_turns']), ('PASS', 2, 8))
        self.assertEqual(proof['coverage'], dict(host=dict(endturn=1), guest=dict(spell=1)))
        self.assertEqual(proof['outcome'], 'unknown')
        self.assertEqual(proof['settlement'], 'NOT_RUN')
        path = self.out.out/'policy.json'
        path.write_text(json.dumps(report))
        for extra, code in (([], 0), (['--last-return'], 2), (['--last-selection'], 2)):
            result = subprocess.run([sys.executable, '-B', sync.__file__, path, '--last-policy', *extra],
                                    text=True, capture_output=True)
            self.assertEqual((result.returncode, result.stderr), (code, ''), result.stdout)
            self.assertEqual(json.loads(result.stdout)['scope'], 'battle_policy')
        for path, changed in [
                ('commands.1.parameters.request', 2), ('commands.1.receipt.owner', 'guest'),
                ('commands.1.confirmation_dispatched', True), ('commands.1.receipt.applied', False),
                ('commands.1.action_evidence.after.readings.0.guest.rng_hash', 'd'*16),
                ('commands.1.action_evidence.after.readings.0.host.battle.input.frame', 1),
                ('commands.1.action_evidence.after.readings.1.guest.battle.last_player.request', 99),
                ('commands.1.action_evidence.after.readings.0.host.actions.pending', 1),
                ('commands.1.action_evidence.after.readings.1.host.battle.last_player.owner', 'guest'),
                ('commands.1.next_turn', 4), ('battle_policy.1.origin', [2, 2]),
                ('battle_policy.1.candidates', True), ('battle_policy.1.synchronized', 1),
                ('battle_policy.1.goal.x', 3), ('battle_policy.1.step', True), ('battle_policy.1.actor', 2),
                ('battle_policy.1.receipt.skill.kind', 'move'), ('battle_policy.1.allies', [[5, 2]]),
                ('battle_policy.1.opponents', []), ('battle_policy.1.seed', -1),
                ('battle_policy.0.applied', 6), ('last_return_evidence', None),
                ('diagnostics.guest.trace.first_fault', dict(event='exception'))]:
            copy = json.loads(json.dumps(report))
            value = copy
            *keys, last = path.split('.')
            for key in keys:
                value = value[int(key) if key.isdigit() else key]
            value[last] = changed
            self.assertNotEqual(policy_replay.audit(copy)['status'], 'PASS', path)
        for key in ('battle_policy', 'commands', 'battle_checks'):
            for item in (None, [], [None], {}, 'x'):
                self.assertNotEqual(policy_replay.audit(dict(report, **{key: item}))['status'], 'PASS')
        for state in ('BLOCKED', 'FAIL', 'NOT_RUN', 'INCONCLUSIVE'):
            self.assertNotEqual(policy_replay.audit(dict(report, status=state))['status'], 'PASS')
        for command in (1, 2, 3):
            copy = json.loads(json.dumps(report))
            copy['commands'].pop(command)
            self.assertNotEqual(policy_replay.audit(copy)['status'], 'PASS')
        report['battle_policy'].pop(0)
        self.assertNotEqual(policy_replay.audit(report)['status'], 'PASS')

    def test_target_can_return_to_map_without_another_player_poll(self):
        report = self.replay_packet(preview=True, confirm=True)
        proof = battle_return.audit(report)
        self.assertEqual(proof['status'], 'PASS', proof)
        self.assertEqual(proof['last_player']['target'], [5, 2])
        self.assertEqual(report['synchronized_battle_actions']['guest'], 1)
        for field, value in (('returned', False), ('reason', 'unknown'), ('receipt', {}),
                             ('parameters', {}), ('expected', ability('move', 0))):
            copy = json.loads(json.dumps(report))
            copy['commands'][-1][field] = value
            self.assertNotEqual(battle_return.audit(copy)['status'], 'PASS', field)

    def test_map_replay_checks_every_preview_separately(self):
        report = self.replay_packet(preview=True)
        proof = battle_return.audit(report)
        self.assertEqual((proof['status'], proof['host_actions'], proof['guest_actions']), ('PASS', 1, 1))
        cmd = report['commands'].pop()
        self.assertNotEqual(battle_return.audit(report)['status'], 'PASS')
        report['commands'].append(cmd)
        cmd['preview_evidence']['after']['readings'][0]['guest']['battle']['input']['request'] += 1
        self.assertNotEqual(battle_return.audit(report)['status'], 'PASS')

    def test_return_recomputes_noncombat_exits_without_inferring_legacy_termination(self):
        report = self.replay_packet()
        self.assertNotIn('direct_exits', battle_return.audit(report))
        self.assertEqual(battle_return.audit(dict(report, station_serial=12))['reason'], 'missing_map_edges')
        packet = report['last_return_evidence']
        for pair in packet['readings']:
            for side in sync.SIDES:
                pair[side]['map'].update(direct_count=1, direct_other=[
                    dict(index=2, type=12, ready=side == 'host', reason='available' if side == 'host' else 'disabled')])
        proof = battle_return.confirm(packet)
        self.assertEqual(proof['direct_exits'], [dict(index=2, type=12, combat=False, host='available',
                                                    guest='disabled', stable=True)])
        self.assertEqual(battle_return.audit(report)['reason'], 'return_report_mismatch')
        report['battle_returns'][-1] = packet['event'] = dict(proof, utc='test')
        self.assertEqual(battle_return.audit(report)['status'], 'PASS')
        first, last = packet['readings']
        last['guest']['map']['direct_other'][0]['index'] = 3
        self.assertEqual(battle_return.audit(report)['reason'], 'joint_map_edges_mismatch')
        last['host']['map']['direct_other'][0]['index'] = 3
        self.assertEqual(battle_return.audit(report)['reason'], 'map_edges_changed')
        for m in (row['map'] for row in first.values()):
            m['direct_other'][0]['index'] = 3
        last['guest']['map']['direct_other'][0]['reason'] = 'bad_incoming'
        self.assertEqual(battle_return.audit(report)['reason'], 'unconfirmed_adjacency')
        last['guest']['map']['direct_other'][0]['reason'] = 'cooldown'
        self.assertFalse(battle_return.confirm(packet)['direct_exits'][0]['stable'])
        for pair in packet['readings']:
            for row in pair.values():
                row['map'].update(direct_count=0, direct_other=[])
        self.assertEqual(battle_return.confirm(packet)['direct_exits'], [])

    def test_recompute_external_terminal_action_without_trusting_success(self):
        report = self.replay_packet()
        proof = battle_return.audit(report)
        self.assertEqual(proof['status'], 'PASS', proof)
        self.assertEqual(proof['source'], 'offline_replay')
        self.assertEqual(proof['mode'], 'fixture')
        self.assertEqual(proof['last_player']['skill'], self.expected['skill'])
        self.assertNotIn('action_point', json.dumps(proof))
        for path, val, reason in [
            ('generation', 1, 'invalid_round_evidence'),
            ('generation', True, 'invalid_round_evidence'),
            ('kit_commit', 'b'*40, 'invalid_round_evidence'),
            ('mode', 'two_real_steam', 'invalid_round_evidence'),
            ('started', 'old', 'invalid_round_evidence'),
            ('writes_frozen', True, 'station_frozen'),
            ('first_divergence', {'turn': 2}, 'station_failed'),
            ('diagnostics.host.trace.first_fault', dict(event='mismatch'), 'mismatch'),
            ('last_return_evidence.origin', [], 'missing_journey'),
            ('last_return_evidence.selected.guest', [], 'missing_selection'),
            ('last_return_evidence.entry_maps', [], 'missing_map_samples'),
            ('last_return_evidence.entry.index', 2, 'map_entry_changed'),
            ('last_return_evidence.expected.target', [4, 4], 'unexpected_player_action'),
            ('last_return_evidence.event.host_actions', 3, 'return_report_mismatch'),
            ('last_return_evidence.diagnostics.guest.trace.combat.agreed', 0, 'unconfirmed_return_checkpoint'),
            ('last_return_evidence.diagnostics.guest.trace.combat.receipt', '6'*32, 'combat_receipt_mismatch')]:
            with self.subTest(field=path):
                copy = json.loads(json.dumps(report))
                change(dict(guest=copy), path, val)
                self.assertEqual(battle_return.audit(copy)['reason'], reason)
        for key in ('commands', 'battle_returns', 'battle_checks', 'last_return_evidence'):
            for invalid in (None, [], [None], {}, 'untrusted'):
                with self.subTest(field=key, val=invalid):
                    self.assertNotEqual(battle_return.audit(dict(report, **{key: invalid}))['status'], 'PASS')

    def test_normal_shutdown_must_preserve_verified_evidence(self):
        report = self.replay_packet()
        report.update(continuous=True, writes_frozen=True, ended='end', local_clean_exit=True,
                      local_campaign_bytes_unchanged=True, gameplay_frozen_before_close=False)
        self.assertEqual(battle_return.audit(report)['status'], 'PASS')
        for key, value in [('gameplay_frozen_before_close', True), ('continuous', False),
                           ('local_clean_exit', None), ('local_campaign_bytes_unchanged', False),
                           ('status', 'INCONCLUSIVE'), ('ended', None)]:
            with self.subTest(field=key):
                self.assertNotEqual(battle_return.audit(dict(report, **{key: value}))['status'], 'PASS')
        report['diagnostics']['guest']['unavailable'] = True
        self.assertNotEqual(battle_return.audit(report)['status'], 'PASS')

    def test_original_map_frames_and_current_presence_are_required(self):
        report = self.replay_packet()
        for window in ('entry_maps', 'readings'):
            for field, value, reason in [
                ('map.frame', 1, 'stale_map_sample'), ('map.observed', 1, 'missing_map_samples'),
                ('map.party.members', [], 'party_changed'), ('map.journey', '2'*32, 'joint_map_mismatch'),
                ('state.pair.frozen', True, 'missing_map_samples'), ('dispatched', True, 'missing_map_samples')]:
                with self.subTest(window=window, field=field):
                    copy = json.loads(json.dumps(report))
                    change(copy['last_return_evidence'][window][1], field, value)
                    self.assertEqual(battle_return.audit(copy)['reason'], reason)
        # Stored result and summary allegedly agree, but the actual log counters do not.
        report['battle_returns'][0]['compared_turns'] = 1
        report['last_return_evidence']['event']['compared_turns'] = True
        self.assertEqual(battle_return.audit(report)['reason'], 'return_report_mismatch')

    def test_conflict_records_first_error_and_freezes(self):
        change(self.diagnostics, 'trace.combat.receipt', '4'*32)
        with self.assertRaisesRegex(lab.Stop, 'combat_receipt_mismatch'):
            self.driver.return_check()
        report = self.out.report
        self.assertEqual((report['status'], report['completed_battles']), ('FAIL', 0))
        self.assertEqual(report['compared_turns'], 1)
        self.assertEqual(report['first_divergence']['event']['reason'], 'combat_receipt_mismatch')
        self.assertEqual(report['last_agreed']['event']['turn'], 5)
        self.assertTrue(self.driver.frozen)
        self.assertFalse(self.driver.events)

    def test_map_label_does_not_allow_substitution(self):
        for row in self.dest.values():
            row['map']['journey'] = '1'*32
        with self.assertRaisesRegex(lab.Stop, 'journey_changed'):
            self.driver.return_check()
        self.assertEqual(self.out.report['status'], 'FAIL')

    def test_missing_terminal_never_retries_a_write(self):
        del self.dest['guest']['map']['previous']
        with patch.object(paired.time, 'monotonic', side_effect=[0, 1, 2, 11]):
            with self.assertRaisesRegex(lab.Stop, 'missing_final_boundary'):
                self.driver.return_check()
        self.assertEqual(self.out.report['status'], 'INCONCLUSIVE')
        self.assertTrue(self.driver.frozen)
        self.assertFalse(self.driver.events)

    def test_both_roles_must_have_played(self):
        for pair in self.driver.last_agreed['readings']:
            for side in sync.SIDES:
                pair[side]['battle']['last_player']['owner'] = 'guest'
        for role in sync.SIDES:
            self.diagnostics[role]['trace']['combat'].update(sent=2 if role == 'guest' else 0,
                                                            received=2 if role == 'host' else 0)
        result = self.driver.return_check()
        self.assertEqual((result['status'], result['reason']), ('INCONCLUSIVE', 'direction_not_exercised'))
        self.assertTrue(result['returned'])
        self.assertEqual(self.out.report['bidirectional_battles'], 0)
        self.assertEqual(self.out.report['status'], 'INCONCLUSIVE')

    def test_terminal_conflicts_and_insufficient_evidence(self):
        before = self.driver.last_agreed['readings'][-1]
        states = {s: self.dest[s]['map']['previous'] for s in sync.SIDES}
        packet = dict(d=self.diagnostics['guest'], final=states['guest'])
        for field, value, reason in [
            ('d.trace.combat.host', True, 'wrong_trace_role'),
            ('d.trace.combat.generation', 3, 'return_generation_mismatch'),
            ('d.trace.combat.sent', 2, 'trace_action_mismatch'),
            ('d.trace.combat.node', 3, 'unexpected_trace_entry'),
            ('d.trace.combat.native_applies', 17, 'native_application_count'),
            ('d.trace.first_fault', dict(event='crash'), 'crash'),
            ('d.mismatch', True, 'mismatch'),
            ('final.turn', 8, 'unexpected_final_boundary'),
            ('final.actions.sent', 5, 'final_application_mismatch'),
            ('final.last_player.owner', 'host', 'final_receipt_mismatch'),
            ('final.last_player.request', 24, 'unexpected_player_request'),
            ('final.player_base', 8, 'action_counter_rewind'),
            ('d.trace.partial', True, 'incomplete_trace'),
            ('d.trace.oversized', 1, 'incomplete_trace'),
            ('d.trace.backlog', True, 'incomplete_trace'),
            ('d.trace.source', 'missing', 'missing_trace'),
            ('d.trace.combat.agreed', 7, 'unconfirmed_return_checkpoint'),
            ('d.trace.combat.receipt', None, 'unconfirmed_return_checkpoint'),
            ('d.trace.combat.generation', True, 'unknown_combat_record'),
            ('d.trace.combat.pending', True, 'unconfirmed_return_checkpoint'),
            ('d.trace.combat.issue', 'interrupted', 'unconfirmed_return_checkpoint'),
            ('final.actions.pending', 1, 'unsettled_actions'),
            ('final.last_player', None, 'missing_player_receipt'),
            ('final.native_applies', True, 'missing_final_boundary')]:
            with self.subTest(field=field):
                case = json.loads(json.dumps(packet))
                change(dict(guest=case), field, value)
                with self.assertRaisesRegex(lab.Stop, reason) as cm:
                    battle_return.verify(before, self.driver.entry, dict(states, guest=case['final']),
                                         dict(self.diagnostics, guest=case['d']), self.expected)
                missing = reason.startswith(('incomplete_', 'missing_', 'unconfirmed_', 'unknown_', 'unsettled_'))
                self.assertEqual(cm.exception.status, 'INCONCLUSIVE' if missing else 'FAIL')
        with self.assertRaisesRegex(lab.Stop, 'unexpected_player_action'):
            battle_return.verify(before, self.driver.entry, states, self.diagnostics,
                                 dict(self.expected, target=[8, 5]))


class Checks(unittest.TestCase):
    def test_cumulative_counts_not_remote_only(self):
        r = sync.stable(samples(), samples(2))
        self.assertEqual((r['status'], r['compared_turns'], r['turn']), ('PASS', 1, 5))
        self.assertEqual((r['host_sent'], r['guest_sent'], r['applied'], r['native_applies']), (3, 5, 8, 15))
        self.assertEqual(r['scope'], 'battle_input')
        self.assertNotIn('roster_tag', str(r))
        for s in samples(), samples(2):
            for row in s.values():
                row['battle'].update(native_applies=0, last_apply=None)
            self.assertEqual(sync.compare(s)['status'], 'PASS')
            for row in s.values():
                row['battle'].update(native_applies=1, last_apply=dict(actor=18, turn=4, kind='endturn'))
            self.assertEqual(sync.compare(s)['status'], 'PASS')

    def test_player_and_reaction_remain_distinct(self):
        pair = samples()
        for n, row in enumerate(pair.values()):
            record = dict(actor=20, turn=0, applied=8, request=2+n, owner='host', kind='ability',
                          skill=dict(kind='attack', index=0), target=[3, 2], direction=[1, 0])
            row['battle'].update(player_base=7, last_player=record)
        v = sync.compare(pair)
        self.assertEqual(v['status'], 'PASS')
        self.assertEqual(v['last_player']['actor'], 20)
        self.assertNotIn('request', v['last_player'])
        record['direction'][0] = -1
        self.assertEqual(sync.compare(pair)['status'], 'FAIL')
        record['skill']['index'] = 1
        self.assertEqual(sync.compare(pair)['status'], 'INCONCLUSIVE')
        for row in pair.values():
            row['battle'].update(player_base=8, last_player=None)
        self.assertEqual(sync.compare(pair)['status'], 'PASS')
        del row['battle']['player_base']
        self.assertEqual(sync.compare(pair)['status'], 'INCONCLUSIVE')

    def test_different_or_invalid_inputs_are_not_desyncs(self):
        for path, value in (('role', 'host'), ('pair.matched', False), ('connected', False), ('stage', 'prep'),
                            ('scene', 'Map'), ('turn', 6), ('turn', False), ('switching', 1),
                            ('battle_id', 'b'*16), ('battle_id', '0'*16), ('lockstep', False),
                            ('barrier_open', False), ('waiting_input', False), ('actions.applied', 7),
                            ('actions.pending', True), ('actions.pending', 1), ('actions.sent', 9),
                            ('actions.outstanding', True), ('queue_depth', False), ('rng_hash', None),
                            ('state_hash', '0'*16), ('battle.control_checked', False), ('battle.agreements', 5),
                            ('battle.roster_read', False), ('battle.roster_tag', None), ('battle.count', 255),
                            ('battle.last_apply.direction', [True, 1]), ('battle.last_apply.actor', None),
                            ('battle.native_applies', False), ('battle.input.actor', 254),
                            ('battle.input.request', 0), ('battle.input.frame', False), ('battle.input', None)):
            with self.subTest(path=path, value=value):
                v = change(samples(), path, value)
                if path in ('turn', 'battle_id', 'actions.applied', 'actions.pending'):
                    v['guest']['state_hash'] = '8'*16
                self.assertEqual(sync.compare(v)['status'], 'INCONCLUSIVE')
        for v in (None, [], {}, dict(guest='bad'), dict(host=None, guest=[])):
            self.assertEqual(sync.compare(v)['status'], 'INCONCLUSIVE')

    def test_fatal_conditions_and_same_point_differences(self):
        for path, value in (('halted', True), ('diverged', True), ('battle.desyncs', 1),
                            ('stage', 'aborted'), ('rng_hash', 'f'*16), ('state_hash', 'f'*16),
                            ('queue_depth', 2), ('local_poll', False), ('actor', 20),
                            ('battle.count', 26), ('battle.roster_tag', 'c'*32), ('battle.native_applies', 9),
                            ('battle.last_apply.direction', [1, 0]), ('battle.last_apply.target', [0, 1])):
            with self.subTest(path=path):
                self.assertEqual(sync.compare(change(samples(), path, value))['status'], 'FAIL')
        self.assertEqual(sync.compare(dict(guest=dict(halted=True)))['status'], 'FAIL')

    def test_repeats_are_fresh_and_stable(self):
        for current, reason in ((samples(), 'stale_poll'), (change(samples(2), 'battle.input.frame', 1), 'stale_poll'),
                                (change(samples(2), 'battle.input.request', 20), 'point_changed')):
            self.assertEqual(sync.stable(samples(), current)['reason'], reason)
        self.assertEqual(sync.stable(samples(), change(samples(2), 'halted', True))['status'], 'FAIL')

    def test_cli_rejects_mixed_generations_stale_and_invalid_json(self):
        with tempfile.TemporaryDirectory() as tmp:
            a, b = Path(tmp)/'a', Path(tmp)/'b'

            def write(path, frame, **kwargs):
                report = dict(last_sample=samples(frame), generation=1, started='a', kit_commit='b'*40,
                              mode='fixture', writes_frozen=False)
                path.write_text(json.dumps(dict(report, **kwargs)), encoding='utf8')

            def check(code, *args):
                r = subprocess.run([sys.executable, '-B', sync.__file__, *args], capture_output=True, text=True)
                self.assertEqual((r.returncode, r.stderr), (code, ''))
                self.assertEqual(json.loads(r.stdout)['status'], ('PASS', 'FAIL', 'INCONCLUSIVE')[code])
                self.assertNotIn('private', r.stdout)

            write(a, 1)
            write(b, 2)
            check(0, a)
            check(0, a, b)
            check(2, a, a)
            write(b, 2, generation=2)
            check(2, a, b)
            write(b, 2, last_sample=change(samples(2), 'rng_hash', 'f'*16))
            check(1, a, b)
            write(b, 2, writes_frozen=True)
            check(2, a, b)
            for event in ('exception', 'crash', 'peer_halt', 'mismatch', 'private'):
                write(b, 2, writes_frozen=True,
                      diagnostics=dict(guest=dict(trace=dict(first_fault=dict(event=event)))))
                check(1, a, b)
            for bad in ('{"private":1,"private":2}', '{"x":NaN}', '[]', 'private'):
                b.write_text(bad, encoding='utf8')
                check(2, b)

    def test_driver_preserves_last_good_and_stops_after_fault(self):
        with tempfile.TemporaryDirectory() as tmp:
            run = object.__new__(paired.Run)
            run.out = Path(tmp)
            run.report = dict(status='PASS', uncovered=['battle'])
            endpoint = Mock()
            driver = paired.Driver(endpoint, {}, run.save)
            rows = [samples(), samples(2), samples(3), samples(4), change(samples(5), 'state_hash', 'd'*16)]
            endpoint.request.side_effect = [dict(ok=True, reason='observed', result='success', dispatched=False,
                                                  state=state) for pair in rows for state in pair.values()] + [
                dict(ok=True, reason='observed', result='success', dispatched=False,
                     diagnostics=dict(frozen=True)) for _ in sync.SIDES]
            for _ in range(2):
                self.assertEqual(driver.sync_check()['status'], 'PASS')
            self.assertEqual((run.report['compared_turns'], run.report['battles']), (1, 1))
            self.assertIn('battle', run.report['uncovered'])
            self.assertEqual(driver.sync_check()['status'], 'FAIL')
            self.assertTrue(driver.frozen)
            self.assertEqual(run.report['status'], 'FAIL')
            self.assertEqual(run.report['first_divergence']['event']['reason'], 'state_hash_mismatch')
            self.assertEqual(run.report['last_agreed']['readings'], rows[2:4])
            self.assertEqual(run.report['player_actions'], 0)
            with self.assertRaisesRegex(lab.Stop, 'writes_frozen'):
                driver.call('guest', 'box ready')
            self.assertEqual([c.args[1]['command'] for c in endpoint.request.call_args_list],
                             ['battle status']*10 + ['diagnostic summary']*2)


if __name__ == '__main__':
    unittest.main()
