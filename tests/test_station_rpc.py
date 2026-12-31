"""Run the station against real ctl pipes backed by two isolated game fixtures."""
import json
from pathlib import Path
import secrets
import subprocess
import sys
import unittest

import test_ctl_live as live

RPC = None
if __name__ == '__main__':
    live.CLI, live.SERVER, RPC = (Path(sys.argv.pop(1)).resolve() for _ in range(3))


@unittest.skipUnless(RPC, 'provide ctl, observer and station fixture')
class StationRPC(unittest.TestCase):
    setUp = live.LiveReader.setUp
    server = live.LiveReader.server
    drive = live.LiveReader.drive
    wait = live.LiveReader.wait
    control = live.LiveReader.control
    check_empty = live.LiveReader.check_empty
    control_ready_pair = live.LiveReader.control_ready_pair
    pack = live.LiveReader.pack

    def station(self, p, wrong_key=False):
        secret = secrets.token_hex(16) if wrong_key else self.env['MGMP_FIXTURE_KEY']
        proc = subprocess.Popen([RPC, str(p.pid)], cwd=self.root, stdin=subprocess.PIPE, text=True,
                                stdout=subprocess.PIPE, env=dict(self.env, MGMP_LAB_KEY=secret))

        def stop():
            proc.stdin.close()
            proc.stdout.close()
            try:
                self.assertEqual(proc.wait(5), 0)
            finally:
                if proc.poll() is None:
                    proc.kill()
                    proc.wait()
        self.addCleanup(stop)

        def call(n, name='', expected='success', **args):
            line = n if isinstance(n, str) else json.dumps(dict(id=n, command=name, **args))
            proc.stdin.write(line + '\n')
            proc.stdin.flush()
            raw = proc.stdout.readline()
            self.assertLessEqual(len(raw), 16385)
            for private in (secret, self.env['MGMP_FIXTURE_KEY'], 'Mochi', str(self.root),
                            '"id_key"', '"ids"', '"name"', '"identity"', '"run"', '"pid"',
                            '"tick_ms"', '"launch_hash"', '"cat_id"', '"key"', '"preview_equipment"'):
                self.assertNotIn(private, raw)
            ans = json.loads(raw)
            self.assertEqual(ans['result'], expected, ans)
            self.assertIs(ans['ok'], expected == 'success')
            return ans
        return call

    def test_reject_noncanonical_and_unknown(self):
        p, _ = self.server('control')
        call = self.station(p)
        for text in ('{}', 'not-json', '[]', '{"id":1,"id":1,"command":"game play"}',
                     '{"id":1,"command":"game play","command":"game play"}',
                     '{"id":1.0,"command":"game play"}', 'x'*513):
            self.assertEqual(call(text, expected='refused')['reason'], 'invalid_request')
        for cmd, args in [('session join', {}), ('game load-lab 2', {}), ('adventure prepare', {}),
                          ('game play\nsession host', {}), ('box add', {}), ('box add', dict(cat=0)),
                          ('box add', dict(cat=True)), ('box remove', dict(cat=129)),
                          ('box remove', dict(cat=2**32+1)), ('game play', dict(timeout_ms=249)),
                          ('game play', dict(timeout_ms=20001)), ('game play', dict(cat=1)),
                          ('diagnostic summary', dict(path='x')), ('game status', dict(data={})),
                          ('prep focus', dict(cat=0)), ('class confirm', dict(cat=2)),
                          ('class select', dict(cat=1)), ('class select', dict(cat=1, job='Cleric')),
                          ('class select', dict(cat=1, job='Fighter', force=True)),
                          ('class select', dict(cat=True, job='Medic')),
                          ('route accept', dict(round=0, act='alley', preference='normal'))]:
            self.assertEqual(call(1, cmd, 'refused', **args)['reason'], 'invalid_request')
        end = dict(actor=0, turn=0, request=1, applied=0)
        for change in [dict(actor=254), dict(actor=True), dict(request=0), dict(turn=-1),
                       dict(turn=2**32), dict(applied=2**32-1), dict(battle_id='a'*16)]:
            self.assertEqual(call(1, 'battle end-turn', 'refused', **dict(end, **change))['reason'],
                             'invalid_request')
        skill = dict(end, skill='spell', index=1)
        for change in [dict(actor=254), dict(actor=2**32), dict(request=0), dict(applied=True),
                       dict(skill='attack'), dict(skill='endturn'), dict(index=True), dict(index=64),
                       dict(index=2**32+3), dict(index=-1), dict(target=1), dict(direction=[1, 0]),
                       dict(ordinal=1), dict(battle_id='a'*16), dict(button='click')]:
            self.assertEqual(call(1, 'battle select', 'refused', **dict(skill, **change))['reason'],
                             'invalid_request')
        for params in (end, dict(end, index=0), dict(end, skill='move')):
            self.assertEqual(call(1, 'battle select', 'refused', **params)['reason'], 'invalid_request')
        target = dict(skill, mode=1, x=1, y=0)
        for change in [dict(skill='attack'), dict(index=64), dict(x=True), dict(x=1.0), dict(x=2),
                       dict(mode=3), dict(x=0), dict(y=2**64-1), dict(mode=0, x=256), dict(mode=0, y=-1),
                       dict(ordinal=1), dict(battle_id='a'*16), dict(force=True), dict(actor=254)]:
            self.assertEqual(call(1, 'battle confirm', 'refused', **dict(target, **change))['reason'],
                             'invalid_request')
        for key in target:
            self.assertEqual(call(1, 'battle confirm', 'refused',
                                  **{k: v for k, v in target.items() if k != key})['reason'], 'invalid_request')
        level = dict(request=7, frame=24, index=1, sequence=0)
        for change in (dict(index=True), dict(index=-1), dict(index=8), dict(frame=6),
                       dict(frame=2**32), dict(request=0), dict(sequence=4), dict(subject='a'*32),
                       dict(battle_id='b'*16), dict(pid=1), dict(button='opt1'), dict(force=True)):
            self.assertEqual(call(1, 'level select', 'refused', **dict(level, **change))['reason'],
                             'invalid_request')
        for key in level:
            self.assertEqual(call(1, 'level select', 'refused',
                                  **{k: v for k, v in level.items() if k != key})['reason'], 'invalid_request')
        edge = dict(node=1, at=0, type=5, frame=1)
        for change in [dict(at=1), dict(at=512), dict(node=512), dict(node=True), dict(type=4),
                       dict(type=9), dict(frame=0), dict(frame=2**32), dict(fingerprint='a'*16)]:
            self.assertEqual(call(1, 'map select', 'refused', **dict(edge, **change))['reason'],
                             'invalid_request')
        for n in (0, -1, True, 2**53, 2**64):
            call(n, 'game play', 'refused')
        self.assertEqual(self.drive(p, 'status')['plays'], 0)
        self.assertEqual(call(1, 'game status')['state']['scene'], 'MainMenu')
        self.assertEqual(call(2, 'prep inspect')['prep'], dict(observed=False))
        self.assertEqual(call(3, 'class select', 'refused', cat=1, job='Medic')['reason'],
                         'prep_unavailable')

    def test_pid_bound_actions_and_receipts(self):
        p, _ = self.server('control')
        other, _ = self.server('control')
        call = self.station(p)
        self.assertEqual(self.station(other, True)(1, 'game play', 'refused')['reason'], 'invalid_request')
        self.assertEqual(call(1, 'game load-lab', 'refused')['reason'], 'precondition')
        self.assertEqual(call(2, 'game play')['reason'], 'picker_observed')
        self.assertTrue(call(2, 'game play')['replayed'])
        for n in (1, 2):
            self.assertEqual(call(n, 'game load-lab', 'refused')['reason'], 'stale_or_conflicting_id')
        self.assertEqual(call(3, 'game load-lab')['reason'], 'lab_home_observed')
        self.assertEqual(call(4, 'box add', 'refused', cat=1)['reason'], 'unknown_cat_handle')
        self.assertEqual([c['cat'] for c in call(5, 'cats list')['cats']], [1, 2])
        self.assertEqual(call(6, 'box add', cat=2)['reason'], 'box_add_observed')
        self.assertTrue(call(6, 'box add', cat=2)['replayed'])
        call(6, 'box add', 'refused', cat=1)
        self.assertEqual([c['boxed'] for c in call(7, 'cats list')['cats']], [False, True])
        self.assertEqual(call(8, 'box remove', cat=2)['reason'], 'box_remove_observed')
        self.assertEqual(call(9, 'game status')['state']['local']['count'], 0)
        self.assertEqual(self.drive(p, 'status')['plays'], 1)
        self.assertEqual(self.drive(other, 'status')['plays'], 0)

    def test_freeze_after_timeout_and_action_failure(self):
        for mode, expected in (('control-disabled', 'timeout'), ('control-reject', 'failed')):
            p, _ = self.server(mode)
            call = self.station(p)
            if expected == 'timeout':
                result = call(4, 'game play', expected, timeout_ms=450)
            else:
                call(1, 'game play')
                call(2, 'game load-lab')
                call(3, 'cats list')
                result = call(4, 'box add', expected, cat=1)
            self.assertTrue(result['frozen'])
            self.assertEqual(call(5, 'game play', 'refused')['reason'], 'writes_frozen')
            d = call(6, 'diagnostic summary')['diagnostics']
            self.assertEqual(d['last_action'], result)
            self.assertTrue(d['frozen'])

    def test_battle_observer_only(self):
        p, _ = self.server('solo')
        call = self.station(p)
        for bad in (dict(page=True), dict(page=11), dict(page=-1), dict(page=1, path='private')):
            call(1, 'battle actors', 'refused', **bad)
        call(1, 'battle actions', 'refused', page=0)
        self.assertEqual(call(1, 'battle status', 'refused')['reason'], 'no_battle_boundary')
        self.drive(p, 'scene network')
        r = call(2, 'battle actors', page=0)
        b = r['state']['battle']
        self.assertEqual((b['count'], b['page'], b['more'], b['roster_read']), (2, 0, False, True))
        self.assertEqual((b['agreements'], b['desyncs'], b['control_checked']), (3, 0, True))
        self.assertEqual(r['actors'][0]['tile'], [2, 1])
        self.assertEqual(r['actors'][0]['passives']['count'], 2)
        self.assertEqual(r['actors'][1], dict(owner='host', slot=1, readable=False, present=False))
        self.assertFalse(r['dispatched'])
        self.assertEqual(call(3, 'battle actors', 'refused', page=1)['reason'], 'unknown_actor_page')
        view = call(4, 'battle actions')['state']['battle']['input']
        self.assertIsNone(view['legal_targets'])
        self.assertEqual(view['owner'], 'guest')
        self.assertFalse(view['local_poll'])
        self.assertEqual(view['slots'], [dict(kind='move', index=0), dict(kind='attack', index=0),
                                         dict(kind='spell', index=1)])
        self.drive(p, 'scene applied')
        self.assertEqual(call(5, 'battle actions', 'refused')['reason'], 'no_fresh_input')
        applied = call(6, 'battle status')['state']['battle']
        self.assertIsNone(applied['input'])
        self.assertEqual(applied['last_apply'], dict(actor=0, turn=2, kind='ability',
                                                   target=[2, 5], direction=[-1, 0]))
        self.drive(p, 'scene unmeasured')
        b = call(7, 'battle actors')['state']['battle']
        self.assertFalse(b['roster_read'])
        self.assertIsNone(b['roster_tag'])

    def test_station_strips_preview_names_and_ignores_intercepted_cursor(self):
        p, _ = self.server('solo')
        call = self.station(p)
        self.drive(p, 'scene battle')
        for i, mode in enumerate(('move', 'attack', 'spell', 'remote', 'caster', 'clear'), 1):
            self.drive(p, 'scene preview-'+mode)
            reply = call(i, 'battle actions')
            self.assertFalse(reply['dispatched'])
            b = reply['state']['battle']
            self.assertEqual(b['native_applies'], 0)
            view = b['input']
            self.assertIsNone(view['legal_targets'])
            if i <= 3:
                self.assertEqual(view['preview_status'], 'observed')
                self.assertEqual(view['preview'], dict(skill=dict(kind=mode, index=int(i == 3)),
                                                       target=[3, 5 if i == 1 else 4], direction=[-1, 0]))
            else:
                self.assertIsNone(view['preview'])
            self.assertNotIn('name', json.dumps(view))
            self.assertNotIn('cat_id', view)

    def test_targets_require_verified_owner_preview_and_bounded_native_points(self):
        slot = dict(kind='attack', index=0)
        valid = dict(skill=slot, mode=1, origin=[5, 2], values=[[1, 0], [0, -1]])
        item = dict(skill=slot, ready=True, reason='available')
        poll = dict(actor=0, request=1, local_poll=True, slots_read=True, slots=[slot],
                    preview_status='observed', preview=dict(skill=slot, target=[5, 2], direction=[0, 1]),
                    button_status='observed', buttons=[item], can_select=True,
                    legal_targets=dict(valid, name='private', skill=dict(slot, tag='private')))
        tiles = dict(valid, mode=0, values=[[0, 0], [3, 4]])
        cases = [poll, dict(poll, legal_targets=tiles), dict(poll, legal_targets=dict(valid, values=[])),
                 dict(poll, local_poll=False), dict(poll, can_select=False), dict(poll, preview=None),
                 dict(poll, button_status='unobserved'), dict(poll, slots_read=False)]
        cases.extend(dict(poll, legal_targets=dict(valid, **diff)) for diff in (
            dict(skill=dict(kind='move', index=0)), dict(mode=True), dict(mode=3),
            dict(origin=[-1, 2]), dict(origin=[1, 1024]), dict(mode=0, values=[[0, -1]]),
            dict(values=[[1, 0], [1, 0]]), dict(values=[[0, 0]]), dict(values=[[1, True]]),
            dict(values=[['private', 0]]), dict(values=[[]]), dict(values=[[2, 0]]),
            dict(mode=0, values=[[i, 0] for i in range(257)])))
        lines = ''.join(json.dumps(dict(waiting_input=True, input=case))+'\n' for case in cases)
        r = subprocess.run([RPC, '--filter-battle-input'], cwd=self.root, input=lines,
                           text=True, capture_output=True, timeout=5, check=True)
        self.assertNotIn('private', r.stdout)
        targets = [json.loads(line)['legal_targets'] for line in r.stdout.splitlines()]
        self.assertEqual(targets, [valid, tiles, dict(valid, values=[])]+[None]*(len(cases)-3))

    def test_fixed_controller_labels_never_forward_native_class_text(self):
        p, _ = self.server('solo')
        call = self.station(p)
        cases = [('0', 'inert'), ('1', 'generic'), ('2', 'pattern'), ('3', 'player'),
                 ('4', 'unknown'), ('stale1', 'unknown')]
        for i, (case, label) in enumerate(cases, 1):
            self.drive(p, 'scene controller-'+case)
            row = call(i, 'battle actors', page=0)['actors'][0]
            self.assertEqual(row['controller'], label)
            self.assertNotIn('Brain', json.dumps(row))

    def test_invalid_skill_claim_cannot_cross_the_station(self):
        slot = dict(kind='attack', index=0)
        item = dict(skill=dict(slot, name='private'), ready=True, reason='available', raw='private')
        poll = dict(actor=0, request=1, local_poll=True, slots_read=True, slots=[slot],
                    button_status='observed', buttons=[item], legal_targets=['private'])
        cases = [poll, dict(poll, local_poll=False), dict(poll, slots_read=False),
                 dict(poll, slots=[slot, slot]), dict(poll, buttons=[item]*2),
                 dict(poll, buttons=[item]*33), dict(poll, button_status='private')]
        cases.extend(dict(poll, buttons=[dict(item, **diff)]) for diff in (
            dict(reason='private'), dict(ready=1), dict(ready=False), dict(reason='disabled'),
            dict(skill=dict(kind='move', index=0)), dict(skill=dict(slot, index=False))))
        lines = ''.join(json.dumps(dict(waiting_input=True, input=case))+'\n' for case in cases)
        r = subprocess.run([RPC, '--filter-battle-input'], cwd=self.root, input=lines,
                           text=True, capture_output=True, timeout=5, check=True)
        self.assertNotIn('private', r.stdout)
        values = [json.loads(line) for line in r.stdout.splitlines()]
        self.assertEqual(len(values), len(cases))
        self.assertEqual(values[0]['buttons'], [dict(skill=slot, reason='available', ready=True)])
        for v in values[1:]:
            self.assertEqual(v['buttons'], [])
            self.assertNotEqual(v['button_status'], 'observed')
            self.assertIsNone(v['legal_targets'])

    def test_station_exposes_verified_skill_buttons_only_on_the_owner(self):
        p, _ = self.server('solo')
        call = self.station(p)
        for i, (case, status) in enumerate([('cooldown', 'observed'), ('tag', 'unverified_binding'),
                                            ('double', 'ambiguous_button'), ('remote', 'not_local')], 1):
            self.drive(p, 'scene skills-'+case)
            reply = call(i, 'battle actions')
            self.assertFalse(reply['dispatched'])
            view = reply['state']['battle']['input']
            self.assertEqual(view['button_status'], status)
            if case == 'cooldown':
                self.assertEqual([b['skill'] for b in view['buttons']], view['slots'])
                self.assertEqual(view['buttons'][1], dict(skill=dict(kind='attack', index=0),
                                                          ready=False, reason='cooldown'))
            else:
                self.assertEqual(view['buttons'], [])
            self.assertIsNone(view['legal_targets'])

    def test_battle_end_button_is_observed_only_in_a_live_bar(self):
        p, _ = self.server('solo')
        call = self.station(p)
        self.drive(p, 'scene network')
        for i, (mode, reason) in enumerate((
                ('active', 'available'), ('press', 'available'), ('wrong', 'wrong_subject'),
                ('stale', 'stale_subject'), ('invalid', 'invalid_bar'), ('ambiguous', 'ambiguous_button'),
                ('unbound', 'unbound_button'), ('extra', 'unsupported_trigger'),
                ('cooldown', 'cooldown'), ('blocked', 'blocked'), ('disabled', 'disabled'),
                ('mode', 'blocked'), ('unrelated', 'unobserved'), ('outer', 'unobserved'),
                ('remote', 'not_local')), 1):
            with self.subTest(mode=mode):
                self.drive(p, 'scene end-'+mode)
                reply = call(i, 'battle actions')
                self.assertFalse(reply['dispatched'])
                b = reply['state']['battle']
                self.assertEqual(b['input']['end_turn'], dict(ready=reason == 'available', reason=reason))
                self.assertEqual(b['native_applies'], 0)

    def test_battle_last_player(self):
        p, _ = self.server('solo')
        call = self.station(p)
        self.drive(p, 'scene network')
        self.assertIsNone(call(1, 'battle status')['state']['battle']['player_base'])
        self.drive(p, 'scene firstturn')
        b = call(2, 'battle status')['state']['battle']
        self.assertEqual(b['player_base'], 7)
        self.assertIsNone(b['last_player'])
        self.drive(p, 'scene peerchoice')
        self.drive(p, 'scene reaction')
        self.drive(p, 'scene nextinput')
        b = call(3, 'battle status')['state']['battle']
        self.assertEqual((b['player_base'], b['native_applies']), (7, 2))
        player = b['last_player']
        self.assertEqual(player, dict(owner='guest', applied=8, request=player['request'],
                                     kind='ability', actor=0, turn=0, skill=dict(kind='move', index=0),
                                     target=[3, 2], direction=[-1, 0]))
        self.assertEqual(b['last_apply']['target'], [9, 1])
        self.drive(p, 'scene localend')
        player = call(4, 'battle status')['state']['battle']['last_player']
        self.assertEqual(player, dict(owner='guest', applied=9, request=player['request'],
                                     kind='endturn', actor=0, turn=1))
        self.drive(p, 'scene changedchoice')
        self.assertIsNone(call(5, 'battle status')['state']['battle']['last_player'])

    def test_battle_full_roster(self):
        p, _ = self.server('solo')
        call = self.station(p)
        self.drive(p, 'scene network')
        self.drive(p, 'scene crowd')
        for page in (0, 1, 10):
            r = call(page+1, 'battle actors', page=page)
            b = r['state']['battle']
            self.assertEqual((b['count'], b['page'], b['more'], b['roster_read']),
                             (254, page, page < 10, True))
            self.assertEqual([a['slot'] for a in r['actors']], list(range(page*24, min(page*24+24, 254))))
            self.assertEqual(r['actors'][-1]['owner'], 'ai')
            self.assertFalse(r['dispatched'])

    def test_disconnected_observer(self):
        p, _ = self.server('ordinary')
        call = self.station(p)
        self.assertTrue(call(1, 'game play', 'failed')['frozen'])
        d = call(2, 'diagnostic summary', 'failed')
        self.assertTrue(d['diagnostics']['frozen'])
        self.assertIsNone(d['diagnostics']['latest'])

    def sample_log(self, body, name='mgmp_trace_20260101-000005.log'):
        path = self.root / name
        path.write_bytes(body)
        self.addCleanup(path.unlink)
        return path

    def test_departure_wear(self):
        p, _ = self.server('control')
        gear = (b'BOX gear reject cause=condition dest=0 slot=0 sources=4 remaining=1 '
                b'diff=128 also=0 grants=0 used=0 fresh=0 wear_from=3 wear_to=7 same_slot=1')
        path = self.sample_log(b'000001 0000 ' + gear.replace(b'from=3', b'from=257') + b'\n'
                               b'000002 0000 ' + gear.replace(b'sources=4', b'sources=1') + b'\n')
        call = self.station(p)
        t = call(1, 'diagnostic summary')['diagnostics']['trace']
        self.assertIsNone(t['gear_rejection'])
        with path.open('ab') as f:
            f.write(b'000003 0000 ' + gear + b'\r\n')
        t = call(2, 'diagnostic summary')['diagnostics']['trace']
        self.assertEqual(t['gear_rejection'], dict(cause='condition', dest=0, slot=0, sources=4,
            remaining=1, diff=128, also=0, grants=0, used=0, fresh=False, wear_from=3, wear_to=7,
            same_slot=True))
        self.assertEqual(t['first_fault']['seq'], 1)

    def test_private_tail_and_stop(self):
        p, _ = self.server('control')
        path = self.sample_log(
            b'log    : private\n000001 0000 CRASH handler armed -- private\n'
            b'000002 0000 SESSION   handshake complete -- Mochi 192.0.2.1\r\n'
            b'000003 0000 UNKNOWN private\n000004 0000 ROUTE preview run=private stage=StorageItems\n'
            b'000005 0000 BOX gear reject cause=fields dest=2 slot=1 sources=2 remaining=1 diff=4 ')
        call = self.station(p)
        d = call(1, 'diagnostic summary')['diagnostics']
        self.assertEqual([e['event'] for e in d['trace']['recent']], ['handshake', 'storage'])
        self.assertIs(d['trace']['partial'], True)
        self.assertIsNone(d['trace']['first_fault'])
        self.assertFalse(d['frozen'])
        with path.open('ab') as f:
            f.write(b'also=0 grants=1 used=0 fresh=0\r\n000006 0000 CRASH ==== unhandled exception\n')
            f.write(b'000007 0000 EXCEPT first-chance throw code private\n'*32)
            f.write(b'000039 0000 BOX gear reject cause=private\n')
            f.write(b'000040 0000 EXPEDITION Partner cancelled private\n')
        r = call(2, 'game play', 'refused')
        self.assertTrue(r['frozen'])
        self.assertEqual(self.drive(p, 'status')['plays'], 0)
        t = call(3, 'diagnostic summary')['diagnostics']['trace']
        self.assertEqual(t['first_fault'], dict(seq=5, turn=0, event='gear_rejected'))
        self.assertEqual(t['gear_rejection']['diff'], 4)
        self.assertIs(t['gear_rejection']['fresh'], False)
        self.assertFalse(t['partial'])
        self.assertEqual(t['first_chance_throws'], 32)
        self.assertEqual([e['event'] for e in t['recent']][-4:],
                         ['crash', 'first_chance_throw', 'gear_rejected', 'partner_cancelled'])
        self.assertNotIn('private', json.dumps(t))
        self.assertNotIn('192.0.2.', json.dumps(t))
        path.write_bytes(b'000001 0000 BOX ready\n')
        t = call(4, 'diagnostic summary')['diagnostics']['trace']
        self.assertEqual(t['source'], 'unavailable')
        self.assertEqual(t['first_fault']['seq'], 5)

    def test_tail_cannot_follow_ambiguous_or_linked_files(self):
        p, _ = self.server('control')
        body = b'000001 0000 LOCKSTEP !! HALT at turn 0: private\n'
        self.sample_log(body, 'mgmp_trace_20260101-000005.log.extra')
        self.sample_log(body, 'mgmp_trace_20260101-00x005.log')
        self.assertEqual(self.station(p)(1, 'diagnostic summary')['diagnostics']['trace']['source'], 'missing')
        path = self.sample_log(body)
        def unavailable():
            t = self.station(p)(1, 'diagnostic summary')['diagnostics']['trace']
            self.assertEqual(t['source'], 'unavailable')
            self.assertFalse(t['recent'])

        alias = self.root / 'alias'
        alias.hardlink_to(path)
        try:
            unavailable()
        finally:
            alias.unlink()
        self.sample_log(body, 'mgmp_trace_20260101-000006.log')
        unavailable()

    @staticmethod
    def combat_log(host=True, node=1, battle_id='000000000000000a'):
        from test_strict_trace import trace
        rows = trace(host)
        rows[3:3] = [
            '000003 0000 RESUME checkpoint confirmed gen=1 id=1111222233334444 target=1',
            f'000004 0000 RESUME entry verified gen=1 type=5 node={node} rng=88889999aaaabbbb attempt=0',
        ]
        return ('\n'.join(rows)+'\n').replace('rng=123', 'rng=0000000000000123').replace(
            'rng=456', 'rng=0000000000000456').replace('000000000000000a', battle_id)

    def window_reader(self):
        path = self.sample_log(b'')

        def inspect(text):
            path.write_bytes(text.encode('ascii'))
            reply = subprocess.check_output([RPC, '--trace-summary'], cwd=self.root, text=True)
            for value in ('private', '1111222233334444', '88889999aaaabbbb', '0000000000000378',
                          '0000000000000abc', '0000000000000123', '0000000000000cde'):
                self.assertNotIn(value, reply)
            return json.loads(reply)['combat']
        return inspect

    def test_paired_checkpoint_label_covers_turns_and_decisions(self):
        inspect = self.window_reader()
        a, b = self.combat_log(), self.combat_log(False)
        first, second = inspect(a), inspect(b)
        self.assertTrue(first['complete'] and second['complete'])
        self.assertEqual(first['receipt'], second['receipt'])
        self.assertRegex(first['receipt'], r'^[0-9a-f]{32}$')
        self.assertEqual((first['turns'], first['agreed'], first['sent'], first['received'],
                          first['native_applies']), (3, 3, 1, 1, 2))
        self.assertTrue(first['host'])
        self.assertFalse(second['host'])
        for old, new in [('0abc', '0abd'), ('0cde', '0cdf'), ('queue=0', 'queue=1'),
                         ('slot=2:0', 'slot=4:3'), ('dir=(1,0)', 'dir=(0,1)'),
                         ('+1/-1', '+2/-1'), ('id=0000000000000378', 'id=0000000000000379')]:
            with self.subTest(token=old):
                self.assertNotEqual(inspect(b.replace(old, new))['receipt'], first['receipt'])
        for old, new in [('private_name', 'other'), ('dir=(0,0)', 'dir=(-1,0)')]:
            self.assertEqual(inspect(b.replace(old, new))['receipt'], first['receipt'])

    def test_never_sign_incomplete_or_ambiguous_window(self):
        inspect = self.window_reader()
        original = self.combat_log()
        for old, new in [('target=0', 'target=1'), ('gen=2', 'gen=3'), ('turn 1 hash', 'turn 2 hash'),
                         ('turn 2 AGREES', 'turn 0 AGREES'), ('peer 1 (rng+', 'peer 0 (rng+'),
                         ('membership_read=1', 'membership_read=0'), ('0000000000000123', '0'*16),
                         ('rng+queue+state', 'rng+queue'), ('slot=2:0', 'slot=2:1'),
                         ('join barrier OPEN', 'missing'), ('control split agreed', 'absent'),
                         ('type=2(ability)', 'type=1(ai)'), ('node=1', 'node=999'),
                         ('0 desync(s)', '0 desync(s) and NO TURN HASH WAS EVER COMPARED'),
                         ('0 still pending', '1 still pending'), ('0 desync(s)', '1 desync(s)'),
                         ('0000000000000378', '1111222233334444'), ('0000000000000abc', '0'*16)]:
            with self.subTest(edit=new):
                self.assertNotIn('receipt', inspect(original.replace(old, new)))
        for suffix in ('fragment', 'x'*4100+'\n', '000090 0000 LOCKSTEP !! HALT\n',
                       '000091 0001 RESUME suspended stage=2\n'):
            self.assertNotIn('receipt', inspect(original+suffix))

    def test_new_node_does_not_inherit_previous_receipt(self):
        inspect = self.window_reader()
        first = self.combat_log().split('done:')[0].rsplit('\n', 1)[0]+'\n'
        partial = first+'000090 0000 RESUME checkpoint confirmed gen=3 id=1111222233334445 target=1\n'
        second = inspect(partial)
        self.assertFalse(second['entered'] or second['complete'])
        self.assertNotIn('receipt', second)
        self.assertEqual(second['turns'], 0)

    def test_tail_limits_and_battle_events(self):
        p, _ = self.server('ordinary')
        self.sample_log(
            b'000000000000000000004 0000 EXCEPTION private\n'
            b'000001 0000 CRASH handler armed\n'
            b'000002 0000 BOX gear reject cause=fields dest=3 slot=1 sources=2 remaining=1 '
            b'diff=4 also=0 grants=1 used=0 fresh=1\n'
            b'000003 0000 LOCKSTEP !! MISMATCH private\n' +
            b'000004 0000 EXCEPTION ' + b'x'*288000 + b'\n' +
            b'000005 0000 LOCKSTEP -> cat 1 private\n'*30 +
            b'000035 0021 LOCKSTEP turn 19 AGREES with peer 1 (rng+queue+state)\n'
            b'000036 0021 LOCKSTEP !! HALT at turn 21: private\n')
        call = self.station(p)

        def read(i):
            return call(i, 'diagnostic summary', 'failed')['diagnostics']['trace']

        t = read(1)
        self.assertTrue(t['backlog'])
        t = read(2)
        self.assertFalse(t['backlog'])
        self.assertEqual(t['oversized'], 1)
        self.assertIsNone(t['gear_rejection'])
        self.assertEqual(t['first_fault']['seq'], 2)
        self.assertEqual(t['evicted'], 14)
        self.assertEqual(len(t['recent']), 20)
        self.assertEqual(t['recent'][-2], dict(seq=35, turn=19, event='full_agreement'))
        self.assertEqual(t['recent'][-1]['event'], 'halt')
        self.assertNotIn('private', json.dumps(t))

    def test_both_endpoints_and_route(self):
        host, guest = self.control_ready_pair()
        h, g = self.station(host), self.station(guest)
        choice = dict(act='alley', preference='normal')
        for p, call, role in ((host, h, 'host'), (guest, g, 'guest')):
            self.wait(p, lambda x: x['stage'] == 'route')
            r = call(11, 'party inspect')
            self.assertEqual(r['state']['role'], role)
            self.assertTrue(r['party']['four'])
            self.assertEqual(call(12, 'route propose', 'refused', round=0, **choice)['reason'],
                             'route_not_observed')
            vote = call(13, 'route status')['route']
            self.assertIn(choice['act'], vote['available'])
        self.assertEqual(g(14, 'route propose', 'refused', round=vote['round'], **choice)['reason'],
                         'wrong_role')
        h(14, 'route propose', round=vote['round'], **choice)
        self.wait(guest, lambda x: x['route']['phase'] == 'proposed')
        g(15, 'route accept', round=vote['round']+1, **choice)
        for p, call in ((host, h), (guest, g)):
            self.wait(p, lambda x: x['stage'] == 'prep')
            self.assertEqual(call(16, 'diagnostic summary')['diagnostics']['last_connected']['scene'],
                             'ClassChooser')


if __name__ == '__main__':
    unittest.main()
