import sys
import tempfile
import unittest
from pathlib import Path

from perf.regressions import checked, paired_ratios, regressions, round_robin, summarize, workloads


class PerformanceRegressionTests(unittest.TestCase):
    def test_filter_checksum_uses_the_inclusive_range(self):
        for size in (1, 2, 7, 8, 9, 16, 17, 256):
            checksum = sum(i * 1664525 + 1013904223 for i in range(1, size + 1) if i & 7 < 3) & 0x7fffffff
            baseline = workloads(size)
            for name in ("filter-fixed", "filter-stdin", "materialize-stdin"):
                with self.subTest(size=size, case=name):
                    self.assertEqual(baseline[name].expected, f"{checksum}\n".encode())

    def test_budgets_accept_equal_sizes_and_reject_missing_memory(self):
        metrics = {"reference": {"binary_bytes": 100, "peak_rss_kib": None},
                   "candidate": {"binary_bytes": 101, "peak_rss_kib": 10}}
        self.assertEqual(regressions(metrics, {"binary_bytes": 1}), [])
        self.assertEqual(len(regressions(metrics, {"binary_bytes": 0, "peak_rss_kib": 20})), 2)

    def test_paired_trials_alternate_and_summarize(self):
        order = list(round_robin([("ref", ""), ("now", "")], 3, lambda key: key))
        self.assertEqual([key for key, _ in order], ["ref", "now", "now", "ref", "ref", "now"])
        self.assertEqual(summarize([1, 2, 3, 4, 5]), {"median": 3, "iqr": 2})
        self.assertEqual(paired_ratios([1, 10, 100], [2, 20, 100]), summarize([2, 2, 1]))
        with self.assertRaises(ValueError):
            paired_ratios([1, 2], [3])
        with self.assertRaises(ValueError):
            paired_ratios([0], [1])

    def test_output_mismatch_fails_measurement(self):
        with tempfile.TemporaryDirectory() as folder:
            with self.assertRaisesRegex(RuntimeError, "expected"):
                checked([sys.executable, "-c", "print(1)"], Path(folder), b"2\n")
