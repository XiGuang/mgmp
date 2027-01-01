"""Verify the final continuous encounter in a paired session directory and print shareable JSON."""
import argparse
from datetime import datetime, timezone
import hashlib
import json
from pathlib import Path

if __package__:
    from . import battle_player, battle_return, battle_sync as sync, lab, pair_summary, paired, policy_replay, strict_trace
else:
    import battle_player
    import battle_return
    import battle_sync as sync
    import lab
    import pair_summary
    import paired
    import policy_replay
    import strict_trace

same = pair_summary.same


def need(condition, reason, status='INCONCLUSIVE'):
    lab.check(condition, reason, status)


def timestamp(value):
    stamp = datetime.fromisoformat(value)
    need(stamp.tzinfo == timezone.utc and stamp.isoformat(timespec='seconds') == value, 'invalid_time')
    return stamp


def reproduction(row, generation):
    # The fingerprint locates an exact private input without exporting its directory or identity tags.
    data = json.dumps(row, sort_keys=True, separators=(',', ':'), allow_nan=False).encode('ascii')
    result = dict(generation=generation, canonical_sha256=hashlib.sha256(data).hexdigest())
    if row.get('scenario') != 'encounter':
        return result
    result.update(scenario='encounter', expected_seed=battle_player.ENCOUNTER_SEED)
    failure = (row.get('first_divergence') or {}).get('event') or {}
    if sync.number(failure.get('turn')):
        result['reported_divergence_turn'] = failure['turn']
    for i, step in enumerate(row.get('battle_policy', [])):
        if type(step) is dict and step.get('synchronized') is False:
            result['reported_unconfirmed_step'] = i
            break
    packet = row.get('last_return_evidence') or {}
    choice, entry = packet.get('choice', {}), packet.get('entry', {})
    if battle_return.valid_route(choice):
        result.update(act=choice['act'], preference=choice['preference'], route_round=choice['round'])
    if sync.number(entry.get('index'), 511) and sync.number(entry.get('type')):
        result.update(node=entry['index'], node_type=entry['type'])
    return result


def sampled_turns(commands, battle, report):
    """Use the turn hashes already checked on both peers by policy replay."""
    turns = {}
    for command in commands:
        if command.get('battle_id') != battle:
            continue
        if command['command'] == 'battle select':
            packet = command['preview_evidence']
        elif command['command'] in ('battle confirm', 'battle end-turn'):
            packet = command['action_evidence']
        else:
            continue
        samples = [packet['before']['readings'][-1]]
        if command['command'] != 'battle select':
            samples.extend(r['readings'] for r in packet.get('resolutions', []))
        if 'after' in packet:
            samples.append(packet['after']['readings'][-1])
        for pair in samples:
            state = pair['host']
            turn = state['turn']
            point = dict(rng=state['rng_hash'], state=state['state_hash'], queue=state['queue_depth'])
            if turns.setdefault(turn, point) != point:
                report['replay']['turn'] = turn
                raise lab.Stop('conflicting_turn_samples', 'FAIL')
    return turns


def verify_encounter(row, report, last):
    paired.require_goal_version('encounter', row['binding'])
    proof = policy_replay.audit(row)  # Includes command windows, turn resolutions, upgrades and map return.
    return verify_actions(row, report, last, proof)


