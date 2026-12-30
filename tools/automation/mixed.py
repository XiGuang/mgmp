"""Verify rejection of an incompatible synthetic guest by an isolated real host."""
import argparse
import json
import re
import secrets

if __package__:
    from . import duo, lab, strict_trace
else:
    import duo
    import lab
    import strict_trace

check = lab.check
BUILD_REFUSAL = re.compile(r"!! (refusing peer [1-3]|peer [1-3] refused us): different Mewgenics build "
                           r"\(([0-9a-f]{16}) vs ([0-9a-f]{16})\)(?: \(dropping peer, host stays up\))?")


def refusal_evidence(lines):
    """A remote banner or generic disconnect alone cannot prove host refusal."""
    local = 0
    for line in lines:
        match = strict_trace.ENTRY.match(line.rstrip())
        if not match:
            continue
        _, tag, msg = match.groups()
        if tag == "SESSION":
            event = BUILD_REFUSAL.fullmatch(msg)
            if event and event[2] != event[3]:
                local += int(event[1].startswith("refusing peer"))
                continue
            check("refusing peer" not in msg and "refused us" not in msg, "unexpected_refusal", "FAIL")
            check("handshake complete" not in msg and " accepted (proto " not in msg,
                  "unexpected_acceptance", "FAIL")
        fault = strict_trace.fault(tag, msg)
        check(not fault, fault or "trace_error", "FAIL")
    check(local == 1, "host_refusal_unconfirmed", "INCONCLUSIVE")


def refused(result):
    check(not result["ok"], "incompatible_guest_joined", "FAIL")
    check(result["result"] == "failed" and result["dispatched"] and not result["replayed"]
          and result["reason"] == "build_incompatible", "guest_refusal_unconfirmed", "INCONCLUSIVE")


class Mixed(lab.Lab):
    def __init__(self):
        super().__init__("home", lab.ROOT / "build_control")
        self.report.update(requested_mode="mixed", scenario="reject_build", guest_launch="fixture",
                           uncovered=["successful_handshake", "real_pair", "adventure", "battle"])
        self.guest_key = secrets.token_hex(16)

    def join(self):
        peer = duo.Fixture(self.bin.parent, self.root / "fixture", self.guest_key, self.port)
        try:
            check(peer.start() == self.port and peer.p.pid != self.clients["solo"]["pid"],
                  "invalid_fixture_start")
            pid = peer.p.pid
            view = lab.snapshot(self.bin, pid, source="fixture")["state"]
            check(lab.startup([], view) and view["role"] == "solo", "invalid_guest_menu")
            self.report["mode"] = "mixed"
            for index, cmd in enumerate(("game play", "game load-lab", "session join"), 1):
                self.check_control("solo", "session host")  # Revalidate the live host, not the fixture slot.
                check(peer.p.poll() is None, "fixture_exited", "FAIL")
                reply = lab.control(self.bin, pid, self.guest_key, index, cmd)
                self.report["operations"].append(dict(
                    side="guest", id=index, operation=cmd, result=reply["result"],
                    reason=reply["reason"] if reply["reason"] in lab.OUTCOMES else "unknown",
                    dispatched=reply.get("dispatched") is True, confirmation_dispatched=False))
                if index == 3:
                    refused(reply)
                else:
                    check(reply["ok"] and reply["dispatched"] and not reply["replayed"],
                          "guest_setup_failed", "FAIL")
                view = lab.snapshot(self.bin, pid, source="fixture")["state"]
                check(not view["connected"] and view["role"] == "solo", "unexpected_guest_session", "FAIL")
                if index < 3:
                    check(view["scene"] == ("SaveSelectionScreen" if index == 1 else "House") and
                          (index == 1 or view["home_source"] == "last_lab_save"), "wrong_fixture_scene")
                    self.report["player_actions"] += 1
                    self.report["dispatched_actions"] += 1
                    self.report["guest_actions"] += 1
            self.mark("guest_build_incompatible")
        finally:
            peer.close()
            self.mark("fixture_closed")

    def evidence(self):
        files = list((self.root / "solo").glob("mgmp_trace_*.log"))
        check(len(files) == 1, "missing_host_trace", "INCONCLUSIVE")
        with files[0].open(encoding="utf-8", errors="replace") as stream:
            refusal_evidence(stream)

    def probe(self):
        self.prepare()
        self.launch("solo")
        self.home()
        s = self.act("session host")["state"]
        check(s["role"] == "host" and not s["connected"], "wrong_listener", "FAIL")
        lab.loopback_listener(self.clients["solo"]["pid"], self.port)
        self.mark("loopback_listener")
        self.join()
        self.evidence()
        self.mark("local_build_refusal_logged")
        s = self.read("solo")["state"]
        check(s["role"] == "host" and not s["connected"] and not s.get("run"),
              "unexpected_host_session", "FAIL")
        lab.loopback_listener(self.clients["solo"]["pid"], self.port)
        self.mark("rejected_without_losing_listener")
        s = self.act("session disconnect")["state"]
        check(s["role"] == "solo" and not s["connected"], "disconnect_unconfirmed", "FAIL")
        self.mark("closed_listener")

    def cleanup(self):
        self.report["host_actions"] = self.report.pop("solo_actions", 0)
        for row in self.report.get("operations", []):
            if row["side"] == "solo":
                row["side"] = "host"
        super().cleanup()
        if "local_build_refusal_logged" in self.report["checks"]:
            self.evidence()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("scenario", choices=["reject-build"])
    parser.parse_args()
    result = Mixed().execute()
    print(json.dumps(result))
    return duo.CODES[result["status"]]


if __name__ == "__main__":
    raise SystemExit(main())
