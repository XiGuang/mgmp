"""Build and replay a private, offline lab template. No deployment or save restoration."""
import argparse
from collections import Counter
import hashlib
import json
import os
import secrets
import struct
import sys

if __package__:
    from . import lab, save_lab as saves
else:
    import lab
    import save_lab as saves

check = lab.check
FIELDS = ('pair', 'pack', 'unpack', 'swap_worn', 'unequip')


def normalize(recipe, home):
    check(home['phase'] == 'home', 'home_required')
    check(type(recipe) is dict and 'pair' in recipe and
          set(recipe) <= {*FIELDS, 'gold', 'food'}, 'invalid_plan')
    result = {k: recipe.get(k, []) for k in FIELDS}
    check(all(type(v) is list for v in result.values()), 'invalid_plan')
    for field, low, high, limit in [('pair', 1, len(home['cats']), 2),
                                     ('pack', 1, len(home['inventory']['storage']), 32),
                                     ('unpack', 1, len(home['inventory']['backpack']), 32),
                                     ('swap_worn', 0, 4, 5)]:
        values = result[field]
        check(len(values) <= limit and all(type(n) is int and low <= n <= high for n in values)
              and len(set(values)) == len(values), 'invalid_'+field)
    check(len(result['pair']) == 2, 'invalid_pair')
    check(len(result['unequip']) <= 10, 'invalid_unequip')
    for item in result['unequip']:
        check(type(item) is dict and set(item) == {'cat', 'slot'} and type(item['cat']) is int
              and item['cat'] in result['pair'] and type(item['slot']) is int and 0 <= item['slot'] < 5,
              'invalid_unequip')
    for k in ('gold', 'food'):
        target = recipe.get(k, home[k])
        check(type(target) is int and 0 <= target <= home[k], 'invalid_'+k)
        result[k] = target
    return result


def kit(db, image, plan):
    stock = [saves.data_file(db, 'inventory_'+k) or bytes(4) for k in ('storage', 'backpack')]
    data = json.dumps({k: plan[k] for k in FIELDS}, separators=(',', ':')).encode('ascii')
    blocks = [image, *stock, data]
    packet = b''.join(struct.pack('<I', len(v))+v for v in blocks)
    reply = saves.probe('--derive', packet)
    at = 0
    parts = []
    for i in range(6):
        check(at+4 <= len(reply), 'short_kit', 'FAIL')
        n, = struct.unpack_from('<I', reply, at)
        at += 4
        check(0 < n <= (saves.MAX_BYTES if i < 2 else 65536) and at+n <= len(reply), 'bad_kit', 'FAIL')
        parts.append(reply[at:at+n])
        at += n
    check(at == len(reply), 'trailing_kit', 'FAIL')
    return parts


def stock(view):
    inventory = [item for bucket in view['inventory'].values() for item in bucket]
    inventory.extend(it for row in view['cats'] for it in row['worn'] if it)
    return Counter(it['variant'] for it in inventory)


def expected_kit(view, plan):
    # Predict exact item variants independently of the native movement code.
    worn = {c['cat']: list(c['worn']) for c in view['cats']}
    a, b = plan['pair']
    for slot in plan['swap_worn']:
        worn[a][slot], worn[b][slot] = worn[b][slot], worn[a][slot]
    old = view['inventory']

    def move(source, outgoing, incoming, other):
        return ([v for i, v in enumerate(old[source], 1) if i not in plan[outgoing]]
                + [old[other][i-1] for i in plan[incoming]])

    storage = move('storage', 'pack', 'unpack', 'backpack')
    bag = move('backpack', 'unpack', 'pack', 'storage')
    for item in plan['unequip']:
        cat, slot = item['cat'], item['slot']
        storage.append(worn[cat][slot])
        worn[cat][slot] = None
    return worn, dict(storage=storage, backpack=bag, trash=old['trash'])


def validate(before, after, plan):
    check(stock(before) == stock(after), 'inventory_changed', 'FAIL')
    worn, inventory = expected_kit(before, plan)
    expected = dict(before, gold=plan['gold'], food=plan['food'], inventory=inventory,
                    cats=[dict(c, worn=worn[c['cat']]) for c in before['cats']])
    check(after == expected, 'unexpected_projection_change', 'FAIL')


