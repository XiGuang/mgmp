"""Drive an opt-in P57 station pair. The host owns both request counters.

The driver never receives a guest path, save key, Steam identity or room code.
Only the local station and its CLI children receive the temporary host key.
"""
import argparse
from datetime import datetime, timezone
import hashlib
import itertools
import json
import os
from pathlib import Path
import queue
import re
import secrets
import subprocess
import threading
import time
import zipfile

if __package__:
    from . import duo, lab
else:
    import duo
    import lab

check = lab.check
SIDES = duo.SIDES
READS = frozenset(('game status', 'diagnostic summary', 'party inspect', 'cats list',
                   'route status', 'battle status', 'prep inspect', 'map inspect'))
WRITES = frozenset(('game play', 'game load-lab', 'box add', 'box remove', 'box ready',
                    'route propose', 'route accept', 'session steam-host', 'session steam-join',
                    'session steam-approve', 'prep focus', 'class select', 'class confirm', 'adventure launch'))
GOALS = ('menu', 'home', 'boxed', 'room', 'prep', 'classes', 'map')
JOBS = ('Fighter', 'Medic', 'Hunter', 'Mage', 'Tank', 'Thief', 'Necromancer', 'Psychic',
        'Tinkerer', 'Druid', 'Butcher', 'Monk', 'Jester')
FIRST_LAUNCHER = '632c97f89f313269860c0db6efd6ba7e7b0f67efaa7fba8a9920f8b182449570'
TAG = re.compile(r'[0-9a-f]{32}')
CLI = lab.ROOT / 'build_pair' / 'Release' / 'mgmp_ctl.exe'


def unique(data):
    check(len(data) == len(dict(data)), 'duplicate_key')
    return dict(data)


def select(residents, preferred=None):
    """Deterministic, cross-home distinct selection with optional exact local handles."""
    pools = {}
    for side in SIDES:
        rows = residents[side]
        check(type(rows) is list and 2 <= len(rows) <= 128, 'need_two_residents')
        check(all(type(c.get('cat')) is int and 1 <= c['cat'] <= 128 and
                  c.get('boxed') is False and type(c.get('tag')) is str and TAG.fullmatch(c['tag'])
                  for c in rows), 'unverified_residents')
        check(len({c['cat'] for c in rows}) == len(rows) == len({c['tag'] for c in rows}),
              'ambiguous_residents')
        by_id = {c['cat']: c for c in rows}
        requested = (preferred or {}).get(side)
        if requested is not None:
            check(len(requested) == 2 and all(type(i) is int and i in by_id for i in requested)
                  and requested[0] != requested[1], 'unknown_resident')
            pools[side] = [by_id[i] for i in requested]
        else:
            pools[side] = [by_id[i] for i in sorted(by_id)]
    for first, second in itertools.combinations(pools['host'], 2):
        guest = [r for r in pools['guest'] if r['tag'] not in (first['tag'], second['tag'])]
        if len(guest) >= 2:
            return dict(host=[first, second], guest=guest[:2])
    raise lab.Stop('need_four_distinct_cats')


def verify_party(replies, selected):
    expected = {c['tag']: side for side in SIDES for c in selected[side]}
    check(len(expected) == 4, 'duplicate_selection', 'FAIL')
    for side in SIDES:
        r = replies[side]
        s = r['state']
        check(s['connected'] and s['role'] == side and s['pair']['matched'] and s['stage'] == 'home',
              'wrong_session', 'FAIL')
        check(all(s[k]['count'] == 2 and s[k]['ready'] is False for k in ('local', 'remote')),
              'unexpected_box', 'FAIL')
        p = r['party']
        check(p and p['four'] and len(p['members']) == 4 and
              {c['tag']: c['owner'] for c in p['members']} == expected, 'party_changed', 'FAIL')


