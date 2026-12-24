import io
import os
import sys
import tarfile
import tempfile
import unittest
from pathlib import Path

from fuzz import run_cases
from release import balanced_phases, MARKER, collect_direct_logs, collect_fuzz_windows, collect_shards, discover_direct_tests, direct_test_stages, compiler_command, make_command, mutation_windows, record_build_receipt, reusable_build_receipt, run_stage, snapshot, worker_counts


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

    def test_balanced_proof_gets_entire_capacity_after_shards(self):
        from unittest.mock import call, patch
        stages = [("test", None, ["test"]), ("fuzz", None, ["fuzz"])]
        proof = ("proof", None, ["make", "VERIFY_ARGS=--jobs 9"])
        with patch("release.run_phases", side_effect=[True, True]) as run:
            self.assertTrue(balanced_phases(stages, proof, 9, "logs", {}))
            self.assertEqual(run.call_args_list, [
                call(stages, 9, "logs", {}), call([proof], 1, "logs", {})])
        with patch("release.run_phases", side_effect=[False, True]) as run:
            self.assertFalse(balanced_phases(stages, proof, 9, "logs", {}))
            self.assertEqual(run.call_count, 2)

    def test_single_worker_fuzz_keeps_fresh_directories_and_order(self):
        inputs = [(j, bytes([j % 2])) for j in range(19)]
        for jobs in (1, 3):
            directories = []
            def compiler(folder):
                directories.append(folder)
                self.assertEqual(set(p.name for p in folder.iterdir()), {"main.q"})
                status = (folder / "main.q").read_bytes()[0]
                if status == 0:
                    (folder / "main").write_bytes(b"compiled")
                return status, b""
            self.assertEqual(run_cases(iter(inputs), jobs, compiler), [j % 2 for j in range(19)])
            self.assertEqual(len(set(directories)), len(inputs))
            self.assertTrue(all(not folder.exists() for folder in directories))

    def test_mutation_windows_cover_each_index_once(self):
        for jobs in (1, 3, 9):
            for count in (0, 256, 5017, 50000):
                with self.subTest(jobs=jobs, count=count):
                    windows=mutation_windows(count,jobs)
                    self.assertEqual([i for start,length in windows for i in range(start,start+length)],
                                     list(range(count)))

    def test_fuzz_windows_require_ordered_complete_vector(self):
        with tempfile.TemporaryDirectory() as path:
            logs=Path(path)
            windows=[(0,3),(3,2)]
            for name, payload in (("fuzz-0",b"\0\1\0"),("fuzz-3",b"\1\1"),("fuzz-depth",b"\0")):
                (logs/(name+"-status.bin")).write_bytes(payload)
                (logs/(name+".log")).write_text("checked\n")
            self.assertEqual(collect_fuzz_windows(logs,windows,1),6)
            self.assertEqual((logs/"fuzz-status.bin").read_bytes(),b"\0\1\0\1\1\0")
            (logs/"fuzz-3-status.bin").write_bytes(b"\1")
            with self.assertRaisesRegex(ValueError,"invalid fuzz window"):
                collect_fuzz_windows(logs,windows,1)
            (logs/"fuzz-3-status.bin").write_bytes(b"\1\xff")
            with self.assertRaisesRegex(ValueError,"invalid fuzz window"):
                collect_fuzz_windows(logs,windows,1)

    def test_direct_c_jobs_are_discovered_and_collected_independently(self):
        from unittest.mock import patch
        with tempfile.TemporaryDirectory() as path:
            root=Path(path)
            (root/"build").mkdir()
            for name in ("runtime-test","numeric"):
                binary=root/"build"/name
                binary.touch()
                binary.chmod(0o755)
            with patch("release.subprocess.check_output", return_value="runtime-test\nnumeric\n"):
                names=discover_direct_tests(root,["make"],"test-c",{})
            self.assertEqual(names,["runtime-test","numeric"])
            jobs=direct_test_stages("gcc-test",root,names,{},2)
            self.assertEqual([job[1][2] for job in jobs],[["./build/runtime-test"],["./build/numeric"]])
            self.assertGreater(jobs[0][0],jobs[1][0])
            for invalid in ("numeric\nnumeric\n","../numeric\n","missing\n"):
                with patch("release.subprocess.check_output",return_value=invalid):
                    with self.assertRaises(ValueError):
                        discover_direct_tests(root,["make"],"test-c",{})
            (root/"gcc-test-c-runtime-test.log").write_text("runtime passed\n")
            with self.assertRaisesRegex(ValueError,"missing direct C test report"):
                collect_direct_logs(root,"gcc-test",names)
            (root/"gcc-test-c-numeric.log").write_text("numeric passed\n")
            self.assertEqual(collect_direct_logs(root,"gcc-test",names),2)
            aggregate=(root/"gcc-test-c.log").read_text()
            self.assertIn("runtime passed",aggregate)
            self.assertIn("numeric passed",aggregate)

    def test_python_shards_verify_assigned_manifest_and_counts(self):
        import json
        with tempfile.TemporaryDirectory() as path:
            logs=Path(path)
            plan=[{"selection":"0","ids":["m.C.test_a","m.C.test_b"]},
                  {"selection":"1","ids":["n.C.test_c"]}]
            (logs/"gcc-test-c.log").write_text("C tests pass\n")
            for i, shard in enumerate(plan):
                (logs/f"gcc-test-python-{i}.log").write_text("Python tests pass\n")
                (logs/f"gcc-test-python-{i}.json").write_text(json.dumps([shard["ids"],len(shard["ids"]),i]))
            self.assertEqual(collect_shards(logs,"gcc-test",plan),(3,1))
            (logs/"gcc-test-python-1.json").write_text(json.dumps([plan[1]["ids"],0,0]))
            with self.assertRaisesRegex(ValueError,"did not report"):
                collect_shards(logs,"gcc-test",plan)
            (logs/"gcc-test-python-1.json").write_text(json.dumps([["wrong"],1,0]))
            with self.assertRaisesRegex(ValueError,"did not report"):
                collect_shards(logs,"gcc-test",plan)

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

    def test_build_receipt_reuses_only_the_exact_owned_snapshot(self):
        with tempfile.TemporaryDirectory() as path:
            root = Path(path)
            lanes = (root / "gcc", root / "clang")
            for lane in lanes:
                lane.mkdir()
                (lane / MARKER).touch()
                (lane / "source.c").write_bytes(b"source")
                (lane / "qs").write_bytes(b"artifact")
                (lane / "qs").chmod(0o755)
            receipt = root / "receipt.json"
            self.assertIsNone(reusable_build_receipt(receipt, "ref A", lanes))
            record_build_receipt(receipt, "ref A", lanes)
            self.assertEqual(set(reusable_build_receipt(receipt, "ref A", lanes)), {"gcc","clang"})
            self.assertIsNone(reusable_build_receipt(receipt, "ref B", lanes))
            (lanes[0] / "qs").write_bytes(b"modified")
            self.assertIsNone(reusable_build_receipt(receipt, "ref A", lanes))
            (lanes[0] / "qs").write_bytes(b"artifact")
            self.assertIsNotNone(reusable_build_receipt(receipt, "ref A", lanes))
            (lanes[0] / "qs").chmod(0o644)
            self.assertIsNone(reusable_build_receipt(receipt, "ref A", lanes))
            (lanes[0] / "qs").chmod(0o755)
            (lanes[1] / "source.c").write_bytes(b"changed source")
            self.assertIsNone(reusable_build_receipt(receipt, "ref A", lanes))
            (lanes[1] / "source.c").write_bytes(b"source")
            extra = lanes[1] / "unexpected"
            extra.symlink_to(lanes[0] / "qs")
            self.assertIsNone(reusable_build_receipt(receipt, "ref A", lanes))
            extra.unlink()
            extra.write_bytes(b"unexpected")
            self.assertIsNone(reusable_build_receipt(receipt, "ref A", lanes))
            extra.unlink()
            receipt.write_text("damaged")
            self.assertIsNone(reusable_build_receipt(receipt, "ref A", lanes))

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
