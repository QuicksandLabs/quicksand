import random

from support import CompilerCase


def encoded(value, step):
    if step < 0:
        value = value[::-1]
    raw = ("." * (abs(step) - 1)).join(value)
    text = '"' + raw.replace("\0", "\\0") + '"'
    return text if step == 1 else f"{text}[::{step}]"


class SearchTests(CompilerCase):
    def test_substrings_in_strided_views(self):
        rng = random.Random(96257)
        for trial in range(48):
            alphabet = "abc\0"[:1 + trial % 4]
            length = rng.randint(0, 260)
            text = "".join(rng.choices(alphabet, k=length))
            if trial % 3:
                start = rng.randint(0, length)
                needle = text[start:start + rng.randint(1, 100)] or "x"
            else:
                needle = "".join(rng.choices(alphabet, k=rng.randint(1, 80)))
            replacement = "".join(rng.choices(alphabet, k=rng.randint(0, 11)))
            stride = lambda: rng.choice([-2, -1, 1, 2])
            limit = rng.randint(-1, 15)
            with self.subTest(trial=trial):
                self.output(f"""
text = {encoded(text, stride())}
needle = {encoded(needle, stride())}
replacement = {encoded(replacement, stride())}
print(text.index(needle) ?? -1, text.count(needle), needle in text)
print(text.startswith(needle), text.endswith(needle), text < needle)
print(text.split(needle, {limit}).join("|"))
print(text.replace(needle, replacement))
""", f"{text.find(needle)} {text.count(needle)} {needle in text}\n".lower() +
                f"{text.startswith(needle)} {text.endswith(needle)} {text < needle}\n".lower() +
                "|".join(text.split(needle, limit)) + "\n" + text.replace(needle, replacement) + "\n")

    def test_large_periodic_miss(self):
        text = "ab" * 200000
        needle = "ab" * 5000 + "aab"
        self.output(f'x = "{text}"\ny = "{needle}"\nprint(x.count(y), x.index(y) ?? -1, y in x)', "0 -1 false\n")

    def test_empty_and_edge_matches(self):
        self.output(r'''print("".index(""), "".count(""), "" in "", "abc".count(""))
print("ababa".replace("aba", "x"), "aaaa".replace("aa", "").len())
print("".replace("abc", "x").len(), "".split("x").len())
print("ababa".split("aba").join("/"), "abab".split("ab").join("/"))
''', "0 1 true 4\nxba 0\n0 1\n/ba //\n")
        self.fails('print("x".replace("", "a"))', "EmptySeparator", "err")

    def test_validation_near_vector_tails(self):
        for length in [0, 15, 16, 31, 32, 33, 62, 63, 64, 65, 127]:
            with self.subTest(length=length):
                prefix = "a" * length
                self.output(f'print(utf8("{prefix}🧪").len())', f"{length + 4}\n")
                self.fails(f'print(utf8("{prefix}\\xf0\\x9f\\xa7"))', "InvalidEncoding", "err")
                self.fails(f'print(ascii("{prefix}🧪"))', "InvalidEncoding", "err")