def map_checkpoint(replies, selected, choice):
    """Only compare fully loaded, stationary points, never partial transitions."""
    expected = {cat['tag']: side for side in SIDES for cat in selected[side]}
    check(len(expected) == 4, 'duplicate_selection', 'FAIL')
    points, frames = [], []
    if any(not replies[side]['map']['observed'] for side in SIDES):
        return None
    for side in SIDES:
        s, point = replies[side]['state'], replies[side]['map']
        check(s['role'] == side and s['connected'] and s['pair']['matched'] and s['stage'] == 'adventure'
              and s['scene'] == 'Map' and s['controllable'] and not s['switching'] and s['starts'] == 1,
              'invalid_map_boundary', 'FAIL')
        check(point['act'] == choice['act'] and point['preference'] == choice['preference']
              and ('round' not in choice or point['round'] == choice['round']), 'route_mismatch', 'FAIL')
        p = point['party']
        check(p['four'] and len(p['members']) == 4 and
              {c['tag']: c['owner'] for c in p['members'] if c['source'] == 'verified_launch'} == expected,
              'party_changed', 'FAIL')
        check(type(point['count']) is int and type(point['at']) is int and 0 <= point['at'] < point['count'] <= 512
              and type(point['frame']) is int and point['frame'] > 0
              and type(point['receipt']) is str and TAG.fullmatch(point['receipt'])
              and type(point['fingerprint']) is str and re.fullmatch('[0-9a-f]{16}', point['fingerprint']), 'invalid_map_observation', 'FAIL')
        points.append(tuple(point[k] for k in ('count', 'at', 'act', 'round', 'fingerprint', 'receipt')))
        frames.append(point['frame'])
    check(points[0] == points[1], 'joint_map_mismatch', 'FAIL')
    return points[0], frames


class Endpoint:
    def __init__(self, cli, pid, key):
        self.cli = cli
        self.pid = pid
        self.key = key

    def request(self, side=None, request=None):
        args = [self.cli, '--pair', '--pid', str(self.pid), '--json']
        if side is None:
            args += ['--status']
        else:
            check(side in SIDES, 'unknown_side')
            args += ['--side', side, '--batch']
        try:
            payload = None if request is None else json.dumps(request).encode('ascii')+b'\n'
            p = subprocess.run(args, input=payload, capture_output=True, timeout=24,
                               env=dict(os.environ, MGMP_LAB_KEY=self.key),
                               creationflags=subprocess.CREATE_NO_WINDOW)
            check(p.returncode in (0, 1) and not p.stderr and len(p.stdout) <= 17000 and
                  self.key.encode() not in p.stdout, 'client_error', 'FAIL')
            r = json.loads(p.stdout, object_pairs_hook=unique)
            check(r.get('mode') == 'pair' and r['ok'] is (p.returncode == 0), 'invalid_response', 'FAIL')
            if request is not None:
                check(r.get('id') == request['id'] and r.get('side') == side and
                      (r.get('command') == request['command'] or not r['ok']), 'wrong_response', 'FAIL')
            return r
        except (OSError, subprocess.SubprocessError, ValueError, KeyError, TypeError) as exc:
            raise lab.Stop('rpc_unavailable', 'INCONCLUSIVE') from exc


