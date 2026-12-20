import hashlib
import json
import stat

from test_notebook import NotebookCase, SAMPLE, cell


class NotebookBundles(NotebookCase):
    def setUp(self):
        super().setUp()
        self.bundle = self.work / "results.json"

    def capture(self, *flags, status=0):
        return self.notebook("run", "--fresh", "--bundle", self.bundle, *flags, status=status)

    def render(self):
        return self.command("doc", self.path, "--bundle", self.bundle).stdout

    def test_multi_node_target_is_replayed(self):
        result = self.capture("--numa")
        self.assertTrue(json.loads(self.bundle.read_text())["target"]["numa"])
        self.assertIn(result.stdout, self.render())

    def test_written_proof_limits_are_replayed(self):
        for flags, written in [((), 10000000), (("--proof-budget", "10000"), 10000)]:
            with self.subTest(flags=flags):
                result = self.capture(*flags)
                data = json.loads(self.bundle.read_text())
                self.assertEqual(data["proof_budget"], 10000)
                self.assertEqual(data["written_budget"], written)
                self.assertIn(result.stdout, self.render())
                data["written_budget"] = 500
                self.bundle.write_text(json.dumps(data, separators=(",", ":")))
                self.assertIn(b"Stale output omitted", self.render())
                self.bundle.unlink()

    def test_bundle_records_complete_fresh_output_and_target(self):
        result = self.capture("--target=v1")
        data = json.loads(self.bundle.read_text())
        self.assertEqual(data["version"], 1)
        self.assertEqual(data["output"], "tested\nPASS works\n42\n")
        self.assertEqual(result.stdout, data["output"].encode())
        self.assertEqual(data["source_digest"], hashlib.sha256(SAMPLE.encode()).hexdigest())
        self.assertEqual(data["output_digest"], hashlib.sha256(result.stdout).hexdigest())
        self.assertEqual(data["target"], {"platform": "linux-amd64", "level": 1, "cpu": "generic", "explicit": True})
        self.assertEqual(data["inputs"], [{"file": "timing.q.md", "digest": data["source_digest"]}])
        self.assertEqual(data["seeds"], [])
        self.assertEqual(stat.S_IMODE(self.bundle.stat().st_mode), 0o600)
        self.assertIn(result.stdout, self.render())
        self.notebook("export", "--html", "--bundle=" + str(self.bundle))
        self.assertEqual((self.work / "timing.html").read_bytes(), self.render())

    def test_stale_imported_source_and_output_tamper_are_omitted(self):
        dependency = self.work / "libdata.q"
        dependency.write_text('answer() { return "fresh-output" }\n')
        self.source(cell("show", '#import "libdata.q" as data\nprint(data.answer())'))
        self.capture()
        self.assertIn(b"fresh-output", self.render())
        self.assertEqual(len(json.loads(self.bundle.read_text())["inputs"]), 2)
        dependency.write_text('answer() { return "changed" }\n')
        for missing in [False, True]:
            if missing:
                dependency.unlink()
            html = self.render()
            self.assertIn(b"Stale output omitted", html)
            self.assertNotIn(b"fresh-output", html)
        dependency.write_text('answer() { return "fresh-output" }\n')
        self.assertIn(b"fresh-output", self.render())
        self.bundle.write_bytes(self.bundle.read_bytes().replace(b"fresh-output", b"forged-output"))
        html = self.render()
        self.assertIn(b"Stale output omitted", html)
        self.assertNotIn(b"forged-output", html)

    def test_escaped_recorded_text_and_changed_file(self):
        self.source(cell("display", r'''print("<video>hi</video>", "\xff\0\u{1b}")'''))
        self.capture()
        html = self.render()
        self.assertNotIn(b"<video>", html)
        self.assertIn(b"&lt;video&gt;hi&lt;/video&gt; \\xff\\x00\\x1b", html)
        self.source(cell("danger", 'panic("changed")'))
        self.assertIn(b"Stale output omitted", self.render())
        self.assertNotIn(b"Recorded output for the complete run", self.render())

    def test_failures_do_not_publish(self):
        self.source(cell("fail", 'print("start")\nassert false'))
        result = self.capture(status=1)
        self.assertEqual(result.stdout, b"start\n")
        self.assertFalse(self.bundle.exists())
        self.source(cell("large", 'print("X" * 1050000)'))
        result = self.capture(status=1)
        self.assertIn(b"capture program output", result.stderr)
        self.assertFalse(self.bundle.exists())
        self.assertFalse(list(self.work.glob(".qs-*")))

    def test_live_effects_rejected_before_execution(self):
        for expr in ["read_line(stdin)", "rand()"]:
            with self.subTest(expr=expr):
                self.source(cell("live", f'print("before")\nprint({expr})'))
                result = self.capture(status=1)
                self.assertEqual(result.stdout, b"")
                self.assertIn(b"live inputs", result.stderr)
                self.assertFalse(self.bundle.exists())

    def test_bundle_options_and_collision_handling(self):
        for flags in [("--plan",), ("--cell", "setup"), ("--bundle=second",)]:
            self.capture(*flags, status=1)
            self.assertFalse(self.bundle.exists())
        self.bundle.write_bytes(b"broken")
        self.assertEqual(self.capture(status=1).stdout, b"")
        self.assertEqual(self.bundle.read_bytes(), b"broken")
        self.notebook("export", "--html", "--bundle", self.bundle, status=1)
        self.notebook("export", "--ipynb", "--bundle", self.bundle, status=1)
        self.assertFalse((self.work / "timing.html").exists())
        self.assertFalse((self.work / "timing.ipynb").exists())
