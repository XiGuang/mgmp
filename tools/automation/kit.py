"""Build a local two-machine observer ZIP, without publishing or signing a release."""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile
import zipfile

if __package__:
    from . import lab
else:
    import lab

PROGRAMS = ("mgmp.dll", "mgmp_loader.exe", "mgmp_preflight.exe", "mgmp_station.exe", "mgmp_test.exe")
PROFILE = lab.configuration("solo", 27600)
LABEL = "mgmp-P57-R1-station"


def content(source, commit):
    files = {}
    for name in PROGRAMS:
        f = source / name
        lab.check(f.resolve() == f and f.is_file() and f.stat().st_nlink == 1, "unexpected_input")
        data = f.read_bytes()
        lab.check(data.startswith(b"MZ") and
                  any(lab.BUILD.encode(e) in data for e in ("ascii", "utf-16-le")), "wrong_image")
        for pattern in ("mgmp-control-v", ".pdb", str(lab.ROOT), str(Path.home()), "\\Users\\"):
            lab.check(all(pattern.lower().encode(e) not in data.lower() for e in ("utf-8", "utf-16-le")),
                      "control_endpoint_or_private_path")
        if name in ("mgmp.dll", "mgmp_station.exe"):
            lab.check("mgmp-inspect-v1-".encode("utf-16-le") in data, "missing_observer")
        files[name] = data
    files["mgmp.json"] = (json.dumps(PROFILE, indent=2) + "\n").encode()
    files["LICENSE"] = (lab.ROOT / "LICENSE").read_bytes()
    files["README.txt"] = (
        "P57-R1 diagnostic station / Steam 25143593 / Windows x64 / protocol 57\r\n"
        "Extract into a fresh folder. Close the game and sign in to Steam on this PC.\r\n"
        "Open mgmp_test.exe for signed startup updates. Wait for VERIFIED + LAB and check both DLL digests.\r\n"
        "Start with Yes. Wait for the second confirmation before playing slot 1.\r\n"
        "Use separate Steam accounts and the Steam room with a trusted partner.\r\n"
        "Exit normally. Keep the private lab copy, raw trace and backups on this computer.\r\n"
        "Two single-side summaries cannot establish battle synchronization.\r\n"
        "Test branch only, no test command server. Keep this original launcher for future updates.\r\n"
        "双机只读测试包。首次分别解压到新目录，以后打开 mgmp_test.exe 自动检查测试版更新。\r\n"
        "退出游戏并登录各自 Steam，确认 VERIFIED + LAB 后选是。\r\n"
        "等第二次确认后才点开始游戏，选 1 号测试副本。若遇 STOP 请勿选档。\r\n"
        "只与可信同伴使用 Steam 房间。正常退出，保留原始日志与测试副本在本机。\r\n"
        "AGPL-3.0. Corresponding source and build files are available at no charge:\r\n"
        f"https://github.com/XiGuang/mgmp/tree/{commit}\r\n"
        f"https://github.com/XiGuang/mgmp/archive/{commit}.zip\r\n"
        "Build with MGMP_BUILD_TESTS=ON, MGMP_LIVE_INSPECT=ON, MGMP_LIVE_CONTROL=OFF, Release x64.\r\n"
    ).encode("utf-8-sig")
    # The stable local launcher is never replaced by a channel update.
    files["SHA256SUMS.txt"] = "".join(f"{hashlib.sha256(data).hexdigest()}  {name}\n"
                                      for name, data in sorted(files.items()) if name != "mgmp_test.exe").encode()
    return files


def build(source, target, commit):
    files = content(source, commit)
    with tempfile.TemporaryDirectory(dir=target.parent) as tmp:
        root = Path(tmp)
        archive = root / "kit.zip"
        with zipfile.ZipFile(archive, "x") as z:
            for name, data in sorted(files.items()):
                info = zipfile.ZipInfo(f"{LABEL}/{name}")
                z.writestr(info, data, compress_type=zipfile.ZIP_DEFLATED, compresslevel=9)
        with zipfile.ZipFile(archive) as z:
            lab.check(z.testzip() is None and len(z.namelist()) == len(files), "bad_zip")
            for name, data in files.items():
                lab.check(z.read(f"{LABEL}/{name}") == data, "kit_mismatch")
            z.extractall(root)
        folder = root / LABEL
        for flag in ("--self-test", "--check-profile"):
            lab.check(lab.run([folder / "mgmp_station.exe", flag], cwd=folder).returncode == 0,
                      "station_guard_failed")
        (folder / "mgmp.json").write_text("{}", encoding="utf-8")
        lab.check(lab.run([folder / "mgmp_station.exe", "--check-profile"], cwd=folder).returncode == 1,
                  "station_accepted_wrong_profile")
        with target.open("xb") as out:
            out.write(archive.read_bytes())
    return {"source": commit, "bytes": target.stat().st_size, "sha256": lab.sha(target).hex(),
            "files": sorted(files)}


def main():
    build_root = lab.ROOT / "build_inspect"
    cache = (build_root / "CMakeCache.txt").read_text(encoding="utf-8").splitlines()
    lab.check(os.name == "nt" and "MGMP_LIVE_INSPECT:BOOL=ON" in cache
              and "MGMP_LIVE_CONTROL:BOOL=OFF" in cache, "read_only_required")
    git = ["git", "-C", lab.ROOT]
    lab.check(not subprocess.check_output([*git, "status", "--porcelain"]), "dirty_checkout")
    commit = subprocess.check_output([*git, "rev-parse", "HEAD"]).decode().strip()
    lab.RESULTS.mkdir(parents=True, exist_ok=True)
    target = lab.RESULTS / f"{LABEL}-{commit[:10]}.zip"
    print(json.dumps(build(build_root / "Release", target, commit)))


if __name__ == "__main__":
    main()
