"""Validate one map return against the paired station's trace and the last observed player input."""
import json

if __package__:
    from . import battle_sync as sync, lab
else:
    import battle_sync as sync
    import lab


def measured(ok, reason):
    lab.check(ok, reason, 'INCONCLUSIVE')


def require(ok, reason):
    lab.check(ok, reason, 'FAIL')


def checked(result):
    lab.check(result['status'] == 'PASS', result['reason'], result['status'])
    return result


def terminal(side, state, diagnostic, entry, point, upgrading=False):
    measured(type(diagnostic) is dict and not diagnostic.get('unavailable'), 'missing_trace')
    trace = diagnostic.get('trace')
    measured(type(trace) is dict and trace.get('source') == 'open', 'missing_trace')
    measured(all(diagnostic.get(k) is False for k in ('halted', 'mismatch', 'aborted'))
             and 'first_fault' in trace and trace['first_fault'] is None, 'incomplete_trace')
    measured(diagnostic.get('frozen') is False and trace.get('backlog') is False
             and trace.get('partial') is False and sync.number(trace.get('oversized'))
             and trace['oversized'] == 0, 'incomplete_trace')
    evidence = trace.get('combat')
    measured(type(evidence) is dict and evidence.get('entered') is True, 'missing_combat_record')
    require(evidence.get('host') is (side == 'host'), 'wrong_trace_role')
    measured(all(sync.number(evidence.get(k)) for k in
                 ('node', 'type', 'turns', 'agreed', 'sent', 'received', 'native_applies'))
             and sync.number(evidence.get('generation'), 2**64-2) and evidence['generation']
             and sync.digest(evidence.get('battle_id')), 'unknown_combat_record')
    require((evidence['node'], evidence['type']) == (entry['index'], entry['type'])
            and evidence['battle_id'] == point['battle_id'], 'unexpected_trace_entry')
    label = 'action_receipt' if upgrading else 'receipt'
    measured('issue' in evidence and evidence['issue'] is None and all(evidence.get(key) is True for key in
             ('control_checked', 'barrier_open')) and evidence.get('returned') is (not upgrading)
             and evidence.get('complete') is (not upgrading)
             and evidence.get('pending') is False and evidence['turns'] == evidence['agreed']
             and evidence['turns'] > 0 and sync.digest(evidence.get(label), 32),
             'unconfirmed_level_checkpoint' if upgrading else 'unconfirmed_return_checkpoint')

    measured(type(state) is dict and sync.digest(state.get('battle_id'))
             and sync.number(state.get('turn')) and sync.number(state.get('count'), 254)
             and state['count'] and sync.number(state.get('native_applies')), 'missing_final_boundary')
    require(state['battle_id'] == point['battle_id'] and state['turn'] >= point['turn']
            and state['turn']+1 == evidence['turns'], 'unexpected_final_boundary')
    require(state['native_applies'] >= point['native_applies'] and
            state['native_applies'] == evidence['native_applies'], 'native_application_count')
    counters = state.get('actions')
    measured(type(counters) is dict and all(sync.number(counters.get(k)) for k in ('sent', 'applied', 'pending'))
             and counters['pending'] == 0 and counters.get('outstanding') is False, 'unsettled_actions')
    measured(sync.number(state.get('player_base')), 'missing_player_base')
    require(counters['sent'] >= point[side+'_sent'] and counters['applied'] >= point['applied']
            and state.get('player_base') == point['player_base'], 'action_counter_rewind')
    measured(sync.receipt(state, state['turn']), 'missing_native_receipt')
    player = sync.player(state, state['turn'], counters['applied'])
    measured(player is not False, 'missing_player_receipt')
    return evidence, counters, player


