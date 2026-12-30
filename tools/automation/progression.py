"""Query progression evidence from the installed game. Never launches or writes to it."""
import argparse
from collections import Counter, defaultdict
import re
import struct
import sys

if __package__:
    from . import goal_plan, gon_table as gon, lab, save_lab as saves
else:
    import goal_plan
    import gon_table as gon
    import lab
    import save_lab as saves

TABLES = ('adventure_progression_unlocks', 'locked_content', 'chapter_id_enum',
          'npc_scripts/butch_progression', 'npc_scripts/beanies_progression',
          'events/quest_events', 'npc_favor_unlocks')
CHECKS = {
    'complete_chapter': 'clear', 'visit_chapter': 'visit', 'beat_house_boss': 'defeat',
    'require_beat_house_boss': 'prior_defeat', 'complete_adventure': 'complete_adventure',
    'requires_unlocked_npc': 'npc', 'surviving_kaiju': 'survivor', 'finish_quest': 'finish',
    'requires_hard_path': 'hard_path', 'require_mapgen_flag': 'flag',
    'complete_item_quest': 'complete_item', 'fail_item_quest': 'fail_item',
    'fail_adventure': 'fail_adventure',
}
EFFECTS = {
    'unlock_boss': 'boss', 'trigger_house_boss': 'house_boss', 'unlock_quest_item': 'quest',
    'unlock_npc_tomorrow': 'npc', 'trigger_npc_sequence': 'scene',
    'trigger_npc_sequence_tomorrow': 'scene', 'set_mapgen_flag': 'flag',
}
# Unknown fields on selected rules must not silently become satisfied.
PRESENTATION = {'popup', 'post_combat_cutscene', 'queue_cutscene_immediate', 'preempt_npc_sequence',
                'set_savefile_flag', 'reset_npc_sequence', 'increment_savefile_counter',
                'repeatable', 'unlock_act_difficulty'}


def ident(value):
    if type(value) is not str or not re.fullmatch(r'[A-Za-z0-9_]{1,100}', value):
        raise gon.FormatError('bad_identifier')
    return value


def number(value):
    if type(value) is not str or not re.fullmatch(r'[0-9]{1,7}', value):
        raise gon.FormatError('bad_count')
    return int(value)


def names(values):
    if type(values) is not list or len(values) > 128:
        raise gon.FormatError('expected_names')
    return [ident(v) for v in values]


def need(kind, name, **extra):
    return dict(kind=kind, name=ident(name), **extra)


class Catalog:
    """Each goal has alternative clauses. Conditions inside one clause are conjunctive."""

    def __init__(self):
        self.goals = {}
        self.routes = {}
        self.destinations = {}

    def add(self, kind, name, source, rule, requires, **details):
        name = ident(name)
        key = (kind, name.lower())
        goal = self.goals.setdefault(key, dict(kind=kind, name=name, alternatives=[]))
        if goal['name'] != name:
            raise gon.FormatError('ambiguous_goal')
        goal['alternatives'].append(dict(source=source, rule=ident(rule),
                                         requires=requires, **details))

    def get(self, kind, name):
        return self.goals.get((kind, name.lower()))

    def explain(self, kind, name):
        goal = self.get(kind, name)
        lab.check(goal, 'unknown_goal')
        if kind == 'map':
            return dict(goal, reverse_paths=self.routes.get(goal['name']))
        return goal


def option_checks(node):
    kinds = {'cat_has_item_equipped': 'equipped', 'has_token': 'token', 'not_has_token': 'no_token'}
    return [need(kinds[k], v) if k in kinds else need('unverified', k) for k, v in gon.pairs(node)]


