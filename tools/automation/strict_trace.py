"""Compare P57 lockstep evidence at logical checkpoints, without exporting raw log fields."""
from collections import Counter
from dataclasses import dataclass, field
from itertools import zip_longest
import re

ENTRY = re.compile(r"^(\d{1,10})\s+\d{1,10}\s+([A-Z_0-9]+)\s+(.*)$")
VERSION = re.compile(r"version:\s*(P\d{1,3}-R\d{1,3})\s*$")
HASH = re.compile(
    r"turn (\d{1,10}) hash rng=([0-9a-f]{1,16}) state=([0-9a-f]{1,16}) queue=(\d{1,10}) "
    r"chars=(\d{1,10})/(\d{1,10})(?:\s+ROSTER \+(\d{1,10})/-(\d{1,10}))?\s+"
    r"battle=([0-9a-f]{1,16})(?: membership_read=([01-]))?$")
AGREE = re.compile(r"turn (\d{1,10}) AGREES with peer (\d{1,3}) \((rng\+queue(?:\+state)?)\)$")
ACTION = re.compile(
    r"(->|<-) cat (\d{1,10}) (ability|endturn) slot=(\d{1,3}):(\d{1,3}) "
    r"target=\((-?\d{1,11}),(-?\d{1,11})\) gon=(.*)$")
APPLY = re.compile(r"type=(?:2\((ability)\)|3\((endturn)\)) abil=.*? target=\((-?\d{1,11}),(-?\d{1,11})\)"
                   r" dir=\((-?\d{1,11}),(-?\d{1,11})\) actor=.* rng=([0-9a-f]{1,16})$")
ROSTER = re.compile(r"battle roster: (\d{1,4}) cats, (\d{1,4}) human, (\d{1,4}) local ")
CAT = re.compile(r"cat\s+(\d{1,4})\s+(LOCAL|peer|ai)\s+(.+)\s+brain=(.*)$")
SPAWN = re.compile(r"spawned actor (\d{1,10}) (?:inherits control from cat (\d{1,4})"
                   r"|has no player-owned source; host controls it)$")
CHECKPOINT = re.compile(r"checkpoint confirmed gen=(\d{1,20}) id=([0-9a-f]{1,16}) target=([01])$")
DONE = re.compile(r"done: (\d{1,10}) sent, (\d{1,10}) applied, (\d{1,10}) still pending, (\d{1,10}) desync\(s\)")
AGREED_TOTAL = re.compile(r"(\d{1,10}) turn hash\(es\) compared and agreed")
SUSPEND = re.compile(r"joint suspend ticket=(\d{1,20}) gen=(\d{1,20})")
SLOTS = {0: "endturn", 1: "move", 2: "attack", 3: "bonus", 4: "spell"}
EXIT = {"PASS": 0, "FAIL": 1, "BLOCKED": 2, "INCONCLUSIVE": 3, "NOT_RUN": 4}


@dataclass
class Turn:
    seq: int
    number: int
    values: dict
    measured: bool
    agreements: int = 0
    actions: list = field(default_factory=list)
    applied: list = field(default_factory=list)
    apply_floor: list = field(default_factory=list)


@dataclass
class Battle:
    key: str
    roster: tuple | None
    actors: dict
    turns: list = field(default_factory=list)
    entry: tuple | None = None
    returned: tuple | None = None
    split: bool = False
    barrier: bool = False


def issue(code, battle=None, turn=None, side=None, seq=None, *, failure=True):
    return dict(code=code, battle=battle, turn=turn, side=side, seq=seq,
                status="FAIL" if failure else "INCONCLUSIVE")


def fault(tag, msg):
    if tag == "CRASH" and re.match(r"\d+ guarded read\(s\) faulted and were caught", msg):
        return None  # SEH counters at clean shutdown, not unhandled exceptions
    if tag == "CRASH" and not msg.startswith("handler armed"):
        return "crash"
    if tag == "EXCEPTION" or "unhandled exception" in msg.lower() or msg.startswith("EXCEPTION "):
        return "exception"
    if tag in ("LOCKSTEP", "NODEHASH", "SESSION", "NET", "RESUME"):
        if "HALT" in msg or "peer halted" in msg:
            return "halt"
        if "MISMATCH" in msg or "DIVERGED" in msg or "opening mismatch" in msg or "hash mismatch" in msg:
            return "mismatch"
        if "STATE DIFF" in msg:
            return "state_diff"
        if ("queue full" in msg or "left mid-battle" in msg or "timed out" in msg
                or "delivery window exhausted" in msg or "peer refused" in msg
                or re.search(r"\b[1-9]\d* (?:dropped|mismatched|still held at exit)\b", msg)):
            return "transport"
    return None