def verify(before, entry, states, diagnostics, expected=None, *, upgrading=False):
    """Both final counters are session-wide. Only trace counts are for this encounter."""
    fault = sync.first_fault(dict(diagnostics=diagnostics))
    require(not fault, fault)
    point = checked(sync.compare(before))
    measured('player_base' in point, 'missing_player_base')
    sides = sync.SIDES
    rows = [terminal(s, states.get(s), diagnostics.get(s), entry, point, upgrading) for s in sides]
    (h, a, player), (g, b, other) = rows
    require(h['generation'] == g['generation'], 'return_generation_mismatch')
    require(h['turns'] == g['turns'], 'return_turn_count')
    require(h['sent'] == g['received'] and g['sent'] == h['received'], 'trace_action_mismatch')
    if upgrading:
        require(h['action_receipt'] == g['action_receipt'], 'action_trace_mismatch')
    else:
        require(h['receipt'] == g['receipt'], 'combat_receipt_mismatch')
    require(a['applied'] == b['applied'] == a['sent'] + b['sent'], 'final_application_mismatch')
    require(player == other and all(states['host'][k] == states['guest'][k]
            for k in ('turn', 'count', 'native_applies', 'last_apply')), 'final_receipt_mismatch')
    require(a['sent'] >= h['sent'] and b['sent'] >= g['sent'], 'sent_counter_rewind')
    decisions = h['sent']+g['sent']
    measured(a['applied']-point['player_base'] == decisions, 'unattributed_applications')
    for side, (trace, counts, _) in zip(sides, rows, strict=True):
        delta = counts['sent'] - point[side+'_sent']
        had_player = point['last_player'] and point['last_player']['owner'] == side
        require(trace['sent'] >= delta + int(bool(had_player)), 'trace_sender_mismatch')
        if player and player['owner'] == side and a['applied'] > point['applied']:
            require(delta > 0, 'unexpected_sender')
    if a['applied'] == point['applied']:
        require(player == point['last_player'] and all(
            states[side]['last_player'] == before[side]['battle']['last_player'] for side in sides),
            'player_receipt_changed')
    else:
        require(h['native_applies'] - point['native_applies'] >= a['applied'] - point['applied']
                and player['turn'] >= point['turn'], 'unexpected_action_count')
    if expected is not None:
        measured(expected == {'kind': 'endturn'} or sync.ability(expected), 'invalid_expectation')
        end = expected['kind'] == 'endturn'
        measured(not end or sync.end_request(before), 'unconfirmed_end_button')
        require(a['applied'] == point['applied']+1 and h['native_applies'] > point['native_applies'],
                'unexpected_action_count')
        want = dict(expected, owner=point['owner'], actor=point['actor'], turn=point['turn'], applied=a['applied'])
        require(player == want, 'unexpected_player_action')
        for side, (_, counts, _) in zip(sides, rows, strict=True):
            prior = before[side]['battle']['input']
            require(counts['sent'] == point[side+'_sent'] + int(point['owner'] == side), 'unexpected_sender')
            require(states[side]['last_player']['request'] == prior['request'], 'unexpected_player_request')
            if not end:
                measured(sync.slot_known(prior, expected['skill']), 'unconfirmed_ability_slot')
        if h['native_applies'] == point['native_applies']+1:
            require(sync.native_matches(states['host']['last_apply'], want), 'unexpected_native_application')
    if upgrading:
        measured(expected is not None, 'unbound_level_action')
        return dict(scope='before_upgrade', battle_id=point['battle_id'], turn=h['turns']-1,
                    last_player=player, applied=a['applied'], host_actions=h['sent'], guest_actions=g['sent'],
                    generation=h['generation'], action_receipt=h['action_receipt'], returned=False)
    both = bool(h['sent'] and g['sent'])
    return dict(scope='battle_return', status='PASS' if both else 'INCONCLUSIVE',
                reason='common_map_return' if both else 'direction_not_exercised',
                battle_id=point['battle_id'], turn=h['turns']-1, compared_turns=h['turns'],
                last_player=player, applied=a['applied'], host_actions=h['sent'], guest_actions=g['sent'],
                node=h['node'], generation=h['generation']+1, confirmed_expected=expected is not None,
                returned=True, outcome='unknown', settlement='NOT_RUN')


def joint_edges(views):
    """Compare destinations, not local button readiness. Old kits only knew combat edges."""
    maps = [views[side]['map'] for side in sync.SIDES]
    host, guest = (lab.map_edges(m) for m in maps)
    measured(('direct_count' in maps[0]) == ('direct_count' in maps[1]), 'mixed_map_evidence')
    require(host.keys() == guest.keys(), 'joint_map_edges_mismatch')
    return {k: (host[k], guest[k]) for k in host}


def stable_edges(readings):
    # A legacy encounter with an empty combat list says nothing about
    # outgoing non-combat edges. Never convert that into a terminal node.
    first, last = (joint_edges(pair) for pair in readings)
    require(first.keys() == last.keys(), 'map_edges_changed')
    complete = ['direct_count' in pair['host']['map'] for pair in readings]
    measured(complete[0] == complete[1], 'mixed_map_evidence')
    if not complete[0]:
        return None
    result = []
    for kind, node in sorted(first):
        before, after = first[kind, node], last[kind, node]
        measured(not any(r in ('wrong_map', 'bad_incoming', 'not_adjacent') for r in before+after),
                 'unconfirmed_adjacency')
        result.append(dict(index=node, type=kind, combat=5 <= kind <= 8,
                           host=after[0], guest=after[1], stable=before == after))
    return result


