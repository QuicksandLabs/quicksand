import io
import os
import sys
import tarfile
import tempfile
import unittest
from pathlib import Path

from release import MARKER, compiler_command, make_command, run_stage, snapshot, worker_counts


class ReleaseRunnerTests(unittest.TestCase):
    def test_parallel_allocations_fit_requested_capacity(self):
        stages = ["fuzz", "sanitize", "gcc-test", "examples", "clang-test"]
        for jobs in range(len(stages), 13):
            self.assertEqual(sum(worker_counts(stages, jobs).values()), jobs)
        self.assertEqual(set(worker_counts(stages, 2).values()), {1})
        self.assertEqual(worker_counts(stages, 10),
                         {"fuzz": 3, "sanitize": 3, "gcc-test": 2, "examples": 1, "clang-test": 1})
        self.assertEqual(worker_counts(["fuzz", "sanitize", "gcc-test"], 9),
                         {"fuzz": 3, "sanitize": 4, "gcc-test": 2})
        self.assertGreaterEqual(worker_counts(["fuzz", "sanitize", "gcc-test"], 9, "exec")["fuzz"],4)
        with_proof = [*stages, "proof"]
        self.assertEqual(sum(worker_counts(with_proof, 12).values()), 12)
        self.assertGreaterEqual(worker_counts(with_proof, 12)["proof"], 2)

    def test_make_jobserver_is_portable(self):
        from unittest.mock import patch
        for output, expected in (
            ("GNU Make 4.4.1\n", ["make","--jobserver-style=pipe"]),
            ("GNU Make 4.3\n", ["make"]),
            ("BSD make\n", ["make"]),
        ):
            with patch("release.subprocess.check_output", return_value=output):
                self.assertEqual(make_command(), expected)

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
