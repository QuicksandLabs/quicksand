import json
import re

from support import CompilerCase


class PropertyPins(CompilerCase):
    def test_exact_text_and_packed_list_in_same_row(self):
        self.source("""test "examples" {
    property str name = text("a-z0-9._-", min_len=1, max_len=16)
    property list(int16) values
    property int n
    pin name="a-b_42", values=[-32768, 100, 32767], n=4242
    pin name="z9", values=[], n=-100
    sometimes(n == 4242 && name == "a-b_42" && values.len()==3)
    sometimes(n == -100 && name=="z9" && values.len()==0)
    if n == 4242 { assert values[0] == -32768 && values[1] == 100 && values[2] == 32767 }
}
""")
        result = self.command("test", "--cases=1", "--seed=0")
        self.assertIn(b"1 cases, 2 pinned", result.stdout)
        report = json.loads(self.command("cover", "--cases=2", "--format=json").stdout)
        self.assertEqual(report["cases"], 4)

    def test_code_units_and_non_bmp_characters(self):
        self.source("""test "encoding" {
    property utf8 narrow
    property utf16 wide
    pin narrow="Ω😀", wide="Ω😀"
    converted = utf8(wide)
    sometimes(narrow.len()==6 && wide.len()==3 && converted==narrow)
}
""")
        self.command("test", "--cases=4")
        data = json.loads(self.command("fuzz", "--cases=12", "--format=json").stdout)
        self.assertEqual(data["search"][0]["pinned"], 1)

    def test_pin_can_be_larger_than_generation_size(self):
        self.source("""test "size" (size=0) {
    property ascii s
    pin s = "fixed"
    sometimes(s == "fixed")
    sometimes(s == "")
}
""")
        self.command("test", "--cases=3")

    def test_dynamic_length_pin_is_checked_at_the_draw(self):
        self.source("""test "bounds" {
    property int n where 1 <= n <= 4
    property str s where s.len() == n
    pin n=2, s="long"
}
""")
        result = self.command("test", status=1)
        self.assertIn(b"pin rejected by constraint", result.stderr)

    def test_witness_uses_test_seed_and_distinguishes_generated_from_pinned_cases(self):
        self.source("""test "witness" {
    property int n
    pin n=731
    if n==731 { event "pinned" } else { event "generated" }
}
""")
        self.command("cover", "--cases=5", "--seed=42")
        query = "select outcome,witness from coverage where kind='event'"
        rows = json.loads(self.command("query", "--format=json", query).stdout)
        names = {row["outcome"]: row["witness"] for row in rows}
        self.assertIn("seed=42 pin=1", names["pinned"])
        self.assertIn("seed=42 attempt=1 cases=5", names["generated"])

    def test_shrinking_a_pinned_input_saves_a_normal_case(self):
        self.source("""test "failing" {
    property list(int) xs
    pin xs = [800, 2, 3]
    if xs.len() != 0 { assert xs[0] < 7 }
}
""")
        failure = self.command("test", status=1)
        self.assertIn(b"pinned case", failure.stderr)
        self.assertIn(b"xs = [7]", failure.stderr)
        token = re.search(rb"--replay ([a-f0-9]{64})", failure.stderr)[1].decode()
        replay = self.command("test", "--replay", token, status=1)
        self.assertIn(b"exact replay", replay.stderr)
        self.assertIn(b"xs = [7]", replay.stderr)

    def test_pins_reject_bad_literals_before_emitting_a_binary(self):
        for body, text in [
            ('property ascii x; pin x="é"', "literal is not valid"),
            ('property str x = text("a-z"); pin x="a1"', "outside the alphabet"),
            ('property str x where x.len() < 3; pin x="abc"', "length range"),
            ("property utf8 x; pin x=1", "literal"),
            ("property list(int) x; pin x=2", "literal list"),
            ("property list(int) x; pin x=[1+1]", "literal value"),
            ("property list(uint8) x; pin x=[256]", "does not fit"),
            ('property list(str) x; pin x=["a"]', "composite list"),
        ]:
            with self.subTest(body=body):
                self.reject('test "bad" { ' + body + ' }\nprint(1)', text)
