"""Synthetic rule and event tables. No game, account, or installed files required."""
from pathlib import Path
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from automation import goal_plan as goals, gon_table as gon, lab, progression as p


def tables():
    return {
        'chapter_id_enum': '''
          chapter_id_enum [alley left right branch exit secret]
          reverse_paths { alley [] left [alley] right [alley] branch [] exit [left right] secret [] }
        ''',
        'locked_content': 'default_unlocked_classes [Basic]',
        'npc_scripts/butch_progression': '''
          sequences { tent { dialog "x // y" dialog "next" unlock_class Climber } }
        ''',
        'npc_scripts/beanies_progression': 'sequences { day2 { trigger_unlock give_key } }',
        'adventure_progression_unlocks': '''
          turn_left { complete_chapter alley set_mapgen_flag LeftUnlocked
                      trigger_npc_sequence_tomorrow tomorrow1 trigger_npc_sequence_tomorrow tomorrow2 }
          turn_right { requires_hard_path true set_mapgen_flag RightUnlocked }
          hard { complete_chapter left set_mapgen_flag HardPathUnlocked }
          gate { complete_chapters [left right] set_mapgen_flag BranchUnlocked }
          climb { complete_chapter branch trigger_npc_sequence tent }
          meet { visit_chapter left unlock_npc_tomorrow friend }
          train { complete_chapter alley repeat 3 unlock_boss trainer }
          double1 { beat_house_boss north require_beat_house_boss south trigger_house_boss final }
          double2 { beat_house_boss south require_beat_house_boss north trigger_house_boss final }
          escape { set_mapgen_flag ExitUnlocked }
          uncertain { set_mapgen_flag SecretUnlocked }
          begin { trigger_npc_sequence day2 }
          give_key { unlock_quest_item Key }
          curious { complete_chapter branch requires_magic yes unlock_quest_item Orb }
        ''',
        'events/quest_events': '''
          door { main { options {
            talk { requirements { not_has_token Tag } good { set_legacy_token Tag
                   trigger_adventure_unlock begin } }
            open { requirements { cat_has_item_equipped Key } good { set_legacy_token Used
                   conditional_reward { requirements { has_token Tag has_token Used }
                     reward { trigger_adventure_unlock escape } } } }
            jump { requirements { cat_has_item_equipped Shoes } good { trigger_adventure_unlock escape } }
            fake { bad { trigger_adventure_unlock escape } }
          } } }
        ''',
        'npc_favor_unlocks': '''
          Visitor { learn { favor 2 required_age 5 repeat infinite reward_text "do not copy" } }
          beanies_questinfo { destinations { exit 5 } prereqs { exit mapflag_LeftUnlocked } }
        '''
    }


def example():
    return p.catalog_from(tables().__getitem__)


def home(**overrides):
    journal = dict(visited=[], normal_clears={}, pending_jobs=[], npc_goals=[])
    return dict(dict(phase='home', cats=[], flags={}, routes=['alley'], inventory=dict(backpack=[]),
                     unlocks=dict(classes=['Basic'], bosses=[]), journal=journal), **overrides)


