import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

RUNNER = Path(__file__).with_name("run_tests.py")


class ValidationRunner(unittest.TestCase):
    def run_fixture(self, jobs, broken=False):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            runner = root / "run_tests.py"
            shutil.copyfile(RUNNER, runner)
            for module in ("test_alpha.py", "test_beta.py"):
                (root / module).write_text("""import unittest

def setUpModule():
    global ready
    ready = True

class Case(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not ready:
            raise AssertionError('fixture lost')
        cls.runs = 0

    def test_first(self):
        self.__class__.runs += 1
        self.assertEqual(self.runs, 1)
        for _ in range(2):
            with self.subTest(case='shared label'):
                self.skipTest('intentional')

    def test_second(self):
        self.assertEqual(self.runs, 1)
""", encoding="utf-8")
            if broken:
                (root / "test_broken.py").write_text("import nonexistent_fixture\n", encoding="utf-8")
            return subprocess.run([sys.executable, "-B", runner, "--jobs", str(jobs)],
                                  cwd=root, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=30)

    def test_parallel_keeps_fixtures_and_repeated_skip_labels(self):
        for jobs in (1, 2, 8):
            with self.subTest(jobs=jobs):
                result = self.run_fixture(jobs)
                self.assertEqual(result.returncode, 0, result.stdout)
                self.assertIn("Ran 4 tests", result.stdout)
                self.assertIn("OK (skipped=4)", result.stdout)

    def test_shard_plan_and_worker_preserve_module_fixture(self):
        import json
        with tempfile.TemporaryDirectory() as directory:
            root=Path(directory)
            runner=root/"run_tests.py"
            shutil.copyfile(RUNNER,runner)
            for name in ("test_a","test_b"):
                (root/(name+".py")).write_text("""import unittest
def setUpModule():
    global ready
    ready=True
class C(unittest.TestCase):
    def test_value(self):
        self.assertTrue(ready)
""", encoding="utf-8")
            inventory=json.loads(subprocess.check_output([sys.executable,"-B",runner,"--plan","8"],cwd=root,text=True))
            plan=inventory["shards"]
            self.assertEqual(inventory["modules"],2)
            self.assertEqual(len(plan),2)
            ids=[]
            for i, shard in enumerate(plan):
                report=root/f"{i}.json"
                subprocess.run([sys.executable,"-B",runner,"--worker",shard["selection"],"--report",str(report)],cwd=root,check=True,capture_output=True)
                actual,attempted,skips=json.loads(report.read_text())
                self.assertEqual(actual,shard["ids"])
                self.assertEqual((attempted,skips),(1,0))
                ids.extend(actual)
            self.assertEqual(sorted(ids),["test_a.C.test_value","test_b.C.test_value"])
            self.assertEqual(sorted(ids),sorted(inventory["ids"]))

    def test_parallel_propagates_import_failure(self):
        result = self.run_fixture(2, broken=True)
        self.assertEqual(result.returncode, 1, result.stdout)
        self.assertIn("nonexistent_fixture", result.stdout)
        self.assertIn("FAILED", result.stdout)
