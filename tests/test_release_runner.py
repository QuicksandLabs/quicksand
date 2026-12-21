import io
import os
import sys
import tarfile
import tempfile
import unittest
from pathlib import Path

from release import FUZZ_CASES, MARKER, SUITE_SHARDS, compiler_command, run_stage, shards, snapshot


class ReleaseRunnerTests(unittest.TestCase):
    def test_shards_cover_every_fuzz_case_and_suite_part_once(self):
        class Options:
            smoke = False
        work = shards(Options(), Path("gcc"), Path("clang"), "CC=gcc")
        windows = []
        fixtures = 0
        for name, _, command in work:
            if not name.startswith("fuzz-"):
                continue
            start = int(command[command.index("--start") + 1])
            windows.append((start, start + int(command[command.index("--cases") + 1])))
            fixtures += "--skip-fixtures" not in command
        windows.sort()
        self.assertEqual(windows[0][0], 0)
        self.assertEqual(windows[-1][1], FUZZ_CASES)
        self.assertTrue(all(a[1] == b[0] for a, b in zip(windows, windows[1:])))
        self.assertEqual(fixtures, 1)
        for lane in ("sanitize", "gcc-test"):
            parts = sorted(command[-1] for name, _, command in work if name.startswith(lane + "-") and "--shard" in command)
            self.assertEqual(parts, sorted(f"{i}/{SUITE_SHARDS}" for i in range(SUITE_SHARDS)))
        names = {name for name, _, _ in work}
        self.assertLessEqual({"sanitize-unit", "gcc-test-unit", "examples", "clang-test"}, names)

    def test_test_shards_partition_the_modules(self):
        from run_tests import assign

        class Part:
            def __init__(self, n):
                self.n = n

            def countTestCases(self):
                return self.n

        modules = [Part(n) for n in (5, 1, 9, 3, 3, 7, 2)]
        for count in (1, 3, 8):
            bins = assign(modules, count)
            self.assertEqual(sorted(i for part in bins for i in part), list(range(len(modules))))

    def test_clean_snapshot_replaces_only_owned_lane(self):
        with tempfile.TemporaryDirectory() as path:
            root = Path(path)
            archive = root / "source.tar"
            data = b"known source"
            with tarfile.open(archive, "w") as out:
                entry = tarfile.TarInfo("source.c")
                entry.size = len(data)
                out.addfile(entry, io.BytesIO(data))
            lane = root / "gcc"
            lane.mkdir()
            old = lane / "keep"
            old.write_text("user")
            with self.assertRaises(ValueError):
                snapshot(archive, lane)
            self.assertTrue(old.exists())
            (lane / MARKER).touch()
            snapshot(archive, lane)
            self.assertFalse(old.exists())
            self.assertEqual((lane / "source.c").read_bytes(), data)

    def test_rejects_unexpected_archive_paths(self):
        with tempfile.TemporaryDirectory() as path:
            root = Path(path)
            archive = root / "source.tar"
            with tarfile.open(archive, "w") as out:
                out.addfile(tarfile.TarInfo("../escape"))
            with self.assertRaises(ValueError):
                snapshot(archive, root / "gcc")
            self.assertFalse((root / "escape").exists())

    def test_cache_wraps_an_explicit_compiler(self):
        self.assertEqual(compiler_command("clang -resource-dir '/safe tools'", "/tmp/ccache"),
                         "CC=/tmp/ccache clang -resource-dir '/safe tools'")

    def test_test_scratch_does_not_inherit_the_repository_root(self):
        with tempfile.TemporaryDirectory() as path:
            logs = Path(path)
            env = dict(os.environ, TMPDIR=str(logs))
            cmd = [sys.executable, "-c", "import os; print(os.environ['TMPDIR'])"]
            _, result, _, log = run_stage(("test", logs, cmd), logs, env)
            self.assertEqual(result, 0)
            scratch = Path(log.read_text().splitlines()[-1])
            self.assertEqual(scratch.parent, Path("/tmp"))
            self.assertFalse(scratch.exists())
