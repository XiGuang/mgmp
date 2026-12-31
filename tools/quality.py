"""Local and CI checks for mgmp. Python 3.13, standard library only."""
import argparse
from collections import Counter, defaultdict
from difflib import SequenceMatcher
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "build_quality"
REQUIRED = set("""
test_proto test_hashring test_timedelay test_barrier test_split test_spawn_control
test_draft test_sigscan test_battleid test_config test_nodehash test_expedition_wire
test_journal test_coop_trace test_strict_trace test_battle_sync test_paired_driver test_quality
""".split())
LAB_REQUIRED = set("""
test_station_guard test_station_update test_station_rpc test_journal_gear_diagnostics
test_pair_link test_pair_transport test_pair_station test_pair_cycles test_pair_prep test_pair_map
test_pair_battle test_pair_select test_pair_confirm test_pair_return test_pair_upgrade_return
test_pair_level test_pair_level_control test_pair_receipts_host test_pair_receipts_guest
""".split())
LAB_FLAGS = set("""
MGMP_LIVE_INSPECT MGMP_LIVE_CONTROL MGMP_LAB_PAIR MGMP_GEAR_EVIDENCE MGMP_LAB_STATION
MGMP_LOCAL_MENU_PROBE MGMP_LOCAL_HOME_PROBE
MGMP_SESSION_TEST MGMP_STEAM_TEST MGMP_RECOVERY_TEST MGMP_OBSERVER_FIXTURE MGMP_RPC_FIXTURE
MGMP_OFFLINE_PROGRESS_VIEW
""".split())
LAB_FILE = re.compile(r"mgmp_(?:inspect|control|pair|lab)(?:[_.]|$)")
FORBIDDEN = (".sav", ".mgr", ".log", ".jsonl", ".exe", ".dll", ".pdb", ".zip",
             ".gpak", ".i64", ".idb", ".id0", ".id1", ".id2", ".nam", ".til")
INCLUDE = re.compile(r'^\s*#\s*include\s*[<"]([^>"]+)[>"]', re.M)


def git(*args):
    return subprocess.check_output(["git", *args], cwd=ROOT).decode("utf-8", "replace")


def private_file(path):
    name = path.lower()
    # Existing station distribution package on the P57 branch.
    return path != "tests/kits/p57-r1-lab.zip" and (
        name.endswith(FORBIDDEN) or Path(name).name.startswith("mewgenics.exe")
        or Path(name).name in {"mgmp.json", "mgmp.ini", "mgmp.ini.bak"}
        or any(p in {"snapshots", "traces", "mgmp-lab"} or p.startswith("mgmp-backup-")
               for p in Path(name).parts))


def layer_errors(files):
    # The DLL uses flat includes. Resolve both "mgmp_net.h" and "../net/mgmp_net.h".
    layers = {("src", d) for d in ("net", "ui", "session", "lab")}
    forbidden = {p.name.lower() for p in files
                 if p.parts[:2] in layers or p.parts[0] in {"tests", "lab", "tools"}}
    for p in files:
        if p.parts[0] == "src" and LAB_FILE.match(p.name.lower()):
            yield f"{p} belongs in lab/."
        if p.parts[:2] != ("src", "determinism") or (ROOT / p).is_symlink():
            continue
        for header in INCLUDE.findall((ROOT / p).read_text(encoding="utf-8-sig", errors="replace")):
            if Path(header.replace("\\", "/")).name.lower() in forbidden:
                yield f"{p} includes {header}. Keep networking, session and UI outside determinism."


def category(name):
    path = Path(name)
    if path.suffix.lower() in {".md", ".rst"} or path.parts[0] == "docs":
        return "docs"
    if path.parts[0] == "lab":
        return "lab"
    if path.parts[0] in {"src", "loader", "res"}:
        return "runtime"
    return path.parts[0] if len(path.parts) > 1 else "root"


