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


def valid_skill(skill):
    return (type(skill) is dict and set(skill) == {'kind', 'index'}
            and skill['kind'] in ('move', 'attack', 'bonus', 'spell')
            and number(skill['index'], 63 if skill['kind'] == 'spell' else 0))


def vector(v):
    return type(v) is list and len(v) == 2 and all(type(i) is int and -(2**31) <= i < 2**31 for i in v)


def ability(a):
    return (type(a) is dict and set(a) == {'kind', 'skill', 'target', 'direction'}
            and a['kind'] == 'ability' and valid_skill(a['skill']) and vector(a['target'])
            and vector(a['direction']))


def slot_known(poll, skill):
    slots = poll.get('slots')
    return (poll.get('slots_read') is True and type(slots) is list and len(slots) <= 67
            and all(valid_skill(s) for s in slots) and slots.count(skill) == 1)


def native_matches(native, decision):
    return native == {k: v for k, v in decision.items() if k not in ('owner', 'applied', 'skill')}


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
    return vector(a['target']) and vector(a['direction'])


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
        if not valid_skill(skill):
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


def resolution(before, samples, expected):
    """Verify an intervening, agreed turn, without claiming a new player input.

    The boundary hashes and roster are turn snapshots. Native application
    counters can already include different amounts of the AI animation.
    Each side must still prove the exact preceding player request.
    """
    first = compare(before)
    if first['status'] != 'PASS':
        return first
    point = dict(scope='battle_resolution', compared_turns=0, battle_id=first['battle_id'])

    def stop(reason, status='INCONCLUSIVE'):
        return dict(point, status=status, reason=reason)

    end = expected == {'kind': 'endturn'}
    if 'player_base' not in first or (end and not end_request(before)) or (not end and not ability(expected)):
        return stop('missing_action_request')
    if type(samples) is not dict or not all(type(samples.get(s)) is dict for s in SIDES):
        return stop('missing_samples')
    want = dict(expected, owner=first['owner'], actor=first['actor'], turn=first['turn'],
                applied=first['applied']+1)
    for side in SIDES:
        row = samples[side]
        pair = row.get('pair')
        b = row.get('battle')
        if row.get('halted') is True or row.get('diverged') is True or row.get('stage') == 'aborted':
            return stop('battle_fault', 'FAIL')
        if (type(b) is not dict or type(pair) is not dict or row.get('role') != side
                or row.get('stage') != 'adventure' or row.get('scene') != 'Battle'
                or pair.get('ready') is not True or pair.get('matched') is not True
                or pair.get('frozen') is not False or pair.get('hosting') is not (side == 'host')
                or any(row.get(k) is not True for k in ('connected', 'lockstep', 'barrier_open'))
                or any(row.get(k) is not False for k in ('switching', 'halted', 'diverged', 'waiting_input'))
                or 'input' not in b or b['input'] is not None):
            return stop('not_resolving')
        if number(b.get('desyncs')) and b['desyncs']:
            return stop('mismatch', 'FAIL')
        turn = row.get('turn')
        if (row.get('battle_id') != first['battle_id'] or not number(turn) or turn <= first['turn']
                or not number(b.get('agreements')) or b['agreements'] <= turn or not number(b.get('desyncs'))
                or b.get('control_checked') is not True or not number(b.get('count'), 254) or not b['count']
                or b.get('roster_read') is not True or not digest(b.get('roster_tag'), 32)
                or not digest(row.get('rng_hash')) or not digest(row.get('state_hash'))
                or not number(row.get('queue_depth'))):
            return stop('missing_agreement')
        a = row.get('actions')
        if (type(a) is not dict or not all(number(a.get(k)) for k in ('applied', 'sent', 'pending'))
                or a['pending'] or a.get('outstanding') is not False or a['applied'] < want['applied']):
            return stop('unsettled_actions')
        if (a['applied'] != want['applied'] or a['sent'] != first[side+'_sent']+int(side == first['owner'])):
            return stop('unexpected_action_count', 'FAIL')
        prior = before[side]['battle']['input']
        actual = player(b, turn, a['applied'])
        if not actual or not receipt(b, turn) or b['native_applies'] <= first['native_applies']:
            return stop('missing_native_receipt')
        if (b['player_base'] != first['player_base'] or actual != want
                or b['last_player']['request'] != prior['request']
                or b['native_applies'] == first['native_applies']+1 and not native_matches(b['last_apply'], want)):
            return stop('unexpected_player_action', 'FAIL')
        if not end and not slot_known(prior, expected['skill']):
            return stop('unconfirmed_ability_slot')
    h, g = samples['host'], samples['guest']
    if h['turn'] != g['turn']:
        return stop('different_checkpoints')
    point['turn'] = h['turn']
    for field in ('rng_hash', 'state_hash', 'queue_depth'):
        if h[field] != g[field]:
            return stop(field+'_mismatch', 'FAIL')
    for field in ('count', 'roster_tag'):
        if h['battle'][field] != g['battle'][field]:
            return stop(field+'_mismatch', 'FAIL')
    return dict(point, status='PASS', reason='resolution_agreed', compared_turns=1,
                last_player=want, applied=want['applied'])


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


