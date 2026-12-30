"""Build, test and sign a Windows release. Only --publish sends it to GitHub."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parents[1]
REMOTE = "git@github.com:XiGuang/mgmp.git"
BRANCH = "mgmp-updates"
PROGRAMS = ("mgmp_loader.exe", "mgmp.dll", "mgmp_preflight.exe")
DOCS = ("README.md", "STEAM.zh-CN.md", "LICENSE")
KEY = Path(os.environ["LOCALAPPDATA"]) / "mgmp-publish" / "XiGuang-mgmp.dpapi"


def check(value, message):
    if not value:
        raise RuntimeError(message)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def version(tag):
    check(re.fullmatch(r"P[1-9][0-9]{0,4}-R[1-9][0-9]{0,4}", tag), "Bad release tag")
    pair = tuple(map(int, tag[1:].split("-R")))
    check(max(pair) <= 65535, "Release number too large")
    return pair


def sign(payload):
    import win32crypt
    from cryptography.hazmat.primitives import hashes, serialization
    from cryptography.hazmat.primitives.asymmetric import ec, utils
    raw = win32crypt.CryptUnprotectData(KEY.read_bytes(), None, None, None, 1)[1]
    key = serialization.load_der_private_key(raw, None)
    public = key.public_key().public_numbers()
    expected = f"{public.x:064x}{public.y:064x}"
    check(expected in (ROOT / "loader/mgmp_update_key.h").read_text(), "Wrong signing key")
    r, s = utils.decode_dss_signature(key.sign(payload.encode(), ec.ECDSA(hashes.SHA256())))
    return f"{r:064x}{s:064x}"


def sources():
    # Distribute build inputs and public documentation, never the working
    # directory, internal reports, local configuration or any game data.
    data = {n: (ROOT / n).read_bytes() for n in (*DOCS, "CMakeLists.txt", "mgmp.json.template", ".gitignore")}
    for folder in ("cmake", "loader", "res", "src", "tests", "tools", "third_party"):
        for f in (ROOT / folder).rglob("*"):
            if not f.is_file() or f.is_symlink() or ".git" in f.parts:
                continue
            if f.name not in ("CMakeLists.txt", "LICENSE") and f.suffix.lower() not in (
                    ".cmake", ".cpp", ".c", ".h", ".hpp", ".rc", ".inl", ".def", ".in", ".py", ".ps1"):
                if folder != "third_party" or f.suffix.lower() not in (".md", ".txt", ".ttf", ".mm", ".vert", ".frag"):
                    continue
            check(f.resolve().is_relative_to(ROOT / folder), f"Outside source tree: {f}")
            data[f.relative_to(ROOT).as_posix()] = f.read_bytes()
    return data


def pack(build, tag):
    src = sources()
    files = {"source/" + k: v for k, v in src.items()}
    files.update({k: src[k] for k in DOCS})
    files["mgmp-update.enabled"] = b"Remove this file to disable automatic update checks.\n"
    for name in PROGRAMS:
        exe = (build / "Release" / name).read_bytes()
        check(tag.encode("utf-16-le") in exe, "Rebuild " + name)
        files[name] = exe
    info = {"format": 1, "tag": tag}
    base = build / "publish"
    base.mkdir(parents=True, exist_ok=True)
    path = Path(tempfile.mkdtemp(prefix=tag+"-", dir=base))
    for mode in ("slot", "lab"):
        cfg = json.loads(src["mgmp.json.template"])
        check(cfg["game"] == "auto" and cfg["net"]["addr"] == "127.0.0.1", "Use a neutral template")
        cfg["net"].update(own_cats=True, native_box=True, role="off")
        cfg["ui"]["visible"] = False
        cfg["debug"]["test_copy"] = mode == "lab"
        files["mgmp.json"] = (json.dumps(cfg, indent=2) + "\n").encode()
        guide = ("正式存档版，住宅与单机进度会正常保存。请使用本人原来的存档位。"
                 if mode == "slot" else "独立测试版。迁移旧测试进度时，在首次预检前把本人的整个 mgmp-lab 复制到新目录。")
        files["先读我.txt"] = (
            f"mgmp {tag} · {guide}\r\n"
            "首次安装请解压到空目录，双方关闭游戏，各自运行 mgmp_preflight.exe，看到 VERIFIED 再启动 mgmp_loader.exe。\r\n"
            "启动时从 GitHub 检查更新。确认安装后自动重启加载器，配置和存档保留。断网或取消可使用旧版。\r\n"
            "请保持双方版本和存档模式一致。关闭自动检查请移走 mgmp-update.enabled 文件。\r\n"
        ).encode("utf-8-sig")
        files["SHA256SUMS.txt"] = "".join(
            f"{sha(v)}  {k}\n" for k, v in sorted(files.items())
            if k not in ("SHA256SUMS.txt", "mgmp.json", "mgmp-update.enabled")
        ).encode()
        name = f"mgmp-{mode}-win64.zip"
        with zipfile.ZipFile(path / name, "x", zipfile.ZIP_DEFLATED, compresslevel=7) as z:
            for k, v in sorted(files.items()):
                z.writestr(f"mgmp-{tag}-{mode}/{k}", v)
        with zipfile.ZipFile(path / name) as z:
            check(z.testzip() is None, "Damaged ZIP")
        blob = (path / name).read_bytes()
        check(len(blob) <= 64 * 1024 * 1024, "Package too large")
        info[mode] = {"size": len(blob), "sha256": sha(blob)}
    payload = json.dumps(info, separators=(",", ":"))
    manifest = {"payload": payload, "signature": sign(payload)}
    (path / "latest.json").write_text(json.dumps(manifest) + "\n", encoding="ascii")
    (path / "README.md").write_text(
        f"# mgmp {tag}\n\nWindows x64 · 两边请使用相同的版本和存档模式。\n\n"
        f"[正式档下载](https://raw.githubusercontent.com/XiGuang/mgmp/{tag}/mgmp-slot-win64.zip) · "
        f"[独立测试档下载](https://raw.githubusercontent.com/XiGuang/mgmp/{tag}/mgmp-lab-win64.zip)\n\n"
        "首次解压到新目录，阅读「先读我」。从 P56-R3 开始，启动器会自动检查此分支的签名清单。"
        "每个压缩包的 source 目录包含对应源代码和编译脚本。\n", encoding="utf-8")
    return path


def smoke(build, path):
    # Simulate replacing a running EXE. The test runner verifies the same signed
    # manifest, runs the production installer and never starts the game.
    with tempfile.TemporaryDirectory(dir=build) as d:
        scratch = Path(d)
        runner = scratch / "mgmp_loader.exe"
        runner.write_bytes((build / "tests/Release/test_update.exe").read_bytes())
        (scratch / "mgmp.json").write_bytes(b'{"local":1}')
        (scratch / "mgmp-lab").mkdir()
        sentinel = scratch / "mgmp-lab" / "sentinel"
        sentinel.write_text("keep")
        subprocess.run([runner, path / "latest.json", path / "mgmp-slot-win64.zip"], check=True)
        for name in PROGRAMS:
            check((scratch / name).read_bytes() == (build / "Release" / name).read_bytes(), name)
        check((scratch / "mgmp.json").read_bytes() == b'{"local":1}' and sentinel.read_text() == "keep",
              "Local data changed")
        check((scratch / "backup/old/mgmp_loader.exe").is_file(), "No backup")
    # Force a late sharing violation after replacing the docs and preflight.
    with tempfile.TemporaryDirectory(dir=build) as d:
        scratch = Path(d)
        runner = scratch / "mgmp_loader.exe"
        runner.write_bytes((build / "tests/Release/test_update.exe").read_bytes())
        for name in ("mgmp.dll", "mgmp_preflight.exe", "README.md"):
            (scratch / name).write_bytes(b"old")
        with (scratch / "mgmp.dll").open("rb"):
            failed = subprocess.run([runner, path / "latest.json", path / "mgmp-slot-win64.zip"],
                                    capture_output=True)
        check(failed.returncode == 2 and (scratch / "backup/new/mgmp_preflight.exe").is_file(),
              "Expected a locked DLL")
        for name in ("mgmp.dll", "mgmp_preflight.exe", "README.md"):
            check((scratch / name).read_bytes() == b"old", "Rollback failed")
        check(not (scratch / "source").exists(), "Rollback left new files")
    print("Signed update smoke test passed")


def publish(path, tag):
    # Isolated distribution history. No changes to the developer's index or refs.
    with tempfile.TemporaryDirectory() as d:
        repo = Path(d)

        def git(*args):
            return subprocess.check_output(["git", *args], cwd=repo, text=True).strip()

        git("init", "-q", "-b", BRANCH)
        if git("ls-remote", REMOTE, "refs/heads/" + BRANCH):
            git("fetch", "--no-tags", "--depth=1", REMOTE, "refs/heads/" + BRANCH)
            previous = json.loads(json.loads(git("show", "FETCH_HEAD:latest.json"))["payload"])
            check(version(tag) > version(previous["tag"]), "Tag must increase")
            git("update-ref", "refs/heads/" + BRANCH, git("rev-parse", "FETCH_HEAD"))
        names = ["README.md", "latest.json", "mgmp-slot-win64.zip", "mgmp-lab-win64.zip"]
        for name in names:
            (repo / name).write_bytes((path / name).read_bytes())
        git("-c", "core.autocrlf=false", "add", "-f", "--", *names)
        git("-c", "user.name=XiGuang", "-c", "user.email=16274121+XiGuang@users.noreply.github.com",
            "commit", "-qm", f"Publish signed Windows packages for {tag}")
        git("push", "--atomic", REMOTE, "HEAD:refs/heads/" + BRANCH, "HEAD:refs/tags/" + tag)
        print("Published", tag, git("rev-parse", "HEAD"))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=Path, default=ROOT / "build")
    parser.add_argument("--publish", action="store_true", help="Publish both packages after tests pass")
    args = parser.parse_args()
    build = args.build.resolve()
    label = (ROOT / "src/core/mgmp_build.h").read_text()
    tag = re.search(r'#define MGMP_BUILD_LABEL "([^"]+)"', label)[1]
    version(tag)
    check(KEY.exists(), "Signing key unavailable for this Windows account")
    subprocess.run(["cmake", "--build", build, "--config", "Release", "--parallel", "5"], check=True)
    subprocess.run(["ctest", "--test-dir", build, "-C", "Release", "--no-tests=error",
                    "--output-on-failure", "-j", "3"], check=True)
    path = pack(build, tag)
    smoke(build, path)
    print(path)
    if args.publish:
        publish(path, tag)


if __name__ == "__main__":
    main()
