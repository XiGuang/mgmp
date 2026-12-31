"""Drive an opt-in P57 station pair. The host owns both request counters.

The driver never receives a guest path, save key, Steam identity or room code.
Only the local station and its CLI children receive the temporary host key.
"""
import argparse
from datetime import datetime, timezone
import hashlib
import hmac
import itertools
import json
import os
from pathlib import Path
import queue
import re
import secrets
import subprocess
import threading
import time
import zipfile

if __package__:
    from . import battle_player, battle_return, battle_sync, duo, lab, level_choice, policy_replay
else:
    import battle_player
    import battle_return
    import battle_sync
    import duo
    import lab
    import level_choice
    import policy_replay

check = lab.check
SIDES = duo.SIDES
READS = frozenset(('game status', 'diagnostic summary', 'party inspect', 'cats list',
                   'route status', 'battle status', 'battle actors', 'battle actions', 'prep inspect', 'map inspect'))
WRITES = frozenset(('game play', 'game load-lab', 'box add', 'box remove', 'box ready',
                    'route propose', 'route accept', 'session steam-host', 'session steam-join',
                    'session steam-approve', 'prep focus', 'class select', 'class confirm', 'adventure launch',
                    'map select', 'battle end-turn', 'battle select', 'battle confirm', 'level select'))
GOALS = ('menu', 'home', 'boxed', 'room', 'prep', 'classes', 'map', 'battle', 'turn')
JOBS = ('Fighter', 'Medic', 'Hunter', 'Mage', 'Tank', 'Thief', 'Necromancer', 'Psychic',
        'Tinkerer', 'Druid', 'Butcher', 'Monk', 'Jester')
FIRST_LAUNCHER = '632c97f89f313269860c0db6efd6ba7e7b0f67efaa7fba8a9920f8b182449570'
TAG = re.compile(r'[0-9a-f]{32}')
CLI = lab.ROOT / 'build_pair' / 'Release' / 'mgmp_ctl.exe'


def unique(data):
    check(len(data) == len(dict(data)), 'duplicate_key')
    return dict(data)


def select(residents, preferred=None):
    """Deterministic, cross-home distinct selection with optional exact local handles."""
    pools = {}
    for side in SIDES:
        rows = residents[side]
        check(type(rows) is list and 2 <= len(rows) <= 128, 'need_two_residents')
        check(all(type(c.get('cat')) is int and 1 <= c['cat'] <= 128 and
                  c.get('boxed') is False and type(c.get('tag')) is str and TAG.fullmatch(c['tag'])
                  for c in rows), 'unverified_residents')
        check(len({c['cat'] for c in rows}) == len(rows) == len({c['tag'] for c in rows}),
              'ambiguous_residents')
        by_id = {c['cat']: c for c in rows}
        requested = (preferred or {}).get(side)
        if requested is not None:
            check(len(requested) == 2 and all(type(i) is int and i in by_id for i in requested)
                  and requested[0] != requested[1], 'unknown_resident')
            pools[side] = [by_id[i] for i in requested]
        else:
            pools[side] = [by_id[i] for i in sorted(by_id)]
    for first, second in itertools.combinations(pools['host'], 2):
        guest = [r for r in pools['guest'] if r['tag'] not in (first['tag'], second['tag'])]
        if len(guest) >= 2:
            return dict(host=[first, second], guest=guest[:2])
    raise lab.Stop('need_four_distinct_cats')


def verify_party(replies, selected):
    expected = {c['tag']: side for side in SIDES for c in selected[side]}
    check(len(expected) == 4, 'duplicate_selection', 'FAIL')
    for side in SIDES:
        r = replies[side]
        s = r['state']
        check(s['connected'] and s['role'] == side and s['pair']['matched'] and s['stage'] == 'home',
              'wrong_session', 'FAIL')
        check(all(s[k]['count'] == 2 and s[k]['ready'] is False for k in ('local', 'remote')),
              'unexpected_box', 'FAIL')
        p = r['party']
        check(p and p['four'] and len(p['members']) == 4 and
              {c['tag']: c['owner'] for c in p['members']} == expected, 'party_changed', 'FAIL')


def map_checkpoint(replies, selected, choice):
    """Only compare fully loaded, stationary points, never partial transitions."""
    expected = {cat['tag']: side for side in SIDES for cat in selected[side]}
    check(len(expected) == 4, 'duplicate_selection', 'FAIL')
    points, frames = [], []
    if any(not replies[side]['map']['observed'] for side in SIDES):
        return None
    for side in SIDES:
        s, point = replies[side]['state'], replies[side]['map']
        check(s['role'] == side and s['connected'] and s['pair']['matched'] and s['stage'] == 'adventure'
              and s['scene'] == 'Map' and s['controllable'] and not s['switching'] and s['starts'] == 1,
              'invalid_map_boundary', 'FAIL')
        check(point['act'] == choice['act'] and point['preference'] == choice['preference']
              and ('round' not in choice or point['round'] == choice['round']), 'route_mismatch', 'FAIL')
        p = point['party']
        check(p['four'] and len(p['members']) == 4 and
              {c['tag']: c['owner'] for c in p['members'] if c['source'] == 'verified_launch'} == expected,
              'party_changed', 'FAIL')
        check(type(point['count']) is int and type(point['at']) is int and 0 <= point['at'] < point['count'] <= 512
              and type(point['frame']) is int and point['frame'] > 0
              and type(point['receipt']) is str and TAG.fullmatch(point['receipt'])
              and type(point['fingerprint']) is str and re.fullmatch('[0-9a-f]{16}', point['fingerprint']), 'invalid_map_observation', 'FAIL')
        points.append(tuple(point[k] for k in ('count', 'at', 'act', 'round', 'fingerprint', 'receipt')))
        if 'journey' in point:
            check(battle_sync.digest(point['journey'], 32), 'invalid_journey', 'FAIL')
            points[-1] += (point['journey'],)
        frames.append(point['frame'])
    check(points[0] == points[1], 'joint_map_mismatch', 'FAIL')
    return points[0], frames


def direct_target(views):
    """Compare the edges, never assume the guest's map buttons are enabled."""
    h, g = (views[s]['map'] for s in SIDES)
    if any(m.get('direct_status') != 'observed' for m in (h, g)):
        return None
    edges = battle_return.joint_edges(views)
    choices = sorted(k for k, (host, _) in edges.items() if 5 <= k[0] <= 8 and host == 'available')
    if not choices:
        return None
    kind, node = choices[0]
    reason = edges[kind, node][1]
    check(reason not in ('wrong_map', 'bad_incoming', 'not_adjacent', 'closed_node'),
          'guest_edge_unconfirmed', 'INCONCLUSIVE')
    return dict(node=node, type=kind, at=h['at'])


def verify_entry(state, target):
    entry = state.get('entry')
    check(type(entry) is dict and all(type(entry.get(k)) is int for k in ('count', 'index', 'type'))
          and battle_sync.digest(entry.get('fingerprint')), 'missing_node_entry', 'INCONCLUSIVE')
    check(entry == target, 'map_entry_changed', 'FAIL')


class Endpoint:
    def __init__(self, cli, pid, key):
        self.cli = cli
        self.pid = pid
        self.key = key

    def request(self, side=None, request=None):
        args = [self.cli, '--pair', '--pid', str(self.pid), '--json']
        if side is None:
            args += ['--status']
        else:
            check(side in SIDES, 'unknown_side')
            args += ['--side', side, '--batch']
        try:
            payload = None if request is None else json.dumps(request).encode('ascii')+b'\n'
            p = subprocess.run(args, input=payload, capture_output=True, timeout=24,
                               env=dict(os.environ, MGMP_LAB_KEY=self.key),
                               creationflags=subprocess.CREATE_NO_WINDOW)
            check(p.returncode in (0, 1) and not p.stderr and len(p.stdout) <= 17000 and
                  self.key.encode() not in p.stdout, 'client_error', 'FAIL')
            r = json.loads(p.stdout, object_pairs_hook=unique)
            check(r.get('mode') == 'pair' and r['ok'] is (p.returncode == 0), 'invalid_response', 'FAIL')
            if request is not None:
                check(r.get('id') == request['id'] and r.get('side') == side and
                      (r.get('command') == request['command'] or not r['ok']), 'wrong_response', 'FAIL')
            return r
        except (OSError, subprocess.SubprocessError, ValueError, KeyError, TypeError) as exc:
            raise lab.Stop('rpc_unavailable', 'INCONCLUSIVE') from exc