class Trace:
    def __init__(self, lines, role):
        self.role = role
        self.peer = "guest" if role == "host" else "host"
        self.version = None
        self.battles = []
        self.issues = []
        self.done = []
        self.footer = None
        self.suspend = None
        self.at_menu = False
        self.armed = 0
        self.total_actions = 0
        self.sent = Counter()
        self.current = None
        self.unbound = False
        self.last_checkpoint = 0
        self.checkpoint_id = None
        self.pending_entry = None
        self.roster = None
        self.actors = {}
        self.split = self.barrier = False
        for line in lines:
            if m := VERSION.fullmatch(line):
                self.version = m[1]
            if m := ENTRY.match(line):
                self.seq = int(m[1])
                self.record(m[2], m[3].strip())
            elif "LOCKSTEP" in line and (m := HASH.search(line.rstrip())):
                # A legacy excerpt can locate a difference, never prove a session.
                self.seq = None
                self.note("unframed_hash", False)
                self.record("LOCKSTEP", m[0])
        if self.roster is not None:
            self.note("roster_without_turn", False)

    def note(self, code, failure=True, turn=None):
        if turn is None and self.current:
            turn = self.current.turns[-1].number
        self.issues.append(issue(code, len(self.battles) or None, turn, self.role,
                                 self.seq, failure=failure))

    def record(self, tag, msg):
        if code := fault(tag, msg):
            m = re.search(r"turn (\d{1,10}) hash mismatch", msg) or re.search(r"at turn (\d{1,10})\b", msg)
            self.note(code, turn=int(m[1]) if m else None)
        if tag == "EXCEPT" and msg.startswith("first-chance throw"):
            self.note("caught_throw", False)
        b = self.current
        if tag == "RESUME":
            if msg.startswith(("joint retry ", "suspended stage=")):
                self.note("interrupted", False)
            if m := SUSPEND.fullmatch(msg):
                ticket, gen = map(int, m.groups())
                if (self.suspend or self.done or not 0 < ticket < 2**64 or gen != self.last_checkpoint
                        or not b or not b.returned or self.pending_entry):
                    self.note("invalid_suspend", False)
                self.suspend = ticket, gen, self.checkpoint_id
            elif msg == "returned to menu via native quit":
                if self.at_menu or not self.suspend:
                    self.note("unexpected_menu", False)
                self.at_menu = True
            if m := CHECKPOINT.fullmatch(msg):
                # Both peers commit only on a fresh stable native map tick.
                # A socket shutdown alone cannot prove the battle finished.
                gen = int(m[1])
                if not self.last_checkpoint < gen < 2**64 or not int(m[2], 16):
                    self.note("invalid_checkpoint", False)
                else:
                    self.checkpoint_id = m[2]
                    if b and not b.returned:
                        b.returned = m.groups()
                    self.pending_entry = m.groups() if m[3] == "1" else None
                self.last_checkpoint = max(self.last_checkpoint, gen)
            return
        if tag == "APPLY" and b and not b.returned and not self.unbound:
            if m := APPLY.fullmatch(msg):
                # Manual end turn reuses the direction fields for facing on
                # the wire. Only an ability's direction has common meaning.
                direction = (int(m[5]), int(m[6])) if m[1] else None
                b.turns[-1].applied.append((m[1] or m[2], int(m[3]), int(m[4]), direction, m[7]))
                if not int(m[7], 16):
                    self.note("unmeasured_apply", False)
            elif msg.startswith(("type=2(", "type=3(", "ta=<")):
                self.note("unreadable_apply", False)
            return
        if tag != "LOCKSTEP":
            return
        # The native shutdown prints the count immediately after 'done'.
        # Never accept other lockstep rows, retries or duplicate totals here.
        if m := AGREED_TOTAL.fullmatch(msg):
            if not self.done or self.footer is not None:
                self.note("unexpected_agreement_total", False)
                return
            self.footer = int(m[1])
            return
        if self.done or (not self.armed and not msg.startswith("armed (")):
            self.note("outside_session", False)
        if msg.startswith("armed ("):
            self.armed += 1
            if not msg.startswith("armed (host)" if self.role == "host" else "armed (client)"):
                self.note("wrong_role")
            if "DISABLED" in msg:
                self.note("barrier_disabled")
        elif m := ROSTER.match(msg):
            if self.roster is not None:
                self.note("roster_without_turn", False)
            self.roster = tuple(map(int, m.groups()))
            self.actors = {}
            self.split = self.barrier = False
            self.current = None
        elif self.roster and (m := CAT.fullmatch(msg)):
            i = int(m[1])
            if i in self.actors:
                self.note("duplicate_actor")
            owner = {"ai": "ai", "LOCAL": self.role, "peer": self.peer}[m[2]]
            if "unreadable" in m[3] or "[odd]" in m[3]:
                self.note("unreadable_actor", False)
            self.actors[i] = (owner, m[3], m[4])
        elif msg.startswith("control split agreed across 2 player(s)"):
            self.split = True
            if b:
                b.split = True
        elif msg.startswith("join barrier OPEN"):
            self.barrier = True
            if b:
                b.barrier = True
        elif m := HASH.fullmatch(msg):
            self.unbound = False
            number, key = int(m[1]), m[9]
            if not b or b.key != key or b.returned:
                b = self.current = Battle(key, self.roster, self.actors,
                                          split=self.split, barrier=self.barrier, entry=self.pending_entry)
                self.pending_entry = None
                self.battles.append(b)
                self.roster = None
                self.actors = {}
                self.split = self.barrier = False
            if number != len(b.turns):
                self.note("turn_gap" if number > len(b.turns) else "duplicate_or_reordered_turn",
                          turn=number)
            values = dict(rng=m[2], state=m[3], queue=int(m[4]), live=int(m[5]), roster=int(m[6]),
                          appeared=int(m[7] or 0), departed=int(m[8] or 0))
            measured = bool(int(key, 16) and int(m[2], 16) and int(m[3], 16) and m[10] == "1")
            if b.roster and values["roster"] != b.roster[0]:
                self.note("roster_size", turn=number)
            b.turns.append(Turn(self.seq, number, values, measured))
        elif m := AGREE.fullmatch(msg):
            number = int(m[1])
            if not b or number >= len(b.turns) or b.turns[number].number != number:
                self.note("unpaired_agreement", False, number)
                # A later confirmation with its hash missing delimits the old
                # turn. Do not attribute subsequent inputs to its predecessor.
                if b and number > b.turns[-1].number:
                    self.unbound = True
            elif m[2] != ("1" if self.role == "host" else "0") or m[3] != "rng+queue+state":
                self.note("partial_agreement", False, number)
            else:
                b.turns[number].agreements += 1
        elif b and (m := SPAWN.fullmatch(msg)):
            source = b.actors.get(int(m[2])) if m[2] else ("host",)
            if not source or source[0] == "ai" or int(m[1]) in b.actors:
                self.note("invalid_spawn_owner")
            else:
                b.actors[int(m[1])] = (source[0], "spawn", m[2])
        elif m := ACTION.fullmatch(msg):
            if not b or b.returned:
                self.note("action_outside_battle")
                return
            owner = self.role if m[1] == "->" else self.peer
            actor, slot = int(m[2]), int(m[4])
            if actor not in b.actors:
                self.note("unknown_actor", False)
            elif b.actors[actor][0] != owner:
                self.note("wrong_owner")
            index = int(m[5])
            if (slot not in SLOTS or (slot == 0) != (m[3] == "endturn")
                    or index >= 64 or (slot != 4 and index)):
                self.note("invalid_slot")
            if m[1] == "->":
                self.sent[SLOTS.get(slot, "unknown")] += 1
            self.total_actions += 1
            if self.unbound:
                return
            b.turns[-1].apply_floor.append(len(b.turns[-1].applied))
            b.turns[-1].actions.append((owner, actor, slot, index, int(m[6]), int(m[7]), m[8]))
        elif m := DONE.match(msg):
            sent, applied, pending, desyncs = map(int, m.groups())
            self.done.append((sent, applied, pending))
            if m.end() != len(msg):
                self.note("unconfirmed_summary", False)
            if pending:
                self.note("pending_actions")
            if desyncs:
                self.note("desync_count")
            self.current = None
        elif msg.startswith(("-> cat ", "<- cat ", "done:", "battle roster:")) or re.match(
                r"turn \d+ (hash|AGREES)", msg):
            self.note("malformed_record", False)
        elif "re-armed INSIDE" in msg or "catch-up:" in msg:
            self.note("replay", False)

    def totals(self):
        return dict(hashes=sum(len(b.turns) for b in self.battles),
                    agreements=sum(t.agreements for b in self.battles for t in b.turns),
                    sent=self.sent.total(), received=self.total_actions-self.sent.total(),
                    applied=self.done[-1][1] if self.done else None,
                    pending=self.done[-1][2] if self.done else None, coverage=dict(self.sent))


