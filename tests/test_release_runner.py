import io
import tarfile
import tempfile
import unittest
from pathlib import Path

from release import MARKER, compiler_command, snapshot, worker_counts


class ReleaseRunnerTests(unittest.TestCase):
    def test_parallel_allocations_fit_requested_capacity(self):
        stages = ["fuzz", "sanitize", "gcc-test", "examples", "clang-test"]
        for jobs in range(len(stages), 13):
            self.assertEqual(sum(worker_counts(stages, jobs).values()), jobs)
        self.assertEqual(set(worker_counts(stages, 2).values()), {1})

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