def event_links(catalog, triggers, events):
    # Only an option's successful outcome is an edge. An option can set a
    # token before a conditional reward tests it. Keep this order explicit.
    for event, block in events.items():
        options = gon.fields(gon.fields(block)['main'])['options']
        for option, row in gon.pairs(options):
            choice = gon.fields(row)
            effects = list(gon.pairs(choice.get('good', ())))
            if not any(k in ('trigger_adventure_unlock', 'set_legacy_token', 'unlock_item_quest',
                             'conditional_reward') for k, _ in effects):
                continue
            requires = option_checks(choice.get('requirements', ()))
            edge = need('event', event, option=ident(option), outcome='good')
            before = [*requires, edge]
            issued = set()
            for command, value in effects:
                if command == 'set_legacy_token':
                    catalog.add('token', value, 'quest_events', event, before)
                    issued.add(value)
                elif command == 'unlock_item_quest':
                    catalog.add('quest', value, 'quest_events', event, before)
                elif command == 'trigger_adventure_unlock':
                    triggers[ident(value)].append(before)
                elif command == 'conditional_reward':
                    conditional = gon.fields(value)
                    checks = option_checks(conditional['requirements'])
                    pending = [c for c in checks if c['kind'] != 'token' or c['name'] not in issued]
                    for k, target in gon.pairs(conditional['reward']):
                        if k == 'trigger_adventure_unlock':
                            triggers[ident(target)].append([*requires, *pending, edge])


def add_favors(catalog, favors):
    for owner, tasks in favors.items():
        if owner == 'tracy_idols':
            continue
        if owner == 'beanies_questinfo':
            table = gon.fields(tasks)
            requirements = gon.fields(table['prereqs'])
            for destination, weight in gon.pairs(table['destinations']):
                gate = requirements.get(destination)
                catalog.destinations[ident(destination)] = dict(
                    value=number(weight), prereq=ident(gate) if gate is not None else None)
            if requirements.keys() - catalog.destinations.keys():
                raise gon.FormatError('unknown_destination')
            continue
        for task, block in gon.pairs(tasks):
            conditions = []
            for key, value in gon.pairs(block):
                if key in ('favor', 'required_age', 'required_act', 'required_chapter', 'required_difficulty'):
                    conditions.append(need('favor_field', key, value=number(value)))
                elif key == 'repeat':
                    conditions.append(need('repeat', value))
                elif key.startswith('require'):
                    conditions.append(need('unverified', key))
            catalog.add('favor', task, 'npc_favor_unlocks', task, conditions, npc=ident(owner))


def add_rule(catalog, triggers, rule, block):
    items = list(gon.pairs(block))
    if not any(k in EFFECTS for k, _ in items):
        return
    checks = []
    count = None
    for key, value in items:
        if key in CHECKS:
            if key == 'requires_hard_path' and value != 'true':
                raise gon.FormatError('unknown_hard_path_rule')
            checks.append(need(CHECKS[key], value))
        elif key == 'complete_chapters':
            chapters = names(value)
            if not chapters or len(chapters) != len(set(chapters)):
                raise gon.FormatError('invalid_conjunction')
            checks.extend(need('clear', chapter, tracker=ident(rule)+'_chaptertrack_'+chapter)
                          for chapter in chapters)
        elif key == 'complete_act_difficulty':
            act, difficulty = names(value)
            checks.append(need('act_difficulty', act, difficulty=number(difficulty)))
        elif key == 'repeat':
            if count is not None or not (1 <= (count := number(value)) <= 1_000_000):
                raise gon.FormatError('invalid_repeat')
        elif key not in EFFECTS and key not in PRESENTATION:
            checks.append(need('unverified', key))
    if count is not None:
        if len(checks) == 1 and checks[0]['kind'] == 'clear':
            checks[0].update(count=count, counter='sfunlockcounter_'+ident(rule))
        else:
            checks.append(need('unverified', 'repeat'))
    # Explicit triggers are leads for performing the very same rule. They
    # never let a route omit that rule's own conditions.
    branches = [checks + path for path in triggers.get(rule, [])]
    if not branches:
        branches.append(checks or [need('unverified', 'external_trigger')])
    for key, name in items:
        if key not in EFFECTS:
            continue
        kind, extra = EFFECTS[key], {}
        if key == 'set_mapgen_flag':
            stem = ident(name).removesuffix('Unlocked').lower()
            if name.endswith('Unlocked') and (stem in catalog.routes or stem == 'hardpath'):
                extra['flag'] = 'mapflag_'+name
                kind, name = 'map', stem
        if key.endswith('_tomorrow'):
            extra['delayed'] = True
        for conditions in branches:
            catalog.add(kind, name, 'adventure_progression_unlocks', rule, conditions, **extra)