class Plans(unittest.TestCase):
    def setUp(self):
        self.c = example()
        self.view = home()

    def plan(self, kind, name):
        return goals.Planner(self.c, self.view).plan(kind, name)

    def test_old_wins_and_pending_scene_never_grant_jobs(self):
        self.assertEqual(self.plan('class', 'basic')['evidence'], 'recorded')
        quest = self.plan('class', 'Climber')
        self.assertEqual(quest['evidence'], 'needs_play')
        self.assertEqual([s['name'] for s in quest['steps'] if s['task'] == 'clear'],
                         ['alley', 'left', 'right', 'branch'])
        self.view['journal']['normal_clears']['branch'] = 1
        steps = self.plan('class', 'Climber')['steps']
        self.assertTrue(any(s['task'] == 'complete_scene' for s in steps))
        self.assertNotIn('clear', [s['task'] for s in steps])
        self.view['journal']['pending_jobs'].append('Climber')
        self.assertEqual(self.plan('class', 'Climber')['evidence'], 'pending')
        self.view['unlocks']['classes'].append('Climber')
        self.assertEqual(self.plan('class', 'Climber')['evidence'], 'recorded')

    def test_counters_use_their_own_evidence_and_preserve_missing_grant(self):
        self.view['journal']['normal_clears']['alley'] = 8
        self.view['flags']['sfunlockcounter_train'] = 1
        quest = self.plan('boss', 'trainer')
        self.assertEqual([s['times'] for s in quest['steps'] if s['task'] == 'clear'], [2])
        self.view['flags']['sfunlockcounter_train'] = 3
        self.assertEqual(self.plan('boss', 'trainer')['evidence'], 'unresolved')
        self.view['unlocks']['bosses'].append('trainer')
        self.assertEqual(self.plan('boss', 'trainer')['evidence'], 'recorded')

    def test_chapter_tracker_and_route_flags(self):
        self.view['flags'].update(gate_chaptertrack_left=1)
        quest = self.plan('map', 'branch')
        self.assertEqual(quest['steps'][0]['field'], 'gate_chaptertrack_left')
        self.assertIn('take_hard_path', [s['task'] for s in quest['steps']])
        self.view['flags']['mapflag_BranchUnlocked'] = 1
        self.assertEqual(self.plan('map', 'branch')['evidence'], 'recorded')
        self.view['flags']['mapflag_BranchUnlocked'] = 2
        self.assertEqual(self.plan('map', 'branch')['evidence'], 'unresolved')

    def test_missing_data_and_cycles_never_prove_anything(self):
        self.view.update(unlocks=None, journal=None)
        for goal in [('map', 'secret'), ('quest', 'Orb'), ('class', 'Basic'), ('boss', 'trainer')]:
            self.assertEqual(self.plan(*goal)['evidence'], 'unresolved')
        self.c.add('scene', 'loop', 'fixture', 'circular', [p.need('scene', 'loop')])
        self.assertEqual(self.plan('scene', 'loop')['steps'][0]['field'], 'cycle')
        with self.assertRaisesRegex(lab.Stop, 'home_required'):
            goals.Planner(self.c, home(phase='adventure'))

    def test_only_selected_equipment_or_backpack_can_shortcut(self):
        self.view['cats'] = [dict(cat=1, worn=[dict(item='Shoes')]), dict(cat=2, worn=[])]
        for selected, evidence in [([1], 'needs_play'), ([2], 'unresolved')]:
            result = goals.Planner(self.c, self.view, selected).plan('map', 'exit')
            self.assertEqual(result['evidence'], evidence)
            self.assertEqual(len(result['alternatives']), 1)
        self.view['inventory']['backpack'].append(dict(item='Key'))
        result = self.plan('map', 'exit')
        self.assertIn('equip', [s['task'] for s in result['steps']+result['alternatives'][0]])

    def test_npc_goal_and_delayed_unlock_are_not_earned_evidence(self):
        self.view['journal'].update(visited=['left'])
        self.assertEqual(self.plan('npc', 'friend')['steps'][1]['task'], 'check_next_day')
        self.view['journal']['npc_goals'].append('friend')
        self.assertEqual(self.plan('npc', 'friend')['evidence'], 'pending')

    def test_alternative_boss_orders_keep_prior_kill_first(self):
        result = self.plan('house_boss', 'final')
        self.assertEqual(len(result['alternatives']), 1)
        for path in (result['steps'], result['alternatives'][0]):
            self.assertEqual([s['task'] for s in path if 'defeat' in s['task']], ['prior_defeat', 'defeat'])