def selection_options(states):
    """Advertise only bound, available buttons on one verified local player bar."""
    point = compare(states)
    if point['status'] != 'PASS' or 'player_base' not in point:
        return []
    owner = point['owner']
    p = states[owner]['battle']['input']
    other = states['guest' if owner == 'host' else 'host']['battle']['input']
    if (max(point['turn'], point['applied'], p['request']) >= 2**32-1
            or other.get('can_select') is not False or other.get('button_status') != 'not_local'
            or other.get('buttons') != [] or other.get('preview_status') != 'not_local'
            or 'preview' not in other or other['preview'] is not None):
        return []
    return [skill for skill in local_selection_options(p) if slot_known(other, skill)]


def local_selection_options(p):
    """Validate one local bar. Paired callers must also check the remote roster."""
    if p.get('can_select') is not True or p.get('button_status') != 'observed':
        return []
    if p.get('preview_status') == 'observed' and preview_matches(p, None):
        current = p['preview']['skill']
    elif p.get('preview_status') == 'none' and 'preview' in p and p['preview'] is None:
        current = None
    else:
        return []
    buttons = p.get('buttons')
    if type(buttons) is not list or not 1 <= len(buttons) <= 32:
        return []
    choices, seen = [], []
    for button in buttons:
        if type(button) is not dict or set(button) != {'skill', 'ready', 'reason'}:
            return []
        skill = button['skill']
        if (not valid_skill(skill) or skill in seen or not slot_known(p, skill)
                or button['ready'] is not (button['reason'] == 'available')):
            return []
        seen.append(skill)
        if button['ready'] and skill != current:
            choices.append(dict(skill))
    return choices


def preview_matches(poll, wanted):
    value = poll.get('preview')
    return (poll.get('preview_status') == 'observed' and type(value) is dict
            and set(value) == {'skill', 'target', 'direction'} and slot_known(poll, value['skill'])
            and valid_skill(value['skill']) and (wanted is None or value['skill'] == wanted)
            and vector(value['target']) and vector(value['direction']))


def local_targets(poll, skill):
    """Native candidates for the selected local ability. None means no evidence."""
    if (not valid_skill(skill) or poll.get('local_poll') is not True
            or poll.get('can_select') is not True or poll.get('button_status') != 'observed'
            or not preview_matches(poll, skill)):
        return None
    buttons = poll.get('buttons')
    if type(buttons) is not list or not 1 <= len(buttons) <= 32:
        return None
    matching = [b for b in buttons if type(b) is dict and b.get('skill') == skill]
    if len(matching) != 1 or not valid_skill(matching[0]['skill']):
        return None
    t = poll.get('legal_targets')
    if (type(t) is not dict or set(t) != {'skill', 'origin', 'mode', 'values'}
            or not valid_skill(t['skill']) or t['skill'] != skill or not number(t['mode'], 2)
            or not vector(t['origin']) or not all(0 <= x < 1024 for x in t['origin'])
            or type(t['values']) is not list or len(t['values']) > 256):
        return None
    seen = set()
    for v in t['values']:
        if not vector(v) or tuple(v) in seen:
            return None
        if t['mode'] == 0:
            if not all(0 <= x < 1024 for x in v):
                return None
        elif v == [0, 0] or not all(-1 <= x <= 1 for x in v):
            return None
        seen.add(tuple(v))
    return t


