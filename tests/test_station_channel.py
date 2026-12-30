"""Exercise the actual ZIP producer and native installer without Steam or signing credentials."""
import io
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from automation import kit, lab, station_channel as channel


def expect_refused(fn):
    try:
        fn()
    except lab.Stop:
        return
    raise AssertionError("publisher accepted an unexpected archive")


def main(runner, station, paired='0'):
    pair = paired == '1'
    source = Path(station).resolve().parent
    commit = "a" * 40
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp).resolve()
        archive = root / "kit.zip"
        expect_refused(lambda: kit.content(source, commit, not pair))
        files = kit.content(source, commit, pair)
        assert b'live_control' not in files['mgmp.json']
        assert b'control_key' not in files['mgmp.json']
        assert b'pair_station' not in files['mgmp.json']
        assert (b'MGMP_LAB_PAIR=ON' in files['README.txt']) == pair
        kit.build(source, archive, commit, pair)
        if pair:
            assert b"Choose No for read-only" in files['README.txt']
        guarded = root / "mgmp.json"
        profile = json.loads(files["mgmp.json"])
        profile["debug"]["live_control"] = True
        profile["debug"]["pair_station"] = 1234
        guarded.write_text(json.dumps(profile), encoding="ascii")
        assert subprocess.run([station, "--check-profile"], cwd=root, timeout=5).returncode == 1
        data = archive.read_bytes()
        doc = channel.index(data, files, commit, 2)
        expect_refused(lambda: channel.index(data, files, commit, 0))
        expect_refused(lambda: channel.index(data, files, "../bad", 2))
        expect_refused(lambda: channel.index(data, dict(files, LICENSE=b"modified"), commit, 2))
        altered = io.BytesIO(data)
        with zipfile.ZipFile(altered, "a") as z:
            z.writestr("../extra", b"blocked")
        expect_refused(lambda: channel.index(altered.getvalue(), files, commit, 2))
        (root / "index.json").write_text(json.dumps(doc), encoding="ascii")
        sandbox = root / "fixture"
        sandbox.mkdir()
        (sandbox / "mgmp-lab").mkdir()
        sentinel = sandbox / "mgmp-lab" / "sentinel"
        sentinel.write_bytes(b"untouched")
        (sandbox / "private.log").write_bytes(b"untouched")
        for name, content in files.items():
            (sandbox / name).write_bytes(content if name == "mgmp.json" else b"previous")
        subprocess.run([runner], cwd=root, check=True, timeout=25)
        for name, content in files.items():
            assert (sandbox / name).read_bytes() == (b"previous" if name == "mgmp_test.exe" else content)
        assert sentinel.read_bytes() == (sandbox / "private.log").read_bytes() == b"untouched"
        assert any(p.read_bytes() == b"previous" for p in sandbox.glob("station-update-*/previous/mgmp.dll"))


if __name__ == "__main__":
    main(*sys.argv[1:])
