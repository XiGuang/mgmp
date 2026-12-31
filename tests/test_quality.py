"""Offline negative cases for the local and CI checks."""
from io import StringIO
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import quality


class QualityTests(unittest.TestCase):
    @patch.object(quality, "REQUIRED", {"core"})
    def test_required_must_run_once(self):
        def report(cases):
            return StringIO("<testsuite>" + cases + "</testsuite>")

        passed = '<testcase name="core" status="run"/>'
        quality.verify(report(passed + '<testcase name="optional" status="notrun"/>'))
        with self.assertRaisesRegex(ValueError, "test_pair_battle"):
            quality.verify(report(passed), lab=True)
        for cases in ("", passed * 2, '<testcase name="core" status="notrun"/>',
                      '<testcase name="core" status="disabled"/>'):
            with self.subTest(cases=cases), self.assertRaises(ValueError):
                quality.verify(report(cases))
        for detail in ("<skipped/>", "<error/>", "<failure/>", "<system-out>SKIP: absent</system-out>",
                       "<system-out>Ran 0 tests in 0s</system-out>", "<system-out>OK (skipped=1)</system-out>"):
            with self.subTest(detail=detail), self.assertRaises(ValueError):
                quality.verify(report(f'<testcase name="core" status="run">{detail}</testcase>'))

    def test_artifacts(self):
        for path in ("run.SAV", "save.mgr", "traces/output.txt", "Mewgenics.exe.bak", "tests/kits/new.zip"):
            self.assertTrue(quality.private_file(path), path)
        for path in ("tests/kits/p57-r1-lab.zip", "src/core/mgmp_sigs.generated.h", "tools/net_test.ps1"):
            self.assertFalse(quality.private_file(path), path)

    def test_release_checks_linked_libraries_without_rejecting_unlinked_tests(self):
        data = {
            "mgmp": {"type": "SHARED_LIBRARY", "dependencies": [{"id": "shared"}]},
            "mgmp_loader": {"type": "EXECUTABLE"},
            "shared": {},
            "test": {"sources": [{"path": "tests/sample.cpp"}]},
        }
        targets = {k: {"id": k, "name": k, "jsonFile": k} for k in data}

        def check():
            quality.check_targets(targets, lambda k: {"name": k, "sources": [], **data[k]})

        check()
        for entry in ({"sources": [{"path": "lab/sample.cpp"}]},
                      {"sources": [{"path": "src/session/mgmp_control_box.cpp"}]},
                      {"compileGroups": [{"includes": [{"path": str(quality.ROOT / "lab")}]}]},
                      {"compileGroups": [{"defines": [{"define": "MGMP_RPC_FIXTURE"}]}]},
                      {"compileGroups": [{"defines": [{"define": "MGMP_LIVE_INSPECT=0"}]}]},
                      {"compileGroups": [{"defines": [{"define": "MGMP_LOCAL_MENU_PROBE=1"}]}]},
                      {"compileGroups": [{"compileCommandFragments": [{"fragment": "/DMGMP_LOCAL_HOME_PROBE"}]}]},
                      {"compileGroups": [{"compileCommandFragments": [{"fragment": "/DMGMP_LAB_PAIR"}]}]}):
            data["shared"] = entry
            with self.subTest(entry=entry), self.assertRaises(ValueError):
                check()

    def test_direct_includes(self):
        self.assertTrue(list(quality.layer_errors([Path("src/session/mgmp_inspect_new.h")])))
        source = Path("src/determinism/sample.cpp")
        headers = [Path("src/net/net.h"), Path("src/session/game.h"), Path("src/ui/ui.h")]
        with tempfile.TemporaryDirectory() as tmp, patch.object(quality, "ROOT", Path(tmp)):
            path = Path(tmp) / source
            path.parent.mkdir(parents=True)
            path.write_text('#include "net.h"\n# include <../session/game.h>\n#include "ui.h"\n'
                            '#include "mgmp_addresses.h"\n', encoding="utf-8")
            self.assertEqual(len(list(quality.layer_errors([source, *headers]))), 3)


if __name__ == "__main__":
    unittest.main()