def confirmed_options(poll, skill):
    """Candidates which also fit the command grammar and have a ready button."""
    data = local_targets(poll, skill)
    if not data or not valid_skill(skill):
        return []
    buttons = poll['buttons']
    seen = []
    for b in buttons:
        if (type(b) is not dict or set(b) != {'skill', 'ready', 'reason'}
                or not valid_skill(b['skill']) or not slot_known(poll, b['skill']) or b['skill'] in seen
                or b['ready'] is not (b['reason'] == 'available')):
            return []
        seen.append(b['skill'])
    if dict(skill=skill, ready=True, reason='available') not in buttons:
        return []
    return [dict(mode=data['mode'], x=x, y=y) for x, y in data['values']
            if data['mode'] or max(x, y) <= 255]


def applied_point(data, goal, player):
    """Check what the native game applied. A tile's facing comes from the controller."""
    if (type(player) is not dict or player.get('kind') != 'ability' or not valid_skill(player.get('skill'))
            or player['skill'] != data['skill'] or not vector(player.get('target'))
            or not vector(player.get('direction'))):
        return False
    point = [goal['x'], goal['y']]
    if data['mode'] != goal['mode'] or point not in data['values']:
        return False
    return ((player['target'] == data['origin'] and player['direction'] == point) if data['mode']
            else player['target'] == point and all(-1 <= x <= 1 for x in player['direction']))


def target_options(states, skill):
    """Owner evidence only. The peer must be waiting on the same known slot."""
    check = compare(states)
    if check['status'] != 'PASS' or 'player_base' not in check or not valid_skill(skill):
        return []
    owner = check['owner']
    p = states[owner]['battle']['input']
    other = states['guest' if owner == 'host' else 'host']['battle']['input']
    if (max(check['turn'], check['applied'], p['request']) >= 2**32-1
            or not slot_known(other, skill) or other.get('local_poll') is not False
            or other.get('can_select') is not False or other.get('button_status') != 'not_local'
            or other.get('buttons') != [] or other.get('preview_status') != 'not_local'
            or other.get('preview', False) is not None or other.get('legal_targets', False) is not None):
        return []
    return confirmed_options(p, skill)


def target_request(states, skill, goal):
    if (type(goal) is not dict or set(goal) != {'mode', 'x', 'y'}
            or not all(type(v) is int for v in goal.values())
            or goal not in target_options(states, skill)):
        return None
    s = states[states['host']['owner']]
    return dict(actor=s['actor'], turn=s['turn'], request=s['battle']['input']['request'],
                applied=s['actions']['applied'], skill=skill['kind'], index=skill['index'], **goal)


def selection_request(states, skill):
    if not valid_skill(skill) or skill not in selection_options(states):
        return None
    owner = states[states['host']['owner']]
    return dict(actor=owner['actor'], turn=owner['turn'], request=owner['battle']['input']['request'],
                applied=owner['actions']['applied'], skill=skill['kind'], index=skill['index'])


