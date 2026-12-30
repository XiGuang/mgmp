"""Read-only single-PC mgmp triage. No network, writes or raw log text in reports.

    python tools/coop_trace.py <trace-or-loader-directory> [--json]

A directory selects the latest timestamped trace. Numbers refer to the first
column of the trace, not file line numbers. Compare both logs with diff_desync
when both players have explicitly provided them.
"""
import argparse
from dataclasses import asdict, dataclass, field
import json
from pathlib import Path
import re

ENTRY = re.compile(r"^(\d+)\s+\d+\s+([A-Z_0-9]+)\s+(.*)")
VERSION = re.compile(r"^version:\s*(P\d{1,3}-R\d{1,3})\s*$")
SDK = re.compile(r"result=(-?\d+) state=(-?\d+) end=(-?\d+)")
ATTEMPT = re.compile(r"selection queued attempt=(\d+)")
TURN = re.compile(r"turn (\d+) hash .* battle=([a-f0-9]+)")
LOSS = re.compile(r"\b([1-9]\d*) (dropped|still pending|desync\(s\)|still held at exit|mismatched)(?!\w)")
GEAR = re.compile(
    r"gear reject cause=(?P<cause>missing|spent|variant|fields|condition) "
    r"dest=(?P<dest>[0-2]) slot=(?P<slot>[0-9]{1,2}) sources=(?P<sources>[0-9]{1,2}) "
    r"remaining=(?P<remaining>[0-9]{1,10}) diff=(?P<diff>[0-9]{1,3}) also=(?P<also>[0-9]{1,3}) "
    r"grants=(?P<grants>[0-9]{1,2}) used=(?P<used>[0-9]{1,2}) fresh=(?P<fresh>[01])"
    r"(?: wear_from=(?P<wear_from>[0-9]{1,3}) wear_to=(?P<wear_to>[0-9]{1,3}) same_slot=(?P<same_slot>[01]))?")

CHAPTERS = ("alley", "desert", "lab")
ROUTE = re.compile(r"(agreed|preview|before-start|after-start|verified) run=([0-9a-f]{16}) "
                   r"side=(host|guest) tick=[0-9]{1,10} (.*)")
STAGE = r"(?P<stage>ClassChooser|StorageItems|ActSelection|unobserved)"
START = re.compile(r"callback=(?P<count>[0-9]{1,10}) preview=" + STAGE +
                   r"@[0-9]{1,10} act=(?P<act>unobserved|attached|suspended) map=(?:attached|unobserved)")
ROUTE_FIELDS = {
    "agreed": re.compile(r"round=[1-9][0-9]{0,19} act=(?P<chapter>[1-3]) preference=(?P<preference>[0-3])"),
    "preview": re.compile("stage=" + STAGE),
    "before-start": START,
    "after-start": START,
    "verified": re.compile(r"callbacks=(?P<count>[0-9]{1,10}) last=" + STAGE +
                           r" act_seen=(?P<act>observed|unobserved) route=(?P<route>[A-Za-z0-9_./-]{1,96})"),
}


def wear_valid(g):
    if "wear_from" not in g:
        return True
    return (g["cause"] == "condition" and g["remaining"] == 1 and g["sources"] in (1, 2, 4, 8)
            and g["diff"] in (128, 160) and not g["also"]
            and max(g["wear_from"], g["wear_to"]) <= 255 and g["wear_from"] != g["wear_to"]
            and (not g["same_slot"] or (g["dest"] < 2 and g["sources"] == 4 << g["dest"])))


@dataclass
class Departure:
    first: int
    side: str
    agreed_route: str = ""
    difficulty_preference: int | None = None
    last_preview: str = "unobserved"
    act_seen: str = "unobserved"
    entries: int = 0
    callbacks: int = 0
    verified_route: str = ""

    def observe(self, event, fields):
        if event == "agreed":
            # The vote precedes native prep. It proves neither an observed
            # picker nor the actual map or difficulty selected in the game.
            self.agreed_route = CHAPTERS[int(fields["chapter"]) - 1] + ".gon"
            self.difficulty_preference = int(fields["preference"])
            return
        self.last_preview = fields["stage"]
        # A short-lived picker can fall between samples. Never diagnose a
        # direct launch from missing observations, even on a verified map.
        if self.last_preview == "ActSelection" or (event != "preview" and fields["act"] != "unobserved"):
            self.act_seen = "observed"
        if event == "before-start":
            self.entries = max(self.entries, int(fields["count"]))
        elif event in ("after-start", "verified"):
            self.callbacks = max(self.callbacks, int(fields["count"]))
        if event == "verified":
            # Only disclose known built-in first chapters, never custom paths.
            route = fields["route"].removeprefix("data/maps/").removesuffix(".gon")
            self.verified_route = route + ".gon" if route in CHAPTERS else "other"