def catalog_from(read):
    catalog = Catalog()

    def table(key):
        return gon.fields(gon.parse(read(key)))

    chapters = table('chapter_id_enum')
    known = set(names(chapters['chapter_id_enum']))
    for key, paths in gon.pairs(chapters['reverse_paths']):
        path = names(paths)
        if key not in known or not known.issuperset(path) or key in catalog.routes:
            raise gon.FormatError('invalid_route_context')
        catalog.routes[ident(key)] = path
    # Starting availability is a property of the mod's starting_routes(),
    # independent of subsequent generated routes.
    catalog.add('map', 'alley', 'mod', 'starting_routes', [])
    for job in names(table('locked_content')['default_unlocked_classes']):
        catalog.add('class', job, 'locked_content', 'default_unlocked_classes', [])
    triggers = defaultdict(list)
    grants = []
    for npc in ('butch', 'beanies'):
        for scene, instructions in gon.pairs(table('npc_scripts/'+npc+'_progression')['sequences']):
            for command, name in gon.pairs(instructions):
                if command == 'trigger_unlock':
                    triggers[ident(name)].append([need('scene', scene, npc=npc)])
                if command == 'unlock_class':
                    grants.append((ident(name), npc, ident(scene)))
    event_links(catalog, triggers, table('events/quest_events'))
    rules = table('adventure_progression_unlocks')
    if triggers.keys() - rules.keys():
        raise gon.FormatError('missing_trigger_rule')
    for rule, block in rules.items():
        add_rule(catalog, triggers, rule, block)
    for job, npc, scene in grants:
        if not catalog.get('scene', scene):
            raise gon.FormatError('missing_class_scene')
        catalog.add('class', job, npc+'_progression', scene, [need('scene', scene, npc=npc)])
    add_favors(catalog, table('npc_favor_unlocks'))
    return catalog


def installed_catalog():
    if __package__ and '.' in __package__:
        from ..gpak import GPak
    else:
        if not __package__:
            sys.path.insert(0, str(lab.ROOT / 'tools'))
        from gpak import GPak
    path = lab.game_path().with_name('resources.gpak')
    lab.check(path.is_file(), 'missing_game_resources')
    try:
        archive = GPak(path)
        try:
            def read(name):
                lab.check(name in TABLES, 'unexpected_table')
                key = 'data/'+name+'.gon'
                size = archive.entries[key][1]
                lab.check(0 < size <= 2_000_000, 'unexpected_table_size')
                data = archive.read(key)
                lab.check(len(data) == size, 'short_table')
                return data.decode('utf-8-sig')

            return catalog_from(read)
        finally:
            archive.fh.close()
    except (struct.error, UnicodeError, ValueError, KeyError, TypeError, IndexError):
        raise lab.Stop('unsupported_progression_table') from None


def execute(args):
    catalog = installed_catalog()
    report = dict(mode='offline_resources', scope='installed_progression_rules', live_verification='NOT_RUN')
    if args.command in ('choose', 'plan'):
        report.update(goal_plan.execute(catalog, args))
    elif args.command == 'stats':
        counts = Counter(k for k, _ in catalog.goals)
        report.update(counts=dict(sorted(counts.items())), routes=len(catalog.routes),
                      destinations=len(catalog.destinations), tables=len(TABLES))
    elif args.command == 'explain':
        report['goal'] = catalog.explain(args.kind, args.name)
    elif args.command == 'destinations':
        report['destinations'] = catalog.destinations
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest='command', required=True)
    goal_plan.add_commands(sub)
    sub.add_parser('stats')
    sub.add_parser('destinations')
    explain = sub.add_parser('explain')
    explain.add_argument('kind')
    explain.add_argument('name')
    return saves.report_command(parser.parse_args(), execute)


if __name__ == '__main__':
    sys.exit(main())
