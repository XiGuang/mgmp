"""Re-derive one local home template from a fresh preflight, then verify it in a solo lab."""
import argparse
import hashlib
import json
import re
import sqlite3

if __package__:
    from . import lab, save_lab as saves, save_templates as templates
else:
    import lab
    import save_lab as saves
    import save_templates as templates

check = lab.check


def same_residents(view):
    # "cat" is a one-based ordinal in a single projected image. "ref" is
    # stable across BOTH images in one invocation of the native probe.
    rows = {c['ref']: {k: v for k, v in c.items() if k != 'cat'} for c in view['cats']}
    check(len(rows) == len(view['cats']), 'duplicate_resident', 'FAIL')
    return rows


def verify_home(candidate, current, pair, snapshot):
    state = snapshot['state']
    check(state.get('home_source') == 'last_lab_save' and state.get('role') == 'solo'
          and state.get('connected') is False and state.get('switching') is False
          and state.get('scene') == 'House' and state.get('scene_controllable') is True
          and not state.get('cats_truncated'), 'template_home_unavailable', 'INCONCLUSIVE')
    committed = state.get('committed_home')
    check(type(committed) is dict and committed.get('sha256') == hashlib.sha256(current).hexdigest(),
          'committed_image_unconfirmed', 'INCONCLUSIVE')
    expected, actual = saves.project(candidate, current)
    check(expected['phase'] == actual['phase'] == 'home', 'template_home_required', 'FAIL')
    for field in ('day', 'gold', 'food'):
        live = state if field == 'day' else committed
        check(type(live.get(field)) is int and live[field] == actual[field] == expected[field],
              'template_' + field + '_mismatch', 'FAIL')
    check(actual['inventory'] == expected['inventory'], 'template_inventory_mismatch', 'FAIL')
    check(same_residents(actual) == same_residents(expected), 'template_roster_mismatch', 'FAIL')

    # The observer and native probe both iterate read_home(image, ..., true)
    # in order. Associate the live keys only after binding that exact image.
    cats = snapshot['data']['cats']
    check(type(cats) is list and len(cats) == len(actual['cats']), 'live_roster_count', 'FAIL')
    by_ref = {}
    for live, row in zip(cats, actual['cats'], strict=True):
        check(not live.get('unavailable') and type(live.get('id')) is int and 0 < live['id'] < 2**63
              and type(live.get('identity')) is int and 0 < live['identity'] < 2**64
              and type(live.get('level')) is int and live['level'] == row['level']
              and (row['job'] == 'unknown' or live.get('job') == row['job']), 'live_resident_mismatch', 'FAIL')
        check(type(row.get('saved_outdoor')) is bool and live.get('saved_outdoor') is row['saved_outdoor']
              and live.get('live_location') in ('assigned', 'unassigned', 'unobserved'),
              'live_placement_unconfirmed', 'INCONCLUSIVE')
        gear = live.get('gear')
        check(type(gear) is list and len(gear) == len(row['worn']) == 5
              and all((v['item'] == 'unknown' or v['item'] == name) if v else name == ''
                      for name, v in zip(gear, row['worn'], strict=True)), 'live_gear_mismatch', 'FAIL')
        by_ref[row['ref']] = (live['id'], live['identity'])
    check(all(len({key[i] for key in by_ref.values()}) == len(cats) for i in (0, 1)),
          'live_duplicate_resident', 'FAIL')
    selected = {c['cat']: by_ref[c['ref']] for c in expected['cats']}
    return {selected[n][0]: selected[n][1] for n in pair}


def verify_departure(candidate, checkpoint, plan, jobs):
    before, after = saves.project(candidate, checkpoint)
    check(after['phase'] == 'adventure', 'missing_private_checkpoint', 'INCONCLUSIVE')
    check(len(after['cats']) == 2, 'departure_party_size', 'FAIL')
    try:
        evidence = templates.launch(candidate, checkpoint, carry=True)
    except lab.Stop as exc:
        if str(exc) in ('planned_item_missing', 'loadout_rejected', 'unknown_departing_cat',
                        'private_launch_rejected', 'selection_changed'):
            raise lab.Stop(str(exc), 'FAIL') from exc
        raise
    check(evidence.get('verified_cats') == 2 and sorted(evidence['pair']) == sorted(plan['pair']),
          'departure_pair_changed', 'FAIL')
    actual = {c['ref']: c['job'] for c in after['cats']}
    refs = {c['cat']: c['ref'] for c in before['cats']}
    expected = {refs[n]: job for n, job in zip(plan['pair'], jobs, strict=True)}
    check(len(expected) == 2 and actual == expected, 'departure_jobs_changed', 'FAIL')
    check(type(evidence.get('carried')) is int and evidence['carried'] == len(before['inventory']['backpack'])
          and evidence['bag'] == len(after['inventory']['backpack']), 'departure_bag_unconfirmed', 'INCONCLUSIVE')
    return dict(verified_cats=2, verified_jobs=2, carried=evidence['carried'], bag=evidence['bag'])


