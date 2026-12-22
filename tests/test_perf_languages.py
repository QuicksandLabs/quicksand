import unittest

from perf.languages import expected


class LanguageBenchmarks(unittest.TestCase):
    def test_fixed_window_checksum_matches_the_elementwise_definition(self):
        for count in (1, 2, 255, 256, 257, 512, 999):
            total = 0
            for i in range(1, count + 1):
                base = i & 255
                values = [base + j for j in range(5)]
                total += values[0] + sum(values) + values.count(values[2])
            self.assertEqual(expected(count), f"{total}\n".encode())
