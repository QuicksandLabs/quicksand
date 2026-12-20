from support import CompilerCase


class SourceTests(CompilerCase):
    def test_direction_controls_require_escapes(self):
        for scalar in [0x61C, 0x200E, 0x200F, *range(0x202A, 0x202F), *range(0x2066, 0x206A)]:
            with self.subTest(scalar=scalar):
                value = chr(scalar)
                self.reject(f'print("é{value}")', ":1:9: error: bidirectional control")
                self.reject(f"// {value}\nprint(1)", "bidirectional control")
                self.output(f'print("\\u{{{scalar:X}}}")', value + "\n")

    def test_adjacent_scalars_and_embedded_zero(self):
        values = "".join(map(chr, [0x61B, 0x61D, 0x200D, 0x2010, 0x2029, 0x202F, 0x2065, 0x206A]))
        self.output(f'print("{values}\\0a")', values + "\0a\n")

    def test_bad_utf8_after_vectorized_run(self):
        for offset in [0, 31, 32, 33, 1022, 1023, 1024, 1025, 1039, 1054, 1055]:
            with self.subTest(offset=offset):
                start = b" " * offset + 'print("é")\r\nprint("🧪'.encode()
                self.reject(start + b'\xff")', ":2:9: error: invalid UTF-8")
                self.reject(b" " * offset + b"\0" + b" " * 1050, f":1:{offset + 1}: error: NUL")
                self.reject(b" " * offset + b"\r" + b" " * 1050, f":1:{offset + 1}: error: expected LF")

    def test_names_sharing_bytes_and_keyword_prefixes(self):
        names = ["inbox", "out", "s", "f", "fo", "or", "ive", "pre", "quire", "elseif",
                 "a000b", "a111b", "a222b", "a333b", "i", "divisor", "lev", "et"]
        lines = [f"{name} = {i}" for i, name in enumerate(names)]
        lines += ["print(" + ", ".join(names) + ")"]
        self.output("\n".join(lines), " ".join(map(str, range(len(names)))) + "\n")

    def test_long_repeated_names_across_token_reallocation(self):
        names = [f"f{n:05d}a" for n in range(320)]
        source = [f"{name}(int x) {{ return x + {n} }}" for n, name in enumerate(names)]
        source.append("x = 0")
        source += [f"x = {name}(x)" for name in names]
        source.append("print(x)")
        self.output("\n".join(source), "51040\n")