class Driver:
    def __init__(self, endpoint, choice, save=lambda _: None):
        self.endpoint = endpoint
        self.choice = choice
        self.sequence = dict.fromkeys(SIDES, 0)
        self.frozen = False
        self.save = save
        self.events = []
        self.marks = []
        self.latest = {}
        self.evidence = {}
        self.last = None
        self.selected = None
        self.map_summary = self.joint_key = self.entry = self._map = None
        self.battle_checks = []
        self.battle_returns = []
        self.last_return_evidence = None
        self.entry_maps = []
        self.kit = None
        self._battle = self._level = self.pending_level = None
        self.spent = set()
        self.policy = []
        self.preview_grant = None
        self.action_error = None
        self.last_agreed = self.first_combat_error = self.last_observation = None

    def mark(self, name):
        self.marks.append(name)
        self.save(self)

    def call(self, side, command, **params):
        check(side in SIDES and command in READS | WRITES, 'unsupported_command')
        write = command in WRITES
        check(not write or not self.frozen, 'writes_frozen', 'FAIL')
        if command == 'level select':
            grant, self._level = self._level, None
            check(grant and grant[0] == side and battle_return.same(grant[1], params)
                  and grant[2] is self.pending_level, 'stable_level_point_required')
        if command == 'map select':
            grant, self._map = self._map, None
            check(side == 'host' and grant == params, 'stable_map_point_required')
        if command in ('battle end-turn', 'battle select', 'battle confirm'):
            grant, self._battle = self._battle, None
            check(grant == (side, command, params), 'stable_battle_point_required')
            self.spent.add((self.last_agreed['event']['battle_id'], side, params['request']))
            self.preview_grant = None
        self.sequence[side] += 1
        request = dict(id=self.sequence[side], command=command, **params)
        event = dict(utc=lab.utc(), side=side, id=request['id'], command=command, result='unknown')
        if write:
            if command == 'map select':
                event.update(parameters=dict(params), selection='first_direct_combat', joint_entry=False)
            if command == 'class select' and params.get('job') in JOBS:
                event['job'] = params['job']
            if command == 'level select':
                event.update(parameters=dict(params), selection='first_ready_upgrade',
                             battle_id=self.last_agreed['event']['battle_id'], level_confirmed=False,
                             level_evidence=grant[2])
            if command == 'battle select':
                event.update(parameters=dict(params), selection='explicit_skill_preview',
                             battle_id=self.last_agreed['event']['battle_id'], preview_confirmed=False)
            if command == 'battle confirm':
                event.update(parameters=dict(params), selection='native_target',
                             battle_id=self.last_agreed['event']['battle_id'], synchronized=False)
            if command == 'battle end-turn':
                event.update(parameters=dict(params), selection='explicit_end_turn',
                             battle_id=self.last_agreed['event']['battle_id'], synchronized=False)
            self.events.append(event)
            self.save(self)
            check(not self.frozen, 'writes_frozen', 'FAIL')
        try:
            r = self.endpoint.request(side, request)
            check(type(r) is dict and r.get('result') in ('success', 'failed', 'timeout', 'refused')
                  and r.get('ok') is (r['result'] == 'success')
                  and type(r.get('reason')) is str and re.fullmatch(r'[a-z0-9_]{1,64}', r['reason'])
                  and ('state' not in r or type(r['state']) is dict)
                  and not r.get('replayed'), 'invalid_receipt', 'FAIL')
            event['result'] = r['result']
            event['reason'] = r['reason']
            event['dispatched'] = r.get('dispatched')
            if write:
                event['confirmation_dispatched'] = r.get('confirmation_dispatched') is True
            if 'state' in r:
                self.latest[side] = r['state']
            if 'diagnostics' in r:
                d = r['diagnostics']
                check(type(d) is dict, 'bad_diagnostics', 'FAIL')
                self.evidence[side] = dict(d, unavailable=not r['ok'])
                if d.get('latest') is not None:
                    self.latest[side] = d['latest']
            elif command == 'diagnostic summary' and r['ok']:
                raise lab.Stop('missing_diagnostics', 'FAIL')
            if r.get('frozen') or (r.get('state') or {}).get('stage') == 'aborted':
                self.frozen = True
            if not r['ok']:
                raise lab.Stop('rpc_' + r['reason'], 'FAIL' if r['result'] != 'refused' else 'BLOCKED')
            if write:
                check(r.get('dispatched') is True, 'unconfirmed_dispatch', 'FAIL')
            return r
        except lab.Stop:
            self.frozen = True
            if command == 'diagnostic summary' or side in self.evidence:
                d = self.evidence.setdefault(side, dict(latest=self.latest.get(side)))
                d['unavailable'] = True
            raise
        finally:
            self.last = event
            self.save(self)

    def both(self, command='game status'):
        rows = {side: self.call(side, command) for side in SIDES}
        check(not self.frozen, 'pair_stopped', 'FAIL')
        for side, r in rows.items():
            s = r['state']
            check(s['pair']['ready'] and s['pair']['hosting'] is (side == 'host') and
                  not s['pair']['frozen'], 'pair_identity_changed', 'FAIL')
        return rows

    def sync_check(self, *, end_from=None, observed=None, selected=None):
        """Require two fresh stable reads. Only a verified local cooldown can get one extra read."""
        def sample():
            values = {}
            for side in SIDES:
                r = self.call(side, 'battle status')
                check(r.get('dispatched') is False and type(r.get('state')) is dict,
                      'invalid_battle_receipt', 'FAIL')
                if self.entry is not None:
                    verify_entry(r['state'], self.entry)
                values[side] = r['state']
            return values

        readings = []
        cooldown = None
        try:
            readings.append(sample())
            result = battle_sync.compare(readings[0])
            if not self.frozen and result['status'] == 'PASS':
                readings.append(sample())
                result = battle_sync.stable(*readings)
                if (selected is not None and not self.frozen and result['reason'] == 'point_changed'
                        and battle_sync.cooldown_released(selected[0]['readings'][-1], *readings, selected[1])):
                    cooldown = readings.pop(0)
                    readings.append(sample())
                    result = battle_sync.stable(*readings)
                if result['status'] == 'PASS' and end_from is not None:
                    result = battle_sync.end_confirmed(end_from, readings[-1])
                if result['status'] == 'PASS' and selected is not None:
                    prior, skill = selected
                    for sample_pair in readings:
                        result = battle_sync.selection_confirmed(prior['readings'][-1], sample_pair, skill)
                        if result['status'] != 'PASS':
                            break
                if result['status'] == 'PASS' and observed is not None:
                    prior, expected, _ = observed
                    before = prior['readings'][-1]
                    result = battle_sync.ability_confirmed(before, readings[-1], expected)
                    if result['status'] == 'PASS' and any(
                            readings[0][s]['battle']['input']['frame'] <= before[s]['battle']['input']['frame']
                            for s in SIDES):
                        result = dict(scope='battle_player_receipt', status='INCONCLUSIVE',
                                      reason='stale_poll', compared_turns=0)
            if self.frozen and result['status'] != 'FAIL':
                result = dict(scope='battle_input', status='INCONCLUSIVE', reason='station_frozen', compared_turns=0)
        except lab.Stop as e:
            self.frozen = True
            result = dict(scope='battle_input', status='FAIL' if e.status == 'FAIL' else 'INCONCLUSIVE',
                          reason=str(e), compared_turns=0)
        event = dict(result, utc=lab.utc())
        if selected is not None:
            prior, skill = selected
            event.update(selected_skill=skill, selection_from=prior['event']['select_point'])
            packet = dict(before=prior, after=dict(event=event, readings=readings))
            if cooldown is not None:
                event['cooldown_rechecked'] = True
                packet['cooldown'] = cooldown
            self.events[-1]['preview_evidence'] = packet
        if observed is not None:
            prior, expected, source = observed
            event.update(expected=expected, observation_from=prior['event']['action_point'],
                         observation_source=source)
            self.last_observation = dict(before=prior, after=dict(event=event, readings=readings))
        if result['status'] == 'PASS' and any(e['battle_id'] == result['battle_id']
                                              for e in self.battle_returns):
            event.update(status='FAIL', reason='stale_battle_id', compared_turns=0)
            result = event
        if result['status'] == 'PASS' and 'player_base' in result:
            event['action_point'] = secrets.token_hex(8)
            owner = result['owner']
            request = readings[-1][owner]['battle']['input']['request']
            key = (result['battle_id'], owner, request)
            if selected is not None:
                self.preview_grant = key, dict(selected[1]), event['selection_from']
            if self.preview_grant is not None:
                granted, skill, marker = self.preview_grant
                if granted != key:
                    self.preview_grant = None
                else:
                    targets = battle_sync.target_options(readings[-1], skill)
                    if targets:
                        event.update(confirm_point=secrets.token_hex(8), confirm_skill=skill,
                                     confirm_from=marker, targets=targets)
            if key not in self.spent:
                # These handles are local and never interpreted by either game.
                if battle_sync.end_request(readings[-1]):
                    event['end_point'] = secrets.token_hex(8)
                skills = battle_sync.selection_options(readings[-1])
                if skills:
                    event.update(select_point=secrets.token_hex(8), skills=skills)
        self.battle_checks.append(event)
        if result['status'] == 'FAIL':
            self.frozen = True
            if self.first_combat_error is None:
                self.first_combat_error = dict(event=event, readings=readings)
                self.save(self)
                self.diagnostics()
        elif result['status'] == 'PASS':
            self.last_agreed = dict(event=event, readings=readings)
        self.save(self)
        return event

    def verify_action(self, point, expected):
        """Read both games after an externally performed ability. No RPC action is sent."""
        check(not self.frozen, 'writes_frozen', 'FAIL')
        check(battle_sync.ability(expected), 'invalid_ability')
        prior = self.last_agreed
        check(type(point) is str and prior and prior['event'].get('action_point') == point
              and not self.returned(prior),
              'stable_battle_point_required')
        return self.sync_check(observed=(prior, expected, 'external'))

    def returned(self, prior):
        return any(e['battle_id'] == prior['event']['battle_id'] for e in self.battle_returns)

    def return_check(self, *, point=None, expected=None, until=None):
        """Confirm a completed node. These reads never authorize an input."""
        check(not self.frozen, 'writes_frozen', 'FAIL')
        prior = self.last_agreed
        check(prior and self.entry and self.joint_key and 'joint_battle_input' in self.marks
              and all(s.get('entry') == self.entry for s in prior['readings'][-1].values()),
              'joint_battle_required', 'INCONCLUSIVE')
        if until is None:
            if point is not None or expected is not None:
                check(battle_sync.ability(expected), 'invalid_ability')
                check(type(point) is str and point == prior['event'].get('action_point'),
                      'stable_battle_point_required')
            check(all(r['state'].get('scene') == 'Map' for r in self.both().values()), 'not_on_common_map')
            until = time.monotonic()+10
        packet = self.last_return_evidence = dict(
            before=prior, entry=self.entry, origin=self.joint_key, entry_maps=self.entry_maps,
            choice=dict(self.choice, round=self.joint_key[3]), readings=[], expected=expected,
            selected={s: [dict(tag=c['tag']) for c in self.selected[s]] for s in SIDES})
        try:
            proof, key = self._return_check(packet, until)
        except (KeyError, TypeError, ValueError, AttributeError, lab.Stop) as exc:
            self.frozen = True
            fault = exc if isinstance(exc, lab.Stop) else lab.Stop('invalid_return_receipt', 'FAIL')
            proof = dict(scope='battle_return', status=fault.status, reason=str(fault), returned=False,
                         battle_id=prior['event']['battle_id'], compared_turns=0, utc=lab.utc())
            self.battle_returns.append(proof)
            packet['event'] = proof
            if fault.status == 'FAIL' and self.first_combat_error is None:
                self.first_combat_error = packet
            self.save(self)
            if 'diagnostics' not in packet:
                packet['diagnostics'] = self.diagnostics()
                self.save(self)
            raise fault
        proof['utc'] = lab.utc()
        packet['event'] = proof
        self.battle_returns.append(proof)
        self.entry = None
        self.joint_key = key
        self.map_summary = dict(count=key[0], at=key[1], act=key[2], samples=2)
        if 'direct_exits' in proof:
            self.map_summary['direct_exits'] = proof['direct_exits']
        self.mark('joint_map_return')
        return proof

    def _return_check(self, packet, until):
        previous = None
        issue = 'joint_return_unconfirmed'
        while time.monotonic() < until:
            views = self.both('map inspect')
            check(all(r.get('dispatched') is False for r in views.values()), 'unexpected_dispatch', 'FAIL')
            packet['readings'] = (packet['readings']+[views])[-2:]
            current = map_checkpoint(views, self.selected, self.choice)
            if current:
                key, frames = current
                battle_return.map_boundary(self.joint_key, self.entry, key, views)
                if self.entry_maps:
                    check(all(views[s]['map']['frame'] > self.entry_maps[-1][s]['map']['frame'] for s in SIDES),
                          'stale_map_sample', 'INCONCLUSIVE')
                if previous:
                    check(previous[0] == key, 'map_changed_during_comparison', 'FAIL')
                    if all(a < b for a, b in zip(previous[1], frames, strict=True)):
                        packet['diagnostics'] = self.diagnostics()
                        try:
                            steps = level_choice.steps_for(self.events, packet['before']['event']['battle_id'])
                            if steps:
                                packet['level_count'] = len(steps)
                            result = battle_return.confirm(packet, steps)
                            check(not self.frozen, 'station_frozen', 'INCONCLUSIVE')
                            check(not self.battle_returns or result['generation'] >
                                  self.battle_returns[-1]['generation'], 'stale_return_checkpoint', 'FAIL')
                            return result, key
                        except lab.Stop as exc:
                            issue = str(exc)
                            if exc.status == 'FAIL' or self.frozen or issue not in (
                                    'incomplete_trace', 'unconfirmed_return_checkpoint',
                                    'missing_final_boundary', 'unconfirmed_completed_node'):
                                raise
            previous = current
            time.sleep(.08)
        raise lab.Stop(issue, 'INCONCLUSIVE')

    def _battle_point(self, point, name):
        check(not self.frozen, 'writes_frozen', 'FAIL')
        check('joint_map_verified' in self.marks, 'joint_map_required')
        prior = self.last_agreed
        check(type(point) is str and prior and prior['event'].get(name) == point
              and self.battle_checks[-1] is prior['event'] and not self.returned(prior),
              'stable_battle_point_required')
        seen = self.sync_check()
        check(seen['status'] == 'PASS', seen['reason'], seen['status'])
        before = self.last_agreed['readings'][-1]
        check(battle_sync.stable(prior['readings'][-1], before)['status'] == 'PASS',
              'battle_point_changed')
        check(name in seen, 'battle_input_spent')
        return seen, before

    def _action_failure(self, exc):
        self.frozen = True
        fault = exc if isinstance(exc, lab.Stop) else lab.Stop('invalid_action_receipt', 'FAIL')
        self.action_error = dict(utc=lab.utc(), reason=str(fault), status=fault.status,
                                 event=self.events[-1], readings=dict(self.latest))
        self.save(self)
        if not self.first_combat_error:
            self.diagnostics()
        raise fault

    def select_skill(self, point, skill):
        """Click a bound skill once. No target is supplied or submitted."""
        check(battle_sync.valid_skill(skill), 'invalid_skill')
        seen, before = self._battle_point(point, 'select_point')
        params = battle_sync.selection_request(before, skill)
        check(params is not None, 'skill_unavailable')
        owner = seen['owner']
        prior = self.last_agreed
        self._battle = (owner, 'battle select', params)
        try:
            result = self.call(owner, 'battle select', **params)
            check(result['reason'] == 'skill_preview_observed' and not self.frozen
                  and not self.events[-1]['confirmation_dispatched'], 'unconfirmed_skill_preview', 'FAIL')
            receipt = self.sync_check(selected=(prior, dict(skill)))
            check(receipt['status'] == 'PASS', receipt['reason'], receipt['status'])
            self.events[-1]['preview_confirmed'] = True
            self.save(self)
            return receipt
        except (KeyError, TypeError, ValueError, AttributeError, lab.Stop) as exc:
            self._action_failure(exc)
        finally:
            self._battle = None

    def confirm_target(self, point, goal, *, upgrades=None):
        """Confirm a single listed goal for the last acknowledged owner preview."""
        seen, before = self._battle_point(point, 'confirm_point')
        skill = seen['confirm_skill']
        params = battle_sync.target_request(before, skill, goal)
        check(params is not None, 'target_unavailable')
        owner = seen['owner']
        self._battle = (owner, 'battle confirm', params)
        try:
            result = self.call(owner, 'battle confirm', **params)
            event = self.events[-1]
            expected = result.get('ability')
            check(result['reason'] == 'ability_applied' and not self.frozen
                  and not event['confirmation_dispatched'] and battle_sync.ability(expected)
                  and battle_sync.applied_point(before[owner]['battle']['input']['legal_targets'], goal, expected),
                  'unconfirmed_ability', 'FAIL')
            event.update(expected=expected, confirm_from=seen['confirm_from'])
            return self._settle(seen, self.last_agreed, event, expected, upgrades)
        except (KeyError, TypeError, ValueError, AttributeError, lab.Stop) as exc:
            self._action_failure(exc)
        finally:
            self._battle = None

    def end_turn(self, point, *, upgrades=None):
        """One explicit action for a verified point. No implicit retry after dispatch."""
        seen, before = self._battle_point(point, 'end_point')
        params = battle_sync.end_request(before)
        check(params is not None, 'end_button_unavailable')
        owner = seen['owner']
        self._battle = (owner, 'battle end-turn', params)
        try:
            result = self.call(owner, 'battle end-turn', **params)
            check(result['reason'] == 'end_turn_observed' and not self.frozen, 'unconfirmed_end_turn', 'FAIL')
            return self._settle(seen, self.last_agreed, self.events[-1], dict(kind='endturn'), upgrades)
        except (KeyError, TypeError, ValueError, AttributeError, lab.Stop) as exc:
            self._action_failure(exc)
        finally:
            self._battle = None

    def _settle(self, seen, prior, event, expected, upgrades=None):
        """End turns and native abilities share action counts, deadline and return checks."""
        end = expected['kind'] == 'endturn'
        owner = seen['owner']
        event['action_evidence'] = dict(before=prior)
        boundary = seen['turn']
        until = time.monotonic()+10
        while time.monotonic() < until:
            # AI can run for several turns. Never compare raw states
            # while the two games are at different action numbers.
            current = {side: r['state'] for side, r in self.both().items()}
            for side, s in current.items():
                check(s.get('role') == side and s.get('connected') is True
                      and s['pair'].get('matched') is True and s.get('stage') == 'adventure',
                      'battle_session_changed', 'FAIL')
                check(s.get('halted') is False and s.get('diverged') is False, 'battle_fault', 'FAIL')
                if s.get('scene') == 'Battle' and s.get('battle_id'):
                    check(s['battle_id'] == seen['battle_id'], 'battle_changed', 'INCONCLUSIVE')
                    a = s.get('actions', {})
                    check(battle_sync.number(a.get('sent')) and battle_sync.number(a.get('applied')),
                          'missing_actions', 'INCONCLUSIVE')
                    check(seen['applied'] <= a['applied'] <= seen['applied']+1 and
                          seen[side+'_sent'] <= a['sent'] <= seen[side+'_sent']+int(side == owner),
                          'unexpected_action_count', 'FAIL')
            on_map = all(s.get('scene') == 'Map' for s in current.values())
            if all(s.get('scene') == 'LevelUp' and s.get('controllable') is True
                   and s.get('switching') is False for s in current.values()):
                check(upgrades is not None, 'level_choice_required', 'INCONCLUSIVE')
                until = level_choice.advance(self, prior, expected, boundary, until, upgrades)
                on_map = True
            if on_map:
                proof = self.return_check(expected=expected, until=until)
                check(proof['turn'] >= boundary, 'turn_counter_rewind', 'FAIL')
                event.update(synchronized=True, returned=True, receipt=proof['last_player'])
                self.save(self)
                return proof
            # A sequence of AI turns is not a single pending player request.
            # Finish this wait only at a newly agreed native turn. Each new
            # transition has the original 10 s limit. A timer, local poll,
            # animation or change in only one game can never start a wait.
            if (all(s.get('scene') == 'Battle' and s.get('waiting_input') is False
                    and s.get('battle_id') == seen['battle_id'] and battle_sync.number(s.get('turn'))
                    and s['turn'] > boundary and s['actions']['applied'] == seen['applied']+1
                    for s in current.values()) and current['host']['turn'] == current['guest']['turn']):
                replies = self.both('battle status')
                check(all(r.get('dispatched') is False for r in replies.values()), 'unexpected_dispatch', 'FAIL')
                sample = {s: replies[s]['state'] for s in SIDES}
                if self.entry is not None:
                    for row in sample.values():
                        verify_entry(row, self.entry)
                progress = battle_sync.resolution(prior['readings'][-1], sample, expected)
                if progress['status'] == 'FAIL':
                    self.frozen = True
                    self.first_combat_error = dict(event=dict(progress, utc=lab.utc()), readings=[sample])
                    self.save(self)
                    self.diagnostics()
                    raise lab.Stop(progress['reason'], 'FAIL')
                if progress['status'] == 'PASS' and progress['turn'] > boundary:
                    if time.monotonic() >= until:
                        break
                    transitions = event['action_evidence'].setdefault('resolutions', [])
                    check(len(transitions) < 32, 'resolution_limit', 'INCONCLUSIVE')
                    transitions.append(dict(event=progress, readings=sample))
                    self.save(self)
                    boundary = progress['turn']
                    until = time.monotonic()+10
                    continue
            if all(s.get('scene') == 'Battle' and s.get('waiting_input') is True and
                   s.get('battle_id') == seen['battle_id'] and
                   s['actions']['applied'] == seen['applied']+1 and not s['actions']['pending'] and
                   s['actions']['outstanding'] is False for s in current.values()):
                receipt = (self.sync_check(end_from=prior['readings'][-1]) if end else
                           self.sync_check(observed=(prior, expected, 'driver')))
                if receipt['status'] == 'PASS':
                    check(receipt['turn'] >= boundary, 'turn_counter_rewind', 'FAIL')
                    event['action_evidence']['after'] = self.last_agreed
                    event.update(synchronized=True, next_turn=receipt['turn'], receipt=receipt['last_player'])
                    self.save(self)
                    return receipt
                if receipt['status'] == 'FAIL' or self.frozen:
                    raise lab.Stop(receipt['reason'], receipt['status'])
            time.sleep(.08)
        raise lab.Stop('end_turn_sync_timeout' if end else 'ability_sync_timeout', 'INCONCLUSIVE')

    def wait(self, goal, ready, command='game status'):
        until = time.monotonic()+10
        while time.monotonic() < until:
            views = self.both(command)
            if ready(views):
                self.mark(goal)
                return views
            time.sleep(.08)
        self.frozen = True
        raise lab.Stop(goal+'_timeout', 'INCONCLUSIVE')

    def diagnostics(self):
        rows = {}
        for side in SIDES:
            try:
                self.call(side, 'diagnostic summary')
            except lab.Stop:
                pass  # Preserve a station's cached reply even when the observer is gone.
            rows[side] = self.evidence.get(side, dict(unavailable=True, latest=self.latest.get(side)))
        return rows

    def probe(self, goal, preferred=None):
        try:
            self._probe(goal, preferred)
        except Exception:
            self.frozen = True
            raise

    def _probe(self, goal, preferred):
        check(goal in GOALS, 'unknown_goal')
        check(not self.frozen, 'writes_frozen', 'FAIL')
        resume = self.marks == ['two_verified_menus', 'two_private_homes']
        if resume:
            check(goal not in ('menu', 'home') and len(self.events) == 4, 'cannot_restart')
            self.both()
        else:
            check(not self.events, 'cannot_restart')
            menus = self.both()
            for r in menus.values():
                s = r['state']
                check(s['scene'] == 'MainMenu' and s['role'] == 'solo' and s['controllable']
                      and not s['connected'] and not s['switching'], 'private_menu_required')
            if not self.marks:
                self.mark('two_verified_menus')
            if goal == 'menu':
                return
        residents = {}
        for side in SIDES:
            if not resume:
                self.call(side, 'game play')
                picker = self.call(side, 'game status')['state']
                check(picker['scene'] == 'SaveSelectionScreen' and picker['controllable']
                      and not picker['connected'] and not picker['switching'], 'unverified_picker', 'FAIL')
                self.call(side, 'game load-lab', timeout_ms=20000)
            home = self.call(side, 'cats list')
            s = home['state']
            check(s['scene'] == 'House' and s['role'] == 'solo' and s['controllable']
                  and not s['switching'] and not s['connected'] and s['home'] == 'last_lab_save'
                  and s['local']['count'] == 0, 'private_empty_home_required')
            residents[side] = home['cats']
        if not resume:
            self.mark('two_private_homes')
        if goal == 'home':
            return
        self.selected = select(residents, preferred)
        for side in SIDES:
            selected = set()
            for row in self.selected[side]:
                self.call(side, 'box add', cat=row['cat'])
                selected.add(row['tag'])
                r = self.call(side, 'cats list')
                check({c['tag'] for c in r['cats'] if c['boxed']} == selected
                      and r['state']['local']['count'] == len(selected), 'box_mismatch', 'FAIL')
        self.mark('four_distinct_residents')
        if goal == 'boxed':
            return
        self.call('host', 'session steam-host')
        self.wait('invitation_received', lambda v: v['guest']['state']['pair']['offer'])
        self.call('guest', 'session steam-join')
        self.wait('request_delivered', lambda v: v['host']['state']['pair']['applicant'] and
                  not any(r['state']['connected'] for r in v.values()))
        self.call('host', 'session steam-approve', timeout_ms=20000)
        views = self.wait('both_home', lambda v: all(
            r['state']['connected'] and r['state']['stage'] == 'home' and r['party'] and
            len(r['party']['members']) == 4 for r in v.values()), 'party inspect')
        verify_party(views, self.selected)
        self.mark('four_matching_owners')
        if goal == 'room':
            return
        self.call('host', 'box ready')
        self.wait('host_ready', lambda v: v['host']['state']['local']['ready']
                  and v['guest']['state']['remote']['ready'])
        self.call('guest', 'box ready')
        votes = self.wait('both_ready', lambda v: all(
            r['state']['local']['ready'] and r['state']['remote']['ready'] for r in v.values()) and
            len({r['route']['phase'] for r in v.values()}) == 1 and
            v['host']['route']['phase'] in ('editing', 'agreed'), 'route status')
        vote = votes['host']['route']
        check(vote == votes['guest']['route'], 'route_mismatch', 'FAIL')
        check(self.choice['act'] in vote['available'] and
              (not vote['normal_only'] or self.choice['preference'] == 'normal'), 'route_unavailable')
        expected = dict(self.choice, round=vote['round'])
        if vote['phase'] == 'editing':
            self.call('host', 'route propose', **expected)
            expected['round'] += 1
            proposals = self.wait('proposal', lambda v: all(
                r['route']['phase'] == 'proposed' for r in v.values()), 'route status')
            for r in proposals.values():
                check(expected.items() <= r['route'].items(), 'proposal_changed', 'FAIL')
            self.call('guest', 'route accept', **expected)
        else:
            check(vote['available'] == ['alley'], 'unexpected_direct_route', 'FAIL')
            self.mark('direct_chapter')
        views = self.wait('both_class_pages', lambda v: all(
            r['state']['stage'] == 'prep' and r['state']['scene'] == 'ClassChooser' and
            r['state']['controllable'] and not r['state']['switching'] and
            r['route']['phase'] == 'agreed' for r in v.values()), 'route status')
        for r in views.values():
            check(expected.items() <= r['route'].items(), 'route_mismatch', 'FAIL')
        self.mark('same_agreed_route')
        if goal in ('classes', 'map', 'battle', 'turn'):
            self.classes()
        if goal in ('map', 'battle', 'turn'):
            self.launch_and_compare(expected)
        if goal in ('battle', 'turn'):
            point = self.enter_battle()
            if goal == 'turn':
                check(point.get('end_point'), 'end_button_unavailable', 'INCONCLUSIVE')
                result = self.end_turn(point['end_point'])
                check(result['status'] == 'PASS', result['reason'], result['status'])
                self.mark('first_end_turn_synchronized')

    def launch_and_compare(self, expected):
        for side in ('guest', 'host'):
            # Stop before issuing the next input if the peer has aborted.
            self.both()
            r = self.call(side, 'adventure launch')
            check(r['reason'] != 'chapter_page_observed', 'chapter_selection_required')
            check(r['reason'] == 'native_start_returned', 'start_unconfirmed', 'INCONCLUSIVE')
            self.mark(side+'_native_start')
            if side == 'guest':
                expected_guest = {c['tag'] for c in self.selected['guest']}

                def guest_verified(views):
                    # A returned callback precedes the native inventory check.
                    # Require the host to have received the verified loadout.
                    for role, row in views.items():
                        s = row['state']
                        check(s['role'] == role and s['connected'] and s['pair']['matched']
                              and s['stage'] == 'prep', 'departure_session_changed', 'FAIL')
                        if role == 'host':
                            check(s['scene'] == 'StorageItems' and not s['starts'],
                                  'host_already_departed', 'FAIL')
                        guests = [c for c in row['party']['members'] if c['owner'] == 'guest']
                        check(len(guests) == 2 and {c['tag'] for c in guests} == expected_guest,
                              'party_changed', 'FAIL')
                        if any(c['source'] != 'verified_launch' for c in guests):
                            return False
                    return True

                self.wait('guest_loadout_received', guest_verified, 'party inspect')
        previous = None
        until = time.monotonic()+30
        while time.monotonic() < until:
            views = self.both('map inspect')
            current = map_checkpoint(views, self.selected, expected)
            if current and previous:
                key, frames = current
                check(previous[0] == key, 'map_changed_during_comparison', 'FAIL')
                if all(a < b for a, b in zip(previous[1], frames, strict=True)):
                    self.joint_key = key
                    self.map_summary = dict(count=key[0], at=key[1], act=key[2], samples=2)
                    samples = [previous[2], views]
                    if all(row['map'].get('direct_status') == 'observed'
                           for replies in samples for row in replies.values()):
                        exits = battle_return.stable_edges(samples)
                        if exits is not None:
                            self.map_summary['direct_exits'] = exits
                    self.mark('joint_map_verified')
                    return
            previous = (*current, views) if current else None
            time.sleep(.1)
        raise lab.Stop('joint_map_unconfirmed', 'INCONCLUSIVE')

    def enter_battle(self):
        check(not self.frozen and self.joint_key and 'joint_map_verified' in self.marks
              and self.entry is None, 'joint_map_required')
        try:
            return self._enter_battle()
        except (lab.Stop, KeyError, TypeError, ValueError, AttributeError) as exc:
            self.frozen = True
            fault = exc if isinstance(exc, lab.Stop) else lab.Stop('invalid_node_receipt', 'FAIL')
            self.action_error = dict(utc=lab.utc(), reason=str(fault), status=fault.status,
                                     event=self.last, readings=dict(self.latest))
            self.save(self)
            if not self.first_combat_error:
                self.diagnostics()
            raise fault
        finally:
            self._map = None

    def _enter_battle(self):
        previous = None
        until = time.monotonic()+10
        while time.monotonic() < until:
            views = self.both('map inspect')
            current = map_checkpoint(views, self.selected, self.choice)
            check(current and self.joint_key == current[0], 'map_changed_before_entry', 'FAIL')
            _, frames = current
            choice = direct_target(views)
            if (choice and previous and choice == previous[0] and
                    all(a < b for a, b in zip(previous[1], frames, strict=True))):
                battle_return.stable_edges([previous[2], views])
                self._map = dict(choice, frame=frames[0])
                result = self.call('host', 'map select', **self._map)
                check(result['reason'] == 'node_entry_observed' and not self.frozen,
                      'unconfirmed_map_selection', 'FAIL')
                self.entry = dict(index=choice['node'], type=choice['type'], count=self.joint_key[0],
                                  fingerprint=self.joint_key[4])
                self.entry_maps = [previous[2], views]
                self.mark('host_native_entry')
                break
            previous = choice, frames, views
            time.sleep(.1)
        else:
            raise lab.Stop('no_direct_combat_button', 'INCONCLUSIVE')

        until = time.monotonic()+10
        while time.monotonic() < until:
            states = {s: row['state'] for s, row in self.both().items()}
            ready = True
            for side, s in states.items():
                check(s.get('role') == side and s.get('connected') is True
                      and s['pair'].get('matched') is True and s.get('stage') == 'adventure',
                      'battle_session_changed', 'FAIL')
                check(s.get('halted') is False and s.get('diverged') is False, 'battle_fault', 'FAIL')
                if s.get('scene') == 'Battle' and s.get('battle_id'):
                    verify_entry(s, self.entry)
                if s.get('scene') != 'Battle' or not s.get('battle_id') or s.get('waiting_input') is not True:
                    ready = False
            if ready:
                point = self.sync_check()
                if point['status'] == 'PASS':
                    self.events[-1].update(joint_entry=True, battle_id=point['battle_id'])
                    self.mark('joint_battle_input')
                    return point
                if point['status'] == 'FAIL' or self.frozen:
                    raise lab.Stop(point['reason'], point['status'])
            time.sleep(.08)
        raise lab.Stop('joint_battle_input_timeout', 'INCONCLUSIVE')

    def prep_view(self, side, page):
        until = time.monotonic()+5
        previous = None
        while time.monotonic() < until:
            r = self.call(side, 'prep inspect')
            s = r['state']
            check(not self.frozen and s['role'] == side and s['connected'] and s['pair']['matched']
                  and s['pair']['ready'] and not s['pair']['frozen'] and s['stage'] == 'prep',
                  'prep_session_changed', 'FAIL')
            p = r['prep']
            if p['observed'] and s['scene'] == page and s['controllable'] and not s['switching']:
                check(p['handles'] == sorted(c['cat'] for c in self.selected[side])
                      and p['focus'] in p['handles'], 'prep_roster_changed', 'FAIL')
                if previous == p:
                    return p
                previous = p
            else:
                previous = None
            time.sleep(.08)
        raise lab.Stop('prep_unconfirmed', 'INCONCLUSIVE')

    def classes(self):
        for side in SIDES:
            view = self.prep_view(side, 'ClassChooser')
            original = {c['cat']: c['job'] for c in self.selected[side]}
            check(all(job in JOBS or job == 'Colorless' for job in original.values()), 'unknown_job')
            expected = {h: j for h, j in original.items() if j in JOBS}

            def verified(p):
                actual = {e['assigned_to']: e['job'] for e in p['jobs'] if e['assigned_to'] is not None}
                check(all(expected.get(h) == j for h, j in actual.items()) and
                      all(actual.get(h) == j for h, j in expected.items() if original[h] == 'Colorless'),
                      'class_assignment_mismatch', 'FAIL')

            verified(view)
            for handle, current in original.items():
                if current != 'Colorless':
                    continue  # Preserve an existing job, even when its tag is hidden.
                if view['focus'] != handle:
                    self.call(side, 'prep focus', cat=handle)
                    view = self.prep_view(side, 'ClassChooser')
                    verified(view)
                check(view['focus'] == handle, 'prep_focus_changed', 'FAIL')
                available = [e['job'] for e in view['jobs'] if e['selectable'] and e['assigned_to'] is None]
                choice = next((j for j in JOBS if available.count(j) == 1 and j not in expected.values()), None)
                check(choice is not None, 'class_unavailable')
                self.call(side, 'class select', cat=handle, job=choice)
                expected[handle] = choice
                view = self.prep_view(side, 'ClassChooser')
                verified(view)
            self.mark(side+'_classes_confirmed')
            self.call(side, 'class confirm')
            self.prep_view(side, 'StorageItems')
        self.wait('both_storage_pages', lambda v: all(
            r['state']['connected'] and r['state']['stage'] == 'prep'
            and r['state']['scene'] == 'StorageItems' and r['state']['pair']['matched']
            and r['prep']['observed'] for r in v.values()), 'prep inspect')


