import unittest
from pathlib import Path
import tempfile

import fuzz
from fuzz import ForkCompiler, InProcessCompiler, cached_run_cases, cases, check, mutate, run_cases, splice, top_level_items


class FuzzWindows(unittest.TestCase):
    def test_mutation_windows_are_contiguous_and_reproducible(self):
        whole = list(cases(20))
        first = list(cases(7))
        resumed = list(cases(13, 7))
        self.assertEqual(first[:7] + resumed[:13], whole[:20])
        self.assertEqual(resumed[:13], [(i, mutate(i)) for i in range(7, 20)])
        self.assertEqual(list(cases(7, include_depth=False)) + list(cases(13,7,False)), whole[:20])
        self.assertEqual(list(cases(0, include_depth=False)), [])

    def test_splice_windows_are_reproducible_and_keep_whole_items(self):
        self.assertEqual(list(cases(5, 40, False, True)), [(i, splice(i)) for i in range(40, 45)])
        self.assertNotEqual([splice(i) for i in range(5)], [mutate(i) for i in range(5)])
        self.assertEqual(top_level_items(b"a = 1\nf() {\n  x\n}\nprint(a)"), [b"a = 1", b"f() {\n  x\n}", b"print(a)"])

    def test_test_programs_are_found_and_widen_only_the_splice_corpus(self):
        found = fuzz.test_programs()
        self.assertGreater(len(found), 1000)
        self.assertTrue(all(b"print(" in program for program in found))
        before = [mutate(i) for i in range(5)]
        fuzz.SPLICE_SEEDS = fuzz.SEEDS + found
        self.addCleanup(setattr, fuzz, "SPLICE_SEEDS", fuzz.SEEDS)
        self.assertEqual([mutate(i) for i in range(5)], before)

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

    def test_exact_cache_reuses_only_self_contained_cases_and_rejects_corruption(self):
        calls=[]
        def compile_case(folder):
            code=(Path(folder)/"main.q").read_bytes()
            calls.append(code)
            if code == b"accept":
                (Path(folder)/"main").write_bytes(b"image")
                return 0,b""
            return 1,b"expected rejection"
        inputs=[(0,b"accept"),(1,b'read_file("/tmp/a")'),(2,b"reject"),("depth",b"reject")]
        with tempfile.TemporaryDirectory() as folder:
            results,reused,key=cached_run_cases(inputs,1,compile_case,folder,b"artifact A")
            self.assertEqual((results,reused),([0,1,1,1],0))
            self.assertEqual(len(calls),4)
            calls.clear()
            results,reused,same=cached_run_cases(inputs,1,compile_case,folder,b"artifact A")
            self.assertEqual((results,reused,same),([0,1,1,1],2,key))
            self.assertEqual(calls,[b'read_file("/tmp/a")',b"reject"])
            calls.clear()
            self.assertEqual(cached_run_cases(inputs,1,compile_case,folder,b"artifact B")[1],0)
            self.assertEqual(len(calls),4)
            calls.clear()
            (Path(folder)/(key+".bin")).write_bytes(b"damaged")
            self.assertEqual(cached_run_cases(inputs,1,compile_case,folder,b"artifact A")[1],0)
            self.assertEqual(len(calls),4)
            calls.clear()
            changed=inputs[:2]+[(2,b"changed")]+inputs[3:]
            self.assertEqual(cached_run_cases(changed,1,compile_case,folder,b"artifact A")[1],0)
            self.assertEqual(len(calls),4)
            calls.clear()
            self.assertEqual(cached_run_cases([],1,compile_case,folder,b"artifact A")[:2],([],0))
            self.assertEqual(calls,[])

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


IN_PROCESS_DRIVER = r"""#!/usr/bin/env python3
import pathlib
import sys
poisoned = False
for line in sys.stdin:
    folder = pathlib.Path(line.rstrip('\n'))
    code = (folder / 'main.q').read_bytes()
    if code == b'poison':
        poisoned = True
    if code == b'crash':
        sys.exit(3)
    if code == b'flip':
        poisoned = not poisoned
        print(1 if poisoned else 2, flush=True)
        continue
    if code == b'accept' and not poisoned:
        (folder / 'main').write_bytes(b'image')
        print(0, flush=True)
    else:
        print(1, flush=True)
"""


