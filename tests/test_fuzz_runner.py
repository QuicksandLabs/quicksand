import unittest
from pathlib import Path
import tempfile

from fuzz import ForkCompiler, cases, check, mutate, run_cases


class FuzzWindows(unittest.TestCase):
    def test_mutation_windows_are_contiguous_and_reproducible(self):
        whole = list(cases(20))
        first = list(cases(7))
        resumed = list(cases(13, 7))
        self.assertEqual(first[:7] + resumed[:13], whole[:20])
        self.assertEqual(resumed[:13], [(i, mutate(i)) for i in range(7, 20)])
        self.assertEqual(list(cases(7, include_depth=False)) + list(cases(13,7,False)), whole[:20])
        self.assertEqual(list(cases(0, include_depth=False)), [])

    def test_windows_keep_the_same_depth_fixtures(self):
        baseline = list(cases(0))
        resumed = list(cases(0, 1000))
        self.assertTrue(baseline)
        self.assertEqual(resumed, baseline)
        self.assertEqual(list(cases(2, 1000))[2:], baseline)

    def test_comparison_runner_keeps_every_case_in_order(self):
        def compile_case(folder):
            code = (Path(folder) / "main.q").read_bytes()
            if code == b"accept":
                (Path(folder) / "main").write_bytes(b"image")
                return 0, b""
            return 1, b"diagnostic"
        inputs = [(i, b"accept" if i % 3 == 0 else b"reject") for i in range(521)]
        self.assertEqual(run_cases(inputs, 3, compile_case),
                         [int(i % 3 != 0) for i in range(521)])

    def test_fork_driver_checks_publication_and_compiler_failures(self):
        with tempfile.TemporaryDirectory() as directory:
            driver = Path(directory) / "driver"
            driver.write_text(r"""#!/usr/bin/env python3
import pathlib
import sys
for line in sys.stdin:
    folder = pathlib.Path(line.rstrip('\n'))
    code = (folder / 'main.q').read_bytes()
    if code == b'accept':
        (folder / 'main').write_bytes(b'image')
        print(0, flush=True)
    elif code == b'reject':
        print(1, flush=True)
    elif code == b'bad-publish':
        print(0, flush=True)
    elif code == b'sanitizer':
        (folder.parent / '.fuzz-diagnostics').write_bytes(b'Sanitizer failure')
        print(1, flush=True)
    else:
        print(-11, flush=True)
""")
            driver.chmod(0o700)
            with ForkCompiler(driver) as compiler:
                self.assertEqual(run_cases([(0,b"accept"),(1,b"reject")], 2, compiler),[0,1])
                for source in (b"bad-publish",b"sanitizer",b"crash"):
                    with self.subTest(source=source), self.assertRaises(AssertionError):
                        check((0,source),compiler)
