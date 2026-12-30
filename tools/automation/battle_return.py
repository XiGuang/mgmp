"""Validate one map return against the paired station's trace and the last observed player input."""
if __package__:
    from . import battle_sync as sync, lab
else:
    import battle_sync as sync
    import lab


def measured(ok, reason):
    lab.check(ok, reason, 'INCONCLUSIVE')


def require(ok, reason):
    lab.check(ok, reason, 'FAIL')


def terminal(side, state, diagnostic, entry, point):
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
    measured('issue' in evidence and evidence['issue'] is None and all(evidence.get(key) is True for key in
             ('control_checked', 'barrier_open', 'returned', 'complete'))
             and evidence.get('pending') is False and evidence['turns'] == evidence['agreed']
             and evidence['turns'] > 0 and sync.digest(evidence.get('receipt'), 32),
             'unconfirmed_return_checkpoint')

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


def verify(before, entry, states, diagnostics, expected=None):
    """Both final counters are session-wide. Only trace counts are for this encounter."""
    fault = sync.first_fault(dict(diagnostics=diagnostics))
    require(not fault, fault)
    point = sync.compare(before)
    lab.check(point['status'] == 'PASS', point['reason'], point['status'])
    measured('player_base' in point, 'missing_player_base')
    sides = sync.SIDES
    rows = [terminal(s, states.get(s), diagnostics.get(s), entry, point) for s in sides]
    (h, a, player), (g, b, other) = rows
    require(h['generation'] == g['generation'], 'return_generation_mismatch')
    require(h['turns'] == g['turns'], 'return_turn_count')
    require(h['sent'] == g['received'] and g['sent'] == h['received'], 'trace_action_mismatch')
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
    both = bool(h['sent'] and g['sent'])
    return dict(scope='battle_return', status='PASS' if both else 'INCONCLUSIVE',
                reason='common_map_return' if both else 'direction_not_exercised',
                battle_id=point['battle_id'], turn=h['turns']-1, compared_turns=h['turns'],
                last_player=player, applied=a['applied'], host_actions=h['sent'], guest_actions=g['sent'],
                node=h['node'], generation=h['generation']+1, confirmed_expected=expected is not None,
                returned=True, outcome='unknown', settlement='NOT_RUN')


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


def confirm(packet):
    prior = packet['before']
    agreed = sync.stable(*prior['readings'])
    lab.check(agreed['status'] == 'PASS', agreed['reason'], agreed['status'])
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
    return verify(prior['readings'][-1], packet['entry'], states, packet['diagnostics'], packet['expected'])
