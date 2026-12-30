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
from automation import lab, save_lab as saves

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

    def test_probe_is_framed_and_bounded(self):
        packet, _ = saves.payload(self.original)
        for content in (b'', packet[:-1], packet+b'x', b'\xff'*4):
            r = subprocess.run([saves.PROBE, '--inspect'], input=content, capture_output=True)
            self.assertNotEqual(r.returncode, 0)
            self.assertFalse(r.stdout)


if __name__ == '__main__':
    unittest.main()
