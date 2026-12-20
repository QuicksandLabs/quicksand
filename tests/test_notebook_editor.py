import os
import stat

from test_notebook import FENCE, SAMPLE, NotebookCase, cell


def output_lines(output):
    return [line.rsplit(b"notebook> ", 1)[-1] for line in output.splitlines()]


class NotebookEditor(NotebookCase):
    def editor(self, commands, status=0):
        return self.command("notebook", self.path, "--interactive", stdin=commands.encode(), status=status)

    def test_open_show_and_quit_do_not_execute(self):
        self.source(cell("code", 'panic("never")'))
        result = self.editor("show code\nquit\n")
        self.assertIn(b"Notebook plan", result.stdout)
        self.assertIn(b'panic("never")', result.stdout)
        self.assertNotIn(b"panic at line", result.stderr)
        self.assertNotIn(b"never", self.editor("quit\n").stdout)
        self.assertEqual(list(self.work.iterdir()), [self.path])

    def test_run_requires_capabilities_and_current_plan(self):
        result = self.editor("plan display\nrun\nquit\n", status=1)
        self.assertEqual(result.stdout.count(b"Notebook plan"), 2)
        self.assertIn(b"--allow io.write", result.stderr)
        self.assertNotIn(b"42", output_lines(result.stdout))
        result = self.editor("plan display\nrun io.write\nquit\n")
        self.assertIn(b"42", output_lines(result.stdout))
        self.assertNotIn(b"PASS works", result.stdout)
        result = self.editor("run io.write\nquit\n")
        self.assertIn(b"PASS works", result.stdout)
        self.assertIn(b"42", output_lines(result.stdout))
        result = self.editor("restart\nrun io.write\nquit\n", status=1)
        self.assertIn(b"Previous outputs are stale", result.stdout)
        self.assertIn(b"review a plan", result.stderr)
        self.assertNotIn(b"42", output_lines(result.stdout))

    def test_checked_edit_preserves_prose_permissions_and_newlines(self):
        original = SAMPLE.replace("\n", "\r\n")
        self.source(original)
        self.path.chmod(0o640)
        edited = self.editor("edit values\nvalue = double_it(20)\n.\nplan display\nrun io.write\nquit\n")
        self.assertIn(b"Saved", edited.stdout)
        self.assertIn(b"40", output_lines(edited.stdout))
        self.assertEqual(self.path.read_bytes(), original.replace("value=double_it(21)", "value = double_it(20)").encode())
        self.assertEqual(stat.S_IMODE(self.path.stat().st_mode), 0o640)
        self.assertFalse(list(self.work.glob(".qs-*")))

    def test_invalid_replacement_preserves_original_bytes_and_inode(self):
        before = self.path.stat()
        for body in ["print(missing)\n.", "print(41)", "if true {\n.", f"{FENCE}\n{FENCE}q cell hidden\nprint(99)\n."]:
            with self.subTest(body=body):
                result = self.editor(f"edit display\n{body}\n", status=1)
                self.assertIn(b"error", result.stderr)
                self.assertEqual(self.path.read_text(), SAMPLE)
                self.assertEqual(self.path.stat().st_ino, before.st_ino)
                self.assertFalse(list(self.work.glob(".qs-*")))

    def test_edit_can_repair_invalid_code_without_executing(self):
        self.source(cell("broken", "print(missing)"))
        result = self.editor("edit broken\nprint(93)\n.\nquit\n")
        self.assertIn(b"Saved", result.stdout)
        self.assertNotIn(b"93", output_lines(result.stdout))
        self.assertEqual(self.command("run", self.path).stdout, b"93\n")

    def test_editor_rejects_links_and_unknown_commands(self):
        linked = self.work / "linked.q.md"
        os.link(self.path, linked)
        self.editor("edit display\nprint(4)\n.\nquit\n", status=1)
        self.assertEqual(self.path.read_bytes(), linked.read_bytes())
        self.assertEqual(self.path.read_text(), SAMPLE)
        self.editor("delete all\nquit\n", status=1)
        self.editor("show unknown\nquit\n", status=1)
        self.editor("edit .\nquit\n", status=1)
