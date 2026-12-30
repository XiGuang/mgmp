"""Read-only reverse planning over extracted rules and replay-verified home templates."""
from collections import Counter
import heapq
import re

if __package__:
    from . import lab, save_lab as saves, save_templates as templates
else:
    import lab
    import save_lab as saves
    import save_templates as templates


def step(task, name, **details):
    return dict(task=task, name=name, **details)


def compact(steps):
    # Shared prerequisites, e.g. a single unlocked chapter on both paths.
    unique = []
    for entry in steps:
        if entry not in unique:
            unique.append(entry)
    return unique


def score(steps):
    return (sum(s['task'] == 'unverified' for s in steps),
            sum(s.get('times', 1) for s in steps if s['task'] not in ('recorded', 'confirm')))


class Planner:
    """Explain a conservative route to a goal. No inference of a completed grant."""

    def __init__(self, catalog, home, pair=()):
        lab.check(home['phase'] == 'home', 'home_required')
        self.catalog = catalog
        self.home = home
        self.journal = home['journal'] or {}
        self.unlocks = home['unlocks'] or {}
        self.flags = home['flags']
        self.equipped = {item['item'] for row in home['cats'] if row['cat'] in pair
                         for item in row['worn'] if item and item['item'] != 'unknown'}
        self.bag = {v['item'] for v in home['inventory']['backpack'] if v['item'] != 'unknown'}

    def observed(self, kind, name, goal):
        if kind == 'map':
            if name in templates.ACTS:
                return 'starting_routes' if name in self.home['routes'] else None
            for row in goal['alternatives']:
                if row.get('flag') and self.flags.get(row['flag']) == 1:
                    return row['flag']
        if kind == 'class' and name in self.unlocks.get('classes', []):
            return 'unlocks.classes'
        if kind == 'boss' and name in self.unlocks.get('bosses', []):
            return 'unlocks.bosses'
        return None

    def check(self, req, stack):
        kind, name = req['kind'], req['name']
        if kind in ('clear', 'visit'):
            target = req.get('count', 1)
            if 'counter' in req:
                source = req['counter']
                count = self.flags.get(source, 0)
                if count > target:
                    return [step('unverified', name, field=source)]
            elif 'tracker' in req and self.flags.get(req['tracker']) == 1:
                source, count = req['tracker'], 1
            elif kind == 'visit':
                source, count = 'journal.visited', int(name in self.journal.get('visited', []))
            else:
                source = 'journal.normal_clears'
                count = self.journal.get('normal_clears', {}).get(name, 0)
            if count >= target:
                return [step('recorded', name, field=source, value=count)]
            result = self.walk('map', name, stack)
            if not self.journal and 'counter' not in req:
                result.append(step('unverified', name, field='journal'))
            result.append(step(kind, name, times=target-count, prior=count, field=source))
            return result
        if kind == 'hard_path':
            return self.walk('map', 'hardpath', stack) + [step('take_hard_path', 'hardpath')]
        if kind == 'equipped':
            if name in self.equipped:
                return [step('recorded', name, field='selected_worn')]
            result = ([step('recorded', name, field='backpack')] if name in self.bag
                      else self.walk('quest', name, stack))
            return [*result, step('equip', name)]
        if kind == 'event':
            return [step('event', name, option=req['option'], outcome=req['outcome'])]
        if kind in ('defeat', 'prior_defeat', 'finish', 'complete_item'):
            source = 'house_boss' if kind in ('defeat', 'prior_defeat') else 'quest'
            return [*self.walk(source, name, stack), step(kind, name)]
        if kind in ('npc', 'scene', 'flag', 'token'):
            return self.walk(kind, name, stack)
        if kind in ('complete_adventure', 'survivor', 'act_difficulty'):
            return [step(kind, name, **{k: v for k, v in req.items() if k not in ('name', 'kind')})]
        # A missing negative token, personal task status or opaque trigger
        # cannot be established by this snapshot. Never assume it is true.
        return [step('unverified', name, field=kind,
                     **{k: v for k, v in req.items() if k not in ('name', 'kind')})]

    def walk(self, kind, name, stack=()):
        key = (kind, name.lower())
        if key in stack:
            return [step('unverified', name, field='cycle')]
        self.visits += 1
        lab.check(self.visits <= 4096 and len(stack) < 64, 'dependency_limit')
        goal = self.catalog.get(kind, name)
        if not goal:
            return [step('unverified', name, field=kind)]
        name = goal['name']
        seen = self.observed(kind, name, goal)
        if seen:
            return [step('recorded', name, field=seen)]
        if kind == 'class' and name in self.journal.get('pending_jobs', []):
            return [step('finish_pending_scene', name), step('confirm', name, kind=kind)]
        if kind == 'npc' and name in self.journal.get('npc_goals', []):
            return [step('check_next_day', name), step('confirm', name, kind=kind)]
        paths = []
        for branch in goal['alternatives']:
            path = []
            if kind in ('class', 'boss') and not self.unlocks:
                path.append(step('unverified', name, field='unlocks'))
            if kind == 'map' and self.flags.get(branch.get('flag'), 0) not in (0, 1):
                path.append(step('unverified', name, field='invalid_mapflag'))
            if kind == 'map' and name == 'lab' and 'desert' not in self.home['routes']:
                path += self.walk('map', 'desert', (*stack, key))
            # The prior boss must have been defeated before the triggering one.
            for req in sorted(branch['requires'], key=lambda x: x['kind'] != 'prior_defeat'):
                path += self.check(req, (*stack, key))
            if branch.get('delayed'):
                path.append(step('check_next_day', name))
            if kind == 'scene':
                path.append(step('complete_scene', name))
            if kind == 'favor':
                path.append(step('check_personal_task', name, npc=branch['npc']))
            if not path or all(s['task'] == 'recorded' for s in path):
                # An old win or a default rule alone cannot prove that a
                # missing grant will be issued upon loading an existing home.
                path.append(step('unverified', name, field='missing_grant'))
            path.append(step('confirm', name, kind=kind, rule=branch['rule']))
            paths.append(compact(path))
        paths.sort(key=score)
        if not stack:
            self.other_paths = paths[1:]
        return paths[0]

    def plan(self, kind, name):
        goal = self.catalog.explain(kind, name)
        self.other_paths = []
        self.visits = 0
        steps = self.walk(kind, goal['name'])
        gaps, effort = score(steps)
        direct = len(steps) == 1 and steps[0]['task'] == 'recorded'
        state = ('recorded' if direct else 'unresolved' if gaps else
                 'pending' if steps[0]['task'] in ('finish_pending_scene', 'check_next_day') else 'needs_play')
        return dict(kind=kind, name=goal['name'], evidence=state, steps=steps, alternatives=self.other_paths,
                    gaps=gaps, estimated_steps=effort, in_game='NOT_RUN')