def map_boundary(origin, entry, key, views):
    measured(len(origin) == len(key) == 7 and sync.digest(origin[6], 32)
             and sync.digest(key[6], 32), 'missing_journey')
    require(all(key[i] == origin[i] for i in (0, 2, 3, 4, 6))
            and (entry['count'], entry['fingerprint']) == (origin[0], origin[4]),
            'journey_changed')
    require(key[1] == entry['index'] and key[1] != origin[1] and key[5] != origin[5], 'wrong_return_node')
    for side in sync.SIDES:
        s = views[side]['state']
        require(s.get('halted') is False and s.get('diverged') is False, 'battle_fault')


def confirm(packet, steps=()):
    prior = packet['before']
    checked(sync.stable(*prior['readings']))
    require(all(s.get('entry') == packet['entry'] for pair in prior['readings'] for s in pair.values()),
            'map_entry_changed')
    readings = packet['readings']
    measured(len(readings) == 2, 'missing_map_samples')
    for pair in readings:
        # Observed direct exits require the source node's native completion
        # flag, including the terminal case with zero outgoing edges.
        measured(all(pair[s]['map'].get('direct_status') == 'observed' for s in sync.SIDES),
                 'unconfirmed_completed_node')
    states = {s: readings[-1][s]['map'].get('previous') for s in sync.SIDES}
    for side in sync.SIDES:
        old = readings[0][side]['map'].get('previous')
        measured(old is not None and states[side] is not None, 'missing_final_boundary')
        require(old == states[side], 'final_receipt_changed')
    result = verify(prior['readings'][-1], packet['entry'], states, packet['diagnostics'], packet['expected'])
    if __package__:
        from . import level_choice
    else:
        import level_choice
    level_choice.replay(packet, steps)
    exits = stable_edges(readings)
    if exits is not None:
        result['direct_exits'] = exits
    if steps:
        result['level_choices'] = len(steps)
    return result


def same(left, right):
    """JSON exact equality, including scalar types (True is not 1)."""
    return json.dumps(left, sort_keys=True, allow_nan=False) == json.dumps(right, sort_keys=True, allow_nan=False)


def replay_maps(packet, checkpoint, direct):
    selected, choice, entry = packet['selected'], packet['choice'], packet['entry']
    measured(set(selected) == set(sync.SIDES) and all(
        len(selected[s]) == 2 and all(sync.digest(c['tag'], 32) for c in selected[s]) for s in sync.SIDES),
        'missing_selection')
    measured(choice['act'] in ('alley', 'desert', 'lab') and choice['preference'] in
             ('normal', 'hard', 'crazy', 'impossible') and sync.number(choice['round']), 'missing_route')
    origin, frames = packet['origin'], [0, 0]
    measured(len(origin) == 7 and all(sync.number(entry.get(k)) for k in ('count', 'index', 'type')),
             'missing_journey')
    measured(len(packet['entry_maps']) == len(packet['readings']) == 2, 'missing_map_samples')
    destination = params = None
    for i, pair in enumerate(packet['entry_maps'] + packet['readings']):
        for side in sync.SIDES:
            row = pair[side]
            state = row['state']
            station = state['pair']
            measured(row.get('dispatched') is False and row['map']['observed'] is True
                     and row['map']['party']['four'] is True and state['connected'] is True
                     and state['controllable'] is True and state['switching'] is False
                     and sync.number(state['starts']) and sync.number(row['map']['round'])
                     and station['matched'] is True and station['ready'] is True
                     and station['hosting'] is (side == 'host') and station['frozen'] is False,
                     'missing_map_samples')
            require(state['halted'] is False and state['diverged'] is False, 'battle_fault')
        key, fresh = checkpoint(pair, selected, choice)
        measured(all(a < b for a, b in zip(frames, fresh, strict=True)), 'stale_map_sample')
        frames = fresh
        if i < 2:
            require(same(key, origin), 'map_changed_before_entry')
            target = direct(pair)
            require(target == dict(at=key[1], node=entry['index'], type=entry['type']), 'map_entry_changed')
            params = dict(target, frame=frames[0])
        else:
            map_boundary(origin, entry, key, pair)
            if destination:
                require(key == destination, 'map_changed_during_comparison')
            destination = key
    stable_edges(packet['entry_maps'])
    return params


