"""Two production TCP/session endpoints with synthetic game boundaries."""
from contextlib import ExitStack
import json
from pathlib import Path
import socket
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from automation import lab


def wait_line(peer, prefix):
    for line in peer.stdout:
        if line.startswith(prefix):
            return line.strip()[len(prefix):]
    raise RuntimeError("Missing " + prefix)


def stop(peer):
    if peer.poll() is None:
        try:
            peer.stdin.write(b"q\n")
            peer.stdin.flush()
        except BrokenPipeError:
            pass
    if peer.wait(timeout=12):
        raise RuntimeError("Session fixture failed")


def probe(executable):
    with tempfile.TemporaryDirectory() as tmp, ExitStack() as stack:
        with socket.socket() as sock:
            sock.bind(("127.0.0.1", 0))
            port = sock.getsockname()[1]
        peers = []
        for role in ("host", "guest"):
            folder = Path(tmp) / role
            folder.mkdir()
            (folder / "mgmp.json").write_text(json.dumps(lab.configuration(role, port)), encoding="utf-8")
            command = [executable, "configured_tcp"] + (["guest"] if peers else [])
            peer = stack.enter_context(subprocess.Popen(command, cwd=folder, stdin=subprocess.PIPE,
                                       stdout=subprocess.PIPE, creationflags=subprocess.CREATE_NO_WINDOW))
            stack.callback(stop, peer)
            if not peers:
                wait_line(peer, b"HOST_LISTENING")
                lab.loopback_listener(peer.pid, port)
                peer.stdin.write(b"g")
                peer.stdin.flush()
            peers.append(peer)
        host = int(wait_line(peers[0], b"TCP_READY host "))
        guest = int(wait_line(peers[1], b"TCP_READY client "))
        if host <= 0 or host != guest:
            raise RuntimeError("Sessions differ")
    print("PASS: loopback listener, two ready peers, same nonzero run, clean shutdown (game fixture)")


if __name__ == "__main__":
    probe(Path(sys.argv[1]).resolve())