@dataclass
class Session:
    ready: int = 0
    closed: int = 0
    bye: int = 0
    declined: bool = False
    offers: int = 0
    solo_checkpoints: int = 0
    checkpoints: int = 0
    generation: int = 0
    continuations: int = 0
    fallbacks: int = 0
    suspends: int = 0
    retries: int = 0
    cancelled_votes: int = 0
    opening_samples: int = 0
    opening_checks: int = 0
    resumed_reviews: int = 0
    prior_picks: int = 0
    prior_payments: int = 0
    unlocked: bool = False
    attached_homes: int = 0
    shared_clears: int = 0
    shared_visits: int = 0
    box_updates: int = 0
    departures: list[Departure] = field(default_factory=list)
    joint_maps: int = 0
    home_returns: int = 0
    exhausted: int = 0
    acknowledged: bool = False
    locked: bool = False
    house: bool = False
    departed: bool = False
    returned: bool = False
    review_start: int = 0
    transfers: dict[str, int] = field(default_factory=dict)
    progress: int = 0
    event_pushes: int = 0
    map_applies: int = 0
    saved: str = ""
    preserved: bool = False
    map_seed: bool = False
    node_checks: int = 0
    node_disagreements: int = 0
    turns: int = 0
    agreed: int = 0
    full_state: int = 0
    battles: int = 0
    dropped: int = 0
    pending: int = 0
    sdk_retries: int = 0
    # Issue codes and first trace sequence numbers only. Never copy path,
    # Steam ID, cat/friend name, IP address or room code into the report.
    issues: dict[str, int] = field(default_factory=dict)
    gear_rejection: dict | None = None
    # Transient parsing state, independent of historical session counters.
    _preparing = False

    def notice(self, code, seq):
        self.issues.setdefault(code, seq)

    def record(self, seq, tag, msg):
        if tag == "INVSYNC":
            self.event_pushes += int(msg.startswith("-> inventory") and "(event preview)" in msg)
            self.map_applies += int("3/3 buckets applied" in msg and "(post-event map refresh)" in msg)
        if tag == "SESSION" and msg.startswith("handshake complete"):
            self.ready = seq
        elif tag == "NET" and msg.startswith("closed:"):
            self.closed = seq
            if self.locked and not self.house:
                self.notice("closed_before_house", seq)
            if self.turns and not self.agreed and not self.suspends:
                self.notice("no_battle_comparison", seq)
        elif tag == "SESSION" and "host declined your request" in msg:
            self.declined = True
            return
        elif tag == "STEAM":
            if "(Bye)" in msg:
                self.bye = seq
            if msg.startswith("opening session unavailable"):
                self.sdk_retries += 1
            if "failed" in msg:
                codes = SDK.search(msg)
                self.notice("steam_failure" + ("_" + "_".join(codes.groups()) if codes else ""), seq)
        elif tag == "RESUME":
            # Only known log shapes. Never retain seeds, IDs, free-form error
            # strings, proofs, raw checkpoint hashes or the selected slot.
            if m := re.match(r"(?:joint start secured slot=\d+|checkpoint confirmed|selected|both maps ready) gen=(\d{1,10})\b", msg):
                self.generation = int(m[1])
                self.checkpoints += int(msg.startswith(("checkpoint confirmed", "joint start secured")))
                self.continuations += int(msg.startswith("selected "))
                self.fallbacks += int(msg.startswith("selected ") and "fallback=1 " in msg)
            if m := re.match(r"reopened review picks=(\d{1,4}) approvals=[0-3] applied=([0-3]),", msg):
                self.resumed_reviews += 1
                self.prior_picks = int(m[1])
                self.prior_payments = int(m[2]).bit_count()
                self.returned = True
            self.suspends += int(msg.startswith("joint suspend ticket="))
            self.retries += int(msg.startswith("joint retry ticket="))
            self.cancelled_votes += int(msg.startswith("vote cancelled "))
            self.opening_samples += int(msg.startswith("opening observed "))
            self.opening_checks += int(msg.startswith("opening verified "))
            self.unlocked |= msg.startswith("both settlements verified, slot unlocked")
            if msg.startswith("!! opening mismatch"):
                self.notice("opening_mismatch", seq)
            elif msg.startswith("!!"):
                self.notice("resume_warning", seq)
            elif msg.startswith("suspended stage="):
                if "timed out" in msg.lower():
                    self.notice("resume_timeout", seq)
                elif "disconnect" in msg.lower() or "host left" in msg.lower():
                    self.notice("resume_disconnect", seq)
                else:
                    self.notice("resume_interrupted", seq)
        elif tag == "SOLO":
            self.solo_checkpoints += int(msg.startswith("lab checkpoint saved with verified backup"))
            self.attached_homes += int(msg.startswith("attached current home "))
            if msg.startswith("!!"):
                self.notice("solo_save_warning", seq)
        elif tag == "PROGRESS":
            self.shared_clears += int(msg.startswith("shared clear "))
            self.shared_visits += int(msg.startswith("shared visit "))
        elif tag == "BOX":
            if msg.startswith("both maps loaded"):
                self._preparing = False
            if msg.startswith("gear reject "):
                self.notice("departure_gear_rejected", seq)
                if self.gear_rejection is None and (match := GEAR.fullmatch(msg)):
                    g = {k: v if k == "cause" else int(v) for k, v in match.groupdict().items() if v is not None}
                    if (g["slot"] <= (31 if g["dest"] == 2 else 4) and g["sources"] <= 15
                            and g["remaining"] <= 0xffffffff and max(g["diff"], g["also"]) <= 255
                            and g["used"] <= g["grants"] <= 56 and wear_valid(g)):
                        if "same_slot" in g:
                            g["same_slot"] = bool(g["same_slot"])
                        g["fresh"] = bool(g["fresh"])
                        self.gear_rejection = g
            if msg.startswith("local gear check failed before publication:"):
                self.notice("departure_gear_rejected", seq)
            if msg.startswith("private start rejected "):
                self.notice("private_start_rejected", seq)
            self.box_updates += int(msg.startswith("local revision="))
            self.joint_maps += int(msg.startswith("both maps loaded"))
            self.exhausted += int(msg.startswith("carried serial="))
        elif tag == "EXPEDITION":
            if msg.startswith(("Own house ready.", "Party verified", "Return verified")):
                self._preparing = False
            if msg.startswith("Cannot verify departure gear"):
                self.notice("departure_gear_rejected", seq)
            self.home_returns += int(msg.startswith("Own house ready."))
            if msg.startswith("Play at home independently."):
                self.house = True
            if msg.startswith("Cannot identify original gear"):
                self.notice("ambiguous_gear", seq)
            if msg.startswith(("Select the same starting route", "Chosen chapter differs from the agreed route.")):
                self.notice("route_mismatch", seq)
            if msg.startswith("Checking the final checkpoint"):
                self.review_start = self.review_start or seq
            if m := re.match(r"(->|<-) (Box|Ready|Preview|Loadout|Joint|MapLoaded|Return|Prepared|Confirm|Receipt|ReviewOpen|Pick|Approve|Applied|Delivered|HomeAgain|HomeLoaded) hash=", msg):
                key = m[1] + m[2]
                self.transfers[key] = self.transfers.get(key, 0) + 1
            if m := re.match(r"local reward .* progress=(\d+) partial=(\d+)", msg):
                self.progress = int(m[1])
                if int(m[2]):
                    self.notice("partial_progress", seq)
            if msg.startswith("Partner cancelled"):
                if self._preparing:
                    self.notice("cancelled_during_departure", seq)
                elif self.departed and not self.returned:
                    self.notice("cancelled_before_review", seq)
            if m := ATTEMPT.match(msg):
                self.offers = max(self.offers, int(m[1]))
            if msg.startswith(("Selection locked", "Selection sent", "selection queued")):
                self.locked = True
            if msg.startswith("Host received your cats"):
                self.acknowledged = True
            if msg.startswith("Temporary house ready"):
                self.house = True
            if msg.startswith("Party verified"):
                self.departed = True
            if msg.startswith("Return verified"):
                self.returned = True
            if msg.startswith("Test copy saved once"):
                self.saved = "lab"
            if msg.startswith("Saved once"):
                self.saved = "local"
            if msg.startswith("Saved locally, but"):
                self.saved = "local_unacknowledged"
                self.notice("save_notification_failed", seq)
            if "preserved" in msg.lower():
                self.preserved = True
            if msg.startswith("No pre-return outfit"):
                self.notice("missing_gear_hint", seq)
            if "timed out" in msg.lower():
                self.notice("expedition_timeout", seq)
            elif re.search(r"failed|mismatch|unexpected|changed since|could not|busy|invalid|refused", msg, re.I):
                self.notice("expedition_warning", seq)
        elif tag == "LOCKSTEP":
            if m := TURN.match(msg):
                self.turns += 1
                if m[1] == "0":
                    self.battles += 1
            if re.match(r"turn \d+ AGREES with peer ", msg):
                self.agreed += 1
                if "rng+queue+state" in msg:
                    self.full_state += 1
                else:
                    self.notice("partial_turn_check", seq)
            if "!! HALT" in msg:
                self.notice("battle_halt", seq)
            if "!! MISMATCH" in msg:
                self.notice("battle_mismatch", seq)
        elif tag == "NODEHASH":
            if "checking 256-bit map seed" in msg:
                self.map_seed = True
            if " AGREES with peer " in msg:
                self.node_checks += 1
            if "!! MISMATCH" in msg:
                self.node_disagreements += 1
                self.notice("node_mismatch", seq)
        elif tag == "CRASH":
            if "unhandled exception" in msg or msg.startswith("FATAL code"):
                self.notice("unhandled_exception", seq)
            elif msg.startswith("first-chance "):
                self.notice("first_chance_fault", seq)

        if tag in {"NET", "SESSION"} and (
            "timed out" in msg.lower() or "failed" in msg.lower() or "MISMATCH" in msg
        ):
            self.notice("connection_warning", seq)
        if tag in {"INVSYNC", "CATSYNC", "RUNHIST", "SAVEFILE", "HOUSE", "FOLLOW", "CHOICE"}:
            if "INCOMPLETE" in msg or msg.startswith("!!"):
                self.notice(tag.lower() + "_warning", seq)
        if msg.startswith(("done:", "closed:")):
            for count, kind in LOSS.findall(msg):
                if kind == "dropped":
                    self.dropped += int(count)
                if kind == "still pending":
                    self.pending += int(count)
                self.notice("summary_" + kind.split()[0], seq)


