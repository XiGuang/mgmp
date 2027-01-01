"""Bounded test player for one already verified joint battle.

AI controller labels are a targeting heuristic for a basic encounter, not
faction evidence. Only the native candidate list can authorize an input.
"""
import random

if __package__:
    from . import battle_sync as sync, lab
else:
    import battle_sync as sync
    import lab

check = lab.check

ENCOUNTER_SEED = 57
ENCOUNTER_STAGES = ((1, False), (3, True), (2, False), (58, True))
# Local previews consume the input request. Only try known melee or
# directional spells here. The resulting native target list is still final.
CONTACT_SPELLS = ('Swat', 'Shatter', 'FreezeRay')
HUNTER_ATTACK = 'BasicRanged_Hunter'


def distance(a, b):
    return abs(a[0]-b[0]) + abs(a[1]-b[1])


def usable(row):
    return (row.get('present') is True and row.get('readable') is True and row.get('dead') is False
            and type(row.get('hp')) is int and row['hp'] > 0 and sync.vector(row.get('tile'))
            and all(0 <= n < 1024 for n in row['tile']))


def actors(driver, point, *, local=False):
    """Read paged public slots at the same boundary as the paired roster digest."""
    side = point['owner']
    prior = driver.last_agreed['readings'][-1][side]
    base = prior['battle']
    roster = []
    for page in range((base['count']+23)//24):
        result = driver.call(side, 'battle actors', page=page)
        current = result['state']
        b = current['battle']
        fields = ('role', 'actor', 'owner', 'actions', 'battle_id', 'turn', 'rng_hash', 'state_hash', 'queue_depth')
        check(result.get('dispatched') is False and current.get('scene') == 'Battle'
              and current.get('connected') is True and current.get('waiting_input') is True
              and current.get('halted') is False and current.get('diverged') is False
              and all(current.get(k) == prior[k] for k in fields)
              and all(b.get(k) == base[k] for k in ('count', 'roster_tag', 'native_applies', 'last_player'))
              and b.get('roster_read') is True and b.get('page') == page
              and b.get('more') is ((page+1)*24 < base['count'])
              and (b.get('input') or {}).get('request') == base['input']['request'],
              'roster_point_changed', 'INCONCLUSIVE')
        rows = result.get('actors')
        check(type(rows) is list and len(rows) == min(24, base['count']-len(roster)),
              'missing_actor_page', 'INCONCLUSIVE')
        for row in rows:
            check(type(row) is dict and sync.number(row.get('slot')) and row['slot'] == len(roster),
                  'invalid_actor_page', 'FAIL')
            if local:
                here = row.get('current')
                check('current' in row and (here is None or
                      (type(here) is dict and set(here) == {'tile', 'hp'} and sync.vector(here.get('tile'))
                       and all(0 <= n < 1024 for n in here['tile'])
                       and sync.number(here.get('hp'), 2**31-1) and here['hp'] > 0)),
                      'missing_current_board', 'INCONCLUSIVE')
            roster.append(row)
    actor = roster[point['actor']]
    check(usable(actor) and actor.get('owner') == side, 'unusable_actor', 'INCONCLUSIVE')
    if local:
        check(actor['current'] is not None, 'missing_current_actor', 'INCONCLUSIVE')
    return roster


def ranking(point, boundary, current=None):
    """This is a targeting hint. Only a fresh native target list supplies an origin."""
    if current is not None:
        return dict(boundary=boundary, basis='poll', tile=current)
    last = point.get('last_player')
    moved = (last and last.get('actor') == point['actor'] and last.get('turn') == point['turn']
             and last.get('kind') == 'ability' and last['skill']['kind'] == 'move')
    return dict(boundary=boundary, basis='last_move' if moved else 'boundary',
                tile=last['target'] if moved else boundary)


def hunter_range_gap(tile, foes):
    # BasicRanged_Hunter inherits BasicRanged's 3..5 + bonus range.
    # Use only its base range before preview. Native targets are still mandatory.
    distances = (distance(tile, e['tile']) for e in foes)
    return min(max(3-d, d-5, 0) for d in distances)


def choose(point, roster, *, spell=False, names=None, attack_name=None):
    """Pick a button without assuming that pressing it will apply an action."""
    actor = roster[point['actor']]
    current = actor.get('current')
    hint = ranking(point, actor['tile'], current and current['tile'])
    if current:
        roster = [dict(r, **r['current']) for r in roster if r['current'] is not None]
    origin = hint['tile']
    foes = [r for r in roster if usable(r) and r.get('owner') == 'ai'
            and r.get('controller') in ('generic', 'pattern')]
    friends = [r['tile'] for r in roster if usable(r) and r.get('owner') in sync.SIDES
               and r['slot'] != point['actor']]
    foes.sort(key=lambda r: (distance(origin, r['tile']), r['hp'], r['slot']))
    choices = point.get('skills', [])
    skill = None
    why = 'no_attack_or_move'
    if foes:
        near = distance(origin, foes[0]['tile']) == 1
        hunter = current is not None and attack_name == HUNTER_ATTACK
        shoot = hunter and not hunter_range_gap(origin, foes)
        order = []
        if shoot:
            order.append(('attack', 'hunter_shot'))
        elif near and not hunter:
            order.append(('attack', 'adjacent_ai'))
        if spell and (not current or near):
            order.append(('spell', 'scenario_spell'))
        if hunter and not shoot:
            order.append(('move', 'hunter_position'))
        elif not hunter and not near:
            order.append(('move', 'approach_ai'))
        for kind, reason in order:
            matches = [k for k in choices if sync.valid_skill(k) and k['kind'] == kind]
            if current and kind == 'spell':
                matches = [k for k in matches if (names or {}).get(k['index']) in CONTACT_SPELLS]
            if matches:
                skill = min(matches, key=lambda k: k['index'])
                why = reason
                break
    else:
        why = 'no_mobile_ai'
    plan = dict(skill=skill, reason=why, ranking=hint, allies=friends,
                opponents=[dict(slot=r['slot'], tile=r['tile'], hp=r['hp']) for r in foes])
    if current and skill and skill['kind'] == 'spell':
        plan['spell_name'] = names[skill['index']]
    if why in ('hunter_shot', 'hunter_position'):
        plan['attack_name'] = attack_name
    return plan


def target(plan, data, options, seed):
    """Rank only current native candidates. Never spend game RNG."""
    origin = data['origin']
    moving = plan['skill']['kind'] == 'move'
    candidates = []
    for option in options:
        x, y = option['x'], option['y']
        tile = [origin[0]+x, origin[1]+y] if option['mode'] else [x, y]
        if tile in plan['allies'] or tile == origin:
            continue
        if moving:
            key = min((distance(tile, e['tile']), e['hp']) for e in plan['opponents'])
            score = (*key, distance(tile, origin))
            if plan['reason'] == 'hunter_position':
                score = (hunter_range_gap(tile, plan['opponents']), -min(key[0], 3), distance(tile, origin))
        else:
            # Directions are legal even when empty. Ranking the closest miss
            # is only meaningful when replaying a historical available_attack.
            if plan['reason'] != 'available_attack' and not any(tile == e['tile'] for e in plan['opponents']):
                continue
            def rank(enemy):
                dx, dy = enemy['tile'][0]-origin[0], enemy['tile'][1]-origin[1]
                along = (x*dy == y*dx and x*dx+y*dy > 0) if option['mode'] else False
                return (int(tile != enemy['tile']), int(not along), distance(tile, enemy['tile']), enemy['hp'])
            score = min(map(rank, plan['opponents']))
        candidates.append((score, x, y, option))
    check(candidates, 'no_safe_native_target', 'INCONCLUSIVE')
    best = min(t[0] for t in candidates)
    ties = [t[3] for t in sorted(candidates) if t[0] == best]
    return random.Random(seed).choice(ties)


def run(driver, limit, seed=57, spells=False, interrupted=lambda: False, *, levelups=False):
    """Play at most limit decisions in one encounter, only from fresh paired evidence."""
    check(type(limit) is int and 1 <= limit <= 64 and sync.number(seed) and type(spells) is bool
          and type(levelups) is bool, 'invalid_policy')
    if levelups and driver.kit is None:
        # Direct local controllers have no released station serial. Require
        # the actual level/update/button hooks on both verified lab peers.
        check(type(driver.latest) is dict and all(
            driver.latest.get(side, {}).get('pair', {}).get('local_levels') is True
            for side in sync.SIDES), 'local_level_controls_required')
    elif levelups:
        serial = driver.kit.get('serial')
        check(type(serial) is int and serial >= 11, 'level_kit_required')
    upgrades = interrupted if levelups else None
    check(not driver.frozen and driver.entry and 'joint_battle_input' in driver.marks
          and driver.last_agreed, 'joint_battle_required', 'INCONCLUSIVE')
    battle = driver.last_agreed['event']['battle_id']
    history = driver.policy
    used = {e['owner'] for e in history if e['battle_id'] == battle
            and (e.get('skill') or {}).get('kind') == 'spell' and e.get('synchronized')}
    for _ in range(limit):
        if interrupted():
            return dict(status='INCONCLUSIVE', reason='policy_interrupted', actions=len(history))
        point = driver.sync_check()
        check(point['status'] == 'PASS', point['reason'], point['status'])
        check(point['battle_id'] == battle, 'battle_changed', 'INCONCLUSIVE')
        side = point['owner']
        local = levelups and driver.kit is None
        agent = getattr(driver, 'agent', None) if local else None
        board = actors(driver, point, local=local)
        cast = spells and side not in used
        attack_name = names = None
        kinds = {s['kind'] for s in point.get('skills', [])}
        if local and (kinds & {'attack', 'move'} or (cast or agent) and 'spell' in kinds):
            attack_name, names = driver.endpoint.skill_names(driver.last_agreed['readings'][-1][side])
        plan = agent.choose(driver, point, board, attack_name, names) if agent else None
        if plan is None:
            plan = choose(point, board, spell=cast, names=names, attack_name=attack_name)
        else:
            actor = board[point['actor']]
            plan['ranking'] = ranking(point, actor['tile'], actor['current']['tile'])
        skill = plan['skill']
        check(skill or point.get('end_point'), 'no_ready_input', 'INCONCLUSIVE')
        if interrupted():
            return dict(status='INCONCLUSIVE', reason='policy_interrupted', actions=len(history))
        record = dict(plan, battle_id=battle, turn=point['turn'], actor=point['actor'], owner=side,
                      applied=point['applied'], seed=seed, step=len(history), synchronized=False,
                      levelups=levelups)
        history.append(record)
        driver.save(driver)
        try:
            if skill:
                selected = driver.select_skill(point['select_point'], skill)
                if not selected.get('confirm_point'):
                    # A single read-only recheck is allowed after a verified preview.
                    selected = driver.sync_check()
                check(selected['status'] == 'PASS' and selected.get('confirm_point')
                      and selected.get('confirm_skill') == skill, 'no_ready_target', 'INCONCLUSIVE')
                poll = driver.last_agreed['readings'][-1][side]['battle']['input']
                data = sync.local_targets(poll, skill)
                if plan['ranking']['basis'] == 'poll':
                    check(data and data['origin'] == plan['ranking']['tile'],
                          'actor_moved_before_target', 'INCONCLUSIVE')
                if plan['reason'] == 'agent':
                    selected, goal = agent.target(driver, selected, data['origin'])
                else:
                    goal = target(plan, data, selected['targets'], seed+record['step'])
                record.update(goal=goal, origin=data['origin'], candidates=len(selected['targets']))
                driver.save(driver)
                check(not interrupted(), 'policy_interrupted', 'INCONCLUSIVE')
            # The terminal command may be followed by separate upgrade clicks.
            command = len(driver.events)
            if skill:
                result = driver.confirm_target(selected['confirm_point'], goal, upgrades=upgrades)
                if skill['kind'] == 'spell':
                    used.add(side)
            else:
                result = driver.end_turn(point['end_point'], upgrades=upgrades)
            check(result['status'] == 'PASS' and len(driver.events) > command and
                  driver.events[command].get('synchronized') is True,
                  'unconfirmed_action', 'INCONCLUSIVE')
            record.update(synchronized=True, result=result['reason'], receipt=result['last_player'])
            if plan['reason'] == 'agent':
                driver.events[command]['agent'] = True
            if agent:
                agent.receipt(record)
            driver.save(driver)
            if result.get('returned'):
                return result
        except (lab.Stop, KeyError, ValueError, AttributeError, TypeError) as exc:
            record['result'] = str(exc) if isinstance(exc, lab.Stop) else 'invalid_policy_evidence'
            driver.save(driver)
            if not driver.frozen and driver.events and driver.events[-1].get('preview_confirmed'):
                driver._action_failure(exc)
            raise
    return dict(status='INCONCLUSIVE', reason='action_limit', actions=len(history), battle_id=battle)


def encounter(driver, interrupted=lambda: False):
    """One autonomous first combat with the same seed and spell windows as LAB-020."""
    check(driver.entry and not driver.policy and not driver.battle_returns, 'first_encounter_required',
          'INCONCLUSIVE')
    return play_node(driver, interrupted)


def play_node(driver, interrupted=lambda: False):
    """Reuse the same bounded schedule for a newly confirmed combat node."""
    for limit, spells in ENCOUNTER_STAGES:
        result = run(driver, limit, seed=ENCOUNTER_SEED, spells=spells, interrupted=interrupted, levelups=True)
        if (result.get('returned') or result.get('status') != 'INCONCLUSIVE'
                or result.get('reason') != 'action_limit'):
            return result
    return result