def replay_resolutions(command, terminal=None):
    """Recompute any intervening non-player boundaries recorded for this action."""
    packet = command.get('action_evidence', {})
    rows = packet.get('resolutions', [])
    measured(type(rows) is list and len(rows) <= 32, 'invalid_resolution_count')
    if not rows:
        return
    before = packet['before']['readings'][-1]
    last = before['host']['turn']
    expected = {'kind': 'endturn'} if command['command'] == 'battle end-turn' else command['expected']
    for row in rows:
        v = checked(sync.resolution(before, row['readings'], expected))
        require(same(row['event'], v) and v['turn'] > last, 'resolution_record_mismatch')
        last = v['turn']
    turn = terminal['turn'] if terminal else packet['after']['readings'][0]['host']['turn']
    require(sync.number(turn) and turn >= last, 'turn_counter_rewind')


def unique_requests(events):
    """Count identical JSON records once, excluding all versions of a conflicting request."""
    rows = {}
    invalid = False
    for event in events:
        side, request = event.get('side'), event.get('id')
        if side not in sync.SIDES or not sync.number(request, 2**64-1) or not request:
            invalid = True
            continue
        key = side, request
        prior = rows.setdefault(key, event)
        if prior is not event and prior is not None and not same(prior, event):
            rows[key] = None
    error = 'conflicting_request' if None in rows.values() else 'invalid_request_id' if invalid else None
    return [row for row in rows.values() if row is not None], error


def check_round(summary):
    fault = sync.first_fault(summary)
    require(not fault, fault)
    require(not summary.get('first_divergence') and summary.get('status') != 'FAIL', 'station_failed')
    measured(sync.gameplay_intact(summary) and not summary.get('action_error'), 'station_frozen')
    _, error = unique_requests(summary['commands'])
    require(not error, error)


def player_commands(summary, battle):
    return [e for e in summary['commands'] if e.get('battle_id') == battle
            and e['command'] in ('battle end-turn', 'battle confirm')]


def replay_end_turn(summary, command, terminal):
    """Recheck the original button, requested turn and both applications."""
    packet = command['action_evidence']
    i, start, rows = sync.bound(summary['battle_checks'], packet['before'])
    checked(start)
    params = sync.end_request(rows[-1])
    measured(params is not None, 'missing_end_button')
    require(command['side'] == start['owner'] and command['battle_id'] == start['battle_id']
            and command['reason'] == 'end_turn_observed' and same(command['parameters'], params)
            and command.get('confirmation_dispatched') is False, 'wrong_end_turn_command')
    if terminal is not None:
        require('after' not in packet and same(packet['before'], terminal['before'])
                and same(terminal['expected'], {'kind': 'endturn'}), 'wrong_final_end_turn')
        return
    j, result, after = sync.bound(summary['battle_checks'], packet['after'])
    checked(result)
    measured(j > i, 'stale_poll')
    for pair in after:
        v = checked(sync.end_confirmed(rows[-1], pair))
        require(same(command['receipt'], v['last_player']) and same(command['next_turn'], v['turn'])
                and all(same(packet['after']['event'].get(k), val) for k, val in v.items()),
                'wrong_end_turn_receipt')


def replay_action(summary, command, end):
    packet = summary['last_return_evidence'] if end else None
    if command['command'] == 'battle confirm':
        checked(sync.target_audit(summary, command, terminal=packet))
    else:
        replay_end_turn(summary, command, packet)
    replay_resolutions(command, end)


