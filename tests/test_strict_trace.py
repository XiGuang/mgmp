"""Synthetic paired P57 traces. Never access actual saves or logs."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

TOOLS = Path(__file__).resolve().parents[1] / "tools"
sys.path.insert(0, str(TOOLS))
from automation.strict_trace import compare


def trace(host, battles=1, both=True):
    side, peer = ("host", 1) if host else ("client", 0)
    lines = ["version: P57-R1"]

    def emit(msg, tag="LOCKSTEP"):
        lines.append(f"{len(lines):06} 0000 {tag:9} {msg}")

    emit("handler armed -- first-chance ring 24 deep", "CRASH")
    emit(f"armed ({side})")
    for n in range(battles):
        key = f"{n+10:016x}"
        emit(f"battle id now {key}")
        emit("battle roster: 3 cats, 2 human, 1 local (auto split)")
        for actor in range(3):
            owner = "ai" if actor == 2 else "LOCAL" if (actor == 0) == host else "peer"
            emit(f"  cat {actor:2}  {owner:6}  hp=9/10 tile=({actor},2)  brain=private_name")
        emit("control split agreed across 2 player(s): 2 human cat(s) -- peer 0:1  peer 1:1")
        emit(f"join barrier OPEN for battle {n} after 1 poll(s)")
        for turn in range(3):
            extra = "  ROSTER +1/-1" if turn == 1 else ""
            emit(f"turn {turn} hash rng=0000000000000abc state=0000000000000cde queue=0 "
                 f"chars=3/3{extra} battle={key} membership_read=1")
            emit(f"turn {turn} AGREES with peer {peer} (rng+queue+state)")
            if turn == 0:
                emit(("->" if host else "<-") + " cat 0 ability slot=2:0 target=(2,2) gon=private_attack")
                emit("type=2(ability) abil=private target=(2,2) dir=(1,0) actor=cat rng=123", "APPLY")
            if turn == 1 and both:
                emit(("<-" if host else "->") + " cat 1 endturn slot=0:0 target=(0,0) gon=-")
                emit("type=3(endturn) abil=none target=(0,0) dir=(0,0) actor=cat rng=456", "APPLY")
        emit(f"checkpoint confirmed gen={n+2} id={n+888:016x} target=0", "RESUME")
    emit(f"done: {battles if host or both else 0} sent, {battles * (1 + both)} applied, "
         "0 still pending, 0 desync(s)")
    return lines


def replace(lines, text, replacement):
    return [line.replace(text, replacement) for line in lines]


class StrictTrace(unittest.TestCase):
    def setUp(self):
        self.h, self.g = trace(True), trace(False)

    def assert_issue(self, result, code, status="FAIL"):
        self.assertEqual(result["status"], status, result)
        self.assertIn(code, [i["code"] for i in result["issues"]], result)

    def test_healthy_two_directions_and_multiple_battles(self):
        r = compare(trace(True, 3), trace(False, 3), 3)
        self.assertEqual(r["status"], "PASS", r)
        self.assertEqual(r["completed_battles"], 3)
        self.assertEqual(r["compared_turns"], 9)
        self.assertEqual(r["sides"]["host"]["coverage"], {"attack": 3})
        self.assertEqual(r["sides"]["guest"]["coverage"], {"endturn": 3})
        self.assertEqual(compare(self.h, self.g)['sides']['guest']['hashes'], 3)
        self.assert_issue(compare(self.h, self.g, 3), "insufficient_completed_battles", "INCONCLUSIVE")

    def test_archive_binds_the_same_battle_inputs_and_sampled_turns(self):
        expected = [(0, 'host', 0, 'attack', 0, [2, 2]), (1, 'guest', 1, 'endturn', 0, None)]
        key = '000000000000000a'
        sample = dict(rng='0000000000000abc', state='0000000000000cde', queue=0)
        evidence = (key, expected, {1: sample, 0: sample})
        self.assertEqual(compare(self.h, self.g, expected_encounter=evidence)['status'], 'PASS')
        self.assert_issue(compare(self.h, self.g, expected_encounter=('d'*16, expected, evidence[2])),
                          'unbound_battle', 'INCONCLUSIVE')
        self.assert_issue(compare(self.h, self.g, expected_encounter=(key, expected[::-1], evidence[2])),
                          'unbound_inputs', 'INCONCLUSIVE')
        self.assert_issue(compare(self.h, self.g, expected_encounter=(key, expected, {0: sample, 1: sample, 3: sample})),
                          'missing_sampled_turn', 'INCONCLUSIVE')
        for field, old, new in [('rng', '0abc', '0abd'), ('state', '0cde', '0cdf'), ('queue', 'queue=0', 'queue=2')]:
            with self.subTest(field=field):
                host, guest = (replace(log, old, new) for log in (self.h, self.g))
                self.assertEqual(compare(host, guest)['status'], 'PASS')
                mismatch = compare(host, guest, expected_encounter=evidence)
                self.assert_issue(mismatch, 'archive_turn_hash')
                first = mismatch['first_divergence']
                self.assertEqual((first['turn'], first['fields']), (0, [field]))
                self.assert_issue(compare(host, self.g, expected_encounter=evidence), 'turn_hash')

    def test_bind_each_battle_to_its_own_inputs_and_turns(self):
        logs = trace(True, 2), trace(False, 2)
        expected = [(0, 'host', 0, 'attack', 0, [2, 2]), (1, 'guest', 1, 'endturn', 0, None)]
        sample = dict(rng='0000000000000abc', state='0000000000000cde', queue=0)
        first, last = [(f'{i:016x}', expected, {0: sample}) for i in (10, 11)]
        self.assertEqual(compare(*logs, expected_encounter=[first, last])['status'], 'PASS')
        for bad in ([first], [last, first], [first, first], []):
            self.assert_issue(compare(*logs, expected_encounter=bad), 'unbound_battle', 'INCONCLUSIVE')
        self.assert_issue(compare(*logs, expected_encounter=[first, (last[0], expected[:-1], last[2])]),
                          'unbound_inputs', 'INCONCLUSIVE')
        for idx in (0, 1):
            rows = [first, last]
            rows[idx] = rows[idx][:2] + ({0: dict(sample, queue=2)},)
            mismatch = compare(*logs, expected_encounter=rows)
            self.assert_issue(mismatch, 'archive_turn_hash')
            self.assertEqual(mismatch['first_divergence']['battle'], idx+1)

    def test_differing_components_and_preceding_action(self):
        for key, old, new in (("state", "0cde", "0cdf"), ("queue", "queue=0", "queue=1"),
                              ("rng", "0abc", "0abd"), ("live", "chars=3", "chars=4"),
                              ("appeared", "+1/-1", "+2/-1"), ("departed", "+1/-1", "+1/-2")):
            guest = [l.replace(old, new) if "turn 1 hash" in l else l for l in self.g]
            r = compare(self.h, guest)
            self.assert_issue(r, "turn_hash")
            self.assertEqual(r["first_divergence"]["fields"], [key])
            self.assertEqual(r["first_divergence"]["turn"], 1)
            self.assertEqual(r["last_agreed"]["turn"], 0)
            self.assertEqual(r["preceding_action"]["owner"], "host")

    def test_truncated_gap_duplicate_and_different_battle(self):
        guest = [l for l in self.g if "turn 2 hash" not in l]
        self.assert_issue(compare(self.h, guest), "hash_count")
        self.assert_issue(compare(guest, self.h), "missing_or_reordered_turn")
        self.assert_issue(compare(self.h, replace(self.g, "turn 1 hash", "turn 0 hash")),
                          "duplicate_or_reordered_turn")
        self.assert_issue(compare(self.h, replace(self.g, "turn 2 hash", "turn 4 hash")), "turn_gap")
        self.assert_issue(compare(self.h, replace(self.g, "battle=000000000000000a",
                                                  "battle=000000000000000b")), "battle_id")
        self.assert_issue(compare(trace(True, 2), self.g), "missing_battle")

    def test_missing_evidence_is_not_success(self):
        excerpt = [line[line.index("LOCKSTEP"):] for line in self.h if " hash rng=" in line]
        result = compare(excerpt, excerpt)
        self.assert_issue(result, "unframed_hash", "INCONCLUSIVE")
        self.assertEqual(result["sides"]["host"]["hashes"], 3)
        self.assert_issue(compare([], []), "no_battles", "INCONCLUSIVE")
        self.assert_issue(compare(trace(True, both=False), trace(False, both=False)),
                          "direction_not_exercised", "INCONCLUSIVE")
        for marker, code in (("checkpoint confirmed", "missing_return_checkpoint"),
                             ("done:", "need_one_complete_session"),
                             ("join barrier OPEN", "unconfirmed_control"),
                             ("AGREES", "incomplete_agreement"), ("APPLY", "missing_native_apply")):
            self.assert_issue(compare(*[[l for l in lines if marker not in l]
                                        for lines in (self.h, self.g)]), code, "INCONCLUSIVE")
        self.assert_issue(compare(self.h, replace(self.g, "membership_read=1", "membership_read=0")),
                          "unmeasured_hash", "INCONCLUSIVE")
        self.assert_issue(compare(self.h, replace(self.g, "rng+queue+state", "rng+queue")),
                          "partial_agreement", "INCONCLUSIVE")

    def test_mismatched_actions_and_roles(self):
        for old, new, code in (("armed (client)", "armed (host)", "wrong_role"),
                               ("peer    ", "LOCAL   ", "roster_or_ownership"),
                               ("<- cat 0", "-> cat 0", "wrong_owner"),
                               ("slot=2:0", "slot=1:0", "send_apply_mismatch"),
                               ("rng=456", "rng=457", "applied_sequence"),
                               ("0 still pending", "1 still pending", "pending_actions"),
                               ("0 desync(s)", "1 desync(s)", "desync_count"),
                               ("1 sent", "9 sent", "action_totals"),
                               ("target=0", "target=1", "return_checkpoint")):
            self.assert_issue(compare(self.h, replace(self.g, old, new)), code)

    def test_explicit_errors(self):
        for msg, code in (("LOCKSTEP !! HALT at turn 1: private", "halt"),
                          ("LOCKSTEP !! peer halted at turn 2", "halt"),
                          ("NODEHASH !! MISMATCH at entry", "mismatch"),
                          ("EXCEPTION private", "exception"), ("CRASH FATAL code", "crash"),
                          ("NET closed: 0 sent / 0 received / 2 dropped", "transport")):
            self.assert_issue(compare(self.h, self.g + ["000100 0003 " + msg]), code)

    def test_native_formats_and_ambiguous_evidence(self):
        self.assertEqual(compare(self.h, self.g +
                         ["000101 0003 CRASH 4 guarded read(s) faulted and were caught"])["status"], "PASS")
        self.assert_issue(compare(self.h, self.g +
                         ["000102 0003 EXCEPT first-chance throw code 00000000"]), "caught_throw", "INCONCLUSIVE")
        for old, new, code in (("2 applied", "3 applied", "extra_applies"),
                               ("id=0000000000000378", "id=0000000000000000", "invalid_checkpoint"),
                               ("rng=456", "rng=000", "unmeasured_apply"),
                               ("type=3(endturn)", "type=2(endturn)", "unreadable_apply")):
            self.assert_issue(compare(*[replace(t, old, new) for t in (self.h, self.g)]),
                              code, "INCONCLUSIVE")
        self.assert_issue(compare(self.h, replace(self.g, "2 applied", "1 applied")), "action_totals")
        self.assert_issue(compare(self.h, replace(self.g, "dir=(1,0)", "dir=(0,1)")), "applied_sequence")
        self.assertEqual(compare(self.h, replace(self.g, "dir=(0,0)", "dir=(-1,0)"))["status"], "PASS")
        self.assert_issue(compare(self.h, replace(self.g, "chars=3/3", "chars=3/2")), "roster_size")
        self.assert_issue(compare(self.h, replace(self.g, "slot=2:0", "slot=2:1")), "invalid_slot")
        self.assert_issue(compare(self.h, replace(self.g, "slot=2:0", "slot=4:64")), "invalid_slot")

    def test_logical_order_and_stale_confirmations(self):
        guest = replace(trace(False, 2), "confirmed gen=3", "confirmed gen=2")
        self.assert_issue(compare(trace(True, 2), guest), "invalid_checkpoint", "INCONCLUSIVE")
        guest = replace(self.g, "0000 LOCKSTEP", "0038 LOCKSTEP")
        self.assertEqual(compare(self.h, guest)["status"], "PASS")
        self.assert_issue(compare(self.h, [guest[0], guest[1], guest[2], guest[-1], *guest[3:-1]]),
                          "outside_session", "INCONCLUSIVE")
        guest = [line.replace("0abc", "0abd") if "turn 1 hash" in line else line for line in self.g]
        guest.insert(-2, "000300 0009 LOCKSTEP !! HALT at turn 3: turn 1 hash mismatch (rng)")
        r = compare(self.h, guest)
        self.assertEqual((r["first_divergence"]["turn"], r["first_divergence"]["fields"]), (1, ["rng"]))
        self.assertEqual(r["preceding_action"]["turn"], 0)

    def test_only_a_clean_map_commit_counts_as_a_return(self):
        report = compare(*(replace(t, "target=0", "target=1") for t in (self.h, self.g)))
        self.assert_issue(report, "entry_checkpoint_only", "INCONCLUSIVE")
        self.assertEqual(report["completed_battles"], 0)

        def entered(lines, point="0000000000000311"):
            return [*lines[:3], f"000003 0000 RESUME checkpoint confirmed gen=1 id={point} target=1", *lines[3:]]

        h, g = entered(self.h), entered(self.g)
        self.assertEqual(compare(h, g)["status"], "PASS")
        self.assert_issue(compare(h, self.g), "missing_entry_checkpoint", "INCONCLUSIVE")
        self.assert_issue(compare(h, entered(self.g, "0000000000000312")), "entry_checkpoint")
        for old, new in [("gen=2", "gen=3"), ("id=0000000000000378", "id=0000000000000311")]:
            r = compare(replace(h, old, new), replace(g, old, new))
            self.assert_issue(r, "unbound_return_checkpoint", "INCONCLUSIVE")
            self.assertEqual(r["completed_battles"], 0)

    def test_prior_native_action_cannot_satisfy_a_later_choice(self):
        def earlier(lines):
            lines = list(lines)
            i = next(i for i, line in enumerate(lines) if "APPLY" in line)
            first, second = lines[i-1:i+1]
            lines[i-1:i+1] = [first[:6]+second[6:], second[:6]+first[6:]]
            return lines
        self.assert_issue(compare(earlier(self.h), earlier(self.g)), "missing_native_apply", "INCONCLUSIVE")
        self.assert_issue(compare(earlier(self.h), self.g), "missing_native_apply", "INCONCLUSIVE")
        # An earlier unrelated reaction is allowed if the choice has its own receipt.
        def reaction(lines):
            i = next(i for i, line in enumerate(lines) if "APPLY" in line)
            return lines[:i-1] + [lines[i]] + lines[i-1:]
        self.assertEqual(compare(reaction(self.h), reaction(self.g))["status"], "PASS")

    def test_incomplete_summary_cannot_be_ignored(self):
        for marker in (" and NO TURN HASH WAS EVER COMPARED", " trailing status"):
            self.assert_issue(compare(self.h, replace(self.g, "desync(s)", "desync(s)"+marker)),
                              "unconfirmed_summary", "INCONCLUSIVE")

    def test_native_shutdown_requires_one_matching_footer_and_a_joint_vote(self):
        def closed(lines):
            return [*lines[:-1], "000060 0000 RESUME joint suspend ticket=7 gen=2",
                    "000061 0000 RESUME returned to menu via native quit", lines[-1],
                    "000063 0000 LOCKSTEP    3 turn hash(es) compared and agreed"]
        h, g = closed(self.h), closed(self.g)
        result = compare(h, g)
        self.assertEqual(result["status"], "PASS", result)
        self.assertTrue(result["joint_suspend"])
        self.assertFalse(compare(self.h, self.g)["joint_suspend"])
        def last_vote(lines, point):
            return [*lines[:-4], f"000059 0000 RESUME checkpoint confirmed gen=3 id={point} target=0",
                    *replace(lines[-4:], "gen=2", "gen=3")]
        self.assert_issue(compare(last_vote(h, "aaa"), last_vote(g, "aab")), "unconfirmed_suspend",
                          "INCONCLUSIVE")
        gap = compare(h, [line for line in g if "turn 1 hash" not in line])
        self.assert_issue(gap, "agreement_total")
        self.assertEqual(gap["first_divergence"]["turn"], 1)
        for bad in [g[:-1], g + g[-1:], replace(g, "3 turn hash", "4 turn hash"),
                    replace(g, "ticket=7 gen=2", "ticket=7 gen=3"), replace(g, "ticket=7", "ticket=9"),
                    replace(g, "returned to menu", "waiting for menu"), self.g,
                    g[:-3]+["000061 0000 RESUME suspended stage=7 reason=lost"]+g[-3:]]:
            self.assertNotEqual(compare(h, bad)["status"], "PASS")
        self.assert_issue(compare(h, g + ["000064 0000 LOCKSTEP battle id now a"]),
                          "outside_session", "INCONCLUSIVE")

    def test_synthetic_long_runs(self):
        for n in (3, 10, 30):
            r = compare(trace(True, n), trace(False, n), n)
            self.assertEqual((r["status"], r["compared_turns"], r["completed_battles"]), ("PASS", n*3, n))

    def test_cli_codes_and_redaction(self):
        with tempfile.TemporaryDirectory() as temp:
            h, g = [Path(temp) / f"private_{side}.log" for side in ("host", "guest")]
            for lines, expected in ((None, 2), (self.g, 0), (self.g[:-1], 3),
                                    (self.g + ["000123 0004 CRASH FATAL private"], 1)):
                h.write_text("\n".join(self.h), encoding="utf-8-sig")
                if lines is not None:
                    g.write_text("\n".join(lines), encoding="utf-8")
                out = subprocess.run([sys.executable, "-B", TOOLS/"diff_desync.py", "--strict",
                                      "--json", h, g], capture_output=True, text=True, timeout=10)
                self.assertEqual(out.returncode, expected, out.stdout or out.stderr)
                self.assertIn("status", json.loads(out.stdout))
                human = subprocess.run([sys.executable, "-B", TOOLS/"diff_desync.py", h, g],
                                       capture_output=True, text=True, timeout=10)
                self.assertEqual(human.returncode, expected, human.stdout or human.stderr)
                self.assertIn(json.loads(out.stdout)["status"], human.stdout)
                for marker in ("private", "000000000000000a", "0abc", temp):
                    self.assertNotIn(marker, out.stdout + out.stderr)

    def test_human_context_uses_local_lines_and_never_passes_partial_logs(self):
        with tempfile.TemporaryDirectory() as temp:
            h, g = Path(temp)/"host.log", Path(temp)/"guest.log"
            changed = [l.replace("0abc", "0abd") if "turn 1 hash" in l else l for l in self.g]
            for guest, code, marker in ((changed, 1, "turn_hash"),
                                        ([l for l in self.g if "turn 2 hash" not in l], 1, "missing_or_reordered_turn"),
                                        (self.g[:-2], 3, "missing_return_checkpoint"),
                                        (replace(changed, " membership_read=1", ""), 3, "unmeasured_hash"),
                                        (self.g + ["004000 0003 LOCKSTEP !! HALT at turn 1: private"], 1, "HALT")):
                for path, lines in ((h, self.h), (g, guest)):
                    path.write_text("padding\n"*80 + "\n".join(lines) + "\ntrailer"*80, encoding="utf-8")
                out = subprocess.run([sys.executable, "-B", TOOLS/"diff_desync.py", h, g],
                                     capture_output=True, text=True, timeout=10)
                self.assertEqual(out.returncode, code, out.stdout or out.stderr)
                self.assertIn(marker, out.stdout)
                if "hash" in marker:
                    self.assertIn("0abd", out.stdout)
                    self.assertIn("turn=1", out.stdout)
                    self.assertIn("private_attack", out.stdout)


if __name__ == "__main__":
    unittest.main()
