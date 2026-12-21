import unittest

from fuzz import cases, mutate


class FuzzWindows(unittest.TestCase):
    def test_mutation_windows_are_contiguous_and_reproducible(self):
        whole = list(cases(20))
        first = list(cases(7))
        resumed = list(cases(13, 7))
        self.assertEqual(first[:7] + resumed[:13], whole[:20])
        self.assertEqual(resumed[:13], [(i, mutate(i)) for i in range(7, 20)])

    def test_windows_keep_the_same_depth_fixtures(self):
        baseline = list(cases(0))
        resumed = list(cases(0, 1000))
        self.assertTrue(baseline)
        self.assertEqual(resumed, baseline)
        self.assertEqual(list(cases(2, 1000))[2:], baseline)
