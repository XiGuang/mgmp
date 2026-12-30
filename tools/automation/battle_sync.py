"""Compare one paired battle input point. Never infer an entire battle from a sample."""
import argparse
import json
from pathlib import Path
import re

SIDES = ('host', 'guest')


def number(n, high=2**32-1):
    return type(n) is int and 0 <= n <= high


def digest(value, n=16):
    return type(value) is str and len(value) == n and value != '0'*n and re.fullmatch('[0-9a-f]+', value)


def receipt(b, turn):
    """The native counter includes AI, independently of the network counters."""
    a = b.get('last_apply')
    if not number(b.get('native_applies')) or 'last_apply' not in b:
        return False
    if not b['native_applies']:
        return a is None
    if (type(a) is not dict or not number(a.get('actor'), b['count']-1) or
            not number(a.get('turn'), turn)):
        return False
    if a.get('kind') == 'endturn':
        return set(a) == {'actor', 'turn', 'kind'}
    if a.get('kind') != 'ability' or set(a) != {'actor', 'turn', 'kind', 'target', 'direction'}:
        return False
    return all(type(v) is list and len(v) == 2 and
               all(type(i) is int and -(2**31) <= i < 2**31 for i in v)
               for v in (a['target'], a['direction']))


def player(b, turn, applied):
    """Validate the last confirmed PlayerBrain decision, excluding the local poll ID."""
    base = b.get('player_base')
    if 'last_player' not in b or not number(base, applied):
        return False
    a = b['last_player']
    if applied == base:
        return None if a is None else False
    if (type(a) is not dict or not number(a.get('applied')) or a['applied'] != applied
            or not number(a.get('request')) or not a['request'] or a.get('owner') not in SIDES
            or not number(a.get('turn'), turn) or not number(a.get('actor'), b['count']-1)):
        return False
    row = dict(a)
    del row['request']
    data = dict(row)
    del data['owner'], data['applied']
    if data.get('kind') == 'ability':
        skill = data.pop('skill', None)
        if (type(skill) is not dict or set(skill) != {'kind', 'index'} or
                skill['kind'] not in ('move', 'attack', 'bonus', 'spell') or
                not number(skill['index'], 63 if skill['kind'] == 'spell' else 0)):
            return False
    if not receipt(dict(count=b['count'], native_applies=b['native_applies'], last_apply=data), turn):
        return False
    return row


