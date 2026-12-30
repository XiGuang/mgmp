"""Build a local two-machine station ZIP, without publishing or signing a release."""
import argparse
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


def content(source, commit, pair=False):
    files = {}
    for name in PROGRAMS:
        f = source / name
        lab.check(f.resolve() == f and f.is_file() and f.stat().st_nlink == 1, "unexpected_input")
        data = f.read_bytes()
        lab.check(data.startswith(b"MZ") and
                  any(lab.BUILD.encode(e) in data for e in ("ascii", "utf-16-le")), "wrong_image")
        for pattern in (".pdb", str(lab.ROOT), str(Path.home()), "\\Users\\"):
            lab.check(all(pattern.lower().encode(e) not in data.lower() for e in ("utf-8", "utf-16-le")),
                      "private_path")
        endpoint = name in ("mgmp.dll", "mgmp_station.exe")
        lab.check(("mgmp-inspect-v1-".encode("utf-16-le") in data) == endpoint, "observer_mismatch")
        for marker in ("mgmp-control-v", "mgmp-pair-v"):
            present = any(marker.encode(e) in data for e in ("ascii", "utf-16-le"))
            lab.check(present == (pair and endpoint), "pair_mode_mismatch")
        if pair and endpoint:
            lab.check("mgmp-pair-v2-".encode("utf-16-le") in data and
                      "mgmp-control-v3-".encode("utf-16-le") in data and b"pair_station" in data,
                      "missing_pair_guard")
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
    if pair:
        readme = files["README.txt"].decode("utf-8-sig")
        readme = readme.replace("Test branch only, no test command server.",
                                "Test branch only. Read-only by default. Pair only with a trusted developer.")
        readme = readme.replace("Start with Yes. Wait for the second confirmation before playing slot 1.",
                                "Choose No for read-only. In paired mode keep the game open and let the driver act.")
        readme = readme.replace("双机只读测试包。", "双机测试包，默认只读。")
        readme = readme.replace("等第二次确认后才点开始游戏，选 1 号测试副本。",
                                "配对模式启动后等待开发机指令。只读模式等第二次确认后再选 1 号测试副本。")
        readme = readme.replace("MGMP_LIVE_CONTROL=OFF", "MGMP_LIVE_CONTROL=ON, MGMP_LAB_PAIR=ON")
        readme = readme.replace("AGPL-3.0.", (
            "Opt-in guest only. Compare the verification codes before enabling this run.\r\n"
            "Developer host: use the source checkout and mgmp_ctl --pair. Do not share the invitation.\r\n"
            "只有可信开发机发出本轮邀请且核对码一致时才选配对。否则选否，保持只读。\r\n"
            "配对时双方使用新建测试副本。仅接受固定游戏命令，回传脱敏诊断。禁止分享邀请或原始日志。\r\n"
            "Continuous tests require separate approval. Close the session window to stop.\r\n"
            "连续模式需另行同意，限有人值守的 90 分钟，仅重启测试副本。工作站窗口可随时停止。\r\n"
            "AGPL-3.0."))
        files["README.txt"] = readme.encode("utf-8-sig")
    # The stable local launcher is never replaced by a channel update.
    files["SHA256SUMS.txt"] = "".join(f"{hashlib.sha256(data).hexdigest()}  {name}\n"
                                      for name, data in sorted(files.items()) if name != "mgmp_test.exe").encode()
    return files


def build(source, target, commit, pair=False):
    files = content(source, commit, pair)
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


def source_root(pair=False):
    build_root = lab.ROOT / ("build_pair" if pair else "build_inspect")
    cache = (build_root / "CMakeCache.txt").read_text(encoding="utf-8").splitlines()
    mode = "ON" if pair else "OFF"
    lab.check(os.name == "nt" and "MGMP_LIVE_INSPECT:BOOL=ON" in cache
              and "MGMP_BUILD_TESTS:BOOL=ON" in cache and f"MGMP_LIVE_CONTROL:BOOL={mode}" in cache
              and f"MGMP_LAB_PAIR:BOOL={mode}" in cache, "wrong_build_profile")
    return build_root / "Release"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pair", action="store_true")
    args = parser.parse_args()
    source = source_root(args.pair)
    git = ["git", "-C", lab.ROOT]
    lab.check(not subprocess.check_output([*git, "status", "--porcelain"]), "dirty_checkout")
    commit = subprocess.check_output([*git, "rev-parse", "HEAD"]).decode().strip()
    lab.RESULTS.mkdir(parents=True, exist_ok=True)
    target = lab.RESULTS / f"{LABEL}-{commit[:10]}.zip"
    print(json.dumps(build(source, target, commit, args.pair)))


if __name__ == "__main__":
    main()