class Tables(unittest.TestCase):
    def test_comments_quoted_tokens_and_repeated_commands(self):
        raw = gon.parse('/* [ */ a { x "value // text", // list\n x [1 2] }')
        node = gon.fields(raw)['a']
        self.assertEqual(list(gon.pairs(node)), [('x', 'value // text'), ('x', ['1', '2'])])
        with self.assertRaisesRegex(gon.FormatError, 'duplicate'):
            gon.fields(node)

    def test_malformed_tables_stop(self):
        for bad in ('x{', 'a [}', '*/', '/* incomplete', '"open', 'x }', '['*100 + ']'*100):
            with self.subTest(case=bad), self.assertRaises(gon.FormatError):
                gon.parse(bad)
        for raw in ('wrong', '[] text', '1 x 1 y'):
            with self.assertRaises(gon.FormatError):
                gon.fields(gon.parse(raw))

    def test_real_table_shape_required(self):
        for extra in ('a { complete_chapters [] unlock_boss x }',
                      'a { repeat 0 unlock_boss x }',
                      'a { requires_hard_path maybe unlock_boss x }',
                      'a { unlock_boss "bad/name" }',
                      'a { visit_chapter left unlock_boss trainer } a {}'):
            t = tables()
            t['adventure_progression_unlocks'] += extra
            with self.subTest(row=extra), self.assertRaises(gon.FormatError):
                p.catalog_from(t.__getitem__)
        t = tables()
        t['npc_scripts/butch_progression'] = 'sequences { lost { unlock_class Climber } }'
        with self.assertRaisesRegex(gon.FormatError, 'missing_class_scene'):
            p.catalog_from(t.__getitem__)

    def test_static_catalog_and_unknown_goal(self):
        c = example()
        with patch.object(p, 'installed_catalog', return_value=c):
            report = p.execute(type('Args', (), {'command': 'stats'}))
            self.assertEqual(report['mode'], 'offline_resources')
            self.assertEqual(report['live_verification'], 'NOT_RUN')
            self.assertEqual(report['counts']['class'], 2)
        with self.assertRaisesRegex(lab.Stop, 'unknown_goal'):
            c.explain('map', 'outside')

    def test_map_and_class_chain(self):
        c = example()
        base = c.explain('map', 'branch')
        self.assertEqual([n['name'] for n in base['alternatives'][0]['requires']], ['left', 'right'])
        self.assertEqual(base['reverse_paths'], [])
        self.assertEqual(base['alternatives'][0]['flag'], 'mapflag_BranchUnlocked')
        for scene in ('tomorrow1', 'tomorrow2'):
            self.assertTrue(c.get('scene', scene)['alternatives'][0]['delayed'])
        grant = c.get('class', 'CLIMBER')['alternatives'][0]
        self.assertEqual(grant['source'], 'butch_progression')
        self.assertEqual(grant['requires'], [p.need('scene', 'tent', npc='butch')])
        self.assertEqual(c.get('scene', 'tent')['alternatives'][0]['requires'], [p.need('clear', 'branch')])
        self.assertEqual(c.get('class', 'basic')['alternatives'][0]['requires'], [])

    def test_boss_order_counter_and_tomorrow(self):
        c = example()
        self.assertTrue(c.get('npc', 'friend')['alternatives'][0]['delayed'])
        require, = c.get('boss', 'trainer')['alternatives'][0]['requires']
        self.assertEqual(require, p.need('clear', 'alley', count=3, counter='sfunlockcounter_train'))
        a, b = c.get('house_boss', 'final')['alternatives']
        self.assertEqual([n['kind'] for n in a['requires']], ['defeat', 'prior_defeat'])
        self.assertEqual([n['name'] for n in b['requires']], ['south', 'north'])

    def test_only_success_branches_and_preexisting_tokens(self):
        c = example()
        a, b = c.get('map', 'exit')['alternatives']
        self.assertEqual([v['name'] for v in a['requires']], ['Key', 'Tag', 'door'])
        self.assertEqual(a['requires'][-1]['option'], 'open')
        self.assertEqual(b['requires'][-1]['option'], 'jump')
        self.assertEqual(c.get('quest', 'key')['alternatives'][0]['requires'][0]['name'], 'day2')
        self.assertEqual(c.get('scene', 'day2')['alternatives'][0]['requires'][-1]['option'], 'talk')
        self.assertEqual(c.get('map', 'secret')['alternatives'][0]['requires'][0]['kind'], 'unverified')
        self.assertEqual(c.get('quest', 'orb')['alternatives'][0]['requires'][-1]['kind'], 'unverified')

    def test_favor_fields_are_not_quest_completion(self):
        c = example()
        row = c.get('favor', 'learn')['alternatives'][0]
        self.assertEqual(row['npc'], 'Visitor')
        self.assertEqual(row['requires'][1]['value'], 5)
        self.assertNotIn('do not copy', str(row))
        self.assertEqual(c.destinations['exit'], dict(value=5, prereq='mapflag_LeftUnlocked'))


if __name__ == '__main__':
    unittest.main()