def analyze(lines):
    version = "unknown"
    current = Session()
    sessions = []
    entries = 0
    last_departure = None
    for line in lines:
        if m := VERSION.match(line):
            version = m[1]
        if not (m := ENTRY.match(line)):
            continue
        entries += 1
        seq, tag, msg = int(m[1]), m[2], m[3]
        # After NET closed, SESSION can still repeat the closing reason.
        # Start the next session at a fresh request or handshake.
        if current.closed and (
            (tag == "SESSION" and ("requested" in msg or msg.startswith(("role set", "handshake complete"))))
            or (tag == "STEAM" and msg.startswith(("opening session", "open failed", "room request")))
        ):
            sessions.append(current)
            current = Session()
        if tag == "ROUTE":
            if (head := ROUTE.fullmatch(msg)) and (fields := ROUTE_FIELDS[head[1]].fullmatch(head[4])):
                # A single network connection can serve multiple adventures.
                # Keep the grouping key outside the serialized session.
                key = (head[2], head[3])
                if not current.departures or last_departure != key:
                    current.departures.append(Departure(seq, head[3]))
                    last_departure = key
                run = current.departures[-1]
                current._preparing = True
                run.observe(head[1], fields)
                if run.callbacks > 1:
                    current.notice("multiple_start_callbacks", seq)
            continue
        current.record(seq, tag, msg)
    if entries:
        sessions.append(current)
    return {"version": version, "entries": entries, "sessions": [asdict(s) for s in sessions]}