def compare(samples):
    """Only compare settled inputs at the same battle, turn and cumulative player action."""
    point = dict(scope='battle_input', compared_turns=0)

    def result(reason, status='INCONCLUSIVE'):
        return dict(point, status=status, reason=reason)

    if type(samples) is not dict:
        return result('missing_samples')
    states = [samples.get(side) for side in SIDES]
    for s in states:
        if type(s) is not dict:
            continue
        b = s.get('battle')
        if s.get('halted') is True or s.get('stage') == 'aborted':
            return result('halt' if s.get('halted') else 'aborted', 'FAIL')
        if (s.get('diverged') is True or
                (type(b) is dict and number(b.get('desyncs')) and b['desyncs'])):
            return result('mismatch', 'FAIL')
    for side, s in zip(SIDES, states):
        if type(s) is not dict:
            return result('missing_samples')
        pair = s.get('pair')
        if (type(pair) is not dict or s.get('role') != side or pair.get('ready') is not True
                or pair.get('hosting') is not (side == 'host') or pair.get('matched') is not True
                or pair.get('frozen') is not False):
            return result('unverified_pair')
        if (s.get('scene') != 'Battle' or s.get('stage') != 'adventure'
                or any(s.get(k) is not True for k in ('connected', 'controllable', 'lockstep',
                                                       'barrier_open', 'waiting_input'))
                or any(s.get(k) is not False for k in ('switching', 'halted', 'diverged'))):
            return result('not_at_player_input')
        a = s.get('actions')
        if (type(a) is not dict or not all(number(a.get(k)) for k in ('sent', 'applied', 'pending'))
                or a['pending'] or a.get('outstanding') is not False):
            return result('unsettled_actions')
        if not digest(s.get('battle_id')) or not number(s.get('turn')):
            return result('missing_boundary')
    h, g = states
    if any(h[k] != g[k] for k in ('battle_id', 'turn')) or h['actions']['applied'] != g['actions']['applied']:
        return result('different_checkpoints')
    point.update(battle_id=h['battle_id'], turn=h['turn'], applied=h['actions']['applied'],
                 host_sent=h['actions']['sent'], guest_sent=g['actions']['sent'])
    if point['applied'] != point['host_sent'] + point['guest_sent']:
        return result('unreconciled_actions')
    for k in ('rng_hash', 'state_hash', 'queue_depth'):
        if not all(number(s.get(k)) if k == 'queue_depth' else digest(s.get(k)) for s in states):
            return result('missing_' + k)
        if h[k] != g[k]:
            return result(k + '_mismatch', 'FAIL')
    for side, s in zip(SIDES, states):
        b = s.get('battle')
        if (type(b) is not dict or not number(b.get('desyncs')) or b.get('control_checked') is not True
                or not number(b.get('agreements')) or b['agreements'] <= s['turn']):
            return result('missing_agreement')
        if (not number(b.get('count'), 254) or b['count'] == 0 or b.get('roster_read') is not True
                or not digest(b.get('roster_tag'), 32)):
            return result('missing_roster')
        if not receipt(b, s['turn']):
            return result('missing_native_receipt')
        p = b.get('input')
        if (type(p) is not dict or not number(p.get('request')) or p['request'] == 0 or
                not number(p.get('frame')) or not p['frame'] or
                any(not number(v.get('actor'), b['count']-1) or v.get('owner') not in SIDES
                    or type(v.get('local_poll')) is not bool for v in (s, p))):
            return result('missing_input')
        if any(s[k] != p[k] for k in ('actor', 'owner', 'local_poll')) or s['local_poll'] != (side == s['owner']):
            return result('input_ownership', 'FAIL')
    for k in ('actor', 'owner'):
        if h[k] != g[k]:
            return result(k + '_mismatch', 'FAIL')
    for k in ('count', 'roster_tag', 'native_applies', 'last_apply'):
        if h['battle'][k] != g['battle'][k]:
            return result(k + '_mismatch', 'FAIL')
    # Serial 7 can compare static points without the new decision receipt.
    # Commands require both sides on the newer format, even before any moves.
    if any(k in s['battle'] for s in states for k in ('player_base', 'last_player')):
        players = [player(s['battle'], s['turn'], point['applied']) for s in states]
        if any(p is False for p in players):
            return result('missing_player_receipt')
        if h['battle']['player_base'] != g['battle']['player_base'] or players[0] != players[1]:
            return result('player_receipt_mismatch', 'FAIL')
        point.update(player_base=h['battle']['player_base'], last_player=players[0])
    point.update(actor=h['actor'], owner=h['owner'], count=h['battle']['count'], compared_turns=1,
                 native_applies=h['battle']['native_applies'])
    return result('point_agreed', 'PASS')


def stable(first, second):
    """Two fresh paired reads with no change on either machine."""
    prior, check = compare(first), compare(second)
    if check['status'] == 'FAIL' and prior['status'] != 'FAIL':
        return check
    if prior['status'] != 'PASS':
        return prior
    if check['status'] != 'PASS':
        return check
    for side in SIDES:
        a, b = first[side], second[side]
        fields = ('battle_id', 'turn', 'actions', 'actor', 'owner', 'rng_hash', 'state_hash', 'queue_depth')
        x, y = a['battle'], b['battle']
        if y['input']['frame'] <= x['input']['frame']:
            return dict(scope='battle_input', status='INCONCLUSIVE', reason='stale_poll', compared_turns=0)
        fresh = dict(x, input=dict(x['input'], frame=y['input']['frame']))
        if any(a[k] != b[k] for k in fields) or fresh != y:
            return dict(scope='battle_input', status='INCONCLUSIVE', reason='point_changed', compared_turns=0)
    return dict(check, reason='stable_point_agreed')


def end_request(states):
    """Return only the parameters accepted by the current owner's paired station."""
    point = compare(states)
    if point['status'] != 'PASS' or 'player_base' not in point:
        return None
    owner = point['owner']
    for side in SIDES:
        poll = states[side]['battle']['input']
        expected = dict(ready=True, reason='available') if side == owner else dict(ready=False, reason='not_local')
        bar = poll.get('end_turn')
        if (type(bar) is not dict or bar.get('ready') is not expected['ready']
                or bar.get('reason') != expected['reason']):
            return None
    request = states[owner]['battle']['input']['request']
    if max(point['turn'], point['applied'], request) >= 2**32-1:
        return None
    return dict(actor=point['actor'], turn=point['turn'], request=request, applied=point['applied'])