def rank(plan):
    return (plan['evidence'] != 'recorded', plan['gaps'], plan['estimated_steps'])


def evaluate(catalog, source, kind, name):
    if saves.TEMPLATE.fullmatch(source):
        image, recipe, _ = templates.replay(source)
        pair = recipe['pair']
    else:
        image, _ = saves.read_source(source)
        pair = ()
    home, = saves.project(image)
    return Planner(catalog, home, pair).plan(kind, name)


def choose(catalog, target, *, other=None, act='alley', preference='normal',
           exact=False, gold=0, food=0, carry=(), different=(),
           guest_gold=0, guest_food=0, guest_carry=()):
    """Prefer direct evidence, then fewer unknowns, then fewer suggested steps."""
    catalog.explain(*target)
    if other:
        catalog.explain(*other)
    lab.check(other or not (different or guest_gold or guest_food or guest_carry), 'guest_goal_required')
    lab.check(len(different) == len(set(different)) and set(different) <= set(templates.DIFFERENCES),
              'invalid_difference_filter')
    lab.check(all(type(n) is int and 0 <= n <= 10**9 for n in (gold, food, guest_gold, guest_food)),
              'invalid_resource_limit')
    lab.check(all(type(name) is str and re.fullmatch(r'[A-Za-z0-9_]{1,96}', name) and name != 'unknown'
                  for name in (*carry, *guest_carry)), 'invalid_item_filter')
    host, guest, pins = [], [], {}
    skipped = 0
    for name in templates.packages():
        try:
            image, recipe, _ = templates.replay(name)
            view, = saves.project(image)
        except lab.Stop as exc:
            if str(exc) not in ('template_replay_mismatch', 'template_changed'):
                raise
            skipped += 1
            continue
        planner = Planner(catalog, view, recipe['pair'])
        if other and act not in view['routes']:
            continue
        on_hand = Counter(v['item'] for v in view['inventory']['backpack'])
        on_hand.update(v['item'] for cat in view['cats'] if cat['cat'] in recipe['pair']
                       for v in cat['worn'] if v)
        if other:
            pins[name] = templates.selection_key(image, recipe)
            if (view['gold'] >= guest_gold and view['food'] >= guest_food
                    and not Counter(guest_carry) - on_hand):
                second = planner.plan(*other)
                if not exact or second['evidence'] == 'recorded':
                    guest.append((rank(second), name, second))
        if view['gold'] < gold or view['food'] < food or Counter(carry) - on_hand:
            continue
        first = planner.plan(*target)
        if not exact or first['evidence'] == 'recorded':
            host.append((rank(first), name, first))
    lab.check(host and (not other or guest), 'no_verified_match', 'INCONCLUSIVE')
    if not other:
        _, name, plan = min(host)
        return dict(template=name, plan=plan, eligible=len(host), rejected_replays=skipped)
    guest.sort()

    def combinations(h, host_name, primary):
        for g, guest_name, secondary in guest:
            if host_name != guest_name:
                score_pair = tuple(a+b for a, b in zip(h, g, strict=True))
                yield score_pair, host_name, guest_name, primary, secondary

    # One ordered stream per primary keeps memory linear in library size.
    for _, h, g, first, second in heapq.merge(*(combinations(*row) for row in host)):
        try:
            proof = templates.pair(h, g, act, preference, pins=(pins[h], pins[g]))
            if not all(proof['differences'][k] is True for k in different):
                continue
        except lab.Stop as exc:
            if str(exc) not in ('overlapping_cats', 'combined_backpack_limit', 'route_unavailable'):
                raise
            continue
        return dict(host=dict(template=h, plan=first), guest=dict(template=g, plan=second),
                    agreement=proof, required_differences=list(different), rejected_replays=skipped)
    raise lab.Stop('no_verified_pair', 'INCONCLUSIVE')