def verify_actions(row, report, last, proof):
    if proof['status'] != 'PASS':
        report.update(verified_actions=proof['verified_actions'], last_verified_turn=proof.get('last_verified_turn'))
        step = proof['verified_actions']
        plan = row.get('battle_policy', [])
        if type(plan) is list and step < len(plan) and type(plan[step]) is dict:
            attempt = plan[step]
            report['replay']['first_unverified_step'] = step
            if attempt.get('owner') in sync.SIDES and sync.number(attempt.get('turn')):
                report['replay'].update(owner=attempt['owner'], turn=attempt['turn'])
        raise lab.Stop(proof['reason'], proof['status'])

    commands, error = pair_summary.unique_requests(row['commands'])
    need(not error and all(c['command'] in paired.WRITES and c['result'] == 'success'
                           and c['dispatched'] is True for c in commands),
         'incomplete_dispatch')
    totals = pair_summary.command_totals(commands)
    counts = {s: sum(proof['coverage'][s].values()) for s in sync.SIDES}
    need(all(same(row[k], v) for k, v in totals.items()) and same(row['policy_audit'], proof)
         and same(row['traced_player_actions'], counts) and totals['synchronized_battle_actions'] == counts
         and same(row['compared_turns'], proof['compared_turns'])
         and all(same(row[k], 1) for k in ('battles', 'completed_battles', 'bidirectional_battles'))
         and len(row['battle_returns']) == 1, 'summary_mismatch', 'FAIL')
    for side in sync.SIDES:
        final = row['diagnostics'][side]['trace']
        verified = row['last_return_evidence']['diagnostics'][side]['trace']
        need(all(same(final[k], verified[k]) for k in (
            'source', 'backlog', 'partial', 'oversized', 'first_fault', 'combat')), 'changed_final_trace')
    turns = sampled_turns(commands, proof['battle_id'], report)
    need(turns and max(turns) < proof['compared_turns'], 'turn_outside_trace', 'FAIL')
    if not last:
        return
    report.update(battles=1, verified_actions=proof['verified_actions'], last_verified_turn=proof['last_verified_turn'],
                  compared_turns=proof['compared_turns'], sampled_turns=len(turns), coverage=proof['coverage'],
                  battle_actions=counts, confirmed_upgrades=totals['confirmed_upgrades'],
                  player_actions=totals['player_actions'], host_actions=totals['host_actions'],
                  guest_actions=totals['guest_actions'], common_map_return='PASS')
    return proof['battle_id'], action_inputs(row['battle_policy']), turns


def action_inputs(history):
    inputs = []
    for step in history:
        receipt = step['receipt']
        skill = receipt.get('skill') or dict(kind='endturn', index=0)
        inputs.append((receipt['turn'], receipt['owner'], receipt['actor'], skill['kind'],
                       skill['index'], receipt.get('target')))
    return inputs


def verify_session(root, report):
    need(not (root/'summary-recovery.json').exists(), 'recovered_session', 'BLOCKED')
    summary = sync.load(root/'summary.json')
    index = summary.pop('rounds')
    status = summary.pop('session_status')
    need(type(index) is list and index and same(len(index), summary['generation']), 'incomplete_index')
    need(all(r['status'] in strict_trace.EXIT for r in index)
         and pair_summary.session_status(r['status'] for r in index) == status, 'invalid_session_status')
    need(len(list(root.glob('round-*.json'))) <= len(index), 'extra_round')
    previous_end = target = restart_commit = None
    for generation, item in enumerate(index, 1):
        last = generation == len(index)
        name = f'round-{generation:03d}.json'
        report['replay'] = dict(generation=generation)
        path = root/name  # Never open a path read from the manifest.
        need(item['file'] == name and path.is_file() and not path.is_symlink(), 'missing_round')
        row = sync.load(path)
        report['replay'] = reproduction(row, generation)
        need(same(item, dict(file=name, generation=generation, status=row['status'], reason=row['reason']))
             and same(row['generation'], generation) and (not last or same(row, summary)), 'round_mismatch')
        need(row['mod'] == lab.BUILD and row['game_build'] == lab.STEAM_BUILD
             and sync.digest(row['commit'], 40) and row['commit'] == summary['commit']
             and row['mode'] in ('two_real_steam', 'fixture') and row['mode'] == summary['mode'],
             'invalid_build_or_mode')
        started, ended = timestamp(row['started']), timestamp(row['ended'])
        need(started <= ended and (not previous_end or previous_end <= started), 'invalid_time')
        serial, binding = row['station_serial'], row['binding']
        need(sync.number(serial, 2**31-1) and serial and sync.digest(row['kit_commit'], 40)
             and same(binding['serial'], serial) and binding['kit_commit'] == row['kit_commit']
             and same(binding['generation'], generation) and binding['previous_clean'] is (generation > 1)
             and (target is None or target == serial)
             and (restart_commit is None or restart_commit == row['kit_commit']), 'invalid_station_binding')
        fault = sync.first_fault(row)
        if last or fault or row['status'] != 'PASS':
            report.update(mode=row['mode'], commit=row['commit'], kit_commit=row['kit_commit'], station=serial,
                          mod=lab.BUILD, game_build=lab.STEAM_BUILD, started=row['started'], ended=row['ended'])
        need(not fault, fault, 'FAIL')
        need(row['status'] == 'PASS', 'round_not_passed', row['status'])
        previous_end, target = ended, row['requested_serial']
        need(sync.number(target, 2**31-1) and (target == 0 if last else target >= serial), 'unfinished_cycle')
        restart_commit = row['kit_commit'] if target == serial else None
        need(row['reason'] is None and row['continuous'] is True and row['writes_frozen'] is True
             and sync.gameplay_intact(row)
             and not any(k in row for k in ('evidence_error', 'driver_error', 'pending_level', 'first_error',
                                             'subsequent_error')), 'unsealed_round')
        if last:
            need(row['scenario'] == 'encounter', 'not_an_encounter', 'NOT_RUN')
        if row['scenario'] == 'encounter':
            battle = verify_encounter(row, report, last)
        else:
            need(row['scenario'] in paired.GOALS, 'invalid_scenario')
            _, error = pair_summary.unique_requests(row['commands'])
            need(not error, error, 'FAIL')
    return battle