def review(base, files, untracked):
    changes = {}
    previous = {}
    rows = iter(git("diff", "--find-renames", "--numstat", "-z", base, "--").split("\0"))
    for row in rows:
        if row:
            added, removed, name = row.split("\t", 2)
            if not name:  # -z encodes a rename as two separate path records.
                old, name = next(rows), next(rows)
                previous[name] = old
            changes[name] = (int(added), int(removed)) if added != "-" else (0, 0)
    for name in untracked:
        p = ROOT / name
        if p.is_file() and not p.is_symlink() and not private_file(name):
            changes[name] = (len(p.read_bytes().splitlines()), 0) if p.stat().st_size < 2**20 else (0, 0)
    totals = defaultdict(Counter)
    for name, (added, removed) in changes.items():
        totals[category(name)].update(files=1, added=added, removed=removed)
    print(f"Changes vs {base[:12]} (binary files count as files only)")
    for group, count in sorted(totals.items()):
        delta = count["added"] - count["removed"]
        print(f"  {group}: {count['files']} files +{count['added']} -{count['removed']} (net {delta:+})")
        if delta > 200 and group in {"runtime", "lab", "tools"}:
            print(f"REVIEW {group}: consider separating unrelated changes.")

    def source(p):
        return (p.parts[0] in {"src", "loader", "tools", "lab", "tests"}
                and p.suffix in {".cpp", ".h", ".inl", ".py", ".ps1"}
                and ".generated." not in p.name)
    history = git("log", "-100", "--format=", "--name-only", "--", "src", "loader", "tools", "tests", "lab")
    hot = Counter(n for n in history.splitlines() if n and source(Path(n)))
    print("Most touched in last 100 relevant commits:", hot.most_common(5))
    changed = {n for n, (a, _) in changes.items() if a and source(Path(n))}
    if not changed:
        return
    # Match literal runs of 12 substantive lines. Review only new occurrences.
    tracked = set(git("ls-tree", "-r", "--name-only", "-z", base).split("\0"))
    seen = {}
    warned = set()
    for p in sorted(filter(source, files), key=lambda p: (p.as_posix() in changed, p)):
        name = p.as_posix()
        if (ROOT / p).is_symlink():
            continue
        lines = (ROOT / p).read_text(encoding="utf-8-sig", errors="replace").splitlines()
        added = set()
        if name in changed:
            before = previous.get(name, name)
            old = git("show", f"{base}:{before}").splitlines() if before in tracked else []
            for tag, _, _, i, j in SequenceMatcher(None, old, lines).get_opcodes():
                if tag != "equal":
                    added.update(range(i, j))
            comments = ("#",) if p.suffix in {".py", ".ps1"} else ("//", "/*", "*/")

            def size(rows):
                return sum(1 for s in rows if s.strip() and not s.lstrip().startswith(comments))

            count = size(lines)
            if count > 800 and count > size(old):
                advice = "Explain continued growth" if count > 1200 else "Review responsibilities"
                print(f"REVIEW {name}: ~{count} code lines. {advice}.")
        code = [(i, s.strip()) for i, s in enumerate(lines) if s.strip() not in {"", "{", "}", "};"}
                and not s.lstrip().startswith(("//", "#", "import ", "from "))]
        for i in range(len(code) - 11):
            block = code[i:i+12]
            key = tuple(s for _, s in block)
            loc = (name, block[0][0]+1)
            other = seen.setdefault(key, loc)
            if other != loc and name not in warned and all(k in added for k, _ in block):
                print(f"REVIEW {name}:{loc[1]} repeats 12 lines from {other[0]}:{other[1]}.")
                warned.add(name)


def check_release(build):
    # Inspect the resolved Release targets, including linked static libraries.
    reply = build / ".cmake/api/v1/reply"

    def read(name):
        return json.loads((reply / name).read_text(encoding="utf-8"))

    index = read(max(reply.glob("index-*.json")))
    model = read(index["reply"]["codemodel-v2"]["jsonFile"])
    config = next(c for c in model["configurations"] if c["name"] == "Release")
    check_targets({t["id"]: t for t in config["targets"]}, read)


