"""Attended stdin choices for the existing local battle driver. No game writes here."""
import json
import queue
import threading
import time

if __package__:
    from . import battle_sync, lab, paired
else:
    import battle_sync
    import lab
    import paired


def hover_only(prior, current):
    """Classify an invalidated prompt. Never use the adjusted copy for a grant."""
    owner = prior['host']['owner']
    state = prior[owner]
    battle = state['battle']
    poll = battle['input']
    old = poll.get('preview')
    latest = current[owner]['battle']['input']
    if not old or not battle_sync.preview_matches(latest, old['skill']):
        return False
    # A cursor crossing the actor can rotate the preview with the tile.
    new = latest['preview']
    if old['target'] == new['target'] or any(abs(x) > 1 for x in new['direction']):
        return False
    adjusted = dict(prior)
    updated = dict(poll, preview=new)
    adjusted[owner] = dict(state, battle=dict(battle, input=updated))
    return battle_sync.stable(adjusted, current)['status'] == 'PASS'


class Console:
    def __init__(self):
        self.lines = queue.Queue(maxsize=1)
        self.auto = 0

    def read(self):
        while True:
            try:
                line = input()
            except (EOFError, OSError):
                line = 'quit'
            self.lines.put(line)
            if line == 'quit':
                return

    def start(self):
        threading.Thread(target=self.read, daemon=True).start()

    def frontier(self, at, edges, refresh, *, stop='suspend'):
        """A route stop requires a fresh, bound decision. Never infer consent from auto turns."""
        prompt = dict(event='route_frontier', at=at, edges=edges, actions=['inspect', stop], wait_seconds=120)
        paired.emit(prompt)
        until = time.monotonic()+120
        while time.monotonic() < until:
            try:
                line = self.lines.get(timeout=2)
            except queue.Empty:
                refresh()
                continue
            try:
                item = json.loads(line, object_pairs_hook=paired.unique) if len(line) <= 512 else None
            except (ValueError, lab.Stop):
                item = None
            if item == dict(at=at, action=stop):
                refresh()
                return 'agent'
            if item == dict(at=at, action='inspect'):
                prompt['edges'] = refresh()
                until = time.monotonic()+120
                paired.emit(prompt)
            else:
                paired.emit(dict(event='rejected', at=at))
        refresh()
        return 'unattended_timeout'

    def ask(self, driver, prompt, board=None, *, selected=None):
        paired.emit(prompt)
        until = time.monotonic()+120
        prior = driver.last_agreed['readings'][-1]
        while time.monotonic() < until:
            try:
                line = self.lines.get(timeout=2)
            except queue.Empty:
                current = {s: r['state'] for s, r in driver.both('battle status').items()}
                check = battle_sync.stable(prior, current)
                if selected and check['reason'] == 'point_changed' and hover_only(prior, current):
                    fresh = driver.sync_check()
                    lab.check(fresh['status'] == 'PASS', fresh['reason'], fresh['status'])
                    latest = driver.last_agreed['readings'][-1]
                    check = battle_sync.stable(current, latest)
                    lab.check(check['status'] == 'PASS', check['reason'], check['status'])
                    lab.check(fresh.get('confirm_point') and fresh['confirm_point'] != prompt['at']
                              and all(fresh.get(k) == selected[k] for k in ('confirm_from', 'confirm_skill', 'targets')),
                              'preview_grant_changed', 'INCONCLUSIVE')
                    selected = fresh
                    prompt = dict(prompt, at=fresh['confirm_point'])
                    paired.emit(prompt)
                    prior = latest
                    continue
                lab.check(check['status'] == 'PASS', check['reason'], check['status'])
                prior = current
                continue
            lab.check(line != 'quit', 'agent_stopped', 'INCONCLUSIVE')
            try:
                item = json.loads(line, object_pairs_hook=paired.unique) if len(line) <= 512 else None
            except (ValueError, lab.Stop):
                item = None
            if type(item) is dict and len(item) == 2 and item.get('at') == prompt['at']:
                if board is None:
                    index = item.get('target')
                    if type(index) is int and 0 <= index < len(prompt['targets']):
                        return selected, selected['targets'][index]
                elif item.get('inspect') is True:
                    paired.emit(dict(at=prompt['at'], actors=board))
                    continue
                elif (type(item.get('auto')) is int and 1 <= item['auto'] <= 128
                      and (len(driver.policy) < 64 or driver.policy[-64]['battle_id'] != prompt['battle_id'])):
                    self.auto = item['auto']-1
                    return None
                elif item.get('use') == 'end' and prompt['end']:
                    return dict(reason='agent', skill=None)
                elif type(item.get('use')) is int and 0 <= item['use'] < len(prompt['skills']):
                    return dict(reason='agent', skill=prompt['skills'][item['use']])
            paired.emit(dict(event='rejected', at=prompt['at']))
        raise lab.Stop('agent_timeout', 'INCONCLUSIVE')

    def choose(self, driver, point, board, attack, spells):
        if self.auto:
            try:
                line = self.lines.get_nowait()
            except queue.Empty:
                line = None
            lab.check(line != 'quit', 'agent_stopped', 'INCONCLUSIVE')
            if line == 'takeover':
                self.auto = 0
            else:
                if line is not None:
                    paired.emit(dict(event='rejected'))
                self.auto -= 1
                return None
        state = driver.last_agreed['readings'][-1][point['owner']]
        prompt = {k: state[k] for k in ('battle_id', 'turn', 'owner', 'actor', 'rng_hash',
                                        'state_hash', 'queue_depth', 'actions')}
        prompt.update(at=point['action_point'], step=len(driver.policy), skills=point.get('skills', []),
                      attack=attack, spells=spells, end='end_point' in point, count=len(board),
                      current=[[r['slot'], r['owner'], r['controller'], *r['current']['tile'],
                                r['current']['hp']] for r in board if r['current']])
        return self.ask(driver, prompt, board)

    def target(self, driver, selected, origin):
        options = selected['targets']
        prompt = dict(at=selected['confirm_point'], origin=origin, skill=selected['confirm_skill'],
                      targets=[[t['mode'], t['x'], t['y']] for t in options])
        return self.ask(driver, prompt, selected=selected)

    def receipt(self, row):
        paired.emit(dict(step=row['step'], agent=row['reason'] == 'agent', auto=self.auto,
                         result=row['result'], receipt=row['receipt']))