def driver_key(master, generation, serial):
    data = f'mgmp-p57/driver/{generation}/{serial}'.encode('ascii')
    return hmac.digest(master.encode('ascii'), data, 'sha256')[:16].hex()


class Lease:
    """One attended round. Never retry an uncertain restart or reuse this driver."""
    def __init__(self, driver, generation, index):
        self.driver = driver
        self.serial = index['serial']
        self.commit = index['commit']
        self.generation = generation
        self.sealed = False
        self.transport = {}

    def _request(self, side, phase, target=0):
        d = self.driver
        d.sequence[side] += 1
        command = 'station ' + phase
        q = dict(id=d.sequence[side], command=command)
        if phase != 'status':
            q.update(generation=self.generation, serial=target)
        r = d.endpoint.request(side, q)
        reason = dict(status='observed', prepare='cycle_prepared', commit='cycle_accepted')[phase]
        check(type(r) is dict and r.get('ok') is True and r.get('result') == 'success'
              and r.get('reason') == reason and r.get('replayed') is False and r.get('dispatched') is False
              and r.get('command') == command and type(r.get('id')) is int and r['id'] == q['id']
              and r.get('side') == side and type(r.get('station')) is dict
              and type(r.get('frozen')) is bool and (phase == 'status' or r['frozen']),
              'cycle_receipt_missing', 'INCONCLUSIVE')
        info = r['station']
        check(all(type(info.get(k)) is int for k in ('serial', 'generation', 'remaining_ms', 'target'))
              and info['generation'] == self.generation and info['serial'] == self.serial
              and info.get('kit_commit') == self.commit and info['target'] == target
              and info.get('prepared') is (phase != 'status') and info.get('committed') is (phase == 'commit')
              and info.get('previous_clean') is (self.generation > 1)
              and 0 < info['remaining_ms'] <= 90*60*1000, 'cycle_identity_changed', 'FAIL')
        if phase == 'status' and 'transport' in info:
            t = info['transport']
            check(type(t) is dict and set(t) == {'hello_restarts', 'frame', 'state', 'result', 'reason'} and
                  all(type(x) is int and -(2**31) <= x < 2**31 for x in t.values()) and
                  0 <= t['frame'] <= 5 and 0 <= t['hello_restarts'] <= 300, 'invalid_pair_transport', 'FAIL')
            self.transport[side] = dict(t)
        if r['frozen']:
            d.frozen = True
        return info['remaining_ms']

    def check_pair(self):
        check(not self.sealed, 'cycle_already_sealed')
        try:
            self.transport = {}
            remaining = min(self._request(side, 'status') for side in SIDES)
            return dict(generation=self.generation, serial=self.serial, kit_commit=self.commit,
                        previous_clean=self.generation > 1, remaining_ms=remaining, transport=self.transport)
        except lab.Stop:
            self.driver.frozen = self.sealed = True
            raise

    def switch(self, target):
        check(type(target) is int and (target == 0 or self.serial <= target <= 0x7fffffff),
              'invalid_target')
        self.check_pair()
        healthy = not self.driver.frozen  # Both final status receipts precede the administrative fence.
        self.driver.frozen = self.sealed = True
        for phase in ('prepare', 'commit'):
            for side in ('guest', 'host'):
                self._request(side, phase, target)
        return healthy