def actions_applied(t):
    # APPLY also contains AI, statuses and reactions. Match player decisions
    # as an ordered subsequence, without counting AI as network inputs.
    # A reaction on the same tile before the choice is not its receipt.
    applied = enumerate(t.applied)
    for first, (_, _, slot, _, x, y, _) in zip(t.apply_floor, t.actions, strict=True):
        action = "ability" if slot else "endturn"
        if not any(i >= first and kind == action and (not slot or (x, y) == (tx, ty))
                   for i, (kind, tx, ty, _, _) in applied):
            return False
    return True


def compare(host_lines, guest_lines, minimum=1, *, expected_encounter=None):
    host, guest = Trace(host_lines, "host"), Trace(guest_lines, "guest")
    issues = host.issues + guest.issues
    counts = {t.role: t.totals() for t in (host, guest)}
    compared = finished = 0
    checkpoints = []
    actions = []
    if not host.version or not guest.version:
        issues.append(issue("missing_build", failure=False))
    elif host.version != guest.version:
        issues.append(issue("different_builds"))
    for trace in (host, guest):
        side = trace.role
        if trace.footer is not None and trace.footer != counts[side]["agreements"]:
            issues.append(issue("agreement_total", side=side))
        if trace.armed != 1 or len(trace.done) != 1:
            issues.append(issue("need_one_complete_session", side=side, failure=False))
        elif (trace.done[0][0] != trace.sent.total() or
              trace.done[0][1] < trace.total_actions):
            issues.append(issue("action_totals", side=side))
        elif trace.done[0][1] > trace.total_actions:
            # Forced local moves may increment applied without an outbound
            # human decision. Can't prove one-to-one coverage in that case.
            issues.append(issue("extra_applies", side=side, failure=False))
        if not trace.sent:
            issues.append(issue("direction_not_exercised", side=side, failure=False))
    if not host.battles and not guest.battles:
        issues.append(issue("no_battles", failure=False))
    suspended = host.suspend is not None and host.suspend == guest.suspend and host.at_menu and guest.at_menu
    if (host.suspend or guest.suspend) and not suspended:
        issues.append(issue("unconfirmed_suspend", failure=False))
    if (suspended or host.footer is not None or guest.footer is not None) and None in (host.footer, guest.footer):
        issues.append(issue("missing_agreement_total", failure=False))
    for n, (a, b) in enumerate(zip_longest(host.battles, guest.battles), 1):
        if a is None or b is None:
            issues.append(issue("missing_battle", n, side="host" if a is None else "guest"))
            break
        if a.key != b.key:
            issues.append(issue("battle_id", n, 0))
            break
        if not a.roster or not b.roster:
            issues.append(issue("missing_roster", n, 0, failure=False))
        else:
            if (a.roster[:2] != b.roster[:2] or a.roster[2]+b.roster[2] != a.roster[1]
                    or a.actors != b.actors):
                issues.append(issue("roster_or_ownership", n, 0))
            for role, battle in (("host", a), ("guest", b)):
                total, human, local = battle.roster
                rows = [battle.actors.get(i) for i in range(total)]
                if not total or not all(rows):
                    issues.append(issue("incomplete_roster", n, 0, role, failure=False))
                elif (sum(row[0] != "ai" for row in rows) != human or
                      sum(row[0] == role for row in rows) != local):
                    issues.append(issue("owner_counts", n, 0, role))
        if not (a.split and b.split and a.barrier and b.barrier):
            issues.append(issue("unconfirmed_control", n, 0, failure=False))
        for i, (left, right) in enumerate(zip_longest(a.turns, b.turns)):
            if not left or not right or left.number != i or right.number != i:
                issues.append(issue("missing_or_reordered_turn", n, i))
                break
            where = dict(battle=n, turn=i, host_seq=left.seq, guest_seq=right.seq)
            fields = [k for k in left.values if left.values[k] != right.values[k]]
            if not left.measured or not right.measured:
                issues.append(dict(issue("unmeasured_hash", n, i, failure=False),
                                   fields=fields, host_seq=left.seq, guest_seq=right.seq))
            else:
                compared += 1
                if fields:
                    issues.append(dict(issue("turn_hash", n, i), fields=fields,
                                       host_seq=left.seq, guest_seq=right.seq))
                elif left.agreements == right.agreements == 1:
                    checkpoints.append(where)
            if left.agreements != 1 or right.agreements != 1:
                issues.append(issue("incomplete_agreement", n, i, failure=False))
            if left.actions != right.actions:
                issues.append(issue("send_apply_mismatch", n, i))
            if left.applied != right.applied:
                issues.append(issue("applied_sequence", n, i))
            if not actions_applied(left) or not actions_applied(right):
                issues.append(issue("missing_native_apply", n, i, failure=False))
            for owner, actor, slot, index, x, y, _ in left.actions:
                actions.append(dict(battle=n, turn=i, owner=owner, actor_slot=actor,
                                    kind=SLOTS.get(slot, "unknown"), index=index, target=[x, y]))
        if not a.returned or not b.returned:
            issues.append(issue("missing_return_checkpoint", n, failure=False))
        elif a.returned != b.returned:
            issues.append(issue("return_checkpoint", n, len(a.turns)))
        elif a.returned[2] != "0":
            # committed() sets target=1 for a pending node entry. Only the
            # empty target captured by a clean post-node map tick proves return.
            issues.append(issue("entry_checkpoint_only", n, failure=False))
        elif a.entry != b.entry:
            known = bool(a.entry and b.entry)
            issues.append(issue("entry_checkpoint" if known else "missing_entry_checkpoint", n, 0,
                                failure=known))
        elif a.entry and (int(a.returned[0]) != int(a.entry[0])+1 or a.returned[1] == a.entry[1]):
            issues.append(issue("unbound_return_checkpoint", n, failure=False))
        else:
            finished += 1

    if expected_encounter is not None:
        expected = [expected_encounter] if isinstance(expected_encounter, tuple) else expected_encounter
        keys = [e[0] for e in expected]
        if not keys or len(set(keys)) != len(keys) or any(
                [b.key for b in side.battles] != keys for side in (host, guest)):
            issues.append(issue("unbound_battle", failure=False))
        elif not issues:
            for n, (_, inputs, samples) in enumerate(expected, 1):
                actual = [(a['turn'], a['owner'], a['actor_slot'], a['kind'], a['index'],
                           a['target'] if a['kind'] != 'endturn' else None) for a in actions if a['battle'] == n]
                if actual != inputs:
                    issues.append(issue("unbound_inputs", n, failure=False))
                    break
                # Bind the common hashes to independently sampled input and AI turns.
                turns = host.battles[n-1].turns
                for turn in sorted(samples):
                    if turn >= len(turns):
                        issues.append(issue("missing_sampled_turn", n, turn, failure=False))
                        break
                    values = turns[turn].values
                    fields = [k for k, v in samples[turn].items()
                              if (values[k] if k == 'queue' else values[k].zfill(16)) != v]
                    if fields:
                        issues.append(dict(issue("archive_turn_hash", n, turn), fields=fields))
                        break
    if finished < minimum:
        issues.append(issue("insufficient_completed_battles", failure=False))
    if counts["host"]["hashes"] != counts["guest"]["hashes"]:
        issues.append(issue("hash_count"))
    # Compare logical order only. Trace sequence numbers are local to one PC.
    def position(row):
        return (row["battle"] or 0, row["turn"] if row["turn"] is not None else -1)

    failures = [e for e in issues if e["status"] == "FAIL"]
    located = [e for e in failures if e["battle"] is not None]
    first = min(located, key=lambda e: (*position(e), e["code"] != "turn_hash"), default=None)
    if first and first['turn'] is not None:
        for trace in (host, guest):
            if first['battle'] <= len(trace.battles):
                turns = trace.battles[first['battle']-1].turns
                if first['turn'] < len(turns):
                    first[trace.role+'_seq'] = turns[first['turn']].seq
    status = "FAIL" if failures else "INCONCLUSIVE" if issues else "PASS"
    last_good = next((e for e in reversed(checkpoints) if not first or position(e) < position(first)), None)
    last_action = next((e for e in reversed(actions) if not first or position(e) < position(first)), None)
    return dict(status=status, scope="paired_traces", versions=[host.version, guest.version],
                battles={"host": len(host.battles), "guest": len(guest.battles)},
                completed_battles=finished, compared_turns=compared, sides=counts, joint_suspend=suspended,
                first_divergence=first, last_agreed=last_good, preceding_action=last_action,
                issue_count=len(issues), issues=issues[:40])