def selection_confirmed(before, after, skill):
    """A preview may change the local bar. It must never advance gameplay."""
    first, last = compare(before), compare(after)
    for status in ('FAIL', 'INCONCLUSIVE'):
        for point in (first, last):
            if point['status'] == status:
                return point

    def result(why, status='FAIL'):
        return dict(last, scope='battle_preview', status=status, reason=why, compared_turns=0)

    if not selection_request(before, skill):
        return result('skill_unavailable', 'INCONCLUSIVE')
    if first != last:
        return result('preview_changed_checkpoint')
    for side in SIDES:
        a, b = before[side], after[side]
        x, y = a['battle']['input'], b['battle']['input']
        if y['frame'] <= x['frame']:
            return result('stale_poll', 'INCONCLUSIVE')
        if (any(a[k] != b[k] for k in ('rng_hash', 'state_hash', 'queue_depth', 'actions'))
                or dict(a['battle'], input=y) != b['battle']
                or any(x.get(k) != y.get(k) for k in ('request', 'slots', 'slots_read'))):
            return result('preview_changed_checkpoint')
        if side != first['owner']:
            if dict(x, frame=y['frame']) != y:
                return result('peer_preview_changed')
        elif not preview_matches(y, skill):
            return result('unconfirmed_skill_preview')
    return result('skill_preview_confirmed', 'PASS')


def cooldown_released(before, first, second, skill):
    """LAB-017. Recognize one UI transition, never grant an action or a PASS here."""
    if any(selection_confirmed(before, pair, skill)['status'] != 'PASS' for pair in (first, second)):
        return False
    owner = before['host']['owner']
    row = first[owner]
    poll = row['battle']['input']
    ready = second[owner]['battle']['input']
    if any(p.get('button_status') != 'observed' or p.get('can_select') is not True
           or type(p.get('buttons')) is not list for p in (poll, ready)):
        return False
    buttons = list(poll['buttons'])
    matches = [i for i, b in enumerate(buttons) if type(b) is dict and b.get('skill') == skill]
    if len(matches) != 1:
        return False
    i = matches[0]
    cold = buttons[i]
    if (not valid_skill(cold['skill']) or cold.get('ready') is not False
            or cold != dict(skill=skill, reason='cooldown', ready=False)):
        return False
    buttons[i] = dict(skill=skill, reason='available', ready=True)
    if (ready['buttons'] != buttons or ready['buttons'][i]['ready'] is not True
            or not valid_skill(ready['buttons'][i]['skill'])):
        return False
    # Compare all other fields with the ordinary strict checkpoint validator.
    # Keep the raw first sample intact for offline audit.
    released = dict(row, battle=dict(row['battle'], input=dict(poll, buttons=buttons)))
    return stable(dict(first, **{owner: released}), second)['status'] == 'PASS'


def end_confirmed(before, after):
    """Compatibility entry point for the one-shot paired end-turn command."""
    return action_confirmed(before, after, dict(kind='endturn'))


def ability_confirmed(before, after, expected):
    """Audit an exact skill request. Never treat an observed slot as permission to act."""
    if not ability(expected):
        return dict(scope='battle_player_receipt', status='INCONCLUSIVE', reason='invalid_expectation',
                    compared_turns=0)
    return action_confirmed(before, after, expected)