class InProcessDriver(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.driver = Path(self.directory.name) / "driver"
        self.driver.write_text(IN_PROCESS_DRIVER)
        self.driver.chmod(0o700)
        self.fresh = []
        def exec_compiler(folder):
            code = (Path(folder) / "main.q").read_bytes()
            self.fresh.append(code)
            if code == b"crash":
                return -11, b""
            if code == b"accept":
                (Path(folder) / "main").write_bytes(b"image")
                return 0, b""
            return 1, b""
        original = fuzz.exec_compiler
        fuzz.exec_compiler = exec_compiler
        self.addCleanup(setattr, fuzz, "exec_compiler", original)

    def test_cases_run_in_one_process_and_audits_agree(self):
        inputs = [(i, b"accept" if i % 2 else b"reject") for i in range(40)]
        with InProcessCompiler(self.driver, audit=8) as compiler:
            self.assertEqual(run_cases(inputs, 1, compiler), [0 if i % 2 else 1 for i in range(40)])
            self.assertEqual(len(compiler.clients), 1)
        self.assertEqual(len(self.fresh), 5)

    def test_state_kept_between_cases_is_a_failure(self):
        inputs = [(0, b"poison")] + [(i, b"accept") for i in range(1, 9)]
        with InProcessCompiler(self.driver, audit=4) as compiler:
            with self.assertRaisesRegex(AssertionError, "state kept"):
                run_cases(inputs, 1, compiler)

    def test_a_lost_driver_is_confirmed_in_a_fresh_process_and_replaced(self):
        with InProcessCompiler(self.driver, audit=0) as compiler:
            with self.assertRaises(AssertionError) as failure:
                check((0, b"crash"), compiler)
            self.assertNotIn("in-process", str(failure.exception))
            self.assertEqual(self.fresh, [b"crash"])
            self.assertEqual(run_cases([(1, b"accept"), (2, b"reject")], 1, compiler), [0, 1])
            self.assertEqual(len(compiler.clients), 1)

    def test_repeated_compiles_must_agree(self):
        with InProcessCompiler(self.driver, audit=0, repeat=True) as compiler:
            self.assertEqual(run_cases([(0, b"accept"), (1, b"reject")], 1, compiler), [0, 1])
            with self.assertRaisesRegex(AssertionError, "twice in one process"):
                check((2, b"flip"), compiler)

    def test_a_target_reaches_both_the_driver_and_the_fresh_process(self):
        self.driver.write_text("#!/bin/sh\necho \"$@\" > \"$(dirname \"$0\")/arguments\"\nwhile read folder; do echo 1; done\n")
        fuzz.BUILD_TARGET = "riscv64"
        self.addCleanup(setattr, fuzz, "BUILD_TARGET", None)
        self.assertEqual(fuzz.build_arguments(), ["build", "--no-cache", "--target=riscv64"])
        with InProcessCompiler(self.driver, audit=0) as compiler:
            self.assertEqual(check((0, b"reject"), compiler), 1)
        self.assertEqual((self.driver.parent / "arguments").read_text(), "--target=riscv64\n")

    def test_an_in_process_failure_that_a_fresh_process_lacks_is_reported(self):
        with InProcessCompiler(self.driver, audit=0) as compiler:
            fuzz.exec_compiler = lambda folder: (1, b"")
            with self.assertRaisesRegex(AssertionError, "fresh process did not"):
                check((0, b"crash"), compiler)


class RunPrograms(unittest.TestCase):
    def test_a_compiled_program_that_dies_by_a_signal_fails_and_panics_pass(self):
        def compile_case(folder):
            code = (Path(folder) / "main.q").read_bytes()
            program = Path(folder) / "main"
            program.write_text("#!/bin/sh\n" + code.decode() + "\n")
            program.chmod(0o700)
            return 0, b""
        fuzz.RUN_PROGRAMS = True
        self.addCleanup(setattr, fuzz, "RUN_PROGRAMS", False)
        self.assertEqual(check((0, b"exit 1"), compile_case), 0)
        self.assertEqual(check((1, b"sleep 5"), compile_case), 0)
        with self.assertRaisesRegex(AssertionError, "died by signal"):
            check((2, b"kill -SEGV $$"), compile_case)

    def test_another_target_that_prints_differently_fails(self):
        def compile_case(folder):
            program = Path(folder) / "main"
            program.write_text("#!/bin/sh\necho same\n")
            program.chmod(0o700)
            return 0, b""
        fuzz.RUN_PROGRAMS = True
        fuzz.CROSS_TARGETS = ("aarch64",)
        original = fuzz.cross_outcome
        self.addCleanup(setattr, fuzz, "RUN_PROGRAMS", False)
        self.addCleanup(setattr, fuzz, "CROSS_TARGETS", ())
        self.addCleanup(setattr, fuzz, "cross_outcome", original)
        fuzz.cross_outcome = lambda folder, target: (0, b"same\n")
        self.assertEqual(check((0, b"print(1)"), compile_case), 0)
        fuzz.cross_outcome = lambda folder, target: None
        self.assertEqual(check((1, b"print(1)"), compile_case), 0)
        fuzz.cross_outcome = lambda folder, target: (0, b"other\n")
        with self.assertRaisesRegex(AssertionError, "aarch64 differs"):
            check((2, b"print(1)"), compile_case)
        self.assertEqual(check((3, b"print(rand())"), compile_case), 0)
