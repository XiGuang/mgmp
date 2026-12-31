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