def source_index():
    # This is the developer's expected version. Each supervisor independently
    # checks the signed receipt and every deployed file before executing it.
    kit = lab.ROOT / 'tests/kits'
    manifest = json.loads((kit / 'p57-r1-lab.json').read_bytes(), object_pairs_hook=unique)
    index = json.loads(manifest['payload'], object_pairs_hook=unique)
    archive = kit / 'p57-r1-lab.zip'
    check(type(index['serial']) is int and 4 <= index['serial'] <= 0x7fffffff
          and re.fullmatch(r'[0-9a-f]{40}', index['commit']) and index['tag'] == lab.BUILD and
          index['channel'] == 'XiGuang/mgmp/test/p57-live-inspect/station-v1' and
          lab.sha(archive).hex() == index['lab']['sha256'], 'pair_kit_required')
    with zipfile.ZipFile(archive) as z:
        digest = hashlib.sha256(z.read('mgmp-P57-R1-station/mgmp_test.exe')).hexdigest()
    check(digest == index['files']['mgmp_test.exe']['sha256'], 'launcher_digest_mismatch')
    return manifest, index


def require_goal_version(goal, index):
    if goal == 'encounter':
        check(type(index.get('serial')) is int and index['serial'] >= 11, 'level_kit_required')
    if goal in ('battle', 'turn'):
        check(type(index.get('serial')) is int and index['serial'] >= 8, 'battle_kit_required')