def replay_map(summary):
    """Check the map, terminal receipt and upgrades. Both callers replay every player command."""
    if __package__:
        from . import paired
    else:
        import paired
    packet = summary['last_return_evidence']
    binding = packet['binding']
    measured(sync.number(binding['generation']) and binding['generation']
             and sync.digest(binding['kit_commit'], 40) and type(binding['started']) is str
             and binding['started'] and binding['mode'] in ('fixture', 'two_real_steam')
             and all(same(binding[k], summary[k]) for k in ('generation', 'kit_commit', 'started', 'mode')),
             'invalid_round_evidence')
    if sync.number(summary.get('station_serial')) and summary['station_serial'] >= 12:
        measured(all('direct_count' in pair[side]['map'] and 'direct_other' in pair[side]['map']
                     for pair in packet['entry_maps'] + packet['readings'] for side in sync.SIDES),
                 'missing_map_edges')
    params = replay_maps(packet, paired.map_checkpoint, paired.direct_target)
    points = summary['battle_checks']
    i, point, readings = sync.bound(points, packet['before'], 'missing_input')
    checked(point)
    battle = point['battle_id']
    measured(not any(e.get('battle_id') == battle and e.get('status') == 'PASS' for e in points[i+1:]),
             'superseded_input')
    commands = [e for e in summary['commands'] if e.get('battle_id') == battle]
    split = next((i for i, c in enumerate(commands) if c['command'] == 'level select'), len(commands))
    commands, steps = commands[:split], commands[split:]
    if steps:
        require(all(e['command'] == 'level select' for e in steps) and
                same(summary['commands'][-len(steps)-1:], commands[-1:]+steps), 'level_command_order')
    measured(commands and commands[0]['command'] == 'map select' and commands[0]['side'] == 'host'
             and commands[0]['joint_entry'] is True and same(commands[0]['parameters'], params)
             and all(e['result'] == 'success' and e['dispatched'] is True for e in commands)
             and all(e['command'] == 'battle select' or
                     (e['command'] in ('battle end-turn', 'battle confirm') and e.get('synchronized') is True)
                     for e in commands[1:]),
             'missing_entry_command')
    applied = [c['receipt']['applied'] for c in commands[1:] if c['command'] != 'battle select']
    require(all(sync.number(n) for n in applied) and applied == sorted(set(applied)), 'receipt_order_mismatch')
    observed = [e['selection_from'] for e in points[:i+1] if e.get('battle_id') == battle
                and 'selection_from' in e and e['status'] == 'PASS']
    measured(observed == [e['preview_evidence']['before']['event']['select_point'] for e in commands[1:]
                          if e['command'] == 'battle select'], 'missing_preview_command')
    # target_audit binds the immediately preceding preview. Check unpaired previews here.
    for index, command in enumerate(commands[1:], 1):
        if command['command'] == 'battle select' and (
                index+1 == len(commands) or commands[index+1]['command'] != 'battle confirm'):
            checked(sync.selection_audit(summary, command))
    result = confirm(packet, steps)
    if packet['expected'] == {'kind': 'endturn'}:
        last = commands[-1]
        measured(len(commands) > 1 and last.get('returned') is True and last['side'] == point['owner']
                 and same(last['parameters'], sync.end_request(readings[-1]))
                 and same(last['receipt'], result['last_player']), 'missing_final_command')
    elif commands[-1]['command'] == 'battle confirm' and commands[-1].get('returned') is True:
        measured(same(commands[-1]['expected'], packet['expected'])
                 and same(commands[-1]['receipt'], result['last_player'])
                 and not any(e.get('returned') for e in commands[:-1]), 'missing_final_command')
    else:
        measured(not any(e.get('returned') for e in commands), 'unexpected_terminal_command')
    events = summary['battle_returns']
    measured(type(events) is list and events and sum(e['battle_id'] == battle for e in events) == 1,
             'missing_return_record')
    require(same(events[-1], packet['event']) and same({k: v for k, v in events[-1].items() if k != 'utc'},
                                                     result), 'return_report_mismatch')
    return dict(result, mode=binding['mode'], source='offline_replay')


def audit(summary):
    try:
        check_round(summary)
        result = replay_map(summary)
        commands = player_commands(summary, result['battle_id'])
        for command in commands:
            replay_action(summary, command, result if command.get('returned') is True else None)
        # Manual play can leave gaps in the command list, but an explicitly
        # automated step must be backed by the matching driver receipt.
        claimed = [r for r in summary.get('battle_policy', []) if r['battle_id'] == result['battle_id']
                   and r.get('synchronized') is True]
        if summary.get('scenario') == 'encounter':
            measured(len(claimed) == len(commands) == result['host_actions'] + result['guest_actions'],
                     'incomplete_encounter_commands')
        receipts = {c['receipt']['applied']: c for c in commands}
        for row in claimed:
            command = receipts.pop(row['receipt']['applied'], None)
            measured(command and command['side'] == row['owner'] and same(command['receipt'], row['receipt']),
                     'missing_policy_command')
        return result
    except lab.Stop as exc:
        status, reason = ('FAIL' if exc.status == 'FAIL' else 'INCONCLUSIVE'), str(exc)
    except (AttributeError, IndexError, KeyError, TypeError, ValueError, RecursionError):
        status, reason = 'INCONCLUSIVE', 'invalid_return_evidence'
    return dict(scope='battle_return', status=status, reason=reason, compared_turns=0)