def derive(image, recipe):
    home, = saves.project(image)
    plan = normalize(recipe, home)
    expected = saves.rows(image)
    replacements = []
    with saves.database(image, writable=True) as db:
        upgrades = saves.stat_value(db, 'house_storage_upgrades', 0)
        capacity = min(20, 3+upgrades)**2
        packed, unpacked = len(plan['pack']), len(plan['unpack'])
        count = len(home['inventory']['storage'])
        check(count-packed+unpacked+len(plan['unequip']) <= max(capacity, count), 'storage_limit')
        storage, bag, old_a, new_a, old_b, new_b = kit(db, image, plan)
        for field in ('gold', 'food'):
            if plan[field] != home[field]:
                replacements.append(('properties', 'house_'+field, home[field], plan[field]))
        for name, data in (('inventory_storage', storage), ('inventory_backpack', bag)):
            old = saves.data_file(db, name)
            if data != (old or bytes(4)):
                check(old, 'missing_inventory_bucket')
                replacements.append(('files', name, old, data))
        for earlier, later in ((old_a, new_a), (old_b, new_b)):
            if earlier != later:
                keys = [key for key, (_, value) in expected['cats'].items() if value == earlier]
                check(len(keys) == 1, 'ambiguous_record')
                replacements.append(('cats', keys[0], earlier, later))
        # Preserve all untouched rows byte for byte, including unknown flags,
        # room placements, progress collections and historical cats.
        with db:
            for table, key, old, value in replacements:
                ident = key.encode('ascii') if type(key) is str else key
                kind, original = expected[table][ident]
                check(original == old, 'row_changed', 'FAIL')
                cursor = db.execute('UPDATE '+table+' SET data=? WHERE key=? AND data=?', (value, key, old))
                check(cursor.rowcount == 1, 'row_count_changed', 'FAIL')
                expected[table][ident] = (kind, value)
        if replacements:
            modified = db.serialize()
            candidate = modified[:18]+image[18:20]+modified[20:]
        else:
            candidate = image
    check(saves.rows(candidate) == expected, 'unexpected_row_change', 'FAIL')
    before, after = saves.project(image, candidate)
    validate(before, after, plan)
    # Reopen as a distinct native home and verify the assigned pair against
    # the candidate's own inventory, with no further changes.
    with saves.database(candidate) as db:
        kit(db, candidate, normalize({'pair': plan['pair']}, after))
    changes = saves.difference((image, candidate), (before, after))
    return candidate, plan, changes


def write_once(folder, name, content):
    saves.plain(folder, directory=True)
    path = folder / name
    with path.open('xb') as f:
        f.write(content)
        f.flush()
        os.fsync(f.fileno())
    check(saves.read_file(path) == content, 'template_write_failed', 'FAIL')


def create(handle, recipe):
    check(saves.SOURCE.fullmatch(handle), 'verified_lab_required')
    image, fresh = saves.read_source(handle)
    candidate, plan, changes = derive(image, recipe)
    check(saves.read_source(handle) == (image, fresh), 'source_changed')
    name = 'template-'+secrets.token_hex(8)
    folder = saves.directory() / name
    folder.mkdir(mode=0o700)
    meta = dict(schema='lab-home-v1', mod=lab.BUILD, game_build=lab.STEAM_BUILD,
                source_sha256=hashlib.sha256(image).hexdigest(), matches_origin=fresh,
                candidate_sha256=hashlib.sha256(candidate).hexdigest(), plan=plan)
    write_once(folder, 'source.sav', image)
    write_once(folder, 'candidate.sav', candidate)
    # The last file marks a complete package. No caller-provided output path.
    write_once(folder, 'recipe.json', json.dumps(meta, sort_keys=True).encode('ascii'))
    saved, stored = saves.read_package(name)
    check(saved == meta and stored == [image, candidate], 'template_readback', 'FAIL')
    return dict(template=name, plan=plan, changes=changes, scope='offline_structure', native_load='NOT_RUN')


def replay(handle):
    meta, (before, actual) = saves.read_package(handle)
    expected, plan, changes = derive(before, meta['plan'])
    check(expected == actual and plan == meta['plan'], 'template_replay_mismatch', 'FAIL')
    return actual, plan, changes


