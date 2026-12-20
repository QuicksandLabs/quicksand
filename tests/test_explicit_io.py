import os
import stat
from support import CompilerCase

FENCE = chr(96) * 3


class ExplicitIOTests(CompilerCase):
    def project(self):
        root = self.work / "shop"
        root.mkdir()
        (root / "lib").mkdir()
        (root / "lib" / "helper.q").write_text("double_it(x) { return x * 2 }\n")
        (root / "main.q").write_text('#import "lib/helper.q" as util\nprint(util.double_it(21))\n')
        return root

    def test_file_inference_uses_entry_without_modifying_other_files(self):
        root = self.project()
        source = root / "lib" / "helper.q"
        main = root / "main.q"
        before = main.read_bytes()
        printed = self.command("explicit", source, "--observed").stdout
        self.assertIn(b"double_it(int x)", printed)
        self.assertIn("double_it(x)", source.read_text())
        self.assertEqual(before, main.read_bytes())
        self.command("explicit", source, "--observed", "--write")
        self.assertEqual(source.read_bytes(), printed)
        self.assertEqual(before, main.read_bytes())
        self.assertEqual(self.command("run", root).stdout, b"42\n")

    def test_directory_requires_output(self):
        root = self.project()
        result = self.command("explicit", root, status=1)
        self.assertIn(b"directory requires", result.stderr)
        self.assertEqual(result.stdout, b"")

    def test_preview_apply_and_no_change_preserve_mode_and_inode(self):
        root = self.project()
        helper = root / "lib" / "helper.q"
        helper.chmod(0o640)
        before = helper.stat()
        result = self.command("explicit", root, "--observed", "--level=2", "--diff")
        self.assertIn(b"--- a/shop/lib/helper.q\n+++ b/shop/lib/helper.q\n", result.stdout)
        self.assertIn(b"--- a/shop/main.q\n+++ b/shop/main.q\n", result.stdout)
        self.assertIn(b"+int double_it(int x)", result.stdout)
        self.assertEqual(before.st_ino, helper.stat().st_ino)
        self.command("check", root, "--patch", "--no-cache", stdin=result.stdout)
        self.command("explicit", root, "--observed", "--level=2", "--write")
        after = helper.stat()
        self.assertNotEqual(before.st_ino, after.st_ino)
        self.assertEqual(stat.S_IMODE(after.st_mode), 0o640)
        self.assertEqual(self.command("explicit", root, "--observed", "--level=2", "--diff").stdout, b"")
        self.command("explicit", root, "--observed", "--level=2", "--write")
        self.assertEqual(after.st_ino, helper.stat().st_ino)
        self.assertEqual(after.st_mtime_ns, helper.stat().st_mtime_ns)
        self.assertEqual(self.command("run", root).stdout, b"42\n")
        self.assertFalse(list(root.rglob(".qs-explicit-*")))

    def test_export_includes_assets_and_docs_excludes_generated_files(self):
        root = self.project()
        helper = root / "lib" / "helper.q"
        helper.chmod(0o600)
        (root / "README.md").write_text("Shop\n")
        assets = root / "assets"
        assets.mkdir()
        (assets / "logo.png").write_bytes(bytes(range(256)))
        for name in ("build", ".git", ".cache", "vendor", "generated", "target", "dist"):
            (root / name).mkdir()
            (root / name / "ignored.q").write_text("not source text")
        (root / "old.o").write_bytes(b"discard")
        (root / "local.gen.q").write_text("not source text")
        destination = self.work / "shop-typed"
        result = self.command("explicit", root, "--observed", "--level=2", "--out", destination)
        self.assertEqual(result.stdout, b"")
        copied = sorted(str(item.relative_to(destination)) for item in destination.rglob("*") if item.is_file())
        self.assertEqual(copied, ["README.md", "assets/logo.png", "lib/helper.q", "main.q"])
        self.assertEqual((destination / "README.md").read_text(), "Shop\n")
        self.assertEqual((destination / "assets" / "logo.png").read_bytes(), bytes(range(256)))
        self.assertIn("double_it(x)", helper.read_text())
        self.assertIn("double_it(int x)", (destination / "lib/helper.q").read_text())
        self.assertEqual(stat.S_IMODE((destination / "lib/helper.q").stat().st_mode), 0o600)
        self.assertEqual(self.command("run", destination).stdout, b"42\n")

    def test_output_destination_cannot_replace_or_contain_input(self):
        root = self.project()
        existing = self.work / "other"
        existing.mkdir()
        marker = existing / "untouched"
        marker.write_text("original")
        self.command("explicit", root, "--out", existing, status=1)
        self.assertEqual(marker.read_text(), "original")
        self.command("explicit", root, "--out", root / "nested", status=1)
        self.assertFalse((root / "nested").exists())
        alias = self.work / "alias"
        alias.symlink_to(root, target_is_directory=True)
        self.command("explicit", root, "--out", alias / "nested", status=1)
        self.assertFalse((root / "nested").exists())
        self.command("explicit", root, "--out", self.work / "missing" / "child", status=1)
        self.assertFalse(list(self.work.rglob(".qs-explicit-*")))

    def test_bad_file_in_project_aborts_entire_plan(self):
        root = self.project()
        (root / "broken.q").write_text("x = }\n")
        path = root / "lib" / "helper.q"
        before = path.stat()
        out = self.work / "typed"
        for mode in (("--write",), ("--diff",), ("--out", out)):
            result = self.command("explicit", root, "--observed", *mode, status=1)
            self.assertIn(b"broken.q", result.stderr)
            self.assertEqual(result.stdout, b"")
            self.assertFalse(out.exists())
            self.assertEqual(before.st_ino, path.stat().st_ino)
            self.assertEqual(before.st_mtime_ns, path.stat().st_mtime_ns)
        self.assertFalse(list(self.work.rglob(".qs-explicit-*")))

    def test_no_partial_writes_for_read_only_or_shared_inode(self):
        root = self.project()
        earlier = root / "a.q"
        earlier.write_text("x = 7\nprint(x)\n")
        original = earlier.read_bytes()
        original_inode = earlier.stat().st_ino
        helper = root / "lib" / "helper.q"
        helper.chmod(0o444)
        result = self.command("explicit", root, "--observed", "--write", status=1)
        self.assertIn(b"cannot safely replace", result.stderr)
        self.assertEqual(earlier.read_bytes(), original)
        self.assertEqual(earlier.stat().st_ino, original_inode)
        helper.chmod(0o644)
        linked = self.work / "linked.q"
        os.link(helper, linked)
        self.command("explicit", root, "--observed", "--write", status=1)
        self.assertEqual(earlier.stat().st_ino, original_inode)
        self.assertEqual(linked.stat().st_ino, helper.stat().st_ino)
        self.assertFalse(list(self.work.rglob(".qs-explicit-*")))

    def test_links_outside_selection_are_never_written(self):
        root = self.project()
        outside = self.work / "outside"
        outside.mkdir()
        text = "x = 1\nprint(x)\n"
        other = outside / "one.q"
        other.write_text(text)
        linked = root / "alias.q"
        linked.symlink_to(other)
        (root / "stuff").symlink_to(outside, target_is_directory=True)
        self.command("explicit", root, "--observed", "--write")
        self.assertEqual(other.read_text(), text)
        self.assertTrue(linked.is_symlink())
        self.command("explicit", linked, "--write", status=1)
        self.command("explicit", root / "stuff" / "one.q", "--write", status=1)
        self.assertEqual(other.read_text(), text)

    def test_escaping_imports_are_not_resolved(self):
        root = self.project()
        outside = self.work / "outside.q"
        outside.write_text("n() { return 1 }\n")
        (root / "main.q").write_text('#import "../outside.q" as ext\nprint(ext.n())\n')
        self.command("explicit", root, "--write", status=1)
        (root / "external.q").symlink_to(outside)
        (root / "main.q").write_text('#import "external.q" as ext\nprint(ext.n())\n')
        self.command("explicit", root, "--write", status=1)
        self.assertEqual(outside.read_text(), "n() { return 1 }\n")

    def test_dependencies_and_generated_outputs_are_never_adopted(self):
        for path in ("vendor/pkg/lib.q", "target/generated.q", "release.gen.q", "build/main.q"):
            with self.subTest(path=path):
                source = self.work / path
                source.parent.mkdir(parents=True, exist_ok=True)
                source.write_text("x = 1\nprint(x)\n")
                self.command("explicit", source, "--write", status=1)
                self.assertEqual(source.read_text(), "x = 1\nprint(x)\n")

    def test_fifo_and_invalid_bytes(self):
        os.mkfifo(self.path)
        self.command("explicit", self.path, "--write", status=1)
        self.path.unlink()
        for data in (b"x = 1\x00print(x)\n", b"x = \xff\n"):
            self.source(data)
            result = self.command("explicit", "--write", status=1)
            self.assertEqual(result.stdout, b"")
            self.assertEqual(self.path.read_bytes(), data)

    def test_line_endings_comments_and_missing_final_newline(self):
        original = b"\t/* user block */\r\n\tvalue = 1 // retained\r\n\tprint(value)"
        self.source(original)
        preview = self.command("explicit", "--level=all").stdout
        self.assertIn(b"\t/* user block */\r\n", preview)
        self.assertIn(b"\tlet int value = 1 // retained\r\n", preview)
        self.assertTrue(preview.endswith(b"\tprint(value)"))
        self.assertNotIn(b"\n", preview.replace(b"\r\n", b""))
        diff = self.command("explicit", "--level=all", "--diff").stdout
        self.assertIn(b"\\ No newline at end of file", diff)
        self.command("check", "--patch", "--no-cache", stdin=diff)
        self.command("explicit", "--level=all", "--write")
        self.assertEqual(self.path.read_bytes(), preview)
        self.assertEqual(self.command("explicit", "--level=all").stdout, preview)

    def test_generated_notes_regenerated_without_touching_literal_or_block_comment(self):
        source = '''// @qs explicit 1 stale
/* user block
// @qs explicit 2 retained in comment
*/
v = """literal
// @qs explicit 3 retained in string
"""
print(v)
'''
        self.source(source)
        annotated = self.command("explicit", "--level=all").stdout
        self.assertNotIn(b"stale", annotated)
        self.assertIn(b"// @qs explicit 2 retained in comment", annotated)
        self.assertIn(b"// @qs explicit 3 retained in string", annotated)
        self.source(annotated)
        self.assertEqual(self.command("explicit", "--level=all").stdout, annotated)
        lower = self.command("explicit", "--level=1").stdout
        self.assertNotIn(b"@qs explicit 5", lower)
        self.assertIn(b"// @qs explicit 3 retained in string", lower)

    def test_no_program_execution_or_cache_write(self):
        self.source('print("executed")\nassert false\n')
        result = self.command("explicit", "--level=all")
        self.assertEqual(result.stdout.count(b"executed"), 1)
        self.assertFalse((self.work / "main").exists())
        self.assertFalse((self.work / "cache").exists())
        self.assertFalse((self.work / "state").exists())

    def test_warnings_are_diagnostics_and_werror_prevents_publication(self):
        source = "unused = 1\nprint(3)\n"
        self.source(source)
        result = self.command("explicit")
        self.assertIn(b"warning:", result.stderr)
        self.assertNotIn(b"warning:", result.stdout)
        result = self.command("explicit", "--write", "-Werror", status=1)
        self.assertIn(b"warnings treated as errors", result.stderr)
        self.assertIn(b"warning:", result.stderr)
        self.assertEqual(self.path.read_text(), source)

    def test_notebook_edit_is_limited_to_named_cells(self):
        path = self.work / "shop.q.md"
        source = f"""# Intro
{FENCE}q
text that is not a program
{FENCE}

{FENCE}q cell setup
value = 42
{FENCE}

Prose with café and 你好.
{FENCE}q cell display
print(value)
{FENCE}
"""
        path.write_text(source)
        result = self.command("explicit", path, "--level=bindings")
        self.assertEqual(result.stdout.decode(), source.replace("value = 42", "let int value = 42"))
        self.assertEqual(path.read_text(), source)
        self.command("explicit", path, "--level=bindings", "--write")
        self.assertEqual(path.read_bytes(), result.stdout)
        self.assertEqual(self.command("explicit", path, "--level=bindings", "--diff").stdout, b"")

    def test_duplicate_unclosed_and_incomplete_cells_rejected(self):
        path = self.work / "shop.q.md"
        for content in (
            f"{FENCE}q cell a\nx = 1\n",
            f"{FENCE}q cell 32\nx = 1\n{FENCE}\n",
            f"{FENCE}q cell a\nx = 1\n{FENCE}\n{FENCE}q cell a\nprint(x)\n{FENCE}\n",
            f"{FENCE}q cell a\nf()\n{FENCE}\n{FENCE}q cell b\n{{ return 1 }}\n{FENCE}\n",
            f"{FENCE}q cell a\nif true {{\n{FENCE}\n{FENCE}q cell b\nprint(1) }}\n{FENCE}\n",
        ):
            with self.subTest(content=content):
                path.write_text(content)
                result = self.command("explicit", path, "--write", status=1)
                self.assertEqual(result.stdout, b"")
                self.assertEqual(path.read_text(), content)

    def test_notebook_diagnostic_uses_original_file_cell_and_line(self):
        path = self.work / "report.q.md"
        path.write_text(f"Read me\n{FENCE}q cell calculate\nprint(missing)\n{FENCE}\n")
        result = self.command("explicit", path, status=1)
        self.assertIn(b"report.q.md:3:", result.stderr)
        self.assertIn(b"cell calculate", result.stderr)
        self.assertNotIn(b"report.q.md.q", result.stderr)

    def test_library_mode_keeps_export_signature_and_never_emits_binary(self):
        source = "int add_one(int x) { y = x; return y }\n"
        path = self.work / "lib.q"
        path.write_text(source)
        result = self.command("explicit", "--lib", "shared", "--level", "all")
        self.assertIn(b"int add_one(int x)", result.stdout)
        self.assertIn(b"exported", result.stdout)
        self.assertEqual(list(self.work.iterdir()), [path])
