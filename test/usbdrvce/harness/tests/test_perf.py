"""Unit tests for perf.py (baseline comparison)."""
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", ".."))

import perf  # noqa: E402


class CompareTest(unittest.TestCase):
    def verdicts(self, metrics, baseline):
        return {k: v for k, v, _ in perf.compare(metrics, baseline)}

    def test_exact_cycles(self):
        base = {"s/x": {"value": 100, "unit": "cycles", "tolerance": 0.0, "better": "lower"}}
        self.assertEqual(self.verdicts([perf.Metric("s", "x", 100, "cycles")], base)["s/x"], "SAME")
        self.assertEqual(self.verdicts([perf.Metric("s", "x", 101, "cycles")], base)["s/x"], "WORSE")
        self.assertEqual(self.verdicts([perf.Metric("s", "x", 99, "cycles")], base)["s/x"], "BETTER")

    def test_higher_is_better_with_tolerance(self):
        base = {"s/t": {"value": 1000, "unit": "B/s", "tolerance": 0.02, "better": "higher"}}
        v = lambda x: self.verdicts([perf.Metric("s", "t", x, "B/s")], base)["s/t"]
        self.assertEqual(v(985), "SAME")
        self.assertEqual(v(970), "WORSE")
        self.assertEqual(v(1030), "BETTER")

    def test_new_and_unit_change(self):
        base = {"s/x": {"value": 1, "unit": "cycles"}}
        self.assertEqual(self.verdicts([perf.Metric("s", "y", 1, "cycles")], base)["s/y"], "NEW")
        self.assertEqual(self.verdicts([perf.Metric("s", "x", 1, "us")], base)["s/x"], "WORSE")

    def test_save_keeps_tolerance_and_other_scenarios(self):
        old = {"s/x": {"value": 5, "unit": "cycles", "tolerance": 0.1, "better": "lower"},
               "other/y": {"value": 1, "unit": "cycles", "tolerance": 0.0, "better": "lower"}}
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "b.json")
            perf.save(path, [perf.Metric("s", "x", 7, "cycles"),
                             perf.Metric("s", "w", 9, "cycles", 0.03)], old)
            new = perf.load(path)
        self.assertEqual(new["s/x"], {"value": 7, "unit": "cycles", "tolerance": 0.1, "better": "lower"})
        self.assertEqual(new["s/w"]["tolerance"], 0.03)
        self.assertIn("other/y", new)

    def test_busy(self):
        busy, window = perf.busy_metrics("s", "w", 1000, 250)
        self.assertEqual((busy.value, busy.unit), (750, "permille"))
        self.assertEqual(window.value, 1000)


if __name__ == "__main__":
    unittest.main()
