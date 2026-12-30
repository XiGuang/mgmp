"""Prepare a signed test-channel index from a reviewed, committed station ZIP.

Run on the publishing Windows account with PowerShell 7. No network or push.
The signed member ranges avoid extracting file names from an archive on the client.
"""
import argparse
import hashlib
import io
import json
from pathlib import Path
import re
import struct
import subprocess
import zipfile

if __package__:
    from . import kit, lab
else:
    import kit
    import lab

BRANCH = "test/p57-live-inspect"
CHANNEL = f"XiGuang/mgmp/{BRANCH}/station-v1"
PACKAGE = "tests/kits/p57-r1-lab.zip"
INDEX = "tests/kits/p57-r1-lab.json"
LIMIT = 32 * 1024 * 1024


def digest(data):
    return hashlib.sha256(data).hexdigest()


def index(data, expected, commit, serial):
    lab.check(0 < len(data) <= LIMIT and re.fullmatch("[a-f0-9]{40}", commit)
              and type(serial) is int and 1 <= serial < 2**31, "invalid_metadata")
    members = {}
    with zipfile.ZipFile(io.BytesIO(data)) as z:
        lab.check(len(z.infolist()) == len(expected) and not z.comment, "unexpected_members")
        end = 0
        for info in z.infolist():
            name = info.filename.removeprefix(kit.LABEL + "/")
            lab.check(name in expected and name not in members and info.filename == kit.LABEL + "/" + name
                      and info.compress_type == zipfile.ZIP_DEFLATED and info.flag_bits == 0
                      and 0 < info.file_size == len(expected[name]) <= LIMIT
                      and info.header_offset == end and not info.extra, "unexpected_member")
            n, extra = struct.unpack_from("<HH", data, end + 26)
            start = end + 30 + n + extra
            end = start + info.compress_size
            lab.check(end <= len(data) and z.read(info) == expected[name], "artifact_mismatch")
            members[name] = {"offset": start, "length": info.compress_size,
                             "size": info.file_size, "sha256": digest(expected[name])}
        lab.check(set(members) == set(expected) and z.start_dir == end, "unexpected_layout")
    return {"format": 1, "channel": CHANNEL, "tag": "P57-R1", "serial": serial, "commit": commit,
            "lab": {"size": len(data), "sha256": digest(data)}, "files": members}


def signed(doc):
    payload = json.dumps(doc, sort_keys=True, separators=(",", ":"), ensure_ascii=True)
    signer = Path(__file__).with_name("station_signature.ps1")
    signature = subprocess.check_output(
        ["pwsh", "-NoProfile", "-NonInteractive", "-File", signer, "-Sign"], input=payload.encode()
    ).decode("ascii").strip()
    lab.check(re.fullmatch("[a-f0-9]{128}", signature), "signature_failed")
    return json.dumps(dict(payload=payload, signature=signature), indent=2) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--serial", required=True, type=int)
    parser.add_argument("--pair", action="store_true")
    args = parser.parse_args()

    def git(*argv):
        return subprocess.check_output(["git", "-C", lab.ROOT, *argv])

    lab.check(git("branch", "--show-current").decode().strip() == BRANCH and
              not git("status", "--porcelain"), "need_clean_test_branch")
    commit = git("rev-parse", "HEAD").decode().strip()
    lab.check(git("rev-parse", f"origin/{BRANCH}").decode().strip() == commit, "publish_zip_first")
    data = git("show", f"HEAD:{PACKAGE}")
    source = git("rev-parse", "HEAD^").decode().strip()
    old = lab.ROOT / INDEX
    if old.exists():
        previous = json.loads(json.loads(old.read_text(encoding="utf-8"))["payload"])
        lab.check(previous["channel"] == CHANNEL and previous["serial"] < args.serial,
                  "serial_must_increase")
        lab.check(previous["lab"]["sha256"] != digest(data), "unchanged_archive")
    expected = kit.content(kit.source_root(args.pair), source, args.pair)
    doc = index(data, expected, commit, args.serial)
    output = lab.RESULTS / f"station-{args.serial}.json"
    lab.RESULTS.mkdir(exist_ok=True, parents=True)
    text = signed(doc)
    with output.open("x", encoding="ascii", newline="\n") as out:
        out.write(text)
    print(json.dumps({"source": source, "commit": commit, "sha256": digest(data),
                      "serial": args.serial, "index": output.name}))


if __name__ == "__main__":
    main()