def report(data):
    print(f"{data['version']}  trace entries={data['entries']}  handshakes="
          f"{sum(bool(s['ready']) for s in data['sessions'])}")
    for n, s in enumerate(data["sessions"], 1):
        status = ("declined" if s["declined"] else "saved " + s["saved"] if s["saved"]
                  else "settled" if s["unlocked"] else "joint save and exit" if s["suspends"]
                  else "original preserved (reported)" if s["preserved"]
                  else "review" if s["returned"] else "adventure" if s["departed"]
                  else "house" if s["house"] else "selecting" if s["locked"] else "-")
        print(f"  {n}. ready={s['ready'] or '-'} close={s['closed'] or '-'} bye={s['bye'] or '-'}"
              f" SDK retries={s['sdk_retries']} offers={s['offers']} {status}")
        if s["solo_checkpoints"] or s["attached_homes"] or s["shared_clears"] or s["shared_visits"]:
            print(f"     solo lab saves={s['solo_checkpoints']} homes attached={s['attached_homes']}"
                  f" shared clears={s['shared_clears']} shared visits={s['shared_visits']}")
        if s["generation"] or s["resumed_reviews"] or s["suspends"] or s["retries"]:
            print(f"     checkpoint={s['generation'] or '-'} saved={s['checkpoints']}"
                  f" resumed={s['continuations']} fallbacks={s['fallbacks']} joint exits={s['suspends']}"
                  f" retries={s['retries']} cancelled votes={s['cancelled_votes']}")
            print(f"     openings sampled={s['opening_samples']} verified={s['opening_checks']}"
                  f" reviews resumed={s['resumed_reviews']} prior picks={s['prior_picks']}"
                  f" prior payments={s['prior_payments']} unlocked={s['unlocked']}")
        if s["box_updates"] or s["joint_maps"]:
            print(f"     box updates={s['box_updates']} joint maps={s['joint_maps']}"
                  f" carried items exhausted={s['exhausted']} home returns={s['home_returns']}")
        for run in s["departures"]:
            preference = run["difficulty_preference"]
            print(f"     departure @{run['first']} {run['side']} last preview={run['last_preview']}"
                  f" ActSelection={run['act_seen']} start entries={run['entries']}"
                  f" callbacks returned={run['callbacks']} agreed route={run['agreed_route'] or '-'}"
                  f" difficulty preference={preference if preference is not None else '-'}"
                  f" verified route={run['verified_route'] or '-'}")
        if s["departed"] or s["turns"] or s["node_checks"] or s["node_disagreements"]:
            print(f"     battles={s['battles']} local turn hashes={s['turns']} peer agreements={s['agreed']}"
                  f" full checks={s['full_state']} map seed={s['map_seed']}"
                  f" nodes agreed={s['node_checks']} mismatched={s['node_disagreements']}")
        if s["review_start"] or s["transfers"] or s["event_pushes"] or s["map_applies"]:
            print(f"     event pushes={s['event_pushes']} map applies={s['map_applies']}"
                  f" checkpoint={s['review_start'] or '-'} review={s['returned']} progress={s['progress']}")
            if s["transfers"]:
                print("     messages " + " ".join(f"{k}={n}" for k, n in s["transfers"].items()))
        if g := s.get("gear_rejection"):
            print(f"     gear rejected ({g['cause']}) dest={g['dest']} slot={g['slot']}"
                  f" sources={g['sources']} remaining={g['remaining']} diff={g['diff']} also={g['also']}"
                  f" grants={g['grants']} used={g['used']} fresh={g['fresh']}")
            if "wear_from" in g:
                print(f"     condition {g['wear_from']} -> {g['wear_to']} same_slot={g['same_slot']}")
        if s["issues"]:
            print("     review: " + ", ".join(f"{k} @{v}" for k, v in s["issues"].items()))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("trace", type=Path)
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args()
    path = args.trace
    try:
        if path.is_dir():
            path = max(path.glob("mgmp_trace_*.log"), key=lambda p: p.stat().st_mtime_ns, default=None)
        if path is None or not path.is_file():
            parser.error("no local trace found")
        with path.open(encoding="utf-8-sig", errors="replace") as stream:
            data = analyze(stream)
    except OSError:
        parser.error("cannot read local trace")
    if not data["entries"]:
        parser.error("no tagged trace entries yet")
    if args.json:
        print(json.dumps(data, indent=2))
    else:
        report(data)


if __name__ == "__main__":
    main()
