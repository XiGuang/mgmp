"""Inspect and compare verified lab homes. No connection to a running game."""
import argparse
from collections import Counter
from contextlib import closing, contextmanager
import hashlib
import json
import os
from pathlib import Path
import re
import sqlite3
import stat
import struct
import subprocess
import sys

if __package__:
    from . import lab
else:
    import lab

PROBE = lab.ROOT / 'build/Release/mgmp_save_probe.exe'
MAX_BYTES = 4 << 20
SOURCE = re.compile(r'(lab-[0-9]{8}-[0-9]{6}-[a-z0-9_-]{8})/(solo|host|guest)')
TEMPLATE = re.compile(r'template-[0-9a-f]{16}')
BUCKETS = ('storage', 'backpack', 'trash')
TABLES = ('cats', 'files', 'properties', 'furniture', 'winning_teams')
check = lab.check


def plain(path, *, directory=False):
    info = path.lstat()
    check(path.resolve(strict=True) == path.absolute() and
          not getattr(info, 'st_file_attributes', 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT and
          (stat.S_ISDIR(info.st_mode) if directory else stat.S_ISREG(info.st_mode) and info.st_nlink == 1),
          'non_private_path')
    return info


def directory(*parts):
    path = lab.RESULTS
    plain(path.parent, directory=True)
    plain(path, directory=True)
    for part in parts:
        check(part not in ('.', '..') and re.fullmatch(r'[A-Za-z0-9_-]+', part), 'bad_source')
        path = path / part
        plain(path, directory=True)
    return path


def read_file(path, limit=MAX_BYTES):
    before = plain(path)
    check(0 < before.st_size <= limit, 'invalid_size')
    with path.open('rb') as f:
        data = f.read(limit + 1)
        actual = os.fstat(f.fileno())
    after = plain(path)
    check(all(os.path.samestat(before, x) and x.st_nlink == 1 and
              x.st_size == len(data) == before.st_size and x.st_mtime_ns == before.st_mtime_ns
              for x in (actual, after)), 'source_changed')
    return data


def standalone(path):
    for ext in ('-wal', '-shm', '-journal'):
        check(not os.path.lexists(str(path)+ext), 'uncheckpointed_copy')


def unique(pairs):
    check(len(pairs) == len(dict(pairs)), 'duplicate_field')
    return dict(pairs)


def read_package(handle):
    check(TEMPLATE.fullmatch(handle), 'invalid_template')
    root = directory(handle)
    meta = json.loads(read_file(root/'recipe.json', 16384), object_pairs_hook=unique)
    check(type(meta) is dict and meta.get('schema') == 'lab-home-v1'
          and meta.get('mod') == lab.BUILD and meta.get('game_build') == lab.STEAM_BUILD
          and type(meta.get('plan')) is dict, 'invalid_template')
    images = []
    for key in ('source', 'candidate'):
        path = root / (key+'.sav')
        standalone(path)
        image = read_file(path)
        standalone(path)
        check(hashlib.sha256(image).hexdigest() == meta.get(key+'_sha256'), 'template_changed', 'FAIL')
        images.append(image)
    return meta, images


def read_source(handle):
    # Callers cannot name a path, an account or a game slot. Only the current
    # checkout's preflighted runs are searchable. Never look under APPDATA.
    if TEMPLATE.fullmatch(handle):
        _, images = read_package(handle)
        return images[1], None
    match = SOURCE.fullmatch(handle)
    check(match, 'bad_source')
    return read_preflight_copy(*match.groups())


def read_preflight_copy(run, side):
    role = directory(run, side)
    log = read_file(role / 'preflight.log', 256*1024)
    lab.verify_preflight(0, log)
    roots = list(directory(run, side, 'mgmp-lab').iterdir())
    check(len(roots) == 1 and re.fullmatch(r'[0-9]{1,20}', roots[0].name), 'ambiguous_lab')
    base = directory(run, side, 'mgmp-lab', roots[0].name)
    origin = read_file(base / 'campaign01.origin.sha256', 64)
    check(re.fullmatch(rb'[0-9a-f]{64}', origin) and
          re.findall(rb'(?m)^LAB[ \t]+([0-9a-f]{12})(?=\s|$)', log) == [origin[:12]], 'lab_origin_changed')
    path = base / 'campaign01.sav'
    standalone(path)
    data = read_file(path)
    standalone(path)
    return data, hashlib.sha256(data).hexdigest().encode() == origin


def handles():
    for root in sorted(directory().iterdir(), reverse=True):
        for role in ('solo', 'host', 'guest'):
            name = root.name+'/'+role
            if SOURCE.fullmatch(name):
                try:
                    read_source(name)
                except (OSError, lab.Stop):
                    continue
                yield name


@contextmanager
def database(image, *, writable=False):
    """Only deserialize an in-memory copy. A WAL header is restored on export."""
    check(512 <= len(image) <= MAX_BYTES and image.startswith(b'SQLite format 3\0')
          and image[18:20] in (b'\1\1', b'\2\2'), 'invalid_image')
    with closing(sqlite3.connect(':memory:')) as db:
        db.setconfig(sqlite3.SQLITE_DBCONFIG_DEFENSIVE, True)
        db.setconfig(sqlite3.SQLITE_DBCONFIG_TRUSTED_SCHEMA, False)
        db.setconfig(sqlite3.SQLITE_DBCONFIG_ENABLE_TRIGGER, False)
        db.setlimit(sqlite3.SQLITE_LIMIT_LENGTH, MAX_BYTES)
        db.setlimit(sqlite3.SQLITE_LIMIT_ATTACHED, 0)
        db.setlimit(sqlite3.SQLITE_LIMIT_COLUMN, 32)
        budget = iter(range(5000))
        db.set_progress_handler(lambda: next(budget, None) is None, 1000)
        db.execute('PRAGMA temp_store=MEMORY')
        db.deserialize(image[:18] + b'\1\1' + image[20:])
        if not writable:
            db.execute('PRAGMA query_only=ON')
        seen = set()
        for kind, name, sql in db.execute('SELECT type,name,sql FROM sqlite_schema'):
            if kind == 'index' and sql is None and name.startswith('sqlite_autoindex_'):
                continue
            check(kind == 'table' and name in TABLES and name not in seen and type(sql) is str,
                  'unsupported_schema')
            key = 'TEXT' if name in ('properties', 'files') else 'INTEGER'
            data = 'ANY' if name == 'properties' else 'BLOB'
            expected = f'CREATE TABLE {name}(key {key} PRIMARY KEY,data {data}) STRICT'
            check(re.sub(r'\s+', '', sql).lower() == expected.replace(' ', '').lower(), 'unsupported_schema')
            seen.add(name)
        check({'properties', 'files', 'cats'} <= seen, 'missing_tables')
        check(db.execute('PRAGMA quick_check(1)').fetchall() == [('ok',)], 'damaged_image')
        yield db


def data_file(db, name):
    row = db.execute('SELECT data FROM files WHERE key=?', (name,)).fetchone()
    check(row is None or type(row[0]) is bytes and row[0], 'invalid_file_record')
    return row[0] if row else b''


def stat_value(db, key, default=None):
    row = db.execute('SELECT data FROM properties WHERE key=?', (key,)).fetchone()
    value = row[0] if row else default
    check(type(value) is int and 0 <= value <= 1_000_000_000, 'invalid_resource')
    return value


def adventure(db):
    running = stat_value(db, 'on_adventure', 0)
    if not running:
        return [b''], None
    data = data_file(db, 'adventure_state')
    check(running == 1 and len(data) >= 12, 'invalid_adventure')
    version, n = struct.unpack_from('<IQ', data)
    check(version == 5 and 1 <= n <= 4 and len(data) >= 12+n*8, 'invalid_adventure')
    keys = struct.unpack_from('<'+'Q'*n, data, 12)
    check(len(set(keys)) == n and all(0 < k < 2**63 for k in keys), 'invalid_adventure_roster')
    meta = dict(count=n, day=stat_value(db, 'current_day'), gold=stat_value(db, 'house_gold'),
                food=stat_value(db, 'house_food'))
    blocks = [json.dumps(meta).encode('ascii')]
    for key in keys:
        row = db.execute('SELECT data FROM cats WHERE key=?', (key,)).fetchone()
        check(row and type(row[0]) is bytes and 0 < len(row[0]) <= 65536, 'invalid_adventure_roster')
        blocks.append(row[0])
    balances = {k: stat_value(db, 'adventure_'+k, 0) for k in ('coins', 'food', 'furniture_boxes')}
    return blocks, balances


def payload(image):
    with database(image) as db:
        flags = {}
        for key, value in db.execute('SELECT key,data FROM properties'):
            if re.fullmatch(r'(?:mapflag_|map_unlock_|unlock_beanies_|sfunlockcounter_)[A-Za-z0-9_]{1,105}', key):
                flags[key] = value if type(value) is int else None
        party, balances = adventure(db)
        blocks = [image, *party, *(data_file(db, 'inventory_'+bucket) for bucket in BUCKETS),
                  json.dumps(flags, separators=(',', ':')).encode('ascii'),
                  data_file(db, 'npc_progress'), data_file(db, 'unlocks')]
        return b''.join(struct.pack('<I', len(b))+b for b in blocks), balances


def probe(mode, packet):
    check(mode in ('--inspect', '--compare', '--derive', '--launch', '--pair'), 'unsupported_probe')
    check(PROBE.is_file(), 'build_save_probe')
    plain(PROBE)
    run = subprocess.run([PROBE, mode], input=packet, capture_output=True, timeout=15)
    if run.returncode:
        reason = run.stderr.decode('ascii', 'ignore')
        known = ('unsupported_campaign', 'home_required', 'invalid_route_flags', 'duplicate_resident',
                 'invalid_adventure', 'invalid_inventory', 'invalid_flag_value', 'bad_resident', 'invalid_flags',
                 'invalid_index', 'duplicate_item', 'quest_item', 'backpack_limit', 'invalid_pair',
                 'bad_slot', 'duplicate_slot', 'empty_slot', 'not_selected', 'outfit_roundtrip',
                 'loadout_rejected', 'inventory_changed', 'selection_changed', 'private_launch_rejected', 'planned_item_missing',
                 'box_exchange_failed', 'route_exchange_failed', 'box_selection_failed', 'overlapping_cats',
                 'roster_changed', 'owner_changed', 'box_ready_failed', 'ready_unconfirmed', 'route_unavailable',
                 'route_not_agreed', 'actual_route_changed', 'loadout_prepare_failed', 'joint_launch_rejected',
                 'joint_inspection_failed', 'incomplete_starts')
        raise lab.Stop(reason if reason in known else 'probe_failed')
    return run.stdout


def project(*images):
    check(len(images) in (1, 2), 'invalid_image_count')
    packets = [payload(image) for image in images]
    packet = b''.join(item[0] for item in packets)
    mode = '--inspect' if len(images) == 1 else '--compare'
    result = json.loads(probe(mode, packet))
    check(type(result) is list and len(result) == len(images), 'invalid_projection')
    for view, (_, balances) in zip(result, packets, strict=True):
        view['adventure'] = balances
        for cat in view['cats']:
            cat['age'] = view['day'] - cat.pop('birthday')
            for item in cat['worn']:
                if item:
                    del item['bytes']
        for items in view['inventory'].values():
            for item in items:
                del item['bytes']
    return result


def rows(image):
    with database(image) as db:
        present = {r[0] for r in db.execute("SELECT name FROM sqlite_schema WHERE type='table'")}
        # Only fixed table names from the closed schema. No keys or payloads
        # from these internal maps are emitted in the public row counts.
        db.text_factory = bytes
        return {name: {key: (kind, value) for key, kind, value in db.execute(
            'SELECT key,typeof(data),data FROM '+name)} for name in TABLES if name in present}


def changes(a, b):
    return {k: dict(before=a.get(k), after=b.get(k)) for k in sorted(a.keys() | b.keys())
            if k not in a or k not in b or a[k] != b[k]}


def difference(images, views):
    a, b = views
    old, new = rows(images[0]), rows(images[1])
    counts = {}
    for name in TABLES:
        x, y = old.get(name, {}), new.get(name, {})
        counts[name] = dict(added=len(y.keys()-x.keys()), removed=len(x.keys()-y.keys()),
                            changed=sum(x[k] != y[k] for k in x.keys() & y.keys()),
                            presence_changed=(name in old) != (name in new))
    cats, inventory = {}, {}
    x, y = ({c['ref']: c for c in v['cats']} for v in views)
    for ref in sorted(x.keys() | y.keys()):
        if ref not in x or ref not in y:
            cats[ref] = dict(status='entered_view' if ref in y else 'left_view')
        else:
            fields = changes(x[ref], y[ref])
            if fields:
                cats[ref] = dict(status='changed', fields=fields)
    for bucket in BUCKETS:
        before, after = ([it['variant'] for it in v['inventory'][bucket]] for v in views)
        if before != after:
            inventory[bucket] = dict(added=list((Counter(after)-Counter(before)).elements()),
                                     removed=list((Counter(before)-Counter(after)).elements()),
                                     order_changed=before != after and Counter(before) == Counter(after))
    files = [im.get('files', {}) for im in (old, new)]
    return dict(bytes_equal=images[0] == images[1], tables=counts,
                home=changes(*({k: v[k] for k in ('phase', 'day', 'gold', 'food', 'routes', 'adventure')} for v in views)),
                flags=changes(a['flags'], b['flags']), roster=cats, inventory=inventory,
                progress=changes(*({k: v[k] for k in ('journal', 'unlocks')} for v in views)),
                collections={k: files[0].get(k.encode()) != files[1].get(k.encode())
                             for k in ('house_state', 'npc_progress', 'unlocks')})


def execute(args):
    if args.command == 'list':
        return dict(sources=list(handles()), scope='discovery')
    names = [args.source] if args.command == 'inspect' else [args.source, args.other]
    pairs = [read_source(n) for n in names]
    images = [pair[0] for pair in pairs]
    views = project(*images)
    result = dict(scope='campaign_snapshot', matches_origin=[p[1] for p in pairs], homes=views)
    if len(images) == 2:
        result['changes'] = difference(images, views)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest='command', required=True)
    sub.add_parser('list')
    for command in ('inspect', 'diff'):
        p = sub.add_parser(command)
        p.add_argument('source')
        if command == 'diff':
            p.add_argument('other')
    return report_command(parser.parse_args(), execute)


def report_command(args, action):
    report = dict(scenario=args.command, mode='offline_lab_copy', started=lab.utc(),
                  mod=lab.BUILD, game_build=lab.STEAM_BUILD, status='BLOCKED', reason=None,
                  battles=0, player_actions=0, host_actions=0, guest_actions=0, compared_turns=0,
                  first_divergence=None, fix=None, uncovered=['native_load', 'gameplay', 'battle'])
    try:
        report['commit'] = subprocess.check_output(['git', '-C', lab.ROOT, 'rev-parse', 'HEAD'],
                                                   stderr=subprocess.DEVNULL, text=True).strip()
        report.update(action(args), status='PASS')
    except lab.Stop as exc:
        report.update(reason=str(exc), status=exc.status)
    except (OSError, UnicodeError, sqlite3.Error, ValueError, TypeError, KeyError,
            subprocess.SubprocessError, RecursionError):
        report['reason'] = 'source_or_parser_unavailable'
    report['ended'] = lab.utc()
    print(json.dumps(report, separators=(',', ':'), ensure_ascii=True, allow_nan=False))
    return 0 if report['status'] == 'PASS' else 1 if report['status'] == 'FAIL' else 2


if __name__ == '__main__':
    sys.exit(main())
