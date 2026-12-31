"""Bind optional upgrade clicks to the just-ended paired battle and original return."""
import time

if __package__:
    from . import battle_return as end, battle_sync as sync, lab
else:
    import battle_return as end
    import battle_sync as sync
    import lab

SIDES = sync.SIDES
require = end.require
measured = end.measured
same = end.same


def session(side, state):
    pair = state['pair']
    require(state['role'] == side and state['stage'] == 'adventure' and state['connected'] is True
            and pair['hosting'] is (side == 'host') and pair['ready'] is True and pair['matched'] is True
            and pair['frozen'] is False and state['halted'] is False and state['diverged'] is False,
            'level_session_changed')


def receipt(side, state, battle, expected):
    session(side, state)
    measured(state['controllable'] is True and state['switching'] is False
             and state['scene'] in ('LevelUp', 'Map') and type(state.get('level')) is dict,
             'missing_level_screen')
    v = state['level']
    require(v['battle_id'] == battle and same(v['last'], expected), 'level_receipt_mismatch')
    return v


def offer(side, state, battle, entry, expected):
    v = receipt(side, state, battle, expected)
    measured(state['scene'] == 'LevelUp' and v['observed'] is True and v['reason'] == 'observed'
             and 'previous' in state and 'entry' in state, 'missing_level_offer')
    require(same(state['entry'], entry) and state['previous']['battle_id'] == battle, 'level_entry_mismatch')
    current = v['offer']
    measured(sync.number(v['frame'], 2**32-2) and sync.number(current['request'], v['frame'])
             and current['request'] and current['owner'] in SIDES and sync.digest(current['subject'], 32)
             and sync.digest(current['offer_tag'], 32), 'invalid_level_offer')
    if expected:
        require(current['request'] > expected['request'], 'reused_level_choice')
    return current


def plan(packet, readings, steps):
    """Use the first ready original button in the same ordered offer on both PCs."""
    measured(type(readings) is list and len(readings) == 2 and len(steps) < 4, 'level_choice_limit')
    battle = packet['before']['event']['battle_id']
    offers = {}
    for side in SIDES:
        expected = steps[-1]['level_receipts'][side] if steps else None
        first, second = (row[side] for row in readings)
        a, b = (offer(side, s, battle, packet['entry'], expected) for s in (first, second))
        measured(second['level']['frame'] > first['level']['frame'], 'stale_level_frame')
        require(same(a, b) and same(first['previous'], second['previous']), 'level_offer_changed')
        offers[side] = b
    h, g = offers['host'], offers['guest']
    require(all(same(h[k], g[k]) for k in ('offer_tag', 'subject', 'owner')), 'level_offer_mismatch')
    side = h['owner']
    members = packet['selected']
    tags = [c['tag'] for s in SIDES for c in members[s]]
    require(len(set(tags)) == 4 and all(len(members[s]) == 2 for s in SIDES)
            and h['subject'] in [c['tag'] for c in members[side]], 'wrong_level_subject')
    require(all(e['level_receipts'][side]['subject'] != h['subject'] for e in steps),
            'repeated_level_subject')
    measured(all(type(p['choices']) is list and 1 <= len(p['choices']) <= 8 for p in offers.values()),
             'invalid_level_options')
    require(len(h['choices']) == len(g['choices']), 'level_option_count')
    ready = []
    for i, (left, right) in enumerate(zip(h['choices'], g['choices'], strict=True)):
        for c in (left, right):
            measured(sync.number(c['type'], 255) and c['reason'] in (
                'available', 'blocked', 'disabled', 'cooldown', 'unsupported_trigger', 'unbound_button')
                and c['ready'] is (c['reason'] == 'available'), 'invalid_level_button')
        require(left['type'] == right['type'], 'level_option_type')
        if left['ready'] and right['ready']:
            ready.append(i)
    measured(ready, 'no_ready_level_choice')
    index = ready[0]
    args = dict(index=index, sequence=len(steps), frame=readings[-1][side]['level']['frame'],
                request=offers[side]['request'])
    wanted = {s: dict(owner=side, subject=h['subject'], offer_tag=h['offer_tag'], request=offers[s]['request'],
                      index=index, sequence=len(steps)+1) for s in SIDES}
    return side, args, wanted


def gate(packet, proof, steps):
    """Compare the terminal action, trace, offers and owners before issuing a command."""
    readings = proof['readings']
    side, params, wanted = plan(packet, readings, steps)
    states = {s: readings[-1][s]['previous'] for s in SIDES}
    checkpoint = end.verify(packet['before']['readings'][-1], packet['entry'], states,
                            proof['diagnostics'], packet['expected'], upgrading=True)
    if steps:
        prior = steps[-1]['level_evidence']
        require(same(prior['checkpoint'], checkpoint) and all(
            same(states[s], prior['readings'][-1][s]['previous']) for s in SIDES), 'level_trace_changed')
    for s in SIDES:
        latest = proof['diagnostics'][s]['latest']
        current = readings[-1][s]
        expected = steps[-1]['level_receipts'][s] if steps else None
        actual = offer(s, latest, checkpoint['battle_id'], packet['entry'], expected)
        require(same(actual, current['level']['offer']) and same(latest['previous'], states[s])
                and latest['level']['frame'] >= current['level']['frame'], 'level_offer_changed')
    return side, params, wanted, checkpoint