class TemplateRun(lab.Lab):
    # Deliberately outside save_lab.SOURCE. A derived copy must never be
    # mistaken for an unmodified campaign or a new root for another recipe.
    run_prefix = 'template-run-'

    def __init__(self, handle, *, prepare_only=False, load_only=False, to_map=False):
        check(sum((prepare_only, load_only, to_map)) <= 1, 'choose_one_mode')
        super().__init__('launch' if to_map else 'box', lab.ROOT / 'build_control')
        self.to_map = to_map
        self.arrived = False
        self.handle = handle
        self.prepare_only = prepare_only
        self.load_only = load_only
        scenario = 'template-prepare' if prepare_only else 'template-load' if load_only else 'template-box'
        self.report.update(scenario='template-launch' if to_map else scenario,
                           native_load='NOT_RUN', native_box='NOT_RUN', native_launch='NOT_RUN', solo_actions=0,
                           uncovered=['native_load', 'native_box', 'departure', 'battle', 'settlement'])

    def prepare_copy(self, role, folder):
        check(role == 'solo' and folder == saves.directory(self.root.name, role)
              and not any(folder.iterdir()) and re.fullmatch(r'[0-9]{1,20}', self.account),
              'requires_empty_solo_lab')
        cache = (self.bin.parent / 'CMakeCache.txt').read_text(encoding='utf-8')
        check('MGMP_LAB_PAIR:BOOL=OFF' in cache.splitlines(), 'requires_unpaired_build')
        meta, (source, stored) = saves.read_package(self.handle)
        check(meta.get('matches_origin') is True, 'pristine_source_required')
        baseline = self.root / 'baseline'
        baseline.mkdir()
        self.preflight(baseline, lab.configuration('solo', self.port))
        self.original, fresh = saves.read_preflight_copy(self.root.name, 'baseline')
        check(fresh and self.original == source, 'template_source_mismatch')
        self.mark('fresh_baseline_matched')

        # Never deploy an imported file. Recompute all modifications on
        # this run's local preflight image, including conservation checks.
        candidate, self.plan, _ = templates.derive(self.original, meta['plan'])
        check(candidate == stored and self.plan == meta['plan'], 'template_replay_mismatch', 'FAIL')
        if self.to_map:
            home, = saves.project(candidate)
            check(all(home['cats'][i-1]['job'] == 'Colorless' for i in self.plan['pair']),
                  'need_two_colorless_residents')
        self.candidate = candidate
        self.mark('verified_local_derivation')
        initial, = saves.project(self.original)
        self.report['changes'] = dict(
            gold=initial['gold'] != self.plan['gold'], food=initial['food'] != self.plan['food'],
            **{k: len(self.plan[k]) for k in templates.FIELDS if k != 'pair'})

        # This new directory starts with its own origin. Never rewrite any
        # slot, baseline marker or package, even if a previous run failed.
        (folder / 'mgmp-lab').mkdir()
        (saves.directory(self.root.name, role, 'mgmp-lab') / self.account).mkdir()
        target = saves.directory(self.root.name, role, 'mgmp-lab', self.account)
        templates.write_once(target, 'campaign01.sav', candidate)
        templates.write_once(target, 'campaign01.origin.sha256', hashlib.sha256(candidate).hexdigest().encode())
        slot = super().prepare_copy(role, folder)
        self.verify_deployment()
        self.mark('candidate_preflight_matched')
        return slot

    def verify_deployment(self):
        check(saves.read_preflight_copy(self.root.name, 'solo') == (self.candidate, True),
              'candidate_changed', 'FAIL')
        check(saves.read_preflight_copy(self.root.name, 'baseline') == (self.original, True),
              'baseline_changed', 'FAIL')
        meta, images = saves.read_package(self.handle)
        check(images == [self.original, self.candidate] and meta.get('matches_origin') is True
              and meta['plan'] == self.plan, 'template_changed', 'FAIL')

    def check_control(self, role, command):
        if command == 'game load-lab':
            self.verify_deployment()
        return super().check_control(role, command)

    def selection(self, view):
        for attempt in range(3):
            current, _ = saves.read_preflight_copy(self.root.name, 'solo')
            try:
                return view, verify_home(self.candidate, current, self.plan['pair'], view)
            except lab.Stop as e:
                if str(e) != 'committed_image_unconfirmed' or attempt == 2:
                    raise
                # A normal save can commit between observation and disk read.
                # Only repeat the read. Never reissue a game operation.
                view = self.read('solo')

    def act(self, command, *args, **kwargs):
        if command == 'game load-lab':
            self.report['native_load'] = 'INCONCLUSIVE'
        return super().act(command, *args, **kwargs)

    def box(self, home):
        home, chosen = self.selection(home)
        residents = {c['id']: c for c in home['data']['cats']}
        self.report['initial_placements'] = [
            {k: residents[cat][k] for k in ('saved_outdoor', 'live_location')} for cat in chosen]
        self.report['native_load'] = 'PASS'
        self.report['uncovered'].remove('native_load')
        self.mark('committed_template_matched')
        if self.load_only:
            return tuple(chosen)
        self.report['native_box'] = 'INCONCLUSIVE'
        pair = super().box(home, order=list(chosen))
        view, final = self.selection(self.read('solo'))
        party = view['data']['party']
        ids = view['state']['local']['ids']
        check(chosen == final and len(party) == len(ids) == 2 and set(ids) == set(chosen) and
              {c['id']: c['identity'] for c in party if c.get('owner') == 'solo'
               and not c.get('unavailable')} == chosen, 'template_party_mismatch', 'FAIL')
        self.report['native_box'] = 'PASS'
        self.report['uncovered'].remove('native_box')
        self.mark('template_pair_confirmed')
        return pair

    def depart(self):
        self.report['native_launch'] = 'INCONCLUSIVE'
        super().depart()
        check(self.report['launch_checkpoint'] == 'Map', 'map_not_observed', 'INCONCLUSIVE')
        self.arrived = True

    def cleanup(self):
        super().cleanup()
        if not self.arrived:
            return
        # Let normal shutdown finish the private save. Never force a save
        # or read an in-flight working mirror to turn a UI receipt into PASS.
        try:
            check(saves.read_preflight_copy(self.root.name, 'baseline') == (self.original, True),
                  'baseline_changed', 'FAIL')
            checkpoint, _ = saves.read_preflight_copy(self.root.name, 'solo')
            result = verify_departure(self.candidate, checkpoint, self.plan, self.report['selected_jobs'])
        except lab.Stop as exc:
            self.report['native_launch'] = exc.status
            raise
        except (sqlite3.Error, RecursionError) as exc:
            raise lab.Stop('checkpoint_unreadable') from exc
        self.report.update(native_launch='PASS', departure=result)
        self.report['uncovered'].remove('departure')
        self.mark('verified_private_departure')

    def probe(self):
        try:
            if self.prepare_only:
                self.prepare()
            else:
                super().probe()
        except lab.Stop as e:
            for key in ('native_load', 'native_box', 'native_launch'):
                if self.report[key] == 'INCONCLUSIVE':
                    self.report[key] = e.status
            raise
        except (sqlite3.Error, RecursionError) as e:
            raise lab.Stop('template_unreadable') from e


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('template', help='private local template handle, never a path')
    modes = parser.add_mutually_exclusive_group()
    modes.add_argument('--prepare-only', action='store_true', help='verify both copies without starting Steam')
    modes.add_argument('--load-only', action='store_true', help='load the home and inspect without placing cats')
    modes.add_argument('--launch', action='store_true', help='choose classes, reach a map and verify the saved party')
    args = parser.parse_args()
    report = TemplateRun(args.template, prepare_only=args.prepare_only, load_only=args.load_only,
                         to_map=args.launch).execute()
    print(json.dumps(report, allow_nan=False))
    return 0 if report['status'] == 'PASS' else 1 if report['status'] == 'FAIL' else 2


if __name__ == '__main__':
    raise SystemExit(main())