def verify(handle):
    _, plan, changes = replay(handle)
    return dict(template=handle, plan=plan, changes=changes, scope='offline_replay', native_load='NOT_RUN')


ACTS = ('alley', 'desert', 'lab')
PREFERENCES = ('normal', 'hard', 'crazy', 'impossible')


def exchange(mode, request, *images):
    blocks = [json.dumps(request, separators=(',', ':')).encode('ascii'), *images]
    packet = b''.join(struct.pack('<I', len(b))+b for b in blocks)
    return json.loads(saves.probe(mode, packet))


def launch(home, checkpoint, *, expected_jobs=None):
    """Historical starts have no planned loadout. Template runs supply jobs by home ordinal."""
    before, after = saves.project(home, checkpoint)
    planned = expected_jobs is not None
    if planned:
        check(after['phase'] == 'adventure', 'missing_private_checkpoint', 'INCONCLUSIVE')
        check(len(after['cats']) == 2, 'departure_party_size', 'FAIL')
    else:
        check(after['phase'] == 'adventure' and len(after['cats']) == 2, 'private_start_required')
    check(before['phase'] == 'home', 'private_start_required')
    # ref is shared only within this comparison. Map the saved party back
    # to home ordinals once, even if native departure reordered the cats.
    handles = {c['ref']: c['cat'] for c in before['cats']}
    check(all(c['ref'] in handles for c in after['cats']), 'unknown_departing_cat', 'FAIL' if planned else 'BLOCKED')
    pair = [handles[c['ref']] for c in after['cats']]
    if not planned:
        evidence = exchange('--launch', dict(host=pair), home, checkpoint)
        return dict(scope='offline_private_launch', pair=pair, **evidence)

    with saves.database(home) as db:
        bag = saves.data_file(db, 'inventory_backpack') or bytes(4)
    try:
        evidence = exchange('--launch', dict(host=pair, carry=True), home, checkpoint, bag)
    except lab.Stop as exc:
        if str(exc) in ('planned_item_missing', 'loadout_rejected', 'private_launch_rejected', 'selection_changed'):
            raise lab.Stop(str(exc), 'FAIL') from exc
        raise
    check(evidence.get('verified_cats') == 2 and sorted(pair) == sorted(expected_jobs),
          'departure_pair_changed', 'FAIL')
    actual = {n: c['job'] for n, c in zip(pair, after['cats'], strict=True)}
    check(len(actual) == 2 and actual == expected_jobs, 'departure_jobs_changed', 'FAIL')
    check(type(evidence.get('carried')) is int and evidence['carried'] == len(before['inventory']['backpack'])
          and evidence['bag'] == len(after['inventory']['backpack']), 'departure_bag_unconfirmed', 'INCONCLUSIVE')
    return dict(verified_cats=2, verified_jobs=2, carried=evidence['carried'], bag=evidence['bag'])


DIFFERENCES = ('progress', 'routes', 'classes', 'bosses', 'journal', 'tasks', 'flags',
               'day', 'resources', 'gear', 'backpack', 'storage')


def differences(views, pairs):
    """Compare only projections made by the same --compare call. None means unknown."""
    a, b = views
    result = dict(routes=set(a['routes']) != set(b['routes']), day=a['day'] != b['day'],
                  resources=any(a[k] != b[k] for k in ('gold', 'food')))
    for bucket in ('backpack', 'storage'):
        left, right = (Counter(item['variant'] for item in v['inventory'][bucket]) for v in views)
        result[bucket] = left != right
    # Compare complete slot layouts for the two selected cats as a multiset.
    # Local row numbers and the order of the two selections have no shared meaning.
    outfits = []
    for view, selection in zip(views, pairs, strict=True):
        rows = [tuple(it['variant'] if it else None for it in c['worn'])
                for c in view['cats'] if c['cat'] in selection]
        check(len(rows) == 2, 'invalid_pair', 'FAIL')
        outfits.append(Counter(rows))
    result['gear'] = outfits[0] != outfits[1]

    for key in ('classes', 'bosses'):
        result[key] = (None if a['unlocks'] is None or b['unlocks'] is None
                       else set(a['unlocks'][key]) != set(b['unlocks'][key]))
    left, right = a['journal'], b['journal']
    if left is None or right is None:
        result.update(journal=None, tasks=None)
    else:
        result['journal'] = (set(left['visited']) != set(right['visited'])
                             or left['normal_clears'] != right['normal_clears']
                             or left['mixed_clears'] != right['mixed_clears'])
        result['tasks'] = any(set(left[k]) != set(right[k]) for k in
                              ('pending_jobs', 'npc_goals', 'pending_intros', 'seen_intros'))
    # Match the native progression merger's value() for absent counters.
    result['flags'] = any(a['flags'].get(k, 0) != b['flags'].get(k, 0)
                          for k in a['flags'].keys() | b['flags'].keys())
    records = [result[k] for k in ('routes', 'classes', 'bosses', 'journal', 'tasks', 'flags')]
    result['progress'] = True if any(records) else None if None in records else False
    return result


