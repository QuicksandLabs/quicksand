from support import CompilerCase


class StaticIntegerParse(CompilerCase):
    def test_successful_constant_parsing_does_not_link_the_parser(self):
        self.output('''
int8 x = int8.parse("-128")
uint64 y = uint64.parse("+18446744073709551615")
print(x, y)
''', "-128 18446744073709551615\n")
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertNotIn(b"rt_parse_int", listing)
        self.assertNotIn(b"rt_startup", listing)

    def test_constant_parse_and_exit_needs_no_runtime_helper(self):
        self.source('main() { return int.parse("42") }')
        self.command("run", status=42)
        listing = self.command("build", "--asm", "--no-cache").stdout
        self.assertFalse(any(line.startswith(b"rt_") for line in listing.splitlines()), listing)

    def test_nonconstant_and_failed_parses_keep_their_observable_results(self):
        self.source('print(int16.parse(read_line(stdin)))')
        self.assertEqual(self.command("run", stdin=b"-32768\r\n").stdout, b"-32768\n")
        for type_name, value in [("int8", "128"), ("uint8", "-0"), ("int", "２"), ("int", "+")]:
            with self.subTest(type=type_name, value=value):
                self.fails(f'print({type_name}.parse("{value}"))', "InvalidInteger", "err")