def inspect_kit(root):
    """Pin the installed launcher before asking it to fetch or run anything."""
    manifest, index = source_index()
    digest = index['files']['mgmp_test.exe']['sha256']
    launcher = root / 'mgmp_test.exe'
    check(launcher.resolve() == launcher and launcher.stat().st_nlink == 1 and
          lab.sha(launcher).hex() in {FIRST_LAUNCHER, digest}, 'unverified_launcher')
    check(lab.run([launcher, '--update-only'], cwd=root, timeout=180).returncode == 0, 'update_failed')
    check(json.loads((root / 'station-installed.json').read_bytes()) == manifest, 'signed_kit_not_current')
    for name in ('mgmp.dll', 'mgmp_station.exe', 'mgmp_loader.exe', 'mgmp.json'):
        file = root / name
        check(file.resolve() == file and file.stat().st_nlink == 1 and
              lab.sha(file).hex() == index['files'][name]['sha256'], 'station_image_mismatch')
    return index


def station_line(station, timeout):
    output = queue.Queue()

    def one():
        try:
            output.put(station.stdout.readline(48))
        except (OSError, ValueError):
            output.put(None)

    threading.Thread(target=one, daemon=True).start()
    try:
        return output.get(timeout=timeout)
    except queue.Empty as exc:
        raise lab.Stop('station_response_timeout', 'INCONCLUSIVE') from exc