def action_confirmed(before, after, expected):
    """Audit one player decision. The most recent native application may already be AI."""
    first, last = compare(before), compare(after)
    for status in ('FAIL', 'INCONCLUSIVE'):
        for point in (first, last):
            if point['status'] == status:
                return point

    def stop(why, status='FAIL'):
        return dict(last, status=status, reason=why, compared_turns=0)

    end = expected == {'kind': 'endturn'}
    if not end and not ability(expected):
        return stop('invalid_expectation', 'INCONCLUSIVE')
    if 'player_base' not in first or 'player_base' not in last or end and not end_request(before):
        return stop('missing_player_receipt', 'INCONCLUSIVE')
    if last['battle_id'] != first['battle_id']:
        return stop('battle_changed', 'INCONCLUSIVE')
    if last['applied'] == first['applied']:
        return stop('end_turn_not_applied' if end else 'ability_not_applied', 'INCONCLUSIVE')
    if (last['applied'] != first['applied']+1 or last['player_base'] != first['player_base']
            or last['native_applies'] <= first['native_applies']):
        return stop('unexpected_action_count')
    decision = dict(expected, owner=first['owner'], actor=first['actor'], turn=first['turn'],
                    applied=first['applied']+1)
    if last['last_player'] != decision:
        return stop('unexpected_player_action')
    if not end:
        for side in SIDES:
            poll = before[side]['battle']['input']
            if not slot_known(poll, expected['skill']):
                return stop('unconfirmed_ability_slot', 'INCONCLUSIVE')
    if last['native_applies'] == first['native_applies']+1:
        if not native_matches(after['host']['battle']['last_apply'], decision):
            return stop('unexpected_native_application')
    for side in SIDES:
        if last[side+'_sent'] != first[side+'_sent'] + int(first['owner'] == side):
            return stop('unexpected_sender')
        prior = before[side]['battle']['input']
        current = after[side]['battle']
        if current['last_player']['request'] != prior['request']:
            return stop('unexpected_player_request')
        if current['input']['frame'] <= prior['frame']:
            return stop('stale_poll', 'INCONCLUSIVE')
        if (current['input']['request'] <= prior['request'] or last['turn'] < first['turn']
                or end and last['turn'] == first['turn']):
            return stop('no_new_player_turn' if end else 'no_new_player_request', 'INCONCLUSIVE')
    if end:
        return dict(last, reason='end_turn_synchronized')
    advanced = last['turn'] > first['turn']
    if not advanced:
        # These observations are captured at the turn boundary, not per action.
        for k in ('rng_hash', 'state_hash', 'queue_depth'):
            if before['host'][k] != after['host'][k]:
                return stop('changed_turn_boundary')
    return dict(last, scope='battle_player_receipt', reason='ability_applied_both',
                next_boundary='agreed' if advanced else 'not_observed', compared_turns=int(advanced))


def agreed(summary):
    """Require a current successful check with two fresh samples, not a cached earlier success."""
    saved = summary.get('last_agreed')
    checks = summary.get('battle_checks')
    if type(saved) is not dict or type(checks) is not list or not checks:
        raise ValueError
    pair, event = saved.get('readings'), saved.get('event')
    if (type(pair) is not list or len(pair) != 2 or type(event) is not dict
            or event.get('status') != 'PASS' or checks[-1] != event):
        raise ValueError
    result = stable(*pair)
    if result['status'] == 'PASS':
        for key in ('battle_id', 'turn', 'actor', 'owner', 'applied', 'host_sent', 'guest_sent'):
            if type(event.get(key)) is not type(result[key]) or event[key] != result[key]:
                raise ValueError
    return result, pair


def gameplay_intact(summary):
    """A clean two-phase shutdown seals writes even on a healthy round."""
    if summary.get('writes_frozen') is False:
        return True
    diagnostics = summary.get('diagnostics')
    return (summary.get('writes_frozen') is True and summary.get('continuous') is True
            and summary.get('gameplay_frozen_before_close') is False
            and summary.get('local_clean_exit') is True and summary.get('local_campaign_bytes_unchanged') is True
            and summary.get('status') == 'PASS' and type(summary.get('ended')) is str and bool(summary['ended'])
            and not summary.get('action_error') and not summary.get('first_divergence')
            and type(diagnostics) is dict and not first_fault(summary)
            and all(type(diagnostics.get(s)) is dict and all(diagnostics[s].get(k) is False
                    for k in ('unavailable', 'frozen', 'halted', 'mismatch', 'aborted')) for s in SIDES))


def audit(before, after, expected):
    """Two station reports, before and after one decision. No game access."""
    if (not number(before.get('generation')) or not before['generation']
            or not digest(before.get('kit_commit'), 40)
            or not all(type(before.get(k)) is str and before[k] for k in ('started', 'mode'))
            or any(type(before[k]) is not type(after.get(k)) or before[k] != after[k]
                   for k in ('started', 'generation', 'kit_commit', 'mode'))):
        raise ValueError
    if expected != {'kind': 'endturn'} and not ability(expected):
        raise ValueError
    for summary in (before, after):
        fault = first_fault(summary)
        if fault or summary.get('first_divergence') or summary.get('status') == 'FAIL':
            return dict(scope='battle_player_receipt', status='FAIL',
                        reason=fault or 'station_failed', compared_turns=0)
    first, last = agreed(before), agreed(after)
    for status in ('FAIL', 'INCONCLUSIVE'):
        for result, _ in (first, last):
            if result['status'] == status:
                return result
    # The two sample windows must not overlap.
    if any(last[1][0][s]['battle']['input']['frame'] <= first[1][1][s]['battle']['input']['frame']
           for s in SIDES):
        return dict(scope='battle_player_receipt', status='INCONCLUSIVE', reason='stale_poll', compared_turns=0)
    result = action_confirmed(first[1][-1], last[1][-1], expected)
    if result['status'] == 'PASS' and any(not gameplay_intact(s) or s.get('action_error')
                                          for s in (before, after)):
        return dict(scope='battle_player_receipt', status='INCONCLUSIVE', reason='station_frozen', compared_turns=0)
    return result