def add_commands(sub):
    for command in ('plan', 'choose'):
        parser = sub.add_parser(command)
        if command == 'plan':
            parser.add_argument('source')
        parser.add_argument('kind')
        parser.add_argument('name')
        if command == 'choose':
            parser.add_argument('--exact', action='store_true')
            parser.add_argument('--gold', type=int, default=0)
            parser.add_argument('--food', type=int, default=0)
            parser.add_argument('--carry', action='append', default=[])
            parser.add_argument('--other', nargs=2, metavar=('GUEST_KIND', 'GUEST_NAME'))
            parser.add_argument('--different', choices=templates.DIFFERENCES, action='append', default=[])
            parser.add_argument('--guest-gold', type=int)
            parser.add_argument('--guest-food', type=int)
            parser.add_argument('--guest-carry', action='append', default=[])
            parser.add_argument('--act', choices=templates.ACTS)
            parser.add_argument('--preference', choices=templates.PREFERENCES)


def execute(catalog, args):
    report = dict(mode='offline_lab_copy', scope='goal_plan', native_load='NOT_RUN')
    if args.command == 'plan':
        report.update(plan=evaluate(catalog, args.source, args.kind, args.name))
    else:
        lab.check(args.other or not (args.act or args.preference or args.different or args.guest_carry
                                     or args.guest_gold is not None or args.guest_food is not None),
                  'guest_goal_required')
        report.update(scope='template_selection', **choose(
            catalog, (args.kind, args.name), other=args.other, act=args.act or 'alley',
            preference=args.preference or 'normal', exact=args.exact, gold=args.gold,
            food=args.food, carry=args.carry, different=args.different, guest_gold=args.guest_gold or 0,
            guest_food=args.guest_food or 0, guest_carry=args.guest_carry))
    return report
