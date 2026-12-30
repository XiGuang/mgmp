"""Exercise the public line protocol, including cleanup after a failed batch."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

EXE = Path(sys.argv.pop(1)).resolve() if __name__ == "__main__" else None


@unittest.skipUnless(EXE, "supply the built mgmp_ctl executable")
class Controller(unittest.TestCase):
    def run_lines(self, commands, batch=False, code=0):
        with tempfile.TemporaryDirectory(prefix="mgmp-ctl-test-") as temp:
            env = dict(os.environ, TEMP=temp, TMP=temp)
            args = [EXE, "--json"]
            if batch:
                args.append("--batch")
            p = subprocess.run(args, input="\n".join(commands)+"\n", text=True, encoding="utf-8",
                               stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env,
                               cwd=temp, timeout=25)
            self.assertEqual(p.returncode, code, p.stderr or p.stdout[-1500:])
            rows = [json.loads(line) for line in p.stdout.splitlines()]
            self.assertEqual(list(Path(temp).iterdir()), [], p.stderr)
        if not code:
            self.assertEqual(len(rows), len(commands), p.stderr)
        for r in rows:
            self.assertEqual(r["mode"], "simulation")
            for side in ("host", "guest"):
                if side in r:
                    self.assertTrue(r[side]["original_unchanged"])
        return rows

    def test_two_process_flow(self):
        rows = self.run_lines([
            '{"id":"start","command":"status"}', "host cats list", "guest cat inspect 1",
            "host box add 1", "host box add 2", "guest box add 2 1", "host ready",
            "host unready", "both ready", "host route propose desert hard",
            "guest route suggest alley normal", "host route withdraw",
            "host route propose desert normal", "guest route accept 2", "guest launch",
            "host launch", "both party inspect", "sync check"], batch=True)
        self.assertTrue(all(r["ok"] and r["synced"] for r in rows))
        self.assertEqual(rows[0]["id"], "start")
        self.assertNotEqual(rows[0]["host"]["pid"], rows[0]["guest"]["pid"])
        self.assertEqual([c["identity"] for c in rows[1]["data"]["host"]], [101, 102])
        self.assertEqual(len(rows[2]["data"]["guest"]["stats"]["base"]), 7)
        self.assertTrue(rows[6]["guest"]["remote"]["ready"])
        self.assertFalse(rows[7]["guest"]["remote"]["ready"])
        self.assertEqual(rows[8]["host"]["route"]["available"], ["alley", "desert"])
        self.assertEqual(rows[10]["host"]["route"]["suggestion"], "alley")
        self.assertEqual(rows[11]["guest"]["route"]["phase"], "editing")
        self.assertEqual(rows[13]["host"]["stage"], "prep")
        self.assertTrue(rows[14]["host"]["peer_packed"])
        for side in ("host", "guest"):
            last = rows[-1][side]
            self.assertEqual(last["stage"], "adventure")
            self.assertEqual(last["map_hash"], rows[-1]["host"]["launch_hash"])
            self.assertEqual(last["identities"], [101, 102, 202, 201])
            party = {c["identity"]: c for c in rows[-2]["data"][side]}
            self.assertEqual(party[101]["gear"][2], "Hat")
            self.assertEqual(party[201]["gear"][2], "Boots")

    def test_rejections_and_abort(self):
        r = self.run_lines([
            "{bad json", "host box add 1", "both box add 1 2", "host box clear",
            "both box add 1 2", "both ready", "guest route propose desert hard",
            "host route propose lab hard", "host route propose desert hard",
            "guest route suggest desert hard", "host route propose desert normal",
            "guest route accept 1", "guest route accept 2", "both launch alley",
            "sync check", "status", "quit"])
        self.assertEqual([i for i, x in enumerate(r) if not x["ok"]], [0, 2, 6, 7, 9, 11, 13, 14])
        self.assertEqual(r[2]["guest"]["local"]["ids"], [])
        self.assertEqual(r[11]["host"]["route"]["phase"], "proposed")
        self.assertIn("chapter", r[13]["error"])
        for side in ("host", "guest"):
            self.assertEqual(r[15][side]["stage"], "aborted")
            self.assertNotIn("launch_hash", r[15][side])

    def test_profiles_and_disconnect(self):
        r = self.run_lines([
            "reset mixed", "both box add 1 2", "both ready", "host route propose alley hard",
            "host route propose desert normal", "guest route cancel", "reset direct",
            "both box add 1 2", "both ready", "both launch", "reset all", "both box add 1 2",
            "both ready", "host route propose lab crazy", "guest disconnect", "reset"])
        self.assertEqual([i for i, x in enumerate(r) if not x["ok"]], [3, 4])
        self.assertEqual(r[2]["guest"]["route"]["available"], ["alley"])
        self.assertFalse(r[5]["synced"])
        self.assertEqual(r[8]["host"]["route"]["act"], "alley")
        self.assertEqual(r[9]["guest"]["stage"], "adventure")
        self.assertEqual(r[13]["guest"]["route"]["act"], "lab")
        self.assertFalse(r[14]["synced"])
        self.assertEqual(r[15]["host"]["stage"], "home")
        self.assertNotEqual(r[15]["host"]["run"], r[0]["host"]["run"])

    def test_batch_stops(self):
        r = self.run_lines(["both ready", "both box add 1 2"], batch=True, code=1)
        self.assertEqual(len(r), 1)
        self.assertFalse(r[0]["ok"])


if __name__ == "__main__":
    unittest.main()