def observation(summary):
    """Re-evaluate just the last read-only ability check preserved in this round."""
    packet, checks = summary.get('last_observation'), summary.get('battle_checks')
    if type(packet) is not dict or type(checks) is not list:
        raise ValueError
    fault = first_fault(summary)
    if fault or summary.get('first_divergence') or summary.get('status') == 'FAIL':
        return dict(scope='battle_player_receipt', status='FAIL',
                    reason=fault or 'station_failed', compared_turns=0)

    def window(name):
        saved = packet.get(name)
        if type(saved) is not dict or type(saved.get('event')) is not dict:
            raise ValueError
        event = saved['event']
        if checks.count(event) != 1:
            raise ValueError
        return dict(summary, battle_checks=checks[:checks.index(event)+1], last_agreed=saved), event

    first, start = window('before')
    second, end = window('after')
    marker = start.get('action_point')
    i, j = checks.index(start), checks.index(end)
    if (not digest(marker) or marker != end.get('observation_from') or i >= j
            or any(type(c) is not dict or c.get('status') != 'INCONCLUSIVE' for c in checks[i+1:j])
            or any(type(c) is not dict or 'observation_from' in c for c in checks[j+1:])
            or not ability(end.get('expected'))):
        raise ValueError
    result = audit(first, second, end['expected'])
    if result['status'] == 'PASS':
        # The pre-label format used this same packet for both command paths.
        # Missing commands alone never establish that a person acted.
        commands = [c for c in summary.get('commands', []) if c.get('command') == 'battle confirm'
                    and c.get('action_evidence', {}).get('before', {}).get('event', {}).get('action_point') == marker]
        source = end.get('observation_source')
        origin = 'unknown'
        if len(commands) == 1 and source in (None, 'driver'):
            c = commands[0]
            if (c.get('dispatched') is True and c.get('synchronized') is True and c.get('result') == 'success'
                    and c.get('side') == start['owner'] and c.get('receipt') == result['last_player']
                    and c.get('expected') == end['expected']
                    and all(c['action_evidence'].get(k) == packet[k] for k in ('before', 'after'))):
                origin = 'driver'
        elif not commands and source == 'external':
            origin = 'external'
        result['observation_source'] = origin
    return result


