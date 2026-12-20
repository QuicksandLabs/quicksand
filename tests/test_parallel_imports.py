import hashlib
import json
import os
import subprocess

from support import CompilerCase


NAMES = ["alpha", "beta", "gamma", "delta"]
WIDTH = 40000


def definition(name, value, width=WIDTH):
    return f'{name}() {{ return "{name[0] * width}".len() + {value} }}\n'


def root(names):
    imports = [f'#from "{name}.q" import {name}' for name in names]
    calls = [f"{name}()" for name in names]
    return "\n".join(imports) + "\nprint(" + ", ".join(calls) + ")\n"


class ParallelImports(CompilerCase):
    def setUp(self):
        super().setUp()
        self.source(root(NAMES))
        for i, name in enumerate(NAMES):
            self.file(name).write_text(definition(name, i))

    def file(self, name):
        return self.work / f"{name}.q"

    def same_error(self, expected):
        serial = self.command("check", "--no-cache", "-j1", status=1)
        self.assertIn(expected, serial.stderr)
        for jobs in [2, 4, 8]:
            result = self.command("check", "--no-cache", f"-j{jobs}", status=1)
            self.assertEqual(result.stderr, serial.stderr)

    def test_worker_pool_scans_even_small_declaration_sets(self):
        serial = self.command("check", "--timings", "--no-cache", "-j1")
        parallel = self.command("check", "--timings", "--no-cache", "-j4")
        self.assertIn(b"modules 5   instances 5   workers 1", serial.stderr)
        self.assertIn(b"modules 5   instances 5   workers 4", parallel.stderr)
        self.command("build", "--no-cache", "-j1", "-o", "serial")
        self.command("build", "--no-cache", "-j4")
        self.assertEqual((self.work / "main").read_bytes(), (self.work / "serial").read_bytes())
        self.assertEqual(subprocess.check_output([self.work / "main"], timeout=5), b"40000 40001 40002 40003\n")

    def test_source_fingerprints_and_cached_results_after_edits(self):
        sql = "select path, hash from files order by path"
        for value in [2, 8, 2]:
            self.file("gamma").write_text(definition("gamma", value))
            fresh = self.command("query", "-j1", "--no-cache", "--format=json", sql)
            cached = self.command("query", "-j4", "--format=json", sql)
            self.assertEqual(cached.stdout, fresh.stdout)
            self.assertEqual(self.command("query", "--no-update", "--format=json", sql).stdout, fresh.stdout)
            rows = json.loads(fresh.stdout)
            self.assertEqual(len(rows), 5)
            for row in rows:
                self.assertEqual(row["hash"], hashlib.sha256((self.work / row["path"]).read_bytes()).hexdigest())
            self.assertEqual(self.command("run", "-j4").stdout, f"40000 40001 {WIDTH + value} 40003\n".encode())

    def test_diamond_and_repeated_paths_preserve_record_identity(self):
        self.file("shared").write_text('struct Value { int x }\nshared() { return Value(3) }\n')
        for i, name in enumerate(NAMES):
            body = (f'#from "./shared.q" import shared\nprivate struct Own {{ int x }}\n'
                    f'{name}() {{ return Own(shared().x + {i} + "{name[0] * WIDTH}".len()).x }}\n')
            self.file(name).write_text(body)
        self.source('#import "shared.q" as common\n' + root(NAMES) + "print(common.shared().x)\n")
        self.assertEqual(self.command("run", "-j4").stdout, b"40003 40004 40005 40006\n3\n")
        for table in ["files", "calls", "types", "functions", "instances", "effects"]:
            with self.subTest(table=table):
                sql = f"select * from {table}"
                expected = self.command("query", "-j1", "--no-cache", "--format=json", sql).stdout
                self.assertEqual(self.command("query", "-j4", "--format=json", sql).stdout, expected)
                if table == "files":
                    self.assertEqual(len(json.loads(expected)), 6)

    def test_nested_import_error_precedes_later_lexical_fault(self):
        self.file("alpha").write_text('#from "missing.q" import foo\n' + definition("alpha", 0))
        self.file("delta").write_bytes(b"\xff")
        self.same_error(b"missing.q")

    def test_early_parse_error_precedes_late_lexical_fault(self):
        self.file("alpha").write_text("alpha() { return } }\n" + definition("another", 1))
        self.file("delta").write_bytes(b"\x00")
        self.same_error(b"alpha.q")

    def test_lexical_errors_keep_original_file_and_position(self):
        self.file("alpha").write_text(definition("alpha", 0) + 'broken() { print("invalid) }\n')
        self.file("gamma").write_bytes(b"\x00")
        self.same_error(b"alpha.q:2:")

    def test_cycle_is_detected_during_ordered_registration(self):
        self.file("alpha").write_text('#from "beta.q" import beta\n' + definition("alpha", 0))
        self.file("beta").write_text('#from "alpha.q" import alpha\n' + definition("beta", 1))
        self.file("delta").write_bytes(b"\xff")
        self.same_error(b"cyclic import")

    def test_ownership_and_missing_file_do_not_bypass_validation(self):
        module = self.file("gamma")
        module.unlink()
        self.same_error(b"cannot resolve")
        other = self.work / "other"
        other.mkdir()
        target = other / "main.q"
        target.write_text(definition("gamma", 2))
        module.symlink_to(target)
        self.same_error(b"crosses project boundary")
        module.unlink()
        os.mkfifo(module)
        self.same_error(b"expected a regular file")

    def test_overlay_is_used_instead_of_prefetched_disk_content(self):
        original = self.file("beta").read_text()
        bad = json.dumps({"beta.q": definition("beta", 1).replace(" + 1", " + missing")}).encode()
        failure = self.command("check", "--no-cache", "-j4", "--patch", stdin=bad, status=1)
        self.assertIn(b"missing", failure.stderr)
        self.assertEqual(self.file("beta").read_text(), original)
        self.file("beta").write_text("invalid(")
        self.command("check", "--no-cache", "-j4", "--patch", stdin=json.dumps({"beta.q": original}).encode())
        self.assertEqual(self.file("beta").read_text(), "invalid(")

    def test_no_pool_for_tiny_imports(self):
        for i, name in enumerate(NAMES):
            self.file(name).write_text(definition(name, i, 2))
        result = self.command("check", "--timings", "--no-cache", "-j4")
        self.assertIn(b"modules 5   instances 5   workers 1", result.stderr)

    def test_large_batch_stops_at_supported_file_limit(self):
        names = [f"m{i}" for i in range(127)]
        for i, name in enumerate(names):
            self.file(name).write_text(definition(name, i, 540))
        source = "\n".join(f'#from "{name}.q" import {name}' for name in names)
        self.source(source + "\nprint(m0())")
        result = self.command("check", "--no-cache", "-j4", "--timings")
        self.assertIn(b"modules 128", result.stderr)
        self.source(source + '\n#from "alpha.q" import alpha\nprint(m0())')
        self.same_error(b"too many imported files")

    def cached(self):
        return self.command("check", "--timings", "-j4").stderr

    def test_warm_digests_reject_matching_stat_metadata_and_changed_lengths(self):
        self.assertIn(b"cache miss", self.cached())
        self.assertIn(b"cache hit", self.cached())
        for i, name in enumerate(NAMES):
            with self.subTest(name=name):
                path = self.file(name)
                stamp = path.stat()
                path.write_text(definition(name, i + 3))
                os.utime(path, ns=(stamp.st_atime_ns, stamp.st_mtime_ns))
                self.assertEqual(path.stat().st_size, stamp.st_size)
                self.assertIn(b"cache miss", self.cached())
                self.assertIn(b"cache hit", self.cached())
                path.write_text(definition(name, i + 3, WIDTH + 5))
                self.assertIn(b"cache miss", self.cached())
                self.assertIn(b"cache hit", self.cached())

    def test_warm_digest_rejects_nonregular_or_missing_inputs(self):
        self.cached()
        self.assertIn(b"cache hit", self.cached())
        path = self.file("gamma")
        path.unlink()
        result = self.command("check", "-j4", status=1)
        self.assertIn(b"cannot resolve", result.stderr)
        os.mkfifo(path)
        result = self.command("check", "-j4", status=1)
        self.assertIn(b"expected a regular file", result.stderr)
        path.unlink()
        path.write_text(definition("gamma", 2))
        self.assertIn(b"cache hit", self.cached())

    def test_warm_ownership_checks_survive_parallel_validation(self):
        path = self.file("delta")
        target = self.work / "sub"
        target.mkdir()
        original = target / "delta.q"
        path.rename(original)
        path.symlink_to(original)
        self.cached()
        self.assertIn(b"cache hit", self.cached())
        marker = target / "main.q"
        marker.write_text("print(0)")
        self.assertIn(b"crosses project boundary", self.command("check", "-j4", status=1).stderr)
        marker.unlink()
        self.assertIn(b"cache hit", self.cached())
        another = self.file("alternate")
        another.write_bytes(original.read_bytes())
        path.unlink()
        path.symlink_to(another)
        self.assertIn(b"cache miss", self.cached())
        self.assertIn(b"cache hit", self.cached())

    def test_warm_manifest_does_not_mask_overlay_changes(self):
        self.cached()
        self.assertIn(b"cache hit", self.cached())
        bad = json.dumps({"gamma.q": "gamma() { return unknown }"}).encode()
        result = self.command("check", "-j4", "--patch", stdin=bad, status=1)
        self.assertIn(b"unknown", result.stderr)
        self.assertIn(b"cache hit", self.cached())
