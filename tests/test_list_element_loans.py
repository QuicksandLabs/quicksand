from support import CompilerCase


class ListElementLoans(CompilerCase):
    def test_replacement_or_rebinding_cannot_invalidate_live_loan(self):
        for statement in ('xs[i]=read_line(stdin)', 'xs=[read_line(stdin)]'):
            self.source(f"""
noinline conflict(int i) {{
    xs=[read_line(stdin),read_line(stdin)]
    before=xs[i]
    {statement}
    print(before)
}}
conflict(0)
""")
            self.assertIn(b"borrowed list element may outlive its source",
                          self.command("check",status=1).stderr)
        self.source("""
noinline conflict() {
    xs=[[1,2],[3]]
    before=xs[0]
    xs[0]=[4]
    print(before.len())
}
conflict()
""")
        self.assertIn(b"borrowed list element may outlive its source",
                      self.command("check",status=1).stderr)

    def test_distinct_positions_and_explicit_copy_are_valid(self):
        self.source("""
noinline other() {
    xs=[read_line(stdin),read_line(stdin)]
    before=xs[0]
    xs[1]=read_line(stdin)
    print(before,xs[1])
}
noinline independent(int i) {
    xs=[read_line(stdin),read_line(stdin)]
    before=copy(xs[i])
    xs[i]=read_line(stdin)
    print(before,xs[i])
}
other()
independent(0)
""")
        self.assertEqual(self.command("run",stdin=b"a\nb\nc\nd\ne\nf\n").stdout,b"a c\nd f\n")

    def test_conflicting_branch_and_reordered_positions(self):
        self.source("""
noinline conflict(bool replace) {
    xs=[read_line(stdin),read_line(stdin)]
    before=xs[0]
    if replace { xs[0]=read_line(stdin) }
    print(before)
}
conflict(true)
""")
        self.assertIn(b"borrowed list element may outlive its source",
                      self.command("check",status=1).stderr)
        self.source("""
noinline conflict() {
    xs=[read_line(stdin),read_line(stdin)]
    before=xs[0]
    xs.reverse()
    xs[1]=read_line(stdin)
    print(before)
}
conflict()
""")
        self.assertIn(b"borrowed list element may outlive its source",
                      self.command("check",status=1).stderr)

    def test_loan_aliases_and_disjoint_control_paths(self):
        for source in ("""
noinline conflict() {
    xs=[read_line(stdin),read_line(stdin)]
    ys=xs
    before=xs[0]
    ys[0]=read_line(stdin)
    print(before)
}
conflict()
""", """
noinline conflict() {
    xs=[read_line(stdin),read_line(stdin)]
    before=xs[0]
    saved=before
    xs[0]=read_line(stdin)
    print(saved)
}
conflict()
"""):
            self.source(source)
            self.assertIn(b"borrowed list element may outlive its source",
                          self.command("check",status=1).stderr)
        self.source("""
noinline independent(bool change) {
    xs=[read_line(stdin),read_line(stdin)]
    before=xs[0]
    if change { xs[0]=read_line(stdin) }
    else { print(before) }
}
independent(false)
independent(true)
""")
        self.assertEqual(self.command("run",stdin=b"a\nb\nc\nd\ne\n").stdout,b"a\n")

    def test_nested_read_and_string_view_inherit_the_outer_loan(self):
        for source in ("""
noinline conflict() {
    xs=[[read_line(stdin)],[read_line(stdin)]]
    before=xs[0][0]
    xs[0]=[read_line(stdin)]
    print(before)
}
conflict()
""", """
noinline conflict() {
    xs=[read_line(stdin),read_line(stdin)]
    before=xs[0][:1]
    xs[0]=read_line(stdin)
    print(before)
}
conflict()
"""):
            self.source(source)
            self.assertIn(b"borrowed list element may outlive its source",
                          self.command("check",status=1).stderr)

    def test_replacement_after_last_read_is_valid(self):
        self.source("""
noinline independent() {
    xs=[read_line(stdin),read_line(stdin)]
    before=xs[0]
    print(before)
    xs[0]=read_line(stdin)
    print(xs[0])
}
independent()
""")
        self.assertEqual(self.command("run",stdin=b"a\nb\nc\n").stdout,b"a\nc\n")

    def test_clear_and_discarded_removal_invalidate_element_loan(self):
        for change in ('xs.clear()', '_=xs.remove(0)', 'xs.remove(0)', '_=xs.pop()'):
            self.source(f"""
noinline conflict() {{
    xs=[read_line(stdin)]
    before=xs[0]
    {change}
    print(before)
}}
conflict()
""")
            self.assertIn(b"borrowed list element may outlive its source",
                          self.command("check",status=1).stderr)

    def test_proved_positions_shift_after_insertion_and_removal(self):
        self.source("""
noinline other() {
    xs=[read_line(stdin),read_line(stdin)]
    before=xs[1]
    xs.insert(0,read_line(stdin))
    _=xs.remove(1)
    xs[0]=read_line(stdin)
    print(before,xs[1])
}
other()
""")
        self.assertEqual(self.command("run",stdin=b"a\nb\nc\nd\n").stdout,b"b b\n")

    def test_named_removed_owner_cannot_be_rebound_while_loan_live(self):
        self.source("""
noinline conflict() {
    xs=[read_line(stdin),read_line(stdin)]
    before=xs[0]
    removed=xs.remove(0)
    removed=read_line(stdin)
    print(before)
}
conflict()
""")
        self.assertIn(b"borrowed list element may outlive its source",
                      self.command("check",status=1).stderr)

    def test_removed_owner_survives_its_last_explicit_read(self):
        self.source("""
noinline preserve(int index) {
    xs=[read_line(stdin),read_line(stdin)]
    before=xs[0]
    removed=xs.remove(index)
    print(removed.len())
    print(before)
}
preserve(0)
preserve(1)
""")
        self.assertEqual(self.command("run",stdin=b"a\nbb\nccc\ndddd\n").stdout,b"1\na\n4\nccc\n")

    def test_removed_owner_cannot_escape_scope(self):
        self.source("""
noinline conflict(bool remove) {
    xs=[read_line(stdin),read_line(stdin)]
    before=xs[0]
    if remove {
        removed=xs.remove(0)
        print(removed)
    }
    print(before)
}
conflict(true)
""")
        self.assertIn(b"borrowed list element may outlive its source",
                      self.command("check",status=1).stderr)

    def test_removed_result_can_replace_the_borrowing_binding(self):
        self.source("""
noinline consume() {
    xs=[read_line(stdin),read_line(stdin)]
    before=xs[0]
    before=xs.remove(0)
    print(before)
    before=read_line(stdin)
    print(before)
}
consume()
""")
        self.assertEqual(self.command("run",stdin=b"a\nb\nc\n").stdout,b"a\nc\n")

    def test_temporary_removed_owner_ends_with_its_statement(self):
        for use in ('print(xs.remove(0))', 'size=xs.remove(0).len()'):
            self.source(f"""
noinline conflict() {{
    xs=[read_line(stdin),read_line(stdin)]
    before=xs[0]
    {use}
    print(before)
}}
conflict()
""")
            self.assertIn(b"borrowed list element may outlive its source",
                          self.command("check",status=1).stderr)

    def test_temporary_removed_owner_lives_through_same_statement(self):
        self.source("""
noinline preserve() {
    xs=[read_line(stdin),read_line(stdin)]
    before=xs[0]
    print(xs.remove(0),before)
}
preserve()
""")
        self.assertEqual(self.command("run",stdin=b"a\nb\n").stdout,b"a a\n")
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertIn(b"<rt_remove_header_list>",asm)
        self.assertNotIn(b"<rt_get>",asm)
        self.assertNotIn(b"<rt_remove>",asm)
        for use, expected in (("xs.remove(0)[:1]",b"a abc\n"), ("copy(xs.remove(0))",b"abc abc\n")):
            self.source(f"""
noinline preserve() {{
    xs=[read_line(stdin),read_line(stdin)]
    before=xs[0]
    print({use},before)
}}
preserve()
""")
            self.assertEqual(self.command("run",stdin=b"abc\nb\n").stdout,expected)
        self.source("""
noinline preserve() {
    xs=[read_line(stdin),read_line(stdin)]
    before=xs[0]
    print(xs.remove(1))
    print(before)
}
preserve()
""")
        self.assertEqual(self.command("run",stdin=b"a\nb\n").stdout,b"b\na\n")
