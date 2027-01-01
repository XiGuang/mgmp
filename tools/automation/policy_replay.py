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
    agent = row['reason'] == 'agent'
    require(command.get('agent', False) is agent, 'decision_source_mismatch')
    # Original station 10 reports predate the separate ranking hint.
    if 'ranking' in row:
        hint = row['ranking']
        current = hint['tile'] if hint.get('basis') == 'poll' else None
        require(sync.vector(hint['boundary']) and all(0 <= n < 1024 for n in hint['boundary'])
                and same(hint, battle_player.ranking(start, hint['boundary'], current))
                and (current is None or (sync.vector(current) and all(0 <= n < 1024 for n in current)
                     and (not ability or same(current, row['origin']))))
                and (ability or 'origin' not in row), 'decision_position_mismatch')
    if not ability:
        require(row['reason'] in ('no_attack_or_move', 'no_mobile_ai', 'agent')
                and row['skill'] is None and 'goal' not in row and receipt['kind'] == 'endturn',
                'unexpected_end_turn_plan')
        return 'endturn'
    skill = row['skill']
    require(sync.valid_skill(skill) and same(skill, receipt['skill']) and receipt['kind'] == 'ability',
            'decision_skill_mismatch')
    data = sync.local_targets(states[row['owner']]['battle']['input'], skill)
    options = sync.target_options(states, skill)
    if agent:
        params = sync.target_request(states, skill, row['goal'])
        require(data and params and same(params, command['parameters'])
                and same(row['candidates'], len(options)) and same(row['origin'], data['origin']),
                'agent_goal_mismatch')
        return skill['kind']
    if skill['kind'] == 'spell' and row.get('ranking', {}).get('basis') == 'poll':
        require(row.get('spell_name') in battle_player.CONTACT_SPELLS, 'unexpected_contact_spell')
    require(row['reason'] in {'move': ('approach_ai', 'hunter_position'),
                              'attack': ('adjacent_ai', 'available_attack', 'hunter_shot'),
                              'spell': ('scenario_spell',)}.get(skill['kind'], ()), 'decision_reason_mismatch')
    measured(data and options and type(row.get('opponents')) is list and row['opponents']
             and len(row['opponents']) <= 254 and type(row.get('allies')) is list
             and len(row['allies']) <= 254, 'missing_target_basis')
    measured(all(sync.vector(r['tile']) and sync.number(r['slot'], start['count']-1)
                 and type(r['hp']) is int and r['hp'] > 0 for r in row['opponents'])
             and len({r['slot'] for r in row['opponents']}) == len(row['opponents'])
             and all(sync.vector(tile) for tile in row['allies']), 'invalid_target_basis')
    if row['reason'] in ('hunter_shot', 'hunter_position') or 'attack_name' in row:
        gap = battle_player.hunter_range_gap(data['origin'], row['opponents'])
        require(row.get('attack_name') == battle_player.HUNTER_ATTACK
                and row.get('ranking', {}).get('basis') == 'poll'
                and row['reason'] == ('hunter_position' if gap else 'hunter_shot'), 'hunter_range_mismatch')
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
            require(row['reason'] == 'agent' or (windows[i] and row['owner'] not in cast),
                    'unexpected_encounter_spell')
            cast.add(row['owner'])


def replay(summary, report):
    """Verify one battle. Only audit() may grade the whole one-shot round."""
    battle_return.check_round(summary)
    history = summary.get('battle_policy')
    measured(type(history) is list and history, 'missing_policy')
    if any(item.get('reason') == 'agent' for item in history):
        require(summary.get('attended') is True and summary.get('scenario') == 'run'
                and 'station_serial' not in summary, 'unexpected_agent_action')
    battle = history[-1]['battle_id']
    measured(sync.digest(battle), 'missing_battle')
    report['battle_id'] = battle
    if summary.get('scenario') == 'encounter':
        encounter_schedule(history, battle)
    plan = [(i, item) for i, item in enumerate(history) if item['battle_id'] == battle]
    if summary.get('scenario') == 'run':
        encounter_schedule([item for _, item in plan], battle)
    actions = battle_return.player_commands(summary, battle)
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
        packet = c['action_evidence']
        before = packet['before']['readings'][-1]
        start = battle_return.checked(sync.compare(before))
        if prior is None:
            base = start['player_base']
            measured(start['applied'] == base, 'policy_started_mid_battle')
        else:
            require(summary['battle_checks'].index(packet['before']['event']) > prior and start['player_base'] == base
                    and start['applied'] == base+n
                    and same(start['last_player'], actions[n-1]['receipt']), 'broken_receipt_chain')
        if c.get('returned') is True:
            require(n+1 == len(plan), 'early_return')
            end = battle_return.checked(battle_return.replay_map(summary))
            if end.get('level_choices'):
                require(row.get('levelups') is True, 'unexpected_level_choice')
                report['level_choices'] = end['level_choices']
            require(end['battle_id'] == battle and same(end['last_player'], c['receipt']),
                    'terminal_action_changed')
        battle_return.replay_action(summary, c, end)
        if end is None:
            prior = summary['battle_checks'].index(packet['after']['event'])
        kind = decision(row, c, start, before)
        seen[c['side']] += 1
        stats = report['coverage'][c['side']]
        stats[kind] = stats.get(kind, 0)+1
        report['verified_actions'] += 1
        report['last_verified_turn'] = start['turn']
    measured(len(actions) == len(plan), 'policy_command_count')
    measured(end is not None, 'missing_policy_return')
    measured(all(seen[s] for s in sync.SIDES), 'direction_not_exercised')
    require(all(seen[s] == end[s+'_actions'] for s in sync.SIDES) and end['applied'] == base+len(plan),
            'policy_trace_count')
    return end


def audit(summary):
    report = dict(scope='battle_policy', status='INCONCLUSIVE', reason='invalid_policy_evidence',
                  verified_actions=0, compared_turns=0, coverage={s: {} for s in sync.SIDES})
    try:
        measured(not summary.get('attended'), 'attended_run')
        end = replay(summary, report)
        measured(summary.get('status') == 'PASS' and not summary.get('evidence_error'), 'incomplete_station_report')
        report.update(status='PASS', reason='autonomous_map_return', compared_turns=end['compared_turns'],
                      outcome=end['outcome'], settlement=end['settlement'], mode=end['mode'])
    except lab.Stop as exc:
        report.update(status='FAIL' if exc.status == 'FAIL' else 'INCONCLUSIVE', reason=str(exc))
    except (AttributeError, IndexError, KeyError, TypeError, ValueError, RecursionError):
        pass
    return report
