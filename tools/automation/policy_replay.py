"""Replay all paired commands and player receipts for one autonomous encounter."""
from collections import Counter

if __package__:
    from . import battle_player, battle_return, battle_sync as sync, lab
else:
    import battle_player
    import battle_return
    import battle_sync as sync
    import lab

same = battle_return.same
measured = battle_return.measured
require = battle_return.require


def check(result):
    lab.check(result['status'] == 'PASS', result['reason'], result['status'])
    return result


def evidence(summary, packet):
    """Bind a raw pair to exactly one check in this round."""
    points = summary['battle_checks']
    event = packet['event']
    measured(points.count(event) == 1, 'unbound_action_window')
    index = points.index(event)
    result, samples = sync.agreed(dict(last_agreed=packet, battle_checks=points[:index+1]))
    return index, check(result), samples


def end_turn(command, start, rows, after, terminal=None):
    """Recheck the original button, requested turn and both applications."""
    packet = command['action_evidence']
    params = sync.end_request(rows[-1])
    measured(params is not None, 'missing_end_button')
    require(command['side'] == start['owner'] and command['battle_id'] == start['battle_id']
            and command['reason'] == 'end_turn_observed' and same(command['parameters'], params)
            and command.get('confirmation_dispatched') is False, 'wrong_end_turn_command')
    if terminal is not None:
        require('after' not in packet and same(packet['before'], terminal['before'])
                and same(terminal['expected'], {'kind': 'endturn'}), 'wrong_final_end_turn')
        return
    for pair in after:
        v = check(sync.end_confirmed(rows[-1], pair))
        require(same(command['receipt'], v['last_player']) and same(command['next_turn'], v['turn'])
                and all(same(packet['after']['event'].get(k), val) for k, val in v.items()),
                'wrong_end_turn_receipt')


def decision(row, command, start, states):
    """Verify the actual receipt and reproduce ranking from the saved board hints."""
    receipt = command['receipt']
    require(all(same(start[k], row[k]) for k in ('actor', 'owner', 'battle_id', 'turn', 'applied'))
            and same(row['receipt'], receipt) and row['owner'] == command['side']
            and row['synchronized'] is True and sync.number(row['seed']), 'decision_mismatch')
    final = command.get('returned') is True
    ability = command['command'] == 'battle confirm'
    outcome = 'ability_applied_both' if ability else 'end_turn_synchronized'
    require(row['result'] == ('common_map_return' if final else outcome), 'decision_outcome_mismatch')
    # Original station 10 reports predate the separate ranking hint.
    if 'ranking' in row:
        hint = row['ranking']
        require(sync.vector(hint['boundary']) and all(0 <= n < 1024 for n in hint['boundary'])
                and same(hint, battle_player.ranking(start, hint['boundary']))
                and (ability or 'origin' not in row), 'decision_position_mismatch')
    if not ability:
        require(row['reason'] in ('no_attack_or_move', 'no_mobile_ai')
                and row['skill'] is None and 'goal' not in row and receipt['kind'] == 'endturn',
                'unexpected_end_turn_plan')
        return 'endturn'
    skill = row['skill']
    require(sync.valid_skill(skill) and same(skill, receipt['skill']) and receipt['kind'] == 'ability',
            'decision_skill_mismatch')
    require(row['reason'] in {'move': ('approach_ai',), 'attack': ('adjacent_ai', 'available_attack'),
                              'spell': ('scenario_spell',)}.get(skill['kind'], ()), 'decision_reason_mismatch')
    data = sync.local_targets(states[row['owner']]['battle']['input'], skill)
    options = sync.target_options(states, skill)
    measured(data and options and type(row.get('opponents')) is list and row['opponents']
             and len(row['opponents']) <= 254 and type(row.get('allies')) is list
             and len(row['allies']) <= 254, 'missing_target_basis')
    measured(all(sync.vector(r['tile']) and sync.number(r['slot'], start['count']-1)
                 and type(r['hp']) is int and r['hp'] > 0 for r in row['opponents'])
             and len({r['slot'] for r in row['opponents']}) == len(row['opponents'])
             and all(sync.vector(tile) for tile in row['allies']), 'invalid_target_basis')
    goal = battle_player.target(row, data, options, row['seed'] + row['step'])
    require(same(row['candidates'], len(options)) and same(row['origin'], data['origin'])
            and same(row['goal'], goal) and same(sync.target_request(states, skill, goal), command['parameters']),
            'decision_goal_mismatch')
    return skill['kind']


