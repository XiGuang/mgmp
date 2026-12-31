"""Pure accounting shared by the live driver and offline paired reports."""
import json

if __package__:
    from . import battle_sync as sync
else:
    import battle_sync as sync


def same(left, right):
    """JSON exact equality, including scalar types (True is not 1)."""
    return json.dumps(left, sort_keys=True, allow_nan=False) == json.dumps(right, sort_keys=True, allow_nan=False)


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


def session_status(statuses):
    seen = set(statuses)
    return next(s for s in ('FAIL', 'BLOCKED', 'INCONCLUSIVE', 'NOT_RUN', 'PASS') if s in seen)


def command_totals(commands):
    """Count unambiguous requests. A failed native click may still have been dispatched."""
    totals = {key: dict.fromkeys(sync.SIDES, 0) for key in (
        'confirmed_commands', 'confirmed_upgrades', 'confirmed_previews', 'synchronized_battle_actions')}
    actions = dict.fromkeys(sync.SIDES, 0)
    applied = {side: set() for side in sync.SIDES}
    dispatched = 0
    for event in commands:
        side = event['side']
        if event.get('synchronized') is True:
            applied[side].add((event['battle_id'], event['receipt']['applied']))
        totals['confirmed_previews'][side] += event.get('preview_confirmed') is True
        totals['confirmed_upgrades'][side] += event.get('level_confirmed') is True
        if event.get('dispatched') is not True:
            continue
        success = event['result'] == 'success'
        totals['confirmed_commands'][side] += success
        if not event['command'].startswith('session ') and event['command'] != 'battle select':
            count = 1 + int(event.get('confirmation_dispatched') is True)
            dispatched += count
            if success:
                actions[side] += count
    for side in sync.SIDES:
        totals['synchronized_battle_actions'][side] = len(applied[side])
        totals[side+'_actions'] = actions[side]
    return dict(totals, player_actions=sum(actions.values()), dispatched_actions=dispatched)


def capture(report, driver, record_failure):
    """Bind counts and replay evidence to this same driver, for either transport."""
    report.update(checks=driver.marks, commands=driver.events, last_sample=driver.latest,
                  writes_frozen=driver.frozen, diagnostics=driver.evidence,
                  joint_map=driver.map_summary, requested_entry=driver.entry)
    if driver.policy:
        report['battle_policy'] = driver.policy
    # Keep every original row for replay. Count a dispatch once per side/request.
    commands, error = unique_requests(driver.events)
    if error:
        driver.frozen = report['writes_frozen'] = True
        if report.get('reason') != error:
            record_failure('FAIL', error)
    report.update(command_totals(commands))
    if driver.pending_level:
        report['pending_level'] = driver.pending_level
    else:
        report.pop('pending_level', None)
    if driver.battle_checks:
        points = {(e['battle_id'], e['turn']) for e in driver.battle_checks if e['status'] == 'PASS'}
        for command in commands:
            for sample in command.get('action_evidence', {}).get('resolutions', []):
                e = sample['event']
                points.add((e['battle_id'], e['turn']))
        report.update(battle_checks=driver.battle_checks, last_agreed=driver.last_agreed,
                      compared_turns=len(points), battles=len({e['battle_id'] for e in
                          driver.battle_checks if 'battle_id' in e}))
        if driver.last_observation:
            report.update(last_observation=driver.last_observation,
                          observed_abilities={side: len({
                              (e['battle_id'], e['applied']) for e in driver.battle_checks
                              if e['status'] == 'PASS' and e.get('observation_source') == 'external'
                              and e['last_player']['owner'] == side}) for side in sync.SIDES})
        if driver.first_combat_error and not report.get('first_divergence'):
            report['first_divergence'] = driver.first_combat_error
            record_failure('FAIL', driver.first_combat_error['event']['reason'])
    if driver.battle_returns:
        closed = [e for e in driver.battle_returns if e['returned']]
        ids = {e['battle_id'] for e in closed}
        binding = {k: report.get(k) for k in ('generation', 'kit_commit', 'started', 'mode')}
        report.update(battle_returns=driver.battle_returns,
                      last_return_evidence=dict(driver.last_return_evidence, binding=binding),
                      completed_battles=len(closed),
                      bidirectional_battles=sum(e['status'] == 'PASS' for e in closed),
                      compared_turns=sum(e['compared_turns'] for e in closed)
                      + sum(b not in ids for b, _ in points),
                      traced_player_actions={s: sum(e[s+'_actions'] for e in closed) for s in sync.SIDES})
        latest = driver.battle_returns[-1]
        if latest['status'] != 'PASS' and report.get('reason') != latest['reason']:
            record_failure(latest['status'], latest['reason'])
    if driver.action_error and not report.get('action_error'):
        fault = report['action_error'] = driver.action_error
        if not driver.first_combat_error:
            record_failure(fault['status'], fault['reason'])
    if driver.map_summary and 'map' in report['uncovered']:
        report['uncovered'].remove('map')
