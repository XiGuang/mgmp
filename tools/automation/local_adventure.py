"""Use the paired station's commands on an already verified local loopback run."""
from contextlib import ExitStack
import json
import os
import secrets
import subprocess

if __package__:
    from . import duo, lab, pair_summary, paired
else:
    import duo
    import lab
    import pair_summary
    import paired


class LocalEndpoint:
    def __init__(self, probe, stack):
        self.probe = probe
        self.streams = {}
        # Same one-run pseudonyms on both ends. The independent per-process
        # control keys never go to the other endpoint or the archive.
        salt = [secrets.randbelow(2**64 - 1) + 1 for _ in range(2)]
        for side in duo.SIDES:
            folder, pid = probe.controller(side)
            proc = subprocess.Popen([folder / "mgmp_ctl.exe", "--local-pair", "--pid", str(pid),
                                     "--side", side, "--json", "--batch"], cwd=folder,
                                    env=dict(os.environ, MGMP_LAB_KEY=probe.keys[side]),
                                    stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                                    creationflags=subprocess.CREATE_NO_WINDOW)
            stack.callback(self.close, proc)
            self.streams[side] = proc
            proc.stdin.write(f"{probe.connected_run} {salt[0]} {salt[1]}\n".encode("ascii"))
            proc.stdin.flush()

    @staticmethod
    def close(proc):
        try:
            proc.stdin.close()
            lab.check(proc.wait(timeout=5) == 0, "local_controller_exited", "FAIL")
        finally:
            if proc.poll() is None:
                proc.kill()  # Only our CLI child, never a game.
                proc.wait()
            proc.stdout.close()

    def request(self, side, request):
        proc = self.streams[side]
        if request["command"] in paired.WRITES:
            self.probe.controller(side)
        try:
            lab.check(proc.poll() is None, "local_controller_exited", "FAIL")
            proc.stdin.write(json.dumps(request).encode("ascii") + b"\n")
            proc.stdin.flush()
            line = paired.station_line(proc, 24, 17000)
            lab.check(line and line.endswith(b"\n") and self.probe.keys[side].encode() not in line,
                      "invalid_response", "FAIL")
            r = json.loads(line, object_pairs_hook=paired.unique)
            lab.check(r.get("mode") == "local_pair" and r.get("side") == side
                      and r.get("id") == request["id"] and r.get("command") == request["command"],
                      "wrong_response", "FAIL")
            return r
        except (OSError, ValueError, TypeError) as exc:
            raise lab.Stop("local_controller_unavailable", "INCONCLUSIVE") from exc


def run(probe):
    report = probe.report
    report.update(choice=duo.scenario(duo.DEFAULT), uncovered=["battle", "settlement", "equipment"])
    with ExitStack() as stack:
        driver = paired.Driver(LocalEndpoint(probe, stack), report["choice"])
        driver.sequence.update(probe.sequences)
        for row in report.pop("operations"):
            row["command"] = row.pop("operation")
            driver.events.append(row)
        try:
            homes = driver.both("cats list")
            driver.selected = {side: [c for c in r["cats"] if c["boxed"]] for side, r in homes.items()}
            lab.check(all(len(cats) == 2 and all(paired.TAG.fullmatch(c["tag"]) for c in cats)
                          for cats in driver.selected.values()), "unverified_residents", "FAIL")
            for side, view in probe.boxes().items():
                duo.verify_party(view, side, probe.roster)
            driver.from_packed_homes(probe.goal)
            lab.check(driver.joint_key and driver.map_summary, "joint_map_unconfirmed", "INCONCLUSIVE")
        finally:
            report["checks"].extend(driver.marks)
            report.update(commands=driver.events, joint_map=driver.map_summary, last_sample=driver.latest)
            commands, error = pair_summary.unique_requests(driver.events)
            lab.check(not error, error, "FAIL")
            report.update(pair_summary.command_totals(commands))