def selection_audit(summary, command=None):
    """Replay a specific preview or the most recent preview, including its station receipt."""
    fault = first_fault(summary)
    if fault or summary.get('first_divergence') or summary.get('status') == 'FAIL':
        return dict(scope='battle_preview', status='FAIL', reason=fault or 'station_failed', compared_turns=0)
    if not gameplay_intact(summary) or summary.get('action_error'):
        return dict(scope='battle_preview', status='INCONCLUSIVE', reason='station_frozen', compared_turns=0)
    selections = [e for e in summary['commands'] if e.get('command') == 'battle select']
    if not selections:
        raise ValueError
    if command is None:
        command = selections[-1]
    packet = command['preview_evidence']
    checks = summary['battle_checks']
    windows = []
    for name in ('before', 'after'):
        saved = packet[name]
        event = saved['event']
        if type(checks) is not list or checks.count(event) != 1:
            raise ValueError
        index = checks.index(event)
        result, pair = agreed(dict(last_agreed=saved, battle_checks=checks[:index+1]))
        if result['status'] != 'PASS':
            return result
        windows.append((index, event, pair))
    (i, start, before), (j, end, after) = windows
    marker = start['select_point']
    skill = end['selected_skill']
    expected = selection_request(before[-1], skill)
    params = command['parameters']
    if (not expected or type(params) is not dict or params != expected
            or any(type(params[k]) is not type(v) for k, v in expected.items())
            or not digest(marker) or marker != end['selection_from'] or j != i+1
            or command['side'] != start['owner'] or command['battle_id'] != start['battle_id']
            or command['result'] != 'success' or command['dispatched'] is not True
            or command['reason'] != 'skill_preview_observed' or command['preview_confirmed'] is not True
            or command.get('synchronized') or command.get('confirmation_dispatched') is not False
            or sum(e.get('side') == command['side'] and e.get('battle_id') == command['battle_id']
                   and e['parameters'].get('request') == params['request'] for e in selections) != 1):
        raise ValueError
    if 'cooldown' in packet or 'cooldown_rechecked' in end:
        if (end.get('cooldown_rechecked') is not True or 'cooldown' not in packet
                or not cooldown_released(before[-1], packet['cooldown'], after[0], skill)):
            raise ValueError
    for sample in after:
        result = selection_confirmed(before[-1], sample, skill)
        if result['status'] != 'PASS':
            return result
    return result


