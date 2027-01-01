"""Offline save analysis on synthetic native rows. No game files or profiles."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from automation import goal_plan as goals, lab, progression, save_lab as saves, save_templates as templates
from automation import template_run as live

FIXTURE = None
if __name__ == '__main__' and len(sys.argv) >= 3:
    saves.PROBE, FIXTURE = (Path(sys.argv.pop(1)).resolve() for _ in range(2))


def image(mode='home'):
    return subprocess.check_output([FIXTURE, mode])


def altered(data, sql, values=()):
    with sqlite3.connect(':memory:') as db:
        db.deserialize(data)
        db.execute(sql, values)
        db.commit()
        output = db.serialize()
    db.close()
    return output


@unittest.skipUnless(FIXTURE, 'requires native fixture')
class Saves(unittest.TestCase):
    def setUp(self):
        self.original = image()
        root = tempfile.TemporaryDirectory()
        self.addCleanup(root.cleanup)
        self.root = Path(root.name).resolve() / 'build' / 'test-results'
        patcher = patch.object(lab, 'RESULTS', self.root)
        patcher.start()
        self.addCleanup(patcher.stop)
        self.handle = 'lab-20261201-000000-testabcd/solo'
        role = self.root / self.handle
        self.base = role / 'mgmp-lab' / '123456789'
        self.base.mkdir(parents=True)
        self.file = self.base / 'campaign01.sav'
        self.file.write_bytes(self.original)
        origin = hashlib.sha256(self.original).hexdigest()
        self.marker = self.base / 'campaign01.origin.sha256'
        self.marker.write_text(origin, encoding='ascii')
        self.log = role / 'preflight.log'
        self.log.write_bytes(b'VERIFIED 1\nLAB '+origin[:12].encode()+b'\n')

    def test_projection_includes_only_current_eligible_cats(self):
        report = saves.execute(argparse.Namespace(command='inspect', source=self.handle))
        self.assertEqual(report['matches_origin'], [True])
        v, = report['homes']
        self.assertEqual((v['phase'], v['day'], v['gold'], v['food']), ('home', 10, 100, 109))
        self.assertEqual(v['routes'], ['alley', 'desert'])
        self.assertEqual([c['age'] for c in v['cats']], [4, 2])
        self.assertEqual([c['job'] for c in v['cats']], ['Colorless', 'Fighter'])
        self.assertEqual(v['cats'][0]['worn'][2]['item'], 'Original')
        self.assertEqual([c['saved_outdoor'] for c in v['cats']], [False, False])
        outside, away = saves.project(image('outdoor'), image('adventure'))
        self.assertEqual([c['saved_outdoor'] for c in outside['cats']], [False, True])
        self.assertTrue(all('saved_outdoor' not in c for c in away['cats']))
        self.assertIsNone(v['cats'][0]['attributes'])
        items = v['inventory']['storage']
        self.assertEqual(items[0]['item'], items[1]['item'])
        self.assertNotEqual(items[0]['variant'], items[1]['variant'])
        self.assertEqual(v['flags'], {'mapflag_DesertUnlocked': 1})
        for token in ('key', 'identity', '123456789', 'keep_me', '猫', 'name', 'campaign01', 'bytes'):
            self.assertNotIn(token, json.dumps(report, ensure_ascii=False))
        self.assertEqual(self.file.read_bytes(), self.original)

    def test_diff_follows_identity_across_reordering_and_exact_item_bytes(self):
        images = (self.original, image('changed'))
        a, b = saves.project(*images)
        delta = saves.difference(images, (a, b))
        self.assertEqual([c['ref'] for c in b['cats']], [2, 3, 1])
        self.assertEqual(delta['roster'][2]['fields']['level'], dict(before=1, after=2))
        self.assertEqual(delta['roster'][3]['status'], 'entered_view')
        self.assertTrue(delta['collections']['house_state'])
        self.assertEqual(delta['home']['gold'], dict(before=100, after=94))
        self.assertIn('mapflag_LabUnlocked', delta['flags'])
        self.assertEqual(delta['tables']['cats']['changed'], 1)
        self.assertEqual(delta['tables']['files']['changed'], 3)
        bucket = delta['inventory']['storage']
        self.assertEqual(bucket['removed'], [a['inventory']['storage'][1]['variant']])
        self.assertEqual(bucket['added'], [b['inventory']['storage'][1]['variant']])
        self.assertNotEqual(bucket['removed'], bucket['added'])

    def test_versioned_progress_and_difficulty_have_distinct_evidence(self):
        images = [image('journal'), image('hard-journal')]
        a, b = saves.project(*images)
        self.assertEqual(a['journal'], dict(visited=['sewers'], normal_clears={'sewers': 3},
                                            pending_jobs=[], npc_goals=[], pending_intros=[], seen_intros=[],
                                            mixed_clears={}))
        self.assertEqual(b['journal']['normal_clears'], {})
        self.assertEqual(b['journal']['mixed_clears'], {'sewers': 3})
        other, = saves.project(images[1])
        other['journal']['mixed_clears']['sewers'] += 1
        self.assertTrue(templates.differences([b, other], [[1, 2]] * 2)['journal'])
        self.assertEqual(set(a['unlocks']['classes']), {'Colorless', 'Medic', 'Thief'})
        self.assertEqual(a['unlocks']['bosses'], ['ratking'])
        delta = saves.difference(images, [a, b])
        self.assertEqual(set(delta['progress']), {'journal'})
        self.assertEqual(delta['progress']['journal']['after'], b['journal'])
        self.assertNotIn('special_healthidol', json.dumps(a))

    def test_scene_queue_is_distinct_from_goals_and_seen_scenes(self):
        original = image('intro')
        with sqlite3.connect(':memory:') as db:
            db.deserialize(original)
            blob, = db.execute("SELECT data FROM files WHERE key='npc_progress'").fetchone()
        db.close()
        # Move the boundary between pending and seen, leaving goals unchanged.
        import struct
        scene = struct.pack('<IQ', 5, 18) + b'tracy_introduction'
        frank = struct.pack('<IQ', 3, 17) + b'frank_caves_intro'
        def count(n):
            return struct.pack('<Q', n)
        before = count(2) + frank + scene + count(1)
        self.assertEqual(blob.count(before), 1)
        def change(after):
            return altered(original, "UPDATE files SET data=? WHERE key='npc_progress'", (blob.replace(before, after),))
        seen = change(count(1) + frank + count(2) + scene)
        wrong = change(before.replace(scene, b'\x03' + scene[1:]))
        a, b = saves.project(original, seen)
        c, = saves.project(wrong)
        for view in (a, b, c):
            self.assertEqual(view['journal']['npc_goals'], ['tracy'])
        self.assertEqual(a['journal']['pending_intros'], ['frank_caves_intro', 'tracy_introduction'])
        self.assertEqual(a['journal']['seen_intros'], [])
        self.assertEqual(b['journal']['seen_intros'], ['tracy_introduction'])
        for view in (b, c):
            self.assertEqual(view['journal']['pending_intros'], ['frank_caves_intro'])
        self.assertEqual(c['journal']['seen_intros'], [])
        self.assertTrue(templates.differences([b, c], [[1, 2]] * 2)['tasks'])

    def test_missing_and_unknown_sections_do_not_claim_locked_or_earned(self):
        home, normal = saves.project(self.original, image('journal'))
        self.assertIsNone(home['journal'])
        self.assertIsNone(home['unlocks'])
        for key, missing, present in [('npc_progress', 'journal', 'unlocks'), ('unlocks', 'unlocks', 'journal')]:
            broken = altered(image('journal'), 'UPDATE files SET data=zeroblob(160) WHERE key=?', (key,))
            view, = saves.project(broken)
            self.assertIsNone(view[missing])
            self.assertEqual(view[present], normal[present])

    def test_unprojected_changes_are_still_counted(self):
        other = altered(self.original, "UPDATE properties SET data=0 WHERE key='keep_me'")
        d = saves.difference((self.original, other), saves.project(self.original, other))
        self.assertFalse(d['bytes_equal'])
        self.assertFalse(d['flags'] or d['home'] or d['roster'] or d['inventory'])
        self.assertEqual(d['tables']['properties']['changed'], 1)
        self.assertNotIn('keep_me', json.dumps(d))
        images = [other, other]
        equal = saves.difference(images, saves.project(*images))
        self.assertTrue(equal['bytes_equal'])
        self.assertFalse(any(any(row.values()) for row in equal['tables'].values()))

    def test_adventure_has_a_distinct_view_and_no_inferred_routes(self):
        self.file.write_bytes(image('adventure'))
        data, fresh = saves.read_source(self.handle)
        self.assertFalse(fresh)
        first, last = saves.project(self.original, data)
        self.assertEqual(last['phase'], 'adventure')
        self.assertEqual(last['roster'], 'adventure_party')
        self.assertIsNone(last['routes'])
        self.assertEqual([c['ref'] for c in last['cats']], [2, 1])
        self.assertEqual(first['cats'][0]['ref'], last['cats'][1]['ref'])
        bad = altered(data, "UPDATE files SET data=zeroblob(12) WHERE key='adventure_state'")
        with self.assertRaisesRegex(lab.Stop, 'invalid_adventure'):
            saves.project(bad)

    def test_reject_bad_rows_schemas_and_twin_identities(self):
        for data, reason in [
            (image('twin'), 'duplicate_resident'),
            (b'bad', 'invalid_image'),
            (altered(self.original, "UPDATE properties SET data='bad' WHERE key='house_food'"),
             'unsupported_campaign'),
            (altered(self.original, "UPDATE properties SET data=2 WHERE key='mapflag_DesertUnlocked'"),
             'invalid_route_flags'),
            (altered(self.original, "UPDATE files SET data=x'01000000' WHERE key='inventory_storage'"),
             'invalid_inventory'),
            (altered(self.original, 'CREATE VIEW x AS SELECT 1'), 'unsupported_schema'),
            (altered(self.original, 'CREATE TRIGGER x AFTER UPDATE ON cats BEGIN SELECT 1; END'),
             'unsupported_schema')]:
            with self.subTest(reason=reason), self.assertRaisesRegex(lab.Stop, reason):
                saves.project(data)

    def test_long_paths_slots_multiple_roots_and_journals_refused(self):
        self.assertEqual(list(saves.handles()), [self.handle])
        for name in ['..', str(self.file), self.handle+'/..', self.handle.replace('/', '\\'),
                     self.handle+'/campaign01.sav', self.handle+' ', self.handle.replace('solo', 'saves')]:
            with self.assertRaisesRegex(lab.Stop, 'bad_source'):
                saves.read_source(name)
        for suffix in ('-journal', '-shm', '-wal'):
            path = self.file.with_name(self.file.name+suffix)
            path.write_bytes(b'')
            with self.assertRaisesRegex(lab.Stop, 'uncheckpointed_copy'):
                saves.read_source(self.handle)
            self.assertEqual(list(saves.handles()), [])
            path.unlink()
        (self.base.parent/'234').mkdir()
        with self.assertRaisesRegex(lab.Stop, 'ambiguous_lab'):
            saves.read_source(self.handle)

    def test_hardlink_and_marker_mismatch_are_not_private_copies(self):
        os.link(self.file, self.base/'duplicate')
        with self.assertRaisesRegex(lab.Stop, 'non_private_path'):
            saves.read_source(self.handle)
        (self.base/'duplicate').unlink()
        self.marker.write_text('f'*64, encoding='ascii')
        with self.assertRaisesRegex(lab.Stop, 'lab_origin_changed'):
            saves.read_source(self.handle)
        self.log.write_bytes(b'VERIFIED 1\nLAB abc\nSTOP failed\n')
        with self.assertRaisesRegex(lab.Stop, 'preflight_refused'):
            saves.read_source(self.handle)

    def test_only_private_header_changes_for_wal_images(self):
        data = self.original[:18]+b'\2\2'+self.original[20:]
        self.assertEqual(saves.project(data), saves.project(self.original))
        self.assertEqual(data[18:20], b'\2\2')

    def test_private_template_is_reproducible_without_original_directory(self):
        plan = dict(pair=[2, 1], gold=0, food=10, pack=[2], unpack=[1], swap_worn=[2])
        created = templates.create(self.handle, plan)
        name = created['template']
        self.assertEqual(created['scope'], 'offline_structure')
        self.assertEqual(created['native_load'], 'NOT_RUN')
        self.assertNotIn('sha256', json.dumps(created))
        self.assertEqual(self.file.read_bytes(), self.original)
        self.file.unlink()
        result = templates.verify(name)
        self.assertEqual(result['plan']['pair'], [2, 1])
        self.assertEqual(result['changes'], created['changes'])
        _, (b, after) = saves.read_package(name)
        self.assertEqual(self.original, b)
        self.assertEqual(saves.read_source(name), (after, None))
        before, view = saves.project(b, after)
        self.assertEqual([view['gold'], view['food']], [0, 10])
        self.assertEqual([cat['worn'][2]['item'] for cat in view['cats']], ['Helmet', 'Original'])
        self.assertEqual(view['inventory']['backpack'], [before['inventory']['storage'][1]])
        self.assertEqual(view['inventory']['storage'][-1], before['inventory']['backpack'][0])
        self.assertEqual(templates.stock(before), templates.stock(view))
        for k in ('cats', 'files', 'properties'):
            self.assertEqual(result['changes']['tables'][k]['changed'], 2)
        self.assertFalse(any(result['changes']['collections'].values()))
        self.assertEqual(before['flags'], view['flags'])

    def test_unequip_preserves_every_other_row_and_mode(self):
        for mode in (b'\1\1', b'\2\2'):
            b = self.original[:18]+mode+self.original[20:]
            after, _, d = templates.derive(b, dict(pair=[1, 2], unequip=[dict(cat=2, slot=2)]))
            self.assertEqual(after[18:20], mode)
            before, home = saves.project(b, after)
            self.assertIsNone(home['cats'][1]['worn'][2])
            self.assertEqual(home['inventory']['storage'][-1], before['cats'][1]['worn'][2])
            self.assertEqual(d['tables']['cats']['changed'], 1)
            self.assertEqual(d['tables']['files']['changed'], 1)
            self.assertFalse(any(d['tables']['properties'].values()))
            self.assertEqual(templates.derive(after, dict(pair=[1, 2]))[0], after)

    def test_no_write_for_invalid_recipes(self):
        for bad in (dict(pair=[1]), dict(pair=[1, 1]), dict(pair=[1, True]), dict(pair=[1, 3]),
                    dict(day=3), dict(gold=-1), dict(gold=101), dict(food=False), dict(food=1.5),
                    dict(award='Stick'), dict(path='elsewhere'), dict(pack=[1, 1]), dict(pack=[4]),
                    dict(unpack=[2]), dict(swap_worn=[1]), dict(swap_worn=[2, 2]), dict(swap_worn=[5]),
                    dict(unequip=[dict(cat=3, slot=2)]), dict(unequip=[dict(cat=1, slot=0)]),
                    dict(unequip=[dict(cat=1, slot=2)]*2), dict(unequip=[dict(cat=1, slot=2)], swap_worn=[2])):
            with self.subTest(bad=bad), self.assertRaises(lab.Stop):
                templates.create(self.handle, {'pair': [1, 2], **bad})
        self.assertFalse(list(self.root.glob('template-*')))
        self.assertEqual(self.file.read_bytes(), self.original)

    def test_adventure_quest_and_capacity_guards(self):
        with self.assertRaisesRegex(lab.Stop, 'home_required'):
            templates.derive(image('adventure'), dict(pair=[1, 2]))
        with self.assertRaisesRegex(lab.Stop, 'quest_item'):
            templates.derive(image('quest'), dict(pair=[1, 2], pack=[1]))
        with saves.database(self.original) as db:
            storage = saves.data_file(db, 'inventory_storage')[4:]
            backpack = saves.data_file(db, 'inventory_backpack')[4:]
        for key, record, plan, message in [
            ('inventory_storage', (18).to_bytes(4, 'little')+storage*6, dict(unpack=[1]), 'storage_limit'),
            ('inventory_backpack', (32).to_bytes(4, 'little')+backpack*32, dict(pack=[1]), 'backpack_limit')]:
            data = altered(self.original, 'UPDATE files SET data=? WHERE key=?', (record, key))
            with self.assertRaisesRegex(lab.Stop, message):
                templates.derive(data, dict(pair=[1, 2], **plan))

    def test_copy_only_and_collision_never_overwrite_an_existing_template(self):
        recipe = dict(pair=[1, 2])
        with patch.object(templates.secrets, 'token_hex', return_value='a'*16):
            name = templates.create(self.handle, recipe)['template']
            with self.assertRaises(FileExistsError):
                templates.create(self.handle, dict(recipe, food=0))
        self.assertEqual(list(templates.packages()), [name])
        self.assertTrue(templates.verify(name)['changes']['bytes_equal'])
        with self.assertRaisesRegex(lab.Stop, 'verified_lab_required'):
            templates.create(name, recipe)
        path = self.root/name/'candidate.sav'
        self.assertFalse(os.path.samefile(self.file, path))
        self.assertFalse(os.path.samefile(path, self.root/name/'source.sav'))
        path.write_bytes(image('guest'))
        with self.assertRaisesRegex(lab.Stop, 'template_changed'):
            templates.verify(name)
        self.assertEqual(list(templates.packages()), [])
        self.assertEqual(self.file.read_bytes(), self.original)

    def test_recipe_replay_detects_changed_but_valid_database_after_hash_refresh(self):
        name = templates.create(self.handle, dict(pair=[1, 2], food=0))['template']
        meta, _ = saves.read_package(name)
        folder = self.root/name
        (folder/'candidate.sav').write_bytes(self.original)
        meta['candidate_sha256'] = meta['source_sha256']
        (folder/'recipe.json').write_text(json.dumps(meta), encoding='ascii')
        with self.assertRaisesRegex(lab.Stop, 'template_replay_mismatch'):
            templates.verify(name)
        with self.assertRaisesRegex(lab.Stop, 'duplicate_field'):
            json.loads('{"pair":[1,2],"pair":[2,1]}', object_pairs_hook=saves.unique)

    def package(self, data, plan=None):
        self.file.write_bytes(data)
        return templates.create(self.handle, plan or dict(pair=[1, 2]))['template']

    def setup_run(self, name, fresh=None, **options):
        run = live.TemplateRun(name, **options)
        run.account = self.base.name
        run.port = 50001
        run.bin = run.root/'control'/'Release'
        run.bin.mkdir(parents=True)
        (run.bin.parent/'CMakeCache.txt').write_text('MGMP_LAB_PAIR:BOOL=OFF\n')
        (run.root/'solo').mkdir()

        def preflight(folder, cfg):
            base = folder/'mgmp-lab'/run.account
            slot = base/'campaign01.sav'
            if folder.name == 'baseline':
                self.assertNotIn('control_key', cfg['debug'])
                base.mkdir(parents=True)
                slot.write_bytes(self.original if fresh is None else fresh)
                (base/self.marker.name).write_text(lab.sha(slot).hex(), encoding='ascii')
            else:
                self.assertEqual(cfg['debug']['control_key'], run.key)
            (folder/'preflight.log').write_bytes(b'VERIFIED 1\nLAB '+lab.sha(slot).hex()[:12].encode()+b'\n')
            return slot

        run.preflight = preflight
        return run

    def test_new_origin_only_in_independent_verified_deployment(self):
        name = self.package(self.original, dict(pair=[2, 1], food=0, pack=[2]))
        run = self.setup_run(name)
        meta, (source, expected) = saves.read_package(name)
        with patch.object(saves, 'project', wraps=saves.project) as project:
            slot = run.prepare_copy('solo', run.root/'solo')
        # Reuse the validated delta for the report. Do not inspect the
        # same baseline again just to find out which resource changed.
        self.assertEqual([len(c.args) for c in project.call_args_list], [1, 2])
        self.assertEqual(run.report['changes'], dict(gold=False, food=True, pack=1, unpack=0,
                                                     swap_worn=0, unequip=0))
        self.assertEqual(slot.read_bytes(), expected)
        self.assertEqual(saves.read_preflight_copy(run.root.name, 'solo'), (expected, True))
        self.assertEqual(saves.read_preflight_copy(run.root.name, 'baseline'), (source, True))
        self.assertEqual(list(saves.handles()), [self.handle])
        self.assertEqual(saves.read_package(name), (meta, [source, expected]))
        self.assertFalse(os.path.samefile(slot, self.root/name/'candidate.sav'))
        with self.assertRaisesRegex(lab.Stop, 'requires_empty_solo_lab'):
            run.prepare_copy('solo', run.root/'solo')
        self.assertEqual(slot.read_bytes(), expected)
        slot.write_bytes(source)
        with self.assertRaisesRegex(lab.Stop, 'candidate_changed'):
            run.verify_deployment()
        self.assertEqual(self.file.read_bytes(), self.original)

    def test_changed_copy_blocks_load_before_dispatch_and_marks_failure(self):
        run = self.setup_run(self.package(self.original, dict(pair=[1, 2], gold=0)))
        slot = run.prepare_copy('solo', run.root/'solo')
        self.assertTrue(run.report['changes']['gold'])
        self.assertFalse(run.report['changes']['food'])
        slot.write_bytes(self.original)
        with patch.object(lab.Lab, 'probe', side_effect=lambda: run.act('game load-lab')), \
                patch.object(lab, 'control') as send, self.assertRaisesRegex(lab.Stop, 'candidate_changed'):
            run.probe()
        send.assert_not_called()
        self.assertEqual(run.report['native_load'], 'FAIL')
        self.assertEqual(run.report['native_box'], 'NOT_RUN')
        self.assertEqual(self.file.read_bytes(), self.original)

    def test_unrelated_or_modified_input_stops_before_candidate_creation(self):
        name = self.package(self.original, dict(pair=[1, 2], gold=9))
        run = self.setup_run(name, fresh=image('guest'))
        with self.assertRaisesRegex(lab.Stop, 'source_mismatch'):
            run.prepare_copy('solo', run.root/'solo')
        self.assertFalse(list((run.root/'solo').iterdir()))
        meta, _ = saves.read_package(name)
        for reason, data in [('pristine_source_required', dict(meta, matches_origin=1)),
                             ('template_replay_mismatch', dict(meta, plan=dict(meta['plan'], gold=10)))]:
            (self.root/name/'recipe.json').write_text(json.dumps(data))
            run = self.setup_run(name)
            with self.assertRaisesRegex(lab.Stop, reason):
                run.prepare_copy('solo', run.root/'solo')
            self.assertFalse(list((run.root/'solo').iterdir()))
        run = self.setup_run(name)
        (run.bin.parent/'CMakeCache.txt').write_text('MGMP_LAB_PAIR:BOOL=ON\n')
        with self.assertRaisesRegex(lab.Stop, 'unpaired_build'):
            run.prepare_copy('solo', run.root/'solo')

    def snapshot(self, data):
        view, = saves.project(data)
        cats = [dict(id=800000+c['ref'], identity=990000+c['ref'], level=c['level'], job=c['job'],
                     saved_outdoor=c['saved_outdoor'], live_location='assigned',
                     gear=[v['item'] if v else '' for v in c['worn']]) for c in view['cats']]
        committed = dict(sha256=hashlib.sha256(data).hexdigest(), gold=view['gold'], food=view['food'])
        return dict(state=dict(role='solo', home_source='last_lab_save', connected=False, switching=False,
                               scene='House', scene_controllable=True, local=dict(ids=[]),
                               day=view['day'], committed_home=committed), data=dict(cats=cats, party=[]))

    def test_observation_binds_exact_resource_inventory_and_roster(self):
        data, plan, _ = templates.derive(self.original, dict(pair=[2, 1], food=7, pack=[1], swap_worn=[2]))
        view = self.snapshot(data)
        def verify(v):
            return live.verify_home(data, data, plan['pair'], v)
        self.assertEqual(list(verify(view).items()), [(800002, 990002), (800001, 990001)])
        expected, actual = saves.project(data, data)
        actual['cats'].reverse()
        for cat, n in zip(actual['cats'], [1, 2], strict=True):
            cat['cat'] = n
        reordered = self.snapshot(data)
        reordered['data']['cats'].reverse()
        with patch.object(saves, 'project', return_value=[expected, actual]):
            self.assertEqual(verify(reordered), {800002: 990002, 800001: 990001})
        for reason, change in [('template_home_unavailable', dict(cats_truncated=True)),
                               ('template_home_unavailable', dict(connected=True)),
                               ('committed_image_unconfirmed', dict(committed_home={})),
                               ('template_day_mismatch', dict(day=8))]:
            with self.assertRaisesRegex(lab.Stop, reason):
                verify(dict(view, state=dict(view['state'], **change)))
        for bad, reason in [(dict(food=5), 'food'), (dict(pack=[2]), 'inventory'),
                            (dict(swap_worn=[]), 'roster')]:
            current, _, _ = templates.derive(self.original, dict(plan, **bad))
            with self.assertRaisesRegex(lab.Stop, 'template_'+reason+'_mismatch'):
                live.verify_home(data, current, plan['pair'], self.snapshot(current))
        for field, value, reason in [('id', 800002, 'duplicate'), ('identity', 990002, 'duplicate'),
                                     ('saved_outdoor', True, 'placement'), ('live_location', 'other', 'placement'),
                                     ('job', 'wrong', 'resident'), ('gear', ['']*5, 'gear')]:
            frame = self.snapshot(data)
            frame['data']['cats'][0][field] = value
            with self.assertRaisesRegex(lab.Stop, 'live_'+reason):
                verify(frame)

    def test_template_load_reads_both_origins_but_does_not_place(self):
        with self.assertRaisesRegex(lab.Stop, 'choose_one_mode'):
            live.TemplateRun('unavailable', load_only=True, prepare_only=True)
        data = image('outdoor')
        self.marker.write_text(hashlib.sha256(data).hexdigest())
        self.log.write_bytes(b'VERIFIED 1\nLAB '+self.marker.read_bytes()[:12]+b'\n')
        name = self.package(data, dict(pair=[2, 1]))
        run = self.setup_run(name, fresh=data, load_only=True)
        run.prepare_copy('solo', run.root/'solo')
        view = self.snapshot(data)
        view['data']['cats'][1]['live_location'] = 'unassigned'
        with patch.object(run, 'act') as send:
            self.assertEqual(run.box(view), (800002, 800001))
            send.assert_not_called()
        self.assertEqual(run.report['native_load'], 'PASS')
        self.assertEqual(run.report['native_box'], 'NOT_RUN')
        self.assertEqual(run.report['initial_placements'], [
            dict(saved_outdoor=True, live_location='unassigned'),
            dict(saved_outdoor=False, live_location='assigned')])

    def test_template_pair_respects_order_checks_final_ownership_and_redacts(self):
        name = self.package(self.original, dict(pair=[2, 1], food=0))
        for bad in (False, True):
            run = self.setup_run(name)
            run.prepare_copy('solo', run.root/'solo')
            home = self.snapshot(run.candidate)
            a, b = home['data']['cats']
            party = [dict(a, owner='guest' if bad else 'solo'), dict(b, owner='solo')]
            final = dict(home, data=dict(home['data'], party=party),
                         state=dict(home['state'], local=dict(ids=[a['id'], b['id']])))
            def turn(*cats):
                return dict(state=dict(home['state'], local=dict(ids=[c['id'] for c in cats])),
                            data=dict(party=[dict(c, owner='solo') for c in cats]))
            frames = [turn(b), turn(b, a), turn(a), turn(a, b)]
            with patch.object(run, 'act', side_effect=frames) as act, patch.object(run, 'read', return_value=final):
                if bad:
                    with self.assertRaisesRegex(lab.Stop, 'template_party_mismatch'):
                        run.box(home)
                else:
                    self.assertEqual(run.box(home), (b['id'], a['id']))
                self.assertEqual([c.kwargs['cat'] for c in act.call_args_list], [b['id'], a['id'], b['id'], b['id']])
            self.assertEqual(run.report['native_box'], 'INCONCLUSIVE' if bad else 'PASS')
            for token in (name, run.key, run.account, '800002', '990001', 'sha256', str(self.root)):
                self.assertNotIn(token, json.dumps(run.report))

    def test_snapshot_mismatch_repeats_only_the_read(self):
        name = self.package(self.original)
        run = self.setup_run(name)
        run.prepare_copy('solo', run.root/'solo')
        view = self.snapshot(run.candidate)
        view['state']['committed_home']['sha256'] = '0'*64
        with patch.object(run, 'act') as send, patch.object(run, 'read', return_value=view) as read:
            with self.assertRaisesRegex(lab.Stop, 'committed_image_unconfirmed'):
                run.box(view)
            self.assertEqual(read.call_count, 2)
            send.assert_not_called()

    def test_verified_template_goal_ranking_and_resource_filters(self):
        catalog = progression.Catalog()
        catalog.add('map', 'alley', 'fixture', 'entry', [])
        catalog.add('map', 'desert', 'fixture', 'rule', [progression.need('clear', 'alley')])
        catalog.add('class', 'Medic', 'fixture', 'class_rule', [])
        host = self.package(image('journal'), dict(pair=[1, 2], gold=10, pack=[1, 2]))
        guest = self.package(image('guest'))
        self.assertEqual(goals.choose(catalog, ('map', 'desert'))['template'], host)
        self.assertEqual(goals.choose(catalog, ('map', 'alley'), gold=11)['template'], guest)
        self.assertEqual(goals.choose(catalog, ('map', 'alley'), carry=['Stick']*2)['template'], host)
        self.assertEqual(goals.choose(catalog, ('map', 'alley'), carry=['Shield'])['template'], guest)
        self.assertEqual(goals.evaluate(catalog, host, 'class', 'Medic')['evidence'], 'recorded')
        self.assertEqual(goals.evaluate(catalog, guest, 'class', 'Medic')['evidence'], 'unresolved')
        result = goals.choose(catalog, ('class', 'Medic'), other=('map', 'alley'), exact=True)
        self.assertEqual((result['host']['template'], result['guest']['template']), (host, guest))
        self.assertEqual(result['agreement']['verified_cats'], 4)
        self.assertFalse(result['agreement']['joint_launch'])
        for kw in (dict(gold=11, exact=True), dict(carry=['Tome']), dict(carry=['Stick']*3),
                   dict(food=1000000), dict(other=('map', 'alley'), act='lab')):
            with self.assertRaisesRegex(lab.Stop, 'no_verified_match'):
                goals.choose(catalog, ('map', 'desert'), **kw)

    def test_goal_selection_refuses_colliding_cats_and_tampered_packages(self):
        catalog = progression.Catalog()
        catalog.add('map', 'alley', 'fixture', 'entry', [])
        host = self.package(self.original)
        guest = self.package(self.original, dict(pair=[2, 1]))
        with self.assertRaisesRegex(lab.Stop, 'no_verified_pair'):
            goals.choose(catalog, ('map', 'alley'), other=('map', 'alley'))
        (self.root/host/'candidate.sav').write_bytes(image('changed'))
        self.assertEqual(goals.choose(catalog, ('map', 'alley'))['template'], guest)
        with self.assertRaisesRegex(lab.Stop, 'template_changed'):
            goals.evaluate(catalog, host, 'map', 'alley')

    def test_mixed_templates_need_proof_of_each_requested_difference(self):
        catalog = progression.Catalog()
        catalog.add('map', 'alley', 'fixture', 'entry', [])
        target = ('map', 'alley')
        a = self.package(image('journal'), dict(pair=[1, 2], food=12, pack=[1, 2]))
        b = self.package(image('guest-journal'), dict(pair=[2, 1], gold=5))
        required = ('progress', 'classes', 'bosses', 'journal', 'routes', 'flags', 'day', 'gear',
                    'resources', 'backpack', 'storage')
        result = goals.choose(catalog, target, other=target, gold=100, carry=['Stick']*2, guest_food=100,
                              guest_carry=['Shield'], different=required, exact=True)
        self.assertEqual((result['host']['template'], result['guest']['template']), (a, b))
        evidence = result['agreement']['differences']
        self.assertEqual(set(evidence), set(templates.DIFFERENCES))
        self.assertEqual({k for k, v in evidence.items() if v}, set(required))
        self.assertIs(evidence['tasks'], False)
        self.assertEqual(templates.pair(b, a)['differences'], evidence)
        parser = argparse.ArgumentParser()
        goals.add_commands(parser.add_subparsers(dest='command', required=True))
        args = parser.parse_args('choose map alley --other map alley --guest-food 100 --guest-carry Shield '
                                 '--gold 100 --different progress --different classes'.split())
        match = goals.execute(catalog, args)
        self.assertEqual((match['host']['template'], match['guest']['template']), (a, b))
        self.assertEqual(match['required_differences'], ['progress', 'classes'])
        with self.assertRaisesRegex(lab.Stop, 'guest_goal_required'):
            goals.execute(catalog, parser.parse_args('choose map alley --guest-gold 0'.split()))
        self.assertNotIn('sha256', json.dumps(result))
        self.assertNotIn('variant', json.dumps(result))
        with self.assertRaisesRegex(lab.Stop, 'no_verified_pair'):
            goals.choose(catalog, target, other=target, different=['progress', 'tasks'])
        with self.assertRaisesRegex(lab.Stop, 'no_verified_match'):
            goals.choose(catalog, target, other=target, guest_carry=['Shield']*2)
        for fields in [dict(different=['gear']), dict(guest_carry=['Shield']), dict(guest_gold=3)]:
            with self.assertRaisesRegex(lab.Stop, 'guest_goal_required'):
                goals.choose(catalog, target, **fields)
        for fields in [dict(different=['day', 'day']), dict(different=['all']), dict(guest_gold=-1),
                       dict(guest_food=True), dict(guest_carry=['unknown'])]:
            with self.assertRaises(lab.Stop):
                goals.choose(catalog, target, other=target, **fields)

    def test_unreadable_progress_does_not_imply_a_difference(self):
        catalog = progression.Catalog()
        catalog.add('map', 'alley', 'fixture', 'entry', [])
        target = ('map', 'alley')
        host = self.package(self.original)
        other = altered(image('guest'), "UPDATE properties SET data=1 WHERE key='mapflag_DesertUnlocked'")
        guest = self.package(other)
        result = templates.pair(host, guest)['differences']
        for key in ('progress', 'classes', 'bosses', 'journal', 'tasks'):
            self.assertIsNone(result[key])
        self.assertTrue(result['day'] and result['gear'])
        self.assertFalse(result['flags'] or result['resources'] or result['backpack'])
        with self.assertRaisesRegex(lab.Stop, 'no_verified_pair') as exc:
            goals.choose(catalog, target, other=target, different=['progress'])
        self.assertEqual(exc.exception.status, 'INCONCLUSIVE')
        # A new, eligible template lets the same search proceed.
        fresh = self.package(image('guest-journal'))
        match = goals.choose(catalog, target, other=target, carry=['Original'], different=['progress'])
        self.assertEqual(match['guest']['template'], fresh)
        self.assertIsNone(match['agreement']['differences']['classes'])

    def test_exact_item_variants_without_order_or_row_number_bias(self):
        a, b = saves.project(image('journal'), image('journal'))
        pairs = ([1, 2], [2, 1])
        b['inventory']['storage'].reverse()
        b['cats'].reverse()
        b['unlocks']['classes'].reverse()
        self.assertTrue(all(x is False for x in templates.differences([a, b], pairs).values()))
        b['inventory']['storage'][-1] = b['inventory']['storage'][-2]
        b['journal']['npc_goals'] = ['steven']
        delta = templates.differences([a, b], pairs)
        self.assertTrue(delta['storage'] and delta['tasks'] and delta['progress'])
        self.assertFalse(delta['gear'] or delta['classes'] or delta['journal'])
        # Ignore changes on an unselected cat and detect changes on the selected pair.
        b['cats'].append(dict(cat=3, worn=[None]*5))
        self.assertFalse(templates.differences([a, b], pairs)['gear'])
        self.assertTrue(templates.differences([a, b], ([1, 2], [1, 3]))['gear'])

    def test_replacement_before_pairing_invalidates_goal_selection(self):
        host = self.package(self.original)
        guest = self.package(image('guest'))
        pins = tuple(templates.selection_key(*templates.replay(n)[:2]) for n in (host, guest))
        self.assertEqual(templates.pair(host, guest, pins=pins)['verified_cats'], 4)
        for change in [dict(pair=[2, 1]), dict(pair=[1, 2], gold=1)]:
            replacement = self.package(image('guest'), change)
            with self.assertRaisesRegex(lab.Stop, 'template_changed'):
                templates.pair(host, replacement, pins=pins)

    def test_different_homes_agree_only_on_overlapping_routes(self):
        host = self.package(self.original)
        guest = self.package(image('guest'))
        for a, b in [(host, guest), (guest, host)]:
            r = templates.pair(a, b)
            self.assertEqual(r['scope'], 'offline_box_vote')
            self.assertEqual(r['verified_cats'], 4)
            self.assertEqual(r['owners'], [2, 2])
            self.assertTrue(r['day_mismatch'] and r['normal_only'])
            self.assertEqual(r['common'], ['alley'])
            self.assertFalse(r['joint_launch'])
            for choice in [dict(act='desert'), dict(preference='hard')]:
                with self.assertRaisesRegex(lab.Stop, 'route_unavailable'):
                    templates.pair(a, b, **choice)
        extra = altered(image('guest'), "UPDATE properties SET data=1 WHERE key='mapflag_DesertUnlocked'")
        result = templates.pair(host, self.package(extra), 'desert', 'hard')
        self.assertFalse(result['normal_only'])
        self.assertEqual(result['common'], ['alley', 'desert'])
        self.assertEqual(result['preference'], 'hard')

    def test_template_departure_requires_both_identities_jobs_and_carried_item(self):
        before, checkpoint = self.original, image('adventure')
        jobs = {1: 'Colorless', 2: 'Fighter'}
        # The native checkpoint orders the cats differently. Bind each
        # assignment to a persistent identity instead of a roster position.
        with patch.object(saves, 'project', wraps=saves.project) as project:
            proof = templates.launch(before, checkpoint, expected_jobs=jobs)
        project.assert_called_once_with(before, checkpoint)
        self.assertEqual(proof, dict(verified_cats=2, verified_jobs=2, carried=1, bag=1))
        for data, expected, reason, status in [
                (checkpoint, {1: jobs[1], 3: jobs[2]}, 'departure_pair_changed', 'FAIL'),
                (checkpoint, {}, 'departure_pair_changed', 'FAIL'),
                (checkpoint, {1: jobs[2], 2: jobs[1]}, 'departure_jobs_changed', 'FAIL'),
                (before, jobs, 'missing_private_checkpoint', 'INCONCLUSIVE'),
                (image('guest-start'), jobs, 'unknown_departing_cat', 'FAIL'),
                (image('extra-item'), jobs, 'loadout_rejected', 'FAIL')]:
            with self.subTest(reason=reason), self.assertRaisesRegex(lab.Stop, reason) as raised:
                templates.launch(before, data, expected_jobs=expected)
            self.assertEqual(raised.exception.status, status)

        def bag(data, items):
            return altered(data, "UPDATE files SET data=? WHERE key='inventory_backpack'", (items,))

        with saves.database(checkpoint) as db:
            payload = saves.data_file(db, 'inventory_backpack')
        self.assertEqual(payload[:4], bytes([1, 0, 0, 0]))
        # Sort position changes are native. A second planned copy still
        # requires a second item in the checkpoint.
        resorted = bag(checkpoint, payload[:-6]+b'ABCD'+payload[-2:])
        self.assertEqual(templates.launch(before, resorted, expected_jobs=jobs), proof)
        missing = bag(checkpoint, bytes(4))
        duplicate = bag(before, bytes([2, 0, 0, 0])+2*payload[4:])
        self.assertEqual(templates.launch(before, missing)['bag'], 0)
        for home, saved in [(before, missing), (duplicate, checkpoint)]:
            with self.assertRaisesRegex(lab.Stop, 'planned_item_missing') as raised:
                templates.launch(home, saved, expected_jobs=jobs)
            self.assertEqual(raised.exception.status, 'FAIL')

    def test_template_launch_refuses_assigned_job_before_deploying(self):
        name = self.package(self.original)
        run = self.setup_run(name, to_map=True)
        self.assertEqual(run.report['scenario'], 'template-launch')
        with self.assertRaisesRegex(lab.Stop, 'need_two_colorless_residents'):
            run.prepare_copy('solo', run.root/'solo')
        self.assertFalse(list((run.root/'solo').iterdir()))
        self.assertEqual(run.report['native_launch'], 'NOT_RUN')

    def test_launch_requires_map_and_private_checkpoint_after_close(self):
        run = live.TemplateRun('unused', to_map=True)
        with patch.object(lab.Lab, 'depart') as depart:
            run.report['launch_checkpoint'] = 'ActSelection'
            with self.assertRaisesRegex(lab.Stop, 'map_not_observed'):
                run.depart()
            self.assertFalse(run.arrived)
            run.report.update(launch_checkpoint='Map', selected_jobs=['Colorless', 'Fighter'])
            run.depart()
            self.assertEqual(depart.call_count, 2)
        run.original = run.candidate = self.original
        run.plan = dict(pair=[1, 2])
        self.assertEqual(run.report['native_launch'], 'INCONCLUSIVE')
        with patch.object(lab.Lab, 'cleanup') as close, patch.object(saves, 'read_preflight_copy',
                side_effect=[(run.original, True), (image('adventure'), False)]):
            run.cleanup()
            close.assert_called_once()
        self.assertEqual(run.report['native_launch'], 'PASS')
        self.assertEqual(run.report['departure']['carried'], 1)
        self.assertNotIn('departure', run.report['uncovered'])
        self.assertIn('battle', run.report['uncovered'])

    def test_repeated_selection_cannot_collapse_into_valid_job_mapping(self):
        run = live.TemplateRun('unused', to_map=True)
        run.original = run.candidate = self.original
        run.arrived = True
        run.plan = dict(pair=[1, 2, 1])
        run.report['selected_jobs'] = ['Colorless', 'Fighter', 'Colorless']
        with patch.object(lab.Lab, 'cleanup'), patch.object(saves, 'read_preflight_copy',
                side_effect=[(run.original, True), (image('adventure'), False)]):
            with self.assertRaisesRegex(lab.Stop, 'departure_pair_changed'):
                run.cleanup()
        self.assertEqual(run.report['native_launch'], 'FAIL')
        self.assertNotIn('departure', run.report)

    def test_two_historical_starts_require_independent_identity_and_original_inventory(self):
        host = self.package(self.original)
        guest = self.package(image('guest'))
        a, b = image('adventure'), image('guest-start')
        self.assertEqual(templates.launch(self.original, a),
                         dict(scope='offline_private_launch', pair=[2, 1], verified_cats=2, bag=1))
        with self.assertRaisesRegex(lab.Stop, 'unknown_departing_cat') as raised:
            templates.launch(self.original, b)
        self.assertEqual(raised.exception.status, 'BLOCKED')
        r = templates.pair(host, guest, starts=[a, b])
        self.assertEqual(r['scope'], 'offline_joint_launch')
        self.assertEqual(r['shared_bag'], 2)
        self.assertTrue(r['joint_launch'])
        self.assertEqual(r['native_load'], 'NOT_RUN')
        self.assertEqual(r['settlement'], 'NOT_RUN')
        self.assertTrue(templates.pair(guest, host, starts=[b, a])['joint_launch'])
        for starts, reason in [([a, a], 'private_launch_rejected'), ([b, a], 'private_launch_rejected'),
                               ([a, image('guest-other')], 'actual_route_changed'),
                               ([image('extra-item'), b], 'loadout_rejected'), ([a], 'incomplete_starts')]:
            with self.subTest(reason=reason), self.assertRaisesRegex(lab.Stop, reason):
                templates.pair(host, guest, starts=starts)

    def test_duplicate_and_combined_bag_limits(self):
        host = self.package(self.original)
        with self.assertRaisesRegex(lab.Stop, 'two_templates_required'):
            templates.pair(host, host)
        with self.assertRaisesRegex(lab.Stop, 'overlapping_cats'):
            templates.pair(host, self.package(self.original, dict(pair=[2, 1])))
        with saves.database(self.original) as db:
            item = saves.data_file(db, 'inventory_backpack')[4:]
        full = altered(image('guest'), "UPDATE files SET data=? WHERE key='inventory_backpack'",
                       ((32).to_bytes(4, 'little')+item*32,))
        with self.assertRaisesRegex(lab.Stop, 'combined_backpack_limit'):
            templates.pair(host, self.package(full))

    def test_probe_is_framed_and_bounded(self):
        packet, _ = saves.payload(self.original)
        for content in (b'', packet[:-1], packet+b'x', b'\xff'*4):
            r = subprocess.run([saves.PROBE, '--inspect'], input=content, capture_output=True)
            self.assertNotEqual(r.returncode, 0)
            self.assertFalse(r.stdout)


if __name__ == '__main__':
    unittest.main()