def selection_key(image, plan):
    """Local planning pin. Never returned by a report."""
    return hashlib.sha256(image).digest(), tuple(plan['pair'])


def pair(host, guest, act='alley', preference='normal', starts=None, *, pins=None):
    check(host != guest, 'two_templates_required')
    check(act in ACTS and preference in PREFERENCES, 'invalid_choice')
    a, h, _ = replay(host)
    b, g, _ = replay(guest)
    if pins is not None:
        check(pins == (selection_key(a, h), selection_key(b, g)), 'template_changed', 'FAIL')
    views = saves.project(a, b)
    common = [name for name in ACTS if all(name in v['routes'] for v in views)]
    check(sum(len(v['inventory']['backpack']) for v in views) <= 32, 'combined_backpack_limit')
    request = dict(host=h['pair'], guest=g['pair'], act=ACTS.index(act)+1,
                   difficulty=PREFERENCES.index(preference))
    if starts is None:
        starts = (b'', b'')
    else:
        check(len(starts) == 2 and all(starts), 'incomplete_starts')
    r = exchange('--pair', request, a, starts[0], b, starts[1])
    mask = r.pop('common_mask')
    check(common == [name for i, name in enumerate(ACTS) if mask & (1 << i)]
          and r['verified_cats'] == 4 and r['owners'] == [2, 2] and r['round'] > 0
          and r['joint_launch'] is bool(starts[0]), 'pair_receipt_changed', 'FAIL')
    delta = differences(views, (h['pair'], g['pair']))
    check(r['day_mismatch'] is delta['day'], 'pair_receipt_changed', 'FAIL')
    return dict(scope='offline_joint_launch' if starts[0] else 'offline_box_vote', differences=delta,
                common=common, act=act, preference=preference, native_load='NOT_RUN',
                settlement='NOT_RUN', **r)


def packages():
    for path in sorted(saves.directory().iterdir()):
        if saves.TEMPLATE.fullmatch(path.name):
            try:
                saves.read_package(path.name)
            except (lab.Stop, OSError, UnicodeError, ValueError, RecursionError):
                continue
            yield path.name


def execute(args):
    if args.command == 'launch':
        return launch(saves.read_source(args.home)[0], saves.read_source(args.checkpoint)[0])
    if args.command == 'pair':
        starts = [saves.read_source(h)[0] for h in args.starts] if args.starts else None
        return pair(args.host, args.guest, args.act, args.preference, starts)
    if args.command == 'verify':
        return verify(args.source)
    if args.command == 'list':
        return dict(templates=list(packages()), scope='discovery')
    raw = sys.stdin.buffer.read(4097)
    check(0 < len(raw) <= 4096, 'invalid_plan')
    recipe = json.loads(raw.decode('utf-8-sig'), object_pairs_hook=saves.unique)
    return create(args.source, recipe)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest='command', required=True)
    sub.add_parser('list')
    sub.add_parser('create', help='read the recipe from stdin').add_argument('source')
    sub.add_parser('verify').add_argument('source')
    start = sub.add_parser('launch')
    start.add_argument('home')
    start.add_argument('checkpoint')
    both = sub.add_parser('pair')
    both.add_argument('host')
    both.add_argument('guest')
    both.add_argument('--act', choices=ACTS, default='alley')
    both.add_argument('--preference', choices=PREFERENCES, default='normal')
    both.add_argument('--starts', nargs=2, metavar=('HOST_LAUNCH', 'GUEST_LAUNCH'))
    return saves.report_command(parser.parse_args(), execute)


if __name__ == '__main__':
    sys.exit(main())