class Driver:
    def __init__(self, endpoint, choice, save=lambda _: None):
        self.endpoint = endpoint
        self.choice = choice
        self.sequence = dict.fromkeys(SIDES, 0)
        self.frozen = False
        self.save = save
        self.events = []
        self.marks = []
        self.latest = {}
        self.evidence = {}
        self.last = None
        self.selected = None
        self.map_summary = None

    def mark(self, name):
        self.marks.append(name)
        self.save(self)

    def call(self, side, command, **params):
        check(side in SIDES and command in READS | WRITES, 'unsupported_command')
        write = command in WRITES
        check(not write or not self.frozen, 'writes_frozen', 'FAIL')
        self.sequence[side] += 1
        request = dict(id=self.sequence[side], command=command, **params)
        event = dict(utc=lab.utc(), side=side, id=request['id'], command=command, result='unknown')
        if write:
            if command == 'class select' and params.get('job') in JOBS:
                event['job'] = params['job']
            self.events.append(event)
            self.save(self)
        try:
            r = self.endpoint.request(side, request)
            check(type(r) is dict and r.get('result') in ('success', 'failed', 'timeout', 'refused')
                  and r.get('ok') is (r['result'] == 'success')
                  and type(r.get('reason')) is str and re.fullmatch(r'[a-z0-9_]{1,64}', r['reason'])
                  and ('state' not in r or type(r['state']) is dict)
                  and not r.get('replayed'), 'invalid_receipt', 'FAIL')
            event['result'] = r['result']
            event['reason'] = r['reason']
            event['dispatched'] = r.get('dispatched')
            if write:
                event['confirmation_dispatched'] = r.get('confirmation_dispatched') is True
            if 'state' in r:
                self.latest[side] = r['state']
            if 'diagnostics' in r:
                d = r['diagnostics']
                check(type(d) is dict, 'bad_diagnostics', 'FAIL')
                self.evidence[side] = dict(d, unavailable=not r['ok'])
                if d.get('latest') is not None:
                    self.latest[side] = d['latest']
            elif command == 'diagnostic summary' and r['ok']:
                raise lab.Stop('missing_diagnostics', 'FAIL')
            if r.get('frozen') or (r.get('state') or {}).get('stage') == 'aborted':
                self.frozen = True
            if not r['ok']:
                raise lab.Stop('rpc_' + r['reason'], 'FAIL' if r['result'] != 'refused' else 'BLOCKED')
            if write:
                check(r.get('dispatched') is True, 'unconfirmed_dispatch', 'FAIL')
            return r
        except lab.Stop:
            self.frozen = True
            if command == 'diagnostic summary' or side in self.evidence:
                d = self.evidence.setdefault(side, dict(latest=self.latest.get(side)))
                d['unavailable'] = True
            raise
        finally:
            self.last = event
            self.save(self)

    def both(self, command='game status'):
        rows = {side: self.call(side, command) for side in SIDES}
        check(not self.frozen, 'pair_stopped', 'FAIL')
        for side, r in rows.items():
            s = r['state']
            check(s['pair']['ready'] and s['pair']['hosting'] is (side == 'host') and
                  not s['pair']['frozen'], 'pair_identity_changed', 'FAIL')
        return rows

    def wait(self, goal, ready, command='game status'):
        until = time.monotonic()+10
        while time.monotonic() < until:
            views = self.both(command)
            if ready(views):
                self.mark(goal)
                return views
            time.sleep(.08)
        self.frozen = True
        raise lab.Stop(goal+'_timeout', 'INCONCLUSIVE')

    def diagnostics(self):
        rows = {}
        for side in SIDES:
            try:
                self.call(side, 'diagnostic summary')
            except lab.Stop:
                pass  # Preserve a station's cached reply even when the observer is gone.
            rows[side] = self.evidence.get(side, dict(unavailable=True, latest=self.latest.get(side)))
        return rows

    def probe(self, goal, preferred=None):
        try:
            self._probe(goal, preferred)
        except Exception:
            self.frozen = True
            raise

    def _probe(self, goal, preferred):
        check(goal in GOALS, 'unknown_goal')
        check(not self.frozen, 'writes_frozen', 'FAIL')
        resume = self.marks == ['two_verified_menus', 'two_private_homes']
        if resume:
            check(goal not in ('menu', 'home') and len(self.events) == 4, 'cannot_restart')
            self.both()
        else:
            check(not self.events, 'cannot_restart')
            menus = self.both()
            for r in menus.values():
                s = r['state']
                check(s['scene'] == 'MainMenu' and s['role'] == 'solo' and s['controllable']
                      and not s['connected'] and not s['switching'], 'private_menu_required')
            if not self.marks:
                self.mark('two_verified_menus')
            if goal == 'menu':
                return
        residents = {}
        for side in SIDES:
            if not resume:
                self.call(side, 'game play')
                picker = self.call(side, 'game status')['state']
                check(picker['scene'] == 'SaveSelectionScreen' and picker['controllable']
                      and not picker['connected'] and not picker['switching'], 'unverified_picker', 'FAIL')
                self.call(side, 'game load-lab', timeout_ms=20000)
            home = self.call(side, 'cats list')
            s = home['state']
            check(s['scene'] == 'House' and s['role'] == 'solo' and s['controllable']
                  and not s['switching'] and not s['connected'] and s['home'] == 'last_lab_save'
                  and s['local']['count'] == 0, 'private_empty_home_required')
            residents[side] = home['cats']
        if not resume:
            self.mark('two_private_homes')
        if goal == 'home':
            return
        self.selected = select(residents, preferred)
        for side in SIDES:
            selected = set()
            for row in self.selected[side]:
                self.call(side, 'box add', cat=row['cat'])
                selected.add(row['tag'])
                r = self.call(side, 'cats list')
                check({c['tag'] for c in r['cats'] if c['boxed']} == selected
                      and r['state']['local']['count'] == len(selected), 'box_mismatch', 'FAIL')
        self.mark('four_distinct_residents')
        if goal == 'boxed':
            return
        self.call('host', 'session steam-host')
        self.wait('invitation_received', lambda v: v['guest']['state']['pair']['offer'])
        self.call('guest', 'session steam-join')
        self.wait('request_delivered', lambda v: v['host']['state']['pair']['applicant'] and
                  not any(r['state']['connected'] for r in v.values()))
        self.call('host', 'session steam-approve', timeout_ms=20000)
        views = self.wait('both_home', lambda v: all(
            r['state']['connected'] and r['state']['stage'] == 'home' and r['party'] and
            len(r['party']['members']) == 4 for r in v.values()), 'party inspect')
        verify_party(views, self.selected)
        self.mark('four_matching_owners')
        if goal == 'room':
            return
        self.call('host', 'box ready')
        self.wait('host_ready', lambda v: v['host']['state']['local']['ready']
                  and v['guest']['state']['remote']['ready'])
        self.call('guest', 'box ready')
        votes = self.wait('both_ready', lambda v: all(
            r['state']['local']['ready'] and r['state']['remote']['ready'] for r in v.values()) and
            len({r['route']['phase'] for r in v.values()}) == 1 and
            v['host']['route']['phase'] in ('editing', 'agreed'), 'route status')
        vote = votes['host']['route']
        check(vote == votes['guest']['route'], 'route_mismatch', 'FAIL')
        check(self.choice['act'] in vote['available'] and
              (not vote['normal_only'] or self.choice['preference'] == 'normal'), 'route_unavailable')
        expected = dict(self.choice, round=vote['round'])
        if vote['phase'] == 'editing':
            self.call('host', 'route propose', **expected)
            expected['round'] += 1
            proposals = self.wait('proposal', lambda v: all(
                r['route']['phase'] == 'proposed' for r in v.values()), 'route status')
            for r in proposals.values():
                check(expected.items() <= r['route'].items(), 'proposal_changed', 'FAIL')
            self.call('guest', 'route accept', **expected)
        else:
            check(vote['available'] == ['alley'], 'unexpected_direct_route', 'FAIL')
            self.mark('direct_chapter')
        views = self.wait('both_class_pages', lambda v: all(
            r['state']['stage'] == 'prep' and r['state']['scene'] == 'ClassChooser' and
            r['state']['controllable'] and not r['state']['switching'] and
            r['route']['phase'] == 'agreed' for r in v.values()), 'route status')
        for r in views.values():
            check(expected.items() <= r['route'].items(), 'route_mismatch', 'FAIL')
        self.mark('same_agreed_route')
        if goal in ('classes', 'map'):
            self.classes()
        if goal == 'map':
            self.launch_and_compare(expected)

    def launch_and_compare(self, expected):
        for side in ('guest', 'host'):
            # Stop before issuing the next input if the peer has aborted.
            self.both()
            r = self.call(side, 'adventure launch')
            check(r['reason'] != 'chapter_page_observed', 'chapter_selection_required')
            check(r['reason'] == 'native_start_returned', 'start_unconfirmed', 'INCONCLUSIVE')
            self.mark(side+'_native_start')
            if side == 'guest':
                expected_guest = {c['tag'] for c in self.selected['guest']}

                def guest_verified(views):
                    # A returned callback precedes the native inventory check.
                    # Require the host to have received the verified loadout.
                    for role, row in views.items():
                        s = row['state']
                        check(s['role'] == role and s['connected'] and s['pair']['matched']
                              and s['stage'] == 'prep', 'departure_session_changed', 'FAIL')
                        if role == 'host':
                            check(s['scene'] == 'StorageItems' and not s['starts'],
                                  'host_already_departed', 'FAIL')
                        guests = [c for c in row['party']['members'] if c['owner'] == 'guest']
                        check(len(guests) == 2 and {c['tag'] for c in guests} == expected_guest,
                              'party_changed', 'FAIL')
                        if any(c['source'] != 'verified_launch' for c in guests):
                            return False
                    return True

                self.wait('guest_loadout_received', guest_verified, 'party inspect')
        previous = None
        until = time.monotonic()+30
        while time.monotonic() < until:
            views = self.both('map inspect')
            current = map_checkpoint(views, self.selected, expected)
            if current and previous:
                key, frames = current
                check(previous[0] == key, 'map_changed_during_comparison', 'FAIL')
                if all(a < b for a, b in zip(previous[1], frames, strict=True)):
                    self.map_summary = dict(count=key[0], at=key[1], act=key[2], samples=2)
                    self.mark('joint_map_verified')
                    return
            previous = current
            time.sleep(.1)
        raise lab.Stop('joint_map_unconfirmed', 'INCONCLUSIVE')

    def prep_view(self, side, page):
        until = time.monotonic()+5
        previous = None
        while time.monotonic() < until:
            r = self.call(side, 'prep inspect')
            s = r['state']
            check(not self.frozen and s['role'] == side and s['connected'] and s['pair']['matched']
                  and s['pair']['ready'] and not s['pair']['frozen'] and s['stage'] == 'prep',
                  'prep_session_changed', 'FAIL')
            p = r['prep']
            if p['observed'] and s['scene'] == page and s['controllable'] and not s['switching']:
                check(p['handles'] == sorted(c['cat'] for c in self.selected[side])
                      and p['focus'] in p['handles'], 'prep_roster_changed', 'FAIL')
                if previous == p:
                    return p
                previous = p
            else:
                previous = None
            time.sleep(.08)
        raise lab.Stop('prep_unconfirmed', 'INCONCLUSIVE')

    def classes(self):
        for side in SIDES:
            view = self.prep_view(side, 'ClassChooser')
            original = {c['cat']: c['job'] for c in self.selected[side]}
            check(all(job in JOBS or job == 'Colorless' for job in original.values()), 'unknown_job')
            expected = {h: j for h, j in original.items() if j in JOBS}

            def verified(p):
                actual = {e['assigned_to']: e['job'] for e in p['jobs'] if e['assigned_to'] is not None}
                check(all(expected.get(h) == j for h, j in actual.items()) and
                      all(actual.get(h) == j for h, j in expected.items() if original[h] == 'Colorless'),
                      'class_assignment_mismatch', 'FAIL')

            verified(view)
            for handle, current in original.items():
                if current != 'Colorless':
                    continue  # Preserve an existing job, even when its tag is hidden.
                if view['focus'] != handle:
                    self.call(side, 'prep focus', cat=handle)
                    view = self.prep_view(side, 'ClassChooser')
                    verified(view)
                check(view['focus'] == handle, 'prep_focus_changed', 'FAIL')
                available = [e['job'] for e in view['jobs'] if e['selectable'] and e['assigned_to'] is None]
                choice = next((j for j in JOBS if available.count(j) == 1 and j not in expected.values()), None)
                check(choice is not None, 'class_unavailable')
                self.call(side, 'class select', cat=handle, job=choice)
                expected[handle] = choice
                view = self.prep_view(side, 'ClassChooser')
                verified(view)
            self.mark(side+'_classes_confirmed')
            self.call(side, 'class confirm')
            self.prep_view(side, 'StorageItems')
        self.wait('both_storage_pages', lambda v: all(
            r['state']['connected'] and r['state']['stage'] == 'prep'
            and r['state']['scene'] == 'StorageItems' and r['state']['pair']['matched']
            and r['prep']['observed'] for r in v.values()), 'prep inspect')