def read_pid(station):
    line = station_line(station, 360)
    check(re.fullmatch(rb'[1-9]\d{0,9}\r?\n', line or b'') and station.poll() is None, 'station_cancelled')
    return int(line)


def closed(station, generation, target):
    expected = f'closed {generation} {target}\n'.encode('ascii')
    check(station_line(station, 25) == expected, 'host_close_unconfirmed', 'FAIL')


def emit(data):
    print(json.dumps(data, ensure_ascii=True, separators=(',', ':')), flush=True)


class CycleStop(lab.Stop):
    pass


def interactive(driver, station, on_goal, on_cycle=None):
    """One input at a time. The prompt cannot set a PID, run programs or name files."""
    lines = queue.Queue(maxsize=1)

    def read():
        while True:
            try:
                line = input()
            except (EOFError, OSError):
                line = None
            lines.put((driver, line))
            if line is None:
                return

    threading.Thread(target=read, daemon=True).start()
    emit(dict(event='interactive', frozen=driver.frozen))
    while station.poll() is None:
        try:
            origin, line = lines.get(timeout=.5)
        except queue.Empty:
            continue
        if line is None or line.strip() == 'quit':
            return
        command = side = None
        # Discard any gameplay typed while an old round was still closing.
        if origin is not driver:
            emit(dict(event='stopped', reason='prior_round_input'))
            continue
        try:
            check(len(line) <= 512, 'request_too_long')
            item = json.loads(line, object_pairs_hook=unique)
            check(type(item) is dict, 'invalid_request')
            if 'cycle' in item:
                check(on_cycle and len(item) == 1 and item['cycle'] in ('restart', 'update', 'status'),
                      'invalid_cycle_request')
                operation = item['cycle']
                # A failure during handoff terminates this input loop. It may
                # already refer to a different process and request sequence.
                try:
                    driver = on_cycle(operation)
                except lab.Stop as exc:
                    raise CycleStop(str(exc), exc.status) from exc
                except (KeyError, TypeError, ValueError) as exc:
                    raise CycleStop('invalid_round_evidence', 'FAIL') from exc
                continue
            if 'battle' in item:
                if item == {'battle': 'sync-check'}:
                    result = driver.sync_check()
                elif item == {'battle': 'enter'}:
                    require_goal_version('battle', driver.kit or {})
                    result = driver.enter_battle()
                elif item.get('battle') == 'return-check':
                    if len(item) == 1:
                        result = driver.return_check()
                    else:
                        check(set(item) == {'battle', 'point', 'expected'}
                              and battle_sync.ability(item['expected']), 'invalid_battle_request')
                        result = driver.return_check(point=item['point'], expected=item['expected'])
                elif item.get('battle') == 'select':
                    check(set(item) == {'battle', 'point', 'skill'}, 'invalid_battle_request')
                    require_goal_version('battle', driver.kit or {})
                    result = driver.select_skill(item['point'], item['skill'])
                elif item.get('battle') == 'auto':
                    check(set(item) <= {'battle', 'limit', 'seed', 'spells', 'levelups'} and 'limit' in item,
                          'invalid_battle_request')
                    serial = (driver.kit or {}).get('serial')
                    check(type(serial) is int and serial >= 10, 'target_kit_required')
                    result = battle_player.run(driver, item['limit'], item.get('seed', 57),
                                               item.get('spells', False), levelups=item.get('levelups', False),
                                               interrupted=lambda: not lines.empty() or station.poll() is not None)
                elif item.get('battle') == 'confirm':
                    check(set(item) == {'battle', 'point', 'target'}, 'invalid_battle_request')
                    serial = (driver.kit or {}).get('serial')
                    check(type(serial) is int and serial >= 10, 'target_kit_required')
                    result = driver.confirm_target(item['point'], item['target'])
                elif item.get('battle') == 'verify-action':
                    check(set(item) == {'battle', 'point', 'expected'}, 'invalid_battle_request')
                    result = driver.verify_action(item['point'], item['expected'])
                else:
                    check(set(item) == {'battle', 'point'} and item['battle'] == 'end-turn',
                          'invalid_battle_request')
                    result = driver.end_turn(item['point'])
                emit(dict(event='battle', **result, frozen=driver.frozen))
                continue
            if 'goal' in item:
                goal = item.pop('goal')
                check(not driver.frozen, 'writes_frozen', 'FAIL')
                check(not set(item)-set(SIDES) and goal in GOALS and driver.marks in (
                    ['two_verified_menus'], ['two_verified_menus', 'two_private_homes']),
                    'scenario_already_started')
                check(all(type(v) is list and len(v) == 2 and all(type(i) is int for i in v)
                          for v in item.values()), 'invalid_selection')
                on_goal(goal, item)
                continue
            side = item.pop('side', None)
            command = item.pop('command', None)
            check(type(command) is str and type(side) is str and
                  not (set(item)-{'cat', 'act', 'round', 'preference', 'job', 'timeout_ms', 'page'}), 'invalid_request')
            emit(driver.call(side, command, **item))
        except CycleStop:
            raise
        except lab.Stop as e:
            result = dict(event='stopped', reason=str(e), frozen=driver.frozen)
            if command == 'diagnostic summary' and type(side) is str and side in driver.evidence:
                result['diagnostics'] = driver.evidence[side]
            emit(result)
        except (ValueError, KeyError, TypeError):
            emit(dict(event='invalid_input'))


class SummaryError(OSError):
    """The game request may already have completed. Never retry the request."""


def publish_snapshot(staged, destination):
    # Windows readers can deny FILE_SHARE_DELETE while reading the old snapshot.
    # Retry only the rename of these same bytes, outside the command path.
    waits = iter((.005, .010, .020, .040, .080))
    while True:
        try:
            staged.replace(destination)
            return
        except PermissionError as exc:
            delay = next(waits, None)
            if (getattr(exc, 'winerror', None) not in (5, 32, 33)
                    or delay is None or not destination.is_file()):
                raise
            time.sleep(delay)