def target_audit(summary, command=None, *, terminal=None):
    """Bind an actual native ability to its own preceding successful preview."""
    commands = summary['commands']
    if command is None:
        matches = [e for e in commands if e.get('command') == 'battle confirm']
        if not matches:
            raise ValueError
        command = matches[-1]
    if commands.count(command) != 1 or command.get('command') != 'battle confirm':
        raise ValueError
    i = commands.index(command)
    if not i or commands[i-1].get('command') != 'battle select':
        raise ValueError
    previous = commands[i-1]
    proof = selection_audit(summary, previous)
    if proof['status'] != 'PASS':
        return proof
    packet = command['action_evidence']
    checks = summary['battle_checks']
    start = packet['before']['event']
    if checks.count(start) != 1 or not digest(start['confirm_point']):
        raise ValueError
    pos = checks.index(start)
    check, readings = agreed(dict(last_agreed=packet['before'], battle_checks=checks[:pos+1]))
    if check['status'] != 'PASS':
        return check
    before = readings[-1]
    preview = previous['preview_evidence']['after']
    prior = preview['event']
    skill = prior['selected_skill']
    if (checks.index(prior) >= pos or not valid_skill(start['confirm_skill']) or start['confirm_skill'] != skill
            or command['confirm_from'] != start['confirm_from'] or start['confirm_from'] != prior['selection_from']
            or command['side'] != start['owner'] or command['side'] != previous['side']
            or command['battle_id'] != start['battle_id'] or command['battle_id'] != previous['battle_id']
            or command['result'] != 'success' or command['reason'] != 'ability_applied'
            or command['dispatched'] is not True or command['confirmation_dispatched'] is not False
            or command['synchronized'] is not True):
        raise ValueError
    params = command['parameters']
    goal = {k: params[k] for k in ('mode', 'x', 'y')}
    want = target_request(before, skill, goal)
    if (not want or want != params or any(type(params[k]) is not type(v) for k, v in want.items())
            or previous['parameters'] != {k: v for k, v in want.items() if k not in goal}
            or start['targets'] != target_options(before, skill)
            or sum(e.get('command') == 'battle confirm' and e.get('confirm_from') == command['confirm_from']
                   for e in commands) != 1):
        raise ValueError
    # The same poll may have completed a button cooldown since selection.
    # Revalidate the original pre-selection checkpoint, including both peers.
    for r in readings:
        result = selection_confirmed(previous['preview_evidence']['before']['readings'][-1], r, skill)
        if result['status'] != 'PASS':
            return result
        if any(r[s]['battle']['input']['frame'] <= preview['readings'][-1][s]['battle']['input']['frame']
               for s in SIDES):
            raise ValueError
    expected = command['expected']
    if not ability(expected) or not applied_point(before[start['owner']]['battle']['input']['legal_targets'],
                                                 goal, expected):
        raise ValueError
    if command.get('returned') is True:
        following = commands[i+1:]
        if (terminal is None or 'after' in packet or terminal['expected'] != expected
                or packet['before'] != terminal['before'] or not number(terminal.get('level_count', 0), 4)
                or len(following) != terminal.get('level_count', 0)
                or any(e['command'] != 'level select' or e['battle_id'] != command['battle_id']
                       or e['level_confirmed'] is not True for e in following)):
            raise ValueError
        return dict(scope='battle_target', status='PASS', reason='terminal_target_bound', compared_turns=0)
    after = packet['after']
    end = after['event']
    if (checks.count(end) != 1 or checks.index(end) <= pos or end['observation_from'] != start['action_point']
            or not digest(start['action_point']) or end['expected'] != expected):
        raise ValueError
    result, pairs = agreed(dict(last_agreed=after, battle_checks=checks[:checks.index(end)+1]))
    if result['status'] != 'PASS':
        return result
    for r in pairs:
        result = ability_confirmed(before, r, expected)
        if result['status'] != 'PASS':
            return result
    if (result['last_player'] != command['receipt'] or result['turn'] != command['next_turn']
            or any(end.get(k) != v for k, v in result.items())):
        raise ValueError
    return result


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
    parser.add_argument('--expect', type=Path, help='Strict JSON action file. Requires two fresh paired reports.')
    parser.add_argument('--last-observation', action='store_true', help='Recheck a saved verify-action result.')
    parser.add_argument('--last-policy', action='store_true', help='Recompute the last autonomous battle and return.')
    parser.add_argument('--last-return', action='store_true', help='Recheck the last joint map return offline.')
    parser.add_argument('--last-target', action='store_true', help='Recheck the last nonterminal target command.')
    parser.add_argument('--last-selection', action='store_true', help='Recheck the last paired preview.')
    args = parser.parse_args()
    try:
        first = load(args.summary)
        if args.last_policy:
            if (args.repeat or args.expect or args.last_target or args.last_observation
                    or args.last_return or args.last_selection):
                raise ValueError
            if __package__:
                from . import policy_replay
            else:
                import policy_replay
            report = policy_replay.audit(first)
            summaries = []
        elif args.last_target:
            if args.repeat or args.expect or args.last_observation or args.last_return or args.last_selection:
                raise ValueError
            summaries = [first]
            report = target_audit(first)
        elif args.last_selection:
            if args.repeat or args.expect or args.last_observation or args.last_return:
                raise ValueError
            summaries = [first]
            report = selection_audit(first)
        elif args.last_return:
            if args.repeat or args.expect or args.last_observation:
                raise ValueError
            if __package__:
                from . import battle_return
            else:
                import battle_return
            report = battle_return.audit(first)
            summaries = []  # audit checks both the saved window and the enclosing round for faults.
        elif args.last_observation:
            if args.repeat or args.expect:
                raise ValueError
            summaries = [first]
            report = observation(first)
        elif args.expect:
            if not args.repeat:
                raise ValueError
            second = load(args.repeat)
            summaries = [first, second]
            report = audit(first, second, load(args.expect))
        elif args.repeat:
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
            if not gameplay_intact(summary) and report['status'] != 'FAIL':
                report = dict(scope='battle_input', status='INCONCLUSIVE', reason='station_frozen', compared_turns=0)
    except (KeyError, OSError, ValueError, TypeError, AttributeError, RecursionError):
        report = dict(scope='battle_policy' if args.last_policy else 'battle_return' if args.last_return else 'battle_input',
                      status='INCONCLUSIVE', reason='invalid_summary', compared_turns=0)
    if args.last_observation:
        report.setdefault('observation_source', 'unknown')
    print(json.dumps(report, separators=(',', ':'), allow_nan=False))
    return {'PASS': 0, 'FAIL': 1, 'INCONCLUSIVE': 2}[report['status']]


if __name__ == '__main__':
    raise SystemExit(main())