def inspect_kit(root):
    """Pin the installed launcher before asking it to fetch or run anything."""
    kit = lab.ROOT / 'tests/kits'
    manifest = json.loads((kit / 'p57-r1-lab.json').read_bytes(), object_pairs_hook=unique)
    index = json.loads(manifest['payload'], object_pairs_hook=unique)
    archive = kit / 'p57-r1-lab.zip'
    check(index['serial'] >= 2 and index['tag'] == lab.BUILD and
          index['channel'] == 'XiGuang/mgmp/test/p57-live-inspect/station-v1' and
          lab.sha(archive).hex() == index['lab']['sha256'], 'pair_kit_required')
    with zipfile.ZipFile(archive) as z:
        digest = hashlib.sha256(z.read('mgmp-P57-R1-station/mgmp_test.exe')).hexdigest()
    launcher = root / 'mgmp_test.exe'
    check(launcher.resolve() == launcher and launcher.stat().st_nlink == 1 and
          lab.sha(launcher).hex() in {FIRST_LAUNCHER, digest}, 'unverified_launcher')
    check(lab.run([launcher, '--update-only'], cwd=root, timeout=180).returncode == 0, 'update_failed')
    check(json.loads((root / 'station-installed.json').read_bytes()) == manifest, 'signed_kit_not_current')
    for name in ('mgmp.dll', 'mgmp_station.exe', 'mgmp_loader.exe', 'mgmp.json'):
        file = root / name
        check(file.resolve() == file and file.stat().st_nlink == 1 and
              lab.sha(file).hex() == index['files'][name]['sha256'], 'station_image_mismatch')
    return index


