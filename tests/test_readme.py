import re

from support import CompilerCase, ROOT


class ReadmeTests(CompilerCase):
    def test_intro_compiles_runs_and_is_formatted(self):
        readme = (ROOT / "README.md").read_text()
        programs = re.findall(r"^```q\n(.*?)^```$", readme, re.M | re.S)
        self.assertEqual(len(programs), 1)
        program = programs[0]
        expected = (
            b"Hello, world!\n5\n[-4, 12]\n20\n-4\n0\n1 5\n21\n"
            b"5250ms\n131072\n2\nempty\nzero divisor\nIntegerOverflow\n0 7\n194\n"
        )
        self.source(program)
        self.command("fmt", "--check")
        for flags in (("-j1", "--no-cache"), (), ()):
            with self.subTest(flags=flags):
                self.assertEqual(self.command("run", "-Werror", *flags).stdout, expected)
        result = self.command("test", "-Werror")
        self.assertIn(b"PASS highest roll\n", result.stdout)