def end_confirmed(before, after):
    """Compare a pair of settled checkpoints. The last native action can already be AI."""
    first, last = compare(before), compare(after)
    if first['status'] != 'PASS' or last['status'] != 'PASS':
        return first if first['status'] != 'PASS' else last

    def stop(why, status='FAIL'):
        return dict(last, status=status, reason=why, compared_turns=0)

    if not end_request(before) or 'player_base' not in last:
        return stop('missing_player_receipt', 'INCONCLUSIVE')
    if last['battle_id'] != first['battle_id']:
        return stop('battle_changed', 'INCONCLUSIVE')
    if last['applied'] == first['applied']:
        return stop('end_turn_not_applied', 'INCONCLUSIVE')
    if (last['applied'] != first['applied']+1 or last['player_base'] != first['player_base']
            or last['native_applies'] <= first['native_applies']):
        return stop('unexpected_action_count')
    expected = dict(owner=first['owner'], actor=first['actor'], turn=first['turn'],
                    applied=first['applied']+1, kind='endturn')
    if last['last_player'] != expected:
        return stop('unexpected_player_action')
    for side in SIDES:
        if last[side+'_sent'] != first[side+'_sent'] + int(first['owner'] == side):
            return stop('unexpected_sender')
        prior = before[side]['battle']['input']['request']
        current = after[side]['battle']
        if current['last_player']['request'] != prior:
            return stop('unexpected_player_request')
        if current['input']['request'] <= prior or last['turn'] <= first['turn']:
            return stop('no_new_player_turn', 'INCONCLUSIVE')
    return dict(last, reason='end_turn_synchronized')


def unique(pairs):
    if len(pairs) != len(dict(pairs)):
        raise ValueError
    return dict(pairs)


def invalid(_):
    raise ValueError


def load(path):
    with path.open('rb') as f:
        data = f.read(4*1024*1024+1)
    if len(data) > 4*1024*1024:
        raise ValueError
    report = json.loads(data.decode('utf-8-sig'), object_pairs_hook=unique, parse_constant=invalid)
    if type(report) is not dict:
        raise ValueError
    return report


def first_fault(report):
    diagnostics = report.get('diagnostics')
    if type(diagnostics) is not dict:
        return None
    for side in SIDES:
        d = diagnostics.get(side)
        if type(d) is not dict:
            continue
        for flag in ('halted', 'mismatch', 'aborted'):
            if d.get(flag) is True:
                return flag
        trace = d.get('trace')
        fault = trace.get('first_fault') if type(trace) is dict else None
        if type(fault) is dict:
            event = fault.get('event')
            if event in ('halt', 'mismatch', 'peer_halt', 'queue_full', 'crash', 'exception'):
                return event
            return 'station_fault'
    return None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('summary', type=Path)
    parser.add_argument('repeat', nargs='?', type=Path)
    args = parser.parse_args()
    try:
        first = load(args.summary)
        if args.repeat:
            second = load(args.repeat)
            if (not number(first.get('generation')) or not first['generation'] or
                    not first.get('started') or not first.get('kit_commit') or
                    any(first.get(k) != second.get(k) for k in ('started', 'generation', 'kit_commit', 'mode'))):
                raise ValueError
            summaries = [first, second]
            report = stable(first.get('last_sample'), second.get('last_sample'))
        else:
            summaries = [first]
            report = compare(first.get('last_sample'))
        for summary in summaries:
            fault = first_fault(summary)
            if fault:
                report = dict(scope='battle_input', status='FAIL', reason=fault, compared_turns=0)
                break
            if summary.get('writes_frozen') is not False and report['status'] != 'FAIL':
                report = dict(scope='battle_input', status='INCONCLUSIVE', reason='station_frozen', compared_turns=0)
    except (KeyError, OSError, ValueError, RecursionError):
        report = dict(scope='battle_input', status='INCONCLUSIVE', reason='invalid_summary', compared_turns=0)
    print(json.dumps(report, separators=(',', ':'), allow_nan=False))
    return {'PASS': 0, 'FAIL': 1, 'INCONCLUSIVE': 2}[report['status']]


if __name__ == '__main__':
    raise SystemExit(main())