def compare_logs(logs, battle=None):
    need(len(logs) == 2, 'need_two_logs', 'BLOCKED')
    with logs[0].open(encoding='utf-8-sig', errors='replace') as host, \
            logs[1].open(encoding='utf-8-sig', errors='replace') as guest:
        return strict_trace.compare(host, guest, expected_encounter=battle)


def verify_logs(logs, battle, report):
    report['two_raw_logs'] = 'BLOCKED'
    trace = compare_logs(logs, battle)
    if trace['status'] != 'PASS':
        report['two_raw_logs'] = trace['status']
        first = trace['first_divergence']
        if first:
            report['replay']['trace_turn'] = first['turn']
            if 'fields' in first:
                report['replay']['trace_fields'] = first['fields']
        raise lab.Stop((first or trace['issues'][0])['code'], trace['status'])
    if (trace['versions'] != [lab.BUILD]*2 or trace['compared_turns'] != report['compared_turns']
            or any(trace['sides'][s]['coverage'] != report['coverage'][s] for s in sync.SIDES)):
        report['two_raw_logs'] = 'FAIL'
        raise lab.Stop('trace_summary_mismatch', 'FAIL')
    report['two_raw_logs'] = 'PASS'
    return trace


def review(root, logs=()):
    report = dict(scope='archived_encounter', offline_replay=True, status='INCONCLUSIVE',
                  reason='invalid_archive', two_raw_logs='NOT_RUN', guest_campaign='unknown',
                  outcome='unknown', settlement='NOT_RUN')
    try:
        battle = verify_session(root, report)
        if logs:
            verify_logs(logs, battle, report)
        report.update(status='PASS', reason='closed_encounter')
    except lab.Stop as exc:
        report.update(status=exc.status, reason=str(exc))
    except OSError:
        report.update(status='BLOCKED', reason='unreadable_evidence')
    except (ValueError, KeyError, AttributeError, IndexError, TypeError, RecursionError, OverflowError):
        pass
    return report


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('directory', type=Path)
    parser.add_argument('logs', nargs='*', type=Path, help='optional host and guest logs of the final encounter')
    args = parser.parse_args()
    result = review(args.directory, args.logs)
    print(json.dumps(result, separators=(',', ':'), allow_nan=False))
    raise SystemExit(strict_trace.EXIT[result['status']])