def read_pid(station):
    output = queue.Queue()

    def one():
        output.put(station.stdout.readline(32))

    threading.Thread(target=one, daemon=True).start()
    try:
        line = output.get(timeout=360)
    except queue.Empty as exc:
        raise lab.Stop('startup_confirmation_timeout') from exc
    check(re.fullmatch(rb'[1-9]\d{0,9}\r?\n', line or b'') and station.poll() is None, 'station_cancelled')
    return int(line)


def emit(data):
    print(json.dumps(data, ensure_ascii=True, separators=(',', ':')), flush=True)


def interactive(driver, station, on_goal):
    """One input at a time. The prompt cannot set a PID, run programs or name files."""
    lines = queue.Queue(maxsize=1)

    def read():
        while True:
            try:
                line = input()
            except (EOFError, OSError):
                line = None
            lines.put(line)
            if line is None:
                return

    threading.Thread(target=read, daemon=True).start()
    emit(dict(event='interactive', frozen=driver.frozen))
    while station.poll() is None:
        try:
            line = lines.get(timeout=.5)
        except queue.Empty:
            continue
        if line is None or line.strip() == 'quit':
            return
        command = side = None
        try:
            check(len(line) <= 512, 'request_too_long')
            item = json.loads(line, object_pairs_hook=unique)
            check(type(item) is dict, 'invalid_request')
            if 'goal' in item:
                goal = item.pop('goal')
                check(not set(item)-set(SIDES) and goal in GOALS and driver.marks in (
                    ['two_verified_menus'], ['two_verified_menus', 'two_private_homes']),
                    'scenario_already_started')
                check(all(type(v) is list and len(v) == 2 and all(type(i) is int for i in v)
                          for v in item.values()), 'invalid_selection')
                on_goal(goal, item)
                continue
            side = item.pop('side', None)
            command = item.pop('command', None)
            check(type(command) is str and type(side) is str and
                  not (set(item)-{'cat', 'act', 'round', 'preference', 'job', 'timeout_ms'}), 'invalid_request')
            emit(driver.call(side, command, **item))
        except lab.Stop as e:
            result = dict(event='stopped', reason=str(e), frozen=driver.frozen)
            if command == 'diagnostic summary' and type(side) is str and side in driver.evidence:
                result['diagnostics'] = driver.evidence[side]
            emit(result)
        except (ValueError, KeyError, TypeError):
            emit(dict(event='invalid_input'))