def replay(packet, steps):
    """Require the entire sequence, including the final paired receipt on both map updates."""
    measured(same(packet.get('level_count', 0), len(steps)) and len(steps) <= 4, 'missing_level_command')
    if not steps:
        require(all((row[s]['state'].get('level') or {}).get('last') is None
                    for row in packet['readings'] for s in SIDES), 'unattributed_level_receipt')
        return
    battle = packet['before']['event']['battle_id']
    for i, event in enumerate(steps):
        proof = event['level_evidence']
        side, params, wanted, checkpoint = gate(packet, proof, steps[:i])
        require(event['battle_id'] == battle and event['command'] == 'level select'
                and event['side'] == side and event['result'] == 'success' and event['dispatched'] is True
                and event.get('confirmation_dispatched') is False and event['reason'] == 'level_choice_observed'
                and event['selection'] == 'first_ready_upgrade' and event['level_confirmed'] is True
                and same(event['parameters'], params) and same(event['level_receipts'], wanted)
                and same(proof['checkpoint'], checkpoint), 'wrong_level_command')
    for s in SIDES:
        combat = packet['diagnostics'][s]['trace']['combat']
        require(combat['action_receipt'] == checkpoint['action_receipt']
                and same(combat['generation'], checkpoint['generation']), 'level_trace_changed')
        for row in packet['readings']:
            state = row[s]['state']
            v = receipt(s, state, battle, wanted[s])
            require(state['scene'] == 'Map' and v['observed'] is False and not v.get('offer') and
                    same(row[s]['map']['previous'], proof['readings'][-1][s]['previous']),
                    'level_return_mismatch')


def steps_for(commands, battle):
    return [e for e in commands if e.get('battle_id') == battle and e['command'] == 'level select']


def wait_pair(driver, battle, until, interrupted, wanted=None):
    """A native callback may arrive on one side before the other. Never re-send."""
    issue = 'missing_level_receipt' if wanted else 'missing_level_offer'
    while time.monotonic() < until:
        measured(not interrupted(), 'policy_interrupted')
        replies = driver.both()
        require(all(v.get('dispatched') is False for v in replies.values()), 'unexpected_dispatch')
        pair = {s: replies[s]['state'] for s in SIDES}
        valid = True
        for side, state in pair.items():
            session(side, state)
            if state['scene'] not in ('Map', 'LevelUp') or state['controllable'] is not True or state['switching']:
                valid = False
                continue
            v = state.get('level')
            if not v:
                valid = False
                continue
            require(v['battle_id'] == battle, 'level_entry_mismatch')
            if wanted:
                last = v['last']
                if not last or last.get('sequence') == wanted[side]['sequence']-1:
                    valid = False
                    continue
                require(same(last, wanted[side]), 'level_receipt_mismatch')
            else:
                require(state['scene'] == 'LevelUp', 'unexpected_level_exit')
                if v.get('observed') is not True:
                    issue = 'level_' + v['reason'] if v.get('reason') else 'missing_level_offer'
                    valid = False
        if valid and time.monotonic() < until:
            return pair
        time.sleep(.08)
    raise lab.Stop(issue, 'INCONCLUSIVE')


def advance(driver, prior, expected, boundary, until, interrupted):
    """Only reached from an opted-in strategy after both games show LevelUp."""
    battle = prior['event']['battle_id']
    packet = dict(before=prior, entry=driver.entry, selected=driver.selected, expected=expected)
    steps = []
    while True:
        measured(len(steps) < 4, 'level_choice_limit')
        proof = dict(readings=[])
        driver.pending_level = proof
        for _ in range(2):
            proof['readings'].append(wait_pair(driver, battle, until, interrupted))
        proof['diagnostics'] = driver.diagnostics()
        side, params, wanted, point = gate(packet, proof, steps)
        proof['checkpoint'] = point
        require(point['turn'] >= boundary and not driver.frozen, 'level_checkpoint_changed')
        measured(time.monotonic() < until, 'level_gate_timeout')
        measured(not interrupted(), 'policy_interrupted')
        driver._level = (side, params, proof)
        reply = driver.call(side, 'level select', **params)
        event = driver.events[-1]
        require(reply['reason'] == 'level_choice_observed' and not event['confirmation_dispatched']
                and not driver.frozen, 'unconfirmed_level_click')
        after = wait_pair(driver, battle, time.monotonic()+10, interrupted, wanted)
        event.update(level_confirmed=True, level_receipts={s: after[s]['level']['last'] for s in SIDES})
        steps.append(event)
        driver.pending_level = None
        driver.save(driver)
        # The next transition starts only after both native callbacks returned.
        until = time.monotonic()+10
        while len({s['scene'] for s in after.values()}) != 1 or any(
                s['scene'] == 'LevelUp' and s['level']['observed'] is not True for s in after.values()):
            after = wait_pair(driver, battle, until, interrupted, wanted)
        if after['host']['scene'] == 'Map':
            return until
