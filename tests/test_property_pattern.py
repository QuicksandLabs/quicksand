import json
import re

from support import CompilerCase


MAIL = r"[a-z]+@[a-z]+\.[a-z]{2,}"


class PropertyPattern(CompilerCase):
    def draws(self, regex, cases=40, seed=112):
        self.source('test "pattern" { property str s = matching(' + json.dumps(regex, ensure_ascii=False) +
                    '); print(s) }\n')
        out = self.command("test", "--seed", str(seed), "--cases", str(cases)).stdout.decode().splitlines()
        self.assertEqual(len(out), cases + 1)
        self.assertIn("PASS pattern", out[-1])
        return out[:-1]

    def test_email_strategy_generates_full_matches(self):
        values = self.draws(MAIL, 120)
        self.assertGreater(len(set(values)), 60)
        for value in values:
            self.assertIsNotNone(re.fullmatch(MAIL, value))
        self.assertEqual(values, self.draws(MAIL, 120))
        self.assertNotEqual(values, self.draws(MAIL, 120, 2026))

    def test_nested_alternatives_and_repetition(self):
        for pattern in (
            r"^(alpha|[0-9]{3}|(xy)?z)+\d$",
            r"^(red|blue)(-(x|y){2,4})?$",
            r"^a(b*|c?){0,3}(e|f){2,6}$",
            r"([a-z]|[h-p]|[m-u0-9]){8}",
            r"\w{6}|x\.\+\?",
            r"^(|blue)$",
            r"^(a?)*$",
            r"((|)*)+",
            r"",
            r"[Ω-ω😀-🙏]+",
        ):
            with self.subTest(pattern=pattern):
                for text in self.draws(pattern):
                    self.assertIsNotNone(re.fullmatch(pattern, text), repr(text))

    def test_posix_and_negative_character_classes(self):
        for value in self.draws("[[:digit:]]{3}[[:lower:]]{2}"):
            self.assertIsNotNone(re.fullmatch(r"[0-9]{3}[a-z]{2}", value))
        self.source(r'''test "classes" {
    property ascii c = matching("[^a-z]")
    property utf8 wide = matching("[^😀-🙏]{6}")
    assert c.len() == 1
    assert c[0] < 97 || c[0] > 122
    assert wide.len() >= 6
    assert utf8(utf16(wide)) == wide
}
''')
        self.command("fuzz", "--cases=256", "--seed=34")

    def test_supplementary_scalars_respect_encoding_and_lengths(self):
        self.source("""test "unicode" {
    property utf8 tiny = matching("[😀-🙏]{3}")
    property utf16 wide = matching("[😀-🙏]{3}")
    assert tiny.len() == 12
    assert wide.len() == 6
    assert utf8(utf16(tiny)) == tiny
    assert utf16(utf8(wide)) == wide
}
""")
        self.command("test", "--cases=100")
        self.command("cover", "--cases=90")
        self.command("fuzz", "--cases=250", "--seed=71")

    def test_shrunk_value_remains_a_match_and_replays(self):
        source = 'test "address" { property s = matching(' + json.dumps(MAIL) + '); assert s.len() < 6 }'
        self.source(source)
        failure = self.command("test", "--seed=44", status=1)
        token = re.search(rb"--replay ([a-f0-9]{64})", failure.stderr)[1].decode()
        replay = self.command("test", "--replay", token, status=1)
        self.assertIn(b"exact replay", replay.stderr)
        for result in (failure, replay):
            self.assertIn(b's = "a@a.aa"', result.stderr)
        self.source(source.replace("[a-z]", "[A-Z]"))
        edited = self.command("test", "--replay", token, status=1)
        self.assertIn(b"generator changed at choice 1", edited.stderr)

    def test_nested_optionals_cannot_overrun_the_choice_tape(self):
        self.source("""test "budget" (size=256) {
    property str s = matching("(((a?){0,1024}){0,1024}){0,1024}")
    assert s.len() <= 256
}
""")
        self.command("fuzz", "--cases=180", "--seed=123")

    def test_invalid_and_oversized_strategies_fail_during_checking(self):
        for expr, message in [
            ('matching(42)', "literal regular expression"),
            ('matching("x", "y")', "literal regular expression"),
            ('matching("[x-a]")', "invalid regular expression range"),
            ('matching("[abc")', "unclosed regular expression"),
            ('matching("(a)")', None),
            ('matching("a^b")', "anchors"),
            ('matching("(a{4096}){4096}")', "choice limit"),
            ('matching("\\\\1")', "backreferences"),
            ('matching("a{99,2}")', "repetition"),
        ]:
            with self.subTest(expr=expr):
                source = 'test "invalid" { property str s = ' + expr + '; assert s == s }\nprint(1)'
                if message is None:
                    self.source(source)
                    self.command("check")
                else:
                    self.reject(source, message)
        self.reject('test "ascii" { property ascii x = matching("😀") }\nprint(1)', "impossible character class")
