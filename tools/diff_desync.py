#!/usr/bin/env python3
"""Quick side-by-side triage for a paired host/client mgmp trace log desync.

Usage:
    python tools/diff_desync.py <host_trace.log> <client_trace.log>
    python tools/diff_desync.py --strict [--min-battles N] <host_trace.log> <client_trace.log>
"""

import argparse
import json
from pathlib import Path

from automation.strict_trace import ENTRY, EXIT, HASH, compare


def dump_window(label: str, lines: list[str], center_idx: int, before: int = 35, after: int = 12) -> None:
    lo = max(0, center_idx - before)
    hi = min(len(lines), center_idx + after)
    print(f"\n=== {label} (lines {lo + 1}..{hi}) ===")
    for i in range(lo, hi):
        print(f"{i + 1:5d}: {lines[i]}")


def context(result, logs):
    print(f"{result['status']}  completed={result['completed_battles']} turns={result['compared_turns']}")
    issues = result['issues']
    if issues:
        print("Issues:", ", ".join(dict.fromkeys(e['code'] for e in issues)))
    first = (result['first_divergence'] or next((e for e in issues if e.get('fields')), None)
             or next((e for e in issues if e['status'] == 'FAIL'), {}))
    if first:
        print(f"{first['code']} battle={first['battle']} turn={first['turn']}", *first.get('fields', []))
    for side, label, lines in zip(('host', 'guest'), ('HOST', 'CLIENT'), logs):
        print(label, result['sides'][side])
        seq = first.get('seq') if first.get('side') == side else first.get(side+'_seq')
        # Trace sequence numbers are local to one process, not file offsets.
        center = next((i for i, line in enumerate(lines)
                       if seq is not None and (m := ENTRY.match(line)) and int(m[1]) == seq), None)
        if center is None and first.get('battle') == 1 and first.get('turn') is not None:
            center = next((i for i, line in enumerate(lines)
                           if (m := HASH.search(line)) and int(m[1]) == first['turn']), None)
        hits = [(i, l) for i, l in enumerate(lines)
                if any(k in l for k in ("MISMATCH", "CRASH", "EXCEPTION", "!!", "HALT"))]
        if center is None and hits and first.get('status') == 'FAIL':
            center = hits[-1][0]
        if issues and lines:
            dump_window(label, lines, center if center is not None else len(lines)-1)
        for i, line in hits[-15:]:
            print(f"{i + 1:5d}: {line}")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("host", type=Path)
    parser.add_argument("guest", type=Path)
    parser.add_argument("--strict", "--json", action="store_true",
                        help="sanitized JSON with nonzero exit on missing or conflicting evidence")
    parser.add_argument("--min-battles", type=int)
    args = parser.parse_args()
    if args.min_battles is not None and (args.min_battles < 1 or not args.strict):
        parser.error("--min-battles requires --strict and a positive count")
    try:
        with args.host.open(encoding="utf-8-sig", errors="replace") as host, \
                args.guest.open(encoding="utf-8-sig", errors="replace") as guest:
            logs = (host, guest) if args.strict else tuple([line.rstrip('\n') for line in f] for f in (host, guest))
            result = compare(*logs, args.min_battles or 1)
    except OSError:
        result = dict(status="BLOCKED", reason="unreadable_trace")
    if args.strict:
        print(json.dumps(result))
    elif result['status'] == 'BLOCKED':
        print("BLOCKED unreadable_trace")
    else:
        context(result, logs)
    return EXIT[result["status"]]


if __name__ == "__main__":
    raise SystemExit(main())