def check_targets(targets, read):
    roots = {"mgmp": "SHARED_LIBRARY", "mgmp_loader": "EXECUTABLE"}
    pending = [t["id"] for t in targets.values() if t["name"] in roots]
    if {targets[k]["name"] for k in pending} != roots.keys():
        raise ValueError("Missing Release DLL or loader")
    seen = set()
    while pending:
        key = pending.pop()
        if key in seen:
            continue
        seen.add(key)
        target = read(targets[key]["jsonFile"])
        if target["name"] in roots and target["type"] != roots[target["name"]]:
            raise ValueError(f"Unexpected target type for {key}")
        pending.extend(dep["id"] for dep in target.get("dependencies", []))
        for group in target.get("compileGroups", []):
            for item in group.get("includes", []):
                if (ROOT / item["path"]).resolve().is_relative_to(ROOT / "lab"):
                    raise ValueError(f"{key} exposes lab headers to a shipping target")
            flags = {item["define"].split("=")[0] for item in group.get("defines", [])}
            for item in group.get("compileCommandFragments", []):
                flags.update(re.findall(r'MGMP_[A-Z_0-9]+', item["fragment"]))
            if flags & LAB_FLAGS:
                raise ValueError(f"{key} defines {sorted(flags & LAB_FLAGS)}")
        for source in target["sources"]:
            p = Path(source["path"])
            if (LAB_FILE.match(p.name.lower()) or p.parts[0].lower() in {"lab", "tools", "tests"}
                    or p.parts[:2] == ("src", "lab")):
                raise ValueError(f"{key} contains diagnostic source {p}")
    print("PASS Release DLL and loader source and definition checks")


def verify(report, lab=False):
    required = REQUIRED | LAB_REQUIRED if lab else REQUIRED
    passed = set()
    cases = ET.parse(report).findall(".//testcase")
    for case in cases:
        name = case.get("name")
        if name not in required:
            continue
        if name in passed or case.get("status") != "run" or any(
                case.find(tag) is not None for tag in ("skipped", "failure", "error")):
            raise ValueError(f"{name} must run and pass exactly once")
        if re.search(r"(?m)^\s*(SKIP:|Ran 0 tests|OK \(.*skipped=)", case.findtext("system-out", "")):
            raise ValueError(f"{name} reported an internal skip")
        passed.add(name)
    if missing := required - passed:
        raise ValueError(f"Missing required tests: {sorted(missing)}")
    print(f"PASS {len(required)} required tests ran. CTest statuses: {dict(Counter(c.get('status') for c in cases))}")


def release(full, lab):
    def run(*args):
        subprocess.run(args, cwd=ROOT, check=True)

    build = ROOT / "build_quality_lab" if lab else BUILD
    options = ["-DMGMP_LIVE_INSPECT=ON", "-DMGMP_LIVE_CONTROL=ON", "-DMGMP_LAB_PAIR=ON"] if lab else []
    query = build / ".cmake/api/v1/query/codemodel-v2"
    query.parent.mkdir(parents=True, exist_ok=True)
    query.touch()
    run("cmake", "-S", ".", "-B", build, "-A", "x64", "-DMGMP_BUILD_TESTS=ON",
        f"-DMGMP_TEST_PYTHON:FILEPATH={sys.executable}", *options)
    if not lab:
        check_release(build)
    run("cmake", "--build", build, "--config", "Release", "--parallel", "4")
    with tempfile.TemporaryDirectory() as tmp:
        report = Path(tmp) / "results.xml"
        selection = ["-j", "4"] if full or lab else ["-R", "^(" + "|".join(sorted(REQUIRED)) + ")$"]
        run("ctest", "--test-dir", build, "-C", "Release", "--no-tests=error",
            "--output-on-failure", "--output-junit", report, *selection)
        verify(report, lab)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base", default="HEAD", help="compare working tree to merge base with this ref")
    modes = parser.add_mutually_exclusive_group()
    modes.add_argument("--release", action="store_true", help="build Release and run required tests")
    modes.add_argument("--full", action="store_true", help="build Release and run all registered tests")
    modes.add_argument("--lab", action="store_true", help="build the paired diagnostic variant and run all offline tests")
    args = parser.parse_args()
    base = git("rev-parse", "--verify", "--end-of-options", args.base + "^{commit}").strip()
    base = git("merge-base", "HEAD", base).strip()
    untracked = set(git("ls-files", "-z", "--others", "--exclude-standard").split("\0")) - {""}
    names = (set(git("ls-files", "-z", "--cached").split("\0")) - {""}) | untracked
    files = [Path(n) for n in sorted(names) if (ROOT / n).is_file()]
    issues = [f"Private or generated file: {p}" for p in files if private_file(p.as_posix())]
    issues.extend(layer_errors(files))
    if issues:
        raise ValueError("\n".join(issues))
    print("PASS repository file and determinism include checks")
    review(base, files, untracked)
    if args.release or args.full or args.lab:
        release(args.full, args.lab)


if __name__ == "__main__":
    try:
        main()
    except (ValueError, OSError, subprocess.CalledProcessError) as error:
        sys.exit(f"BLOCK {error}")