class Run:
    def __init__(self, root, args):
        self.root = root
        self.args = args
        self.out = lab.RESULTS / ('pair-' + datetime.now(timezone.utc).strftime('%Y%m%dT%H%M%SZ')
                                  + '-' + secrets.token_hex(4))
        self.out.mkdir(parents=True)
        self.commit = subprocess.check_output(['git', '-C', lab.ROOT, 'rev-parse', 'HEAD']).decode().strip()
        self.before = self.station = self.client = self.driver = None
        self.lease = self.index = self.master = self.installation = None
        self.generation = 1
        self.completed = []
        self.report = self.new_report(args.goal)

    def new_report(self, goal):
        return dict(started=lab.utc(), commit=self.commit, mod=lab.BUILD, game_build=lab.STEAM_BUILD,
                    scenario=goal, mode='not_started', status='NOT_RUN', checks=[],
                    generation=self.generation, continuous=self.args.continuous,
                    battles=0, player_actions=0, host_actions=0, guest_actions=0, compared_turns=0,
                    first_divergence=None, reason=None, fix=None, uncovered=['battle', 'map', 'gear'])

    def record_failure(self, status, reason):
        if self.report['status'] == 'FAIL':
            self.report['subsequent_error'] = reason
        else:
            if self.report.get('reason') and self.report['reason'] != reason:
                self.report.setdefault('first_error', self.report['reason'])
            self.report.update(status=status, reason=reason)

    def aggregate(self):
        statuses = {r['status'] for r in self.completed} | {self.report['status']}
        return next(s for s in ('FAIL', 'BLOCKED', 'INCONCLUSIVE', 'NOT_RUN', 'PASS') if s in statuses)

    def verify_encounter(self):
        if self.report.get('scenario') != 'encounter':
            return
        proof = policy_replay.audit(self.report)
        self.report['policy_audit'] = proof
        if self.report['status'] != 'PASS':
            return
        if proof['status'] != 'PASS':
            self.record_failure(proof['status'], proof['reason'])
            return
        uncovered = self.report['uncovered']
        if 'battle' in uncovered:
            uncovered.remove('battle')
        for task in ('outcome', 'settlement'):
            if task not in uncovered:
                uncovered.append(task)

    def archive(self):
        self.report['ended'] = lab.utc()
        self.save(self.driver, audit=True)
        if self.args.continuous:
            filename = f'round-{self.generation:03d}.json'
            with (self.out / filename).open('x', encoding='ascii') as f:
                json.dump(self.report, f, ensure_ascii=True, separators=(',', ':'))
            self.completed.append(dict(file=filename, generation=self.generation,
                                       status=self.report['status'], reason=self.report['reason']))
            self.save()

    def save(self, driver=None, *, audit=False):
        if driver:
            self.report.update(checks=driver.marks, commands=driver.events, last_sample=driver.latest,
                               writes_frozen=driver.frozen, diagnostics=driver.evidence,
                               joint_map=driver.map_summary, requested_entry=driver.entry)
            if driver.policy:
                self.report['battle_policy'] = driver.policy
            # Keep every original row for replay. Count a dispatch once per side/request.
            commands, error = battle_return.unique_requests(driver.events)
            if error:
                driver.frozen = self.report['writes_frozen'] = True
                if self.report.get('reason') != error:
                    self.record_failure('FAIL', error)
            self.report['confirmed_upgrades'] = {
                s: sum(e['side'] == s and e.get('level_confirmed') is True for e in commands)
                for s in SIDES}
            if driver.pending_level:
                self.report['pending_level'] = driver.pending_level
            else:
                self.report.pop('pending_level', None)
            if driver.battle_checks:
                points = {(e['battle_id'], e['turn']) for e in driver.battle_checks if e['status'] == 'PASS'}
                for command in commands:
                    for sample in command.get('action_evidence', {}).get('resolutions', []):
                        e = sample['event']
                        points.add((e['battle_id'], e['turn']))
                self.report.update(battle_checks=driver.battle_checks, last_agreed=driver.last_agreed,
                                   compared_turns=len(points), battles=len({e['battle_id'] for e in
                                       driver.battle_checks if 'battle_id' in e}))
                if driver.last_observation:
                    self.report.update(last_observation=driver.last_observation,
                                       observed_abilities={side: len({
                                           (e['battle_id'], e['applied']) for e in driver.battle_checks
                                           if e['status'] == 'PASS' and e.get('observation_source') == 'external'
                                           and e['last_player']['owner'] == side}) for side in SIDES})
                if driver.first_combat_error and not self.report.get('first_divergence'):
                    self.report['first_divergence'] = driver.first_combat_error
                    self.record_failure('FAIL', driver.first_combat_error['event']['reason'])
            if driver.battle_returns:
                closed = [e for e in driver.battle_returns if e['returned']]
                ids = {e['battle_id'] for e in closed}
                binding = {k: self.report.get(k) for k in ('generation', 'kit_commit', 'started', 'mode')}
                self.report.update(battle_returns=driver.battle_returns,
                                   last_return_evidence=dict(driver.last_return_evidence, binding=binding),
                                   completed_battles=len(closed),
                                   bidirectional_battles=sum(e['status'] == 'PASS' for e in closed),
                                   compared_turns=sum(e['compared_turns'] for e in closed)
                                   + sum(b not in ids for b, _ in points),
                                   traced_player_actions={s: sum(e[s+'_actions'] for e in closed) for s in SIDES})
                latest = driver.battle_returns[-1]
                if latest['status'] != 'PASS' and self.report.get('reason') != latest['reason']:
                    self.record_failure(latest['status'], latest['reason'])
            if driver.action_error and not self.report.get('action_error'):
                fault = self.report['action_error'] = driver.action_error
                if not driver.first_combat_error:
                    self.record_failure(fault['status'], fault['reason'])
            self.report['synchronized_battle_actions'] = {
                side: len({(e['battle_id'], e['receipt']['applied']) for e in commands
                           if e['side'] == side and e.get('synchronized') is True})
                for side in SIDES}
            self.report['confirmed_commands'] = {
                side: sum(e['side'] == side and e.get('dispatched') is True and e['result'] == 'success'
                          for e in commands) for side in SIDES}
            # Keep RPC receipts, native confirmations and gameplay counts
            # distinct. A failed click may have been dispatched exactly once.
            self.report['confirmed_previews'] = {
                side: sum(e['side'] == side and e.get('preview_confirmed') is True for e in commands)
                for side in SIDES}
            actions = [e for e in commands if not e['command'].startswith('session ')
                       and e['command'] != 'battle select']
            for side in SIDES:
                self.report[side+'_actions'] = sum(
                    1+int(e.get('confirmation_dispatched') is True) for e in actions
                    if e['side'] == side and e.get('dispatched') is True and e['result'] == 'success')
            self.report['player_actions'] = sum(self.report[s+'_actions'] for s in SIDES)
            self.report['dispatched_actions'] = sum(
                1+int(e.get('confirmation_dispatched') is True) for e in actions if e.get('dispatched') is True)
            if driver.map_summary and 'map' in self.report['uncovered']:
                self.report['uncovered'].remove('map')
        if audit:
            self.verify_encounter()
        # A permanent publication failure must not prevent the normal, single
        # shutdown of both supervisors. Keep filling the in-memory report.
        if 'evidence_error' in self.report:
            return
        temp = self.out / 'summary.tmp'
        stage = 'write'
        try:
            temp.write_text(self.snapshot(), encoding='ascii')
            stage = 'replace'
            publish_snapshot(temp, self.out / 'summary.json')
        except OSError as exc:
            self.report['evidence_error'] = dict(utc=lab.utc(), stage=stage, errno=exc.errno,
                                                 winerror=getattr(exc, 'winerror', None))
            self.record_failure('BLOCKED', 'summary_'+stage+'_failed')
            if not getattr(self, 'closing', False):
                raise SummaryError from exc

    def snapshot(self):
        current = dict(self.report)
        if self.report.get('continuous'):
            current.update(rounds=self.completed, session_status=self.aggregate())
        return json.dumps(current, ensure_ascii=True, separators=(',', ':'))

    def launch(self):
        self.installation = lab.installed()
        check(not lab.processes(), 'game_already_running')
        check(CLI.is_file() and CLI.resolve() == CLI, 'build_paired_cli')
        self.index = inspect_kit(self.root)
        require_goal_version(self.args.goal, self.index)
        self.before = lab.profiles()
        self.master = secrets.token_hex(16)
        continuous = self.args.continuous
        option = '--continuous-host' if continuous else '--pair-host'
        self.station = subprocess.Popen([self.root / 'mgmp_station.exe', option],
                                       cwd=self.root, stdin=subprocess.PIPE if continuous else subprocess.DEVNULL,
                                       stdout=subprocess.PIPE, env=dict(os.environ, MGMP_LAB_KEY=self.master),
                                       creationflags=subprocess.CREATE_NO_WINDOW)
        emit(dict(event='confirm_station', serial=self.index['serial'], continuous=continuous))
        self.bind_round()

    def check_campaign(self):
        if self.before is not None:
            self.report['local_campaign_bytes_unchanged'] = lab.profiles() == self.before
            check(self.report['local_campaign_bytes_unchanged'], 'local_campaign_changed', 'FAIL')

    def bind_round(self):
        index = self.index
        self.report.update(station_serial=index['serial'], kit_commit=index['commit'])
        self.save()
        pid = read_pid(self.station)
        check(lab.installed() == self.installation, 'steam_installation_changed', 'FAIL')
        self.check_campaign()
        running = lab.processes()
        check(len(running) == 1 and running[0]['pid'] == pid and len(running[0]['mods']) == 1,
              'wrong_host_process')
        client = running[0]
        dll = Path(client['mods'][0])
        private = Path(os.environ['LOCALAPPDATA']) / 'mgmp-lab'
        if self.client:
            check((client['pid'], client['birth']) != (self.client['pid'], self.client['birth'])
                  and dll.parent != Path(self.client['mods'][0]).parent, 'reused_deployment', 'FAIL')
        check(dll.parent.parent == private and re.fullmatch('pair-[a-f0-9]{16}', dll.parent.name)
              and lab.matching(client, self.installation[0], dll.parent)
              and not (dll.parent/'mgmp.json').exists(), 'unverified_host_image')
        for name in ('mgmp.dll', 'mgmp_loader.exe'):
            file = dll.parent / name
            check(file.resolve() == file and file.stat().st_nlink == 1 and
                  lab.sha(file).hex() == index['files'][name]['sha256'], 'unverified_host_image')
        self.client = client
        self.report['mode'] = 'single_real'
        self.save()
        key = (driver_key(self.master, self.generation, index['serial'])
               if self.args.continuous else self.master)
        endpoint = Endpoint(CLI, pid, key)
        emit(dict(event='waiting_for_guest', serial=index['serial'], generation=self.generation))
        until = time.monotonic()+300
        while time.monotonic() < until:
            check(self.station.poll() is None, 'station_cancelled')
            state = endpoint.request()
            check(state['ok'] and not state['frozen'], 'pairing_stopped')
            if state.get('paired'):
                self.driver = Driver(endpoint, duo.scenario(self.args.scenario), self.save)
                self.driver.kit = index
                if self.args.continuous:
                    self.lease = Lease(self.driver, self.generation, index)
                    self.report['binding'] = self.lease.check_pair()
                    check(not self.driver.frozen, 'new_round_frozen', 'FAIL')
                self.report['mode'] = 'two_real_steam'
                self.save(self.driver)
                emit(dict(event='paired', generation=self.generation, serial=index['serial']))
                return
            time.sleep(.4)
        raise lab.Stop('invitation_expired')

    def end_round(self, target):
        if self.driver.frozen and self.report['status'] == 'PASS':
            self.report.update(status='INCONCLUSIVE', reason='stopped_after_checkpoint')
        # Evidence precedes the irreversible preparation fence. The management
        # requests never count as player actions or overwrite a gameplay error.
        self.report['diagnostics'] = self.driver.diagnostics()
        if self.driver.frozen and self.report['status'] == 'PASS':
            self.report.update(status='INCONCLUSIVE', reason='diagnostics_incomplete')
        self.report['requested_serial'] = target
        self.save(self.driver)
        self.report['gameplay_frozen_before_close'] = not self.lease.switch(target)
        if self.report['gameplay_frozen_before_close'] and self.report['status'] == 'PASS':
            self.record_failure('INCONCLUSIVE', 'stopped_before_close')
        closed(self.station, self.generation, target)
        self.report['local_clean_exit'] = True
        self.check_campaign()

    def cycle(self, action):
        check(self.lease and not self.lease.sealed, 'cycle_already_sealed')
        if action == 'status':
            emit(dict(event='station', **self.lease.check_pair(), frozen=self.driver.frozen))
            return self.driver
        check(action in ('update', 'restart'), 'invalid_cycle_request')
        index = self.index
        if action == 'update':
            _, index = source_index()
            if index['serial'] == self.index['serial'] and index == self.index:
                emit(dict(event='already_current', serial=index['serial']))
                return self.driver
            check(index['serial'] > self.index['serial'], 'refused_channel_rollback', 'FAIL')
        self.end_round(index['serial'])
        self.archive()
        self.generation += 1
        self.driver = self.lease = None
        self.index = index
        self.report = self.new_report('menu')
        self.save()
        emit(dict(event='restarting', generation=self.generation, serial=index['serial']))
        self.bind_round()
        self.scenario('menu')
        return self.driver

    def scenario(self, goal, preferred=None):
        d = self.driver
        self.report.update(scenario=goal, status='INCONCLUSIVE', reason=None)
        options = dict(host=self.args.host_cats, guest=self.args.guest_cats)
        options.update(preferred or {})
        try:
            require_goal_version(goal, self.index)
            if goal == 'encounter':
                check(self.args.continuous, 'attended_station_required')
                d.probe('battle', options)
                outcome = battle_player.encounter(d, interrupted=lambda: self.station.poll() is not None)
                if outcome.get('status') != 'PASS':
                    state = outcome.get('status')
                    raise lab.Stop(outcome.get('reason', 'incomplete_encounter'),
                                   state if state in ('FAIL', 'BLOCKED') else 'INCONCLUSIVE')
                check(outcome.get('returned') is True and outcome.get('reason') == 'common_map_return',
                      'incomplete_encounter', 'INCONCLUSIVE')
            else:
                d.probe(goal, options)
            self.report['status'] = 'PASS'
            if goal == 'encounter':
                # Build the proof from this exact driver state before publishing
                # any success, then recheck after the supervised shutdown.
                self.save(d, audit=True)
        except lab.Stop as e:
            self.report.update(status=e.status, reason=str(e))
        finally:
            if goal == 'encounter' and self.report['status'] != 'PASS':
                d.frozen = True
            self.report['diagnostics'] = d.diagnostics()
            if d.frozen and self.report['status'] == 'PASS':
                self.report.update(status='INCONCLUSIVE', reason='diagnostics_incomplete')
            self.save(d)
            emit(dict(event='scenario', goal=goal, status=self.report['status'], checks=d.marks,
                      reason=self.report['reason'], writes=len(d.events), frozen=d.frozen))

    def finish(self):
        try:
            if self.args.continuous and self.station:
                try:
                    if self.lease and not self.lease.sealed and self.station.poll() is None:
                        self.end_round(0)
                    elif self.driver and not self.report.get('local_clean_exit'):
                        self.record_failure('INCONCLUSIVE', 'unconfirmed_station_stop')
                finally:
                    # EOF stops the host supervisor even after a broken reply.
                    # It owns the only close request, never issue it twice.
                    self.station.stdin.close()
                    check(self.station.wait(timeout=25) == 0, 'station_close_unconfirmed', 'FAIL')
                    check(not lab.processes(), 'host_close_unconfirmed', 'FAIL')
            elif self.client and self.args.close_host:
                remaining = lab.processes()
                if remaining:
                    check(remaining == [self.client], 'host_identity_changed', 'FAIL')
                    lab.processes(close=self.client)
                    until = time.monotonic()+15
                    while time.monotonic() < until and lab.processes():
                        time.sleep(.25)
                    check(not lab.processes(), 'host_close_unconfirmed', 'FAIL')
        finally:
            self.master = None
            self.check_campaign()

    def execute(self):
        try:
            self.save()
            self.launch()
            self.scenario(self.args.goal)
            if self.args.interactive:
                interactive(self.driver, self.station, self.scenario, self.cycle if self.args.continuous else None)
                if self.driver.frozen and self.report['status'] == 'PASS':
                    self.report.update(status='INCONCLUSIVE', reason='stopped_after_checkpoint')
        except lab.Stop as e:
            self.record_failure(e.status, str(e))
        except SummaryError:
            pass  # save() has already recorded a bounded, path-free reason.
        except (ValueError, KeyError, TypeError, OSError, subprocess.SubprocessError, zipfile.BadZipFile) as exc:
            self.report['driver_error'] = dict(kind=type(exc).__name__, errno=getattr(exc, 'errno', None),
                                               winerror=getattr(exc, 'winerror', None))
            self.record_failure('BLOCKED', 'station_or_evidence_unavailable')
        except KeyboardInterrupt:
            self.record_failure('INCONCLUSIVE', 'interrupted')
        finally:
            self.closing = True
            try:
                self.finish()
            except lab.Stop as exc:
                self.record_failure('FAIL', str(exc))
            except (OSError, subprocess.SubprocessError):
                self.record_failure('FAIL', 'host_cleanup_unconfirmed')
            try:
                self.archive()
            except OSError:
                self.record_failure('BLOCKED', 'round_archive_failed')
            if 'evidence_error' in self.report or self.report.get('reason') == 'round_archive_failed':
                try:
                    with (self.out / 'summary-recovery.json').open('x', encoding='ascii') as f:
                        f.write(self.snapshot())
                    emit(dict(event='summary_recovered', file='summary-recovery.json'))
                except OSError:
                    emit(dict(event='summary_unavailable'))
        emit(dict(event='report', status=self.aggregate(), scenario=self.report['scenario'],
                  reason=self.report['reason'], rounds=self.completed, folder=self.out.name))
        return duo.CODES[self.aggregate()]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--kit', required=True, type=Path, help='installed signed station directory')
    parser.add_argument('--goal', choices=(*GOALS, 'encounter'), required=True)
    parser.add_argument('--scenario', type=Path, default=duo.DEFAULT)
    parser.add_argument('--host-cats', type=int, nargs=2)
    parser.add_argument('--guest-cats', type=int, nargs=2)
    parser.add_argument('--interactive', action='store_true')
    parser.add_argument('--close-host', action='store_true', help='ask the verified local game to close normally')
    parser.add_argument('--continuous', action='store_true',
                        help='attended pairing for up to 90 minutes with --interactive or --goal encounter')
    args = parser.parse_args()
    if args.goal == 'encounter' and not args.continuous:
        parser.error('--goal encounter requires --continuous on both attended stations')
    if args.continuous and not args.interactive and args.goal != 'encounter':
        parser.error('--continuous requires --interactive or --goal encounter')
    return Run(args.kit.resolve(), args).execute()


if __name__ == '__main__':
    raise SystemExit(main())
