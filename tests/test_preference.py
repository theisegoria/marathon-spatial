# SPDX-License-Identifier: Apache-2.0
import json
from pathlib import Path
import tempfile
import unittest

from tools.summarize_preference import summarize


class PreferenceTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)

    def export(self, name, verdict, a_is_on, version="0.3.0"):
        path = self.root / name
        row = {"pair": "hrtf-preference", "verdict": verdict, "aIsOn": a_is_on}
        path.write_text(json.dumps({"schema": 1, "libraryVersion": version, "results": [row]}))
        return path

    def test_counterbalanced_verdicts(self):
        files = [self.export(str(i), v, on) for i, (v, on) in enumerate([
            ("preferA", True), ("preferB", False), ("preferA", False), ("preferB", True),
            ("noDifference", False), ("unsure", True)])]
        report = summarize(files)
        self.assertEqual(report["counts"], {"selected": 2, "baseline": 2, "noDifference": 1, "unsure": 1})
        self.assertEqual(report["selectedFractionAll"], 2/6)
        self.assertEqual(report["selectedFractionDecisive"], .5)
        self.assertNotIn(str(self.root), json.dumps(report))

    def test_missing_decision_and_invalid_inputs(self):
        one = self.export("one", "unsure", True)
        self.assertIsNone(summarize([one])["selectedFractionDecisive"])
        for files in ([], [one, one], [one, self.export("two", "preferA", True, "0.3.1")],
                      [self.export("bad", "preferA", "false")], [self.export("other", "yes", False)]):
            with self.assertRaises(ValueError):
                summarize(files)


if __name__ == "__main__":
    unittest.main()