def encounter_schedule(history, battle):
    """One-shot runs have a fixed first battle, seed and limited spell windows."""
    windows = [allow for count, allow in battle_player.ENCOUNTER_STAGES for _ in range(count)]
    require(len(history) <= len(windows), 'encounter_action_limit')
    cast = set()
    for i, row in enumerate(history):
        require(row['battle_id'] == battle and same(row['seed'], battle_player.ENCOUNTER_SEED)
                and row.get('levelups') is True and 'ranking' in row, 'encounter_plan_mismatch')
        if (row.get('skill') or {}).get('kind') == 'spell':
            require(windows[i] and row['owner'] not in cast, 'unexpected_encounter_spell')
            cast.add(row['owner'])


def replay(summary, report):
    fault = sync.first_fault(summary)
    require(not fault, fault)
    require(not summary.get('first_divergence') and summary.get('status') != 'FAIL', 'station_failed')
    measured(sync.gameplay_intact(summary) and not summary.get('action_error'), 'station_frozen')
    history = summary.get('battle_policy')
    measured(type(history) is list and history, 'missing_policy')
    battle = history[-1]['battle_id']
    measured(sync.digest(battle), 'missing_battle')
    report['battle_id'] = battle
    if summary.get('scenario') == 'encounter':
        encounter_schedule(history, battle)
    plan = [(i, item) for i, item in enumerate(history) if item['battle_id'] == battle]
    actions = [e for e in summary['commands'] if e.get('battle_id') == battle
               and e['command'] in ('battle end-turn', 'battle confirm')]
    seen = Counter()
    prior = None
    base = None
    end = None
    for n, (i, row) in enumerate(plan):
        measured(n < len(actions) and row.get('synchronized') is True, 'incomplete_policy_step')
        c = actions[n]
        measured(c.get('synchronized') is True and c.get('result') == 'success'
                 and c.get('dispatched') is True, 'unconfirmed_command')
        require(same(row['step'], i) and row['step'] == plan[0][0]+n, 'policy_order_mismatch')
        start_index, start, window = evidence(summary, c['action_evidence']['before'])
        if prior is None:
            base = start['player_base']
            measured(start['applied'] == base, 'policy_started_mid_battle')
        else:
            require(start_index > prior and start['player_base'] == base and start['applied'] == base+n
                    and same(start['last_player'], actions[n-1]['receipt']), 'broken_receipt_chain')
        after = None
        if c.get('returned') is True:
            require(n+1 == len(plan), 'early_return')
            end = check(battle_return.audit(summary))
            if end.get('level_choices'):
                require(row.get('levelups') is True, 'unexpected_level_choice')
                report['level_choices'] = end['level_choices']
            require(end['battle_id'] == battle and same(end['last_player'], c['receipt']),
                    'terminal_action_changed')
        else:
            prior, _, after = evidence(summary, c['action_evidence']['after'])
            measured(prior > start_index and all(window[-1][s]['battle']['input']['frame'] <
                     after[0][s]['battle']['input']['frame'] for s in sync.SIDES), 'stale_poll')
        packet = summary['last_return_evidence'] if end else None
        if c['command'] == 'battle confirm':
            check(sync.target_audit(summary, c, terminal=packet))
        else:
            end_turn(c, start, window, after, packet)
        battle_return.replay_resolutions(c, end)
        kind = decision(row, c, start, window[-1])
        seen[c['side']] += 1
        stats = report['coverage'][c['side']]
        stats[kind] = stats.get(kind, 0)+1
        report['verified_actions'] += 1
        report['last_verified_turn'] = start['turn']
    measured(len(actions) == len(plan), 'policy_command_count')
    measured(end is not None, 'missing_policy_return')
    measured(summary.get('status') == 'PASS' and not summary.get('evidence_error'), 'incomplete_station_report')
    measured(all(seen[s] for s in sync.SIDES), 'direction_not_exercised')
    require(all(seen[s] == end[s+'_actions'] for s in sync.SIDES) and end['applied'] == base+len(plan),
            'policy_trace_count')
    report.update(status='PASS', reason='autonomous_map_return', compared_turns=end['compared_turns'],
                  outcome=end['outcome'], settlement=end['settlement'], mode=end['mode'])


def audit(summary):
    report = dict(scope='battle_policy', status='INCONCLUSIVE', reason='invalid_policy_evidence',
                  verified_actions=0, compared_turns=0, coverage={s: {} for s in sync.SIDES})
    try:
        replay(summary, report)
    except lab.Stop as exc:
        report.update(status='FAIL' if exc.status == 'FAIL' else 'INCONCLUSIVE', reason=str(exc))
    except (AttributeError, IndexError, KeyError, TypeError, ValueError, RecursionError):
        pass
    return report