class Run:
    def __init__(self, root, args):
        self.root = root
        self.args = args
        self.out = lab.RESULTS / ('pair-' + datetime.now(timezone.utc).strftime('%Y%m%dT%H%M%SZ')
                                  + '-' + secrets.token_hex(4))
        self.out.mkdir(parents=True)
        commit = subprocess.check_output(['git', '-C', lab.ROOT, 'rev-parse', 'HEAD']).decode().strip()
        self.report = dict(started=lab.utc(), commit=commit, mod=lab.BUILD, game_build=lab.STEAM_BUILD,
                           scenario=args.goal, mode='not_started', status='NOT_RUN', checks=[],
                           battles=0, player_actions=0, host_actions=0, guest_actions=0, compared_turns=0,
                           first_divergence=None, reason=None, fix=None, uncovered=['battle', 'map', 'gear'])
        self.before = self.station = self.client = self.driver = None

    def save(self, driver=None):
        if driver:
            self.report.update(checks=driver.marks, commands=driver.events, last_sample=driver.latest,
                               writes_frozen=driver.frozen, diagnostics=driver.evidence,
                               joint_map=driver.map_summary)
            self.report['confirmed_commands'] = {
                side: sum(e['side'] == side and e.get('dispatched') is True and e['result'] == 'success'
                          for e in driver.events) for side in SIDES}
            # Keep RPC receipts, native confirmations and gameplay counts
            # distinct. A failed click may have been dispatched exactly once.
            actions = [e for e in driver.events if not e['command'].startswith('session ')]
            for side in SIDES:
                self.report[side+'_actions'] = sum(
                    1+int(e.get('confirmation_dispatched') is True) for e in actions
                    if e['side'] == side and e.get('dispatched') is True and e['result'] == 'success')
            self.report['player_actions'] = sum(self.report[s+'_actions'] for s in SIDES)
            self.report['dispatched_actions'] = sum(
                1+int(e.get('confirmation_dispatched') is True) for e in actions if e.get('dispatched') is True)
            if driver.map_summary and 'map' in self.report['uncovered']:
                self.report['uncovered'].remove('map')
        temp = self.out / 'summary.tmp'
        temp.write_text(json.dumps(self.report, ensure_ascii=True, indent=2), encoding='ascii')
        temp.replace(self.out / 'summary.json')

    def launch(self):
        game, _ = lab.installed()
        check(not lab.processes(), 'game_already_running')
        check(CLI.is_file() and CLI.resolve() == CLI, 'build_paired_cli')
        index = inspect_kit(self.root)
        self.report.update(station_serial=index['serial'], kit_commit=index['commit'])
        self.before = lab.profiles()
        key = secrets.token_hex(16)
        self.station = subprocess.Popen([self.root / 'mgmp_station.exe', '--pair-host'],
                                       cwd=self.root, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                       env=dict(os.environ, MGMP_LAB_KEY=key), creationflags=subprocess.CREATE_NO_WINDOW)
        emit(dict(event='confirm_station', serial=index['serial']))
        pid = read_pid(self.station)
        running = lab.processes()
        check(len(running) == 1 and running[0]['pid'] == pid and len(running[0]['mods']) == 1,
              'wrong_host_process')
        client = running[0]
        dll = Path(client['mods'][0])
        private = Path(os.environ['LOCALAPPDATA']) / 'mgmp-lab'
        check(dll.parent.parent == private and re.fullmatch('pair-[a-f0-9]{16}', dll.parent.name)
              and lab.matching(client, game, dll.parent) and lab.sha(dll).hex() == index['files']['mgmp.dll']['sha256']
              and not (dll.parent/'mgmp.json').exists(), 'unverified_host_image')
        self.client = client
        self.report['mode'] = 'single_real'
        self.save()
        endpoint = Endpoint(CLI, pid, key)
        emit(dict(event='waiting_for_guest', serial=index['serial']))
        until = time.monotonic()+300
        while time.monotonic() < until:
            state = endpoint.request()
            check(state['ok'] and not state['frozen'], 'pairing_stopped')
            if state.get('paired'):
                self.report['mode'] = 'two_real_steam'
                self.driver = Driver(endpoint, duo.scenario(self.args.scenario), self.save)
                emit(dict(event='paired'))
                return
            time.sleep(.4)
        raise lab.Stop('invitation_expired')

    def scenario(self, goal, preferred=None):
        d = self.driver
        self.report.update(scenario=goal, status='INCONCLUSIVE', reason=None)
        options = dict(host=self.args.host_cats, guest=self.args.guest_cats)
        options.update(preferred or {})
        try:
            d.probe(goal, options)
            self.report['status'] = 'PASS'
        except lab.Stop as e:
            self.report.update(status=e.status, reason=str(e))
        finally:
            self.report['diagnostics'] = d.diagnostics()
            if d.frozen and self.report['status'] == 'PASS':
                self.report.update(status='INCONCLUSIVE', reason='diagnostics_incomplete')
            self.save(d)
            emit(dict(event='scenario', goal=goal, status=self.report['status'], checks=d.marks,
                      reason=self.report['reason'], writes=len(d.events), frozen=d.frozen))

    def finish(self):
        if self.client and self.args.close_host:
            remaining = lab.processes()
            if remaining:
                check(remaining == [self.client], 'host_identity_changed', 'FAIL')
                lab.processes(close=self.client)
                until = time.monotonic()+15
                while time.monotonic() < until and lab.processes():
                    time.sleep(.25)
                check(not lab.processes(), 'host_close_unconfirmed', 'FAIL')
        if self.before is not None:
            self.report['local_campaign_bytes_unchanged'] = lab.profiles() == self.before
            check(self.report['local_campaign_bytes_unchanged'], 'local_campaign_changed', 'FAIL')

    def execute(self):
        self.save()
        try:
            self.launch()
            self.scenario(self.args.goal)
            if self.args.interactive:
                interactive(self.driver, self.station, self.scenario)
                if self.driver.frozen and self.report['status'] == 'PASS':
                    self.report.update(status='INCONCLUSIVE', reason='stopped_after_checkpoint')
        except lab.Stop as e:
            self.report.update(status=e.status, reason=str(e))
        except (ValueError, KeyError, TypeError, OSError, subprocess.SubprocessError, zipfile.BadZipFile):
            self.report.update(status='BLOCKED', reason='station_or_evidence_unavailable')
        finally:
            try:
                self.finish()
            except (lab.Stop, OSError, subprocess.SubprocessError):
                self.report.update(status='FAIL', reason='host_cleanup_or_campaign_check')
            self.report['ended'] = lab.utc()
            self.save(self.driver)
        emit(dict(event='report', status=self.report['status'], scenario=self.report['scenario'],
                  reason=self.report['reason'], folder=self.out.name))
        return duo.CODES[self.report['status']]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--kit', required=True, type=Path, help='installed signed station directory')
    parser.add_argument('--goal', choices=GOALS, required=True)
    parser.add_argument('--scenario', type=Path, default=duo.DEFAULT)
    parser.add_argument('--host-cats', type=int, nargs=2)
    parser.add_argument('--guest-cats', type=int, nargs=2)
    parser.add_argument('--interactive', action='store_true')
    parser.add_argument('--close-host', action='store_true', help='ask the verified local game to close normally')
    args = parser.parse_args()
    return Run(args.kit.resolve(), args).execute()


if __name__ == '__main__':
    raise SystemExit(main())
