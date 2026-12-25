from support import CompilerCase


class PrincipalInference(CompilerCase):
    def report(self, source, name, status=0):
        self.source(source)
        return self.command("lower", "--principal", name, status=status)

    def solved(self, source, output):
        """Every result is inferred, and gives the program the checker alone builds."""
        self.source(source)
        self.assertEqual(self.command("run", "--require-algebraic-result").stdout.decode(), output)
        self.command("build", "--no-type-seed", "--no-cache")
        reference = (self.work / "main").read_bytes()
        self.command("build", "--require-algebraic-result", "--no-cache")
        self.assertEqual(reference, (self.work / "main").read_bytes())

    TASKS = """
struct Bad { int code }
noinline work(int n) {
    if n > 3 { return err(Bad(n)) }
    return n
}
leave(int n) {
    spawn work(n)
    return n
}
held(int n) {
    h = spawn work(n)
    return await h
}
scoped(int n) {
    apply (sched=Scheduler()) { leave(n) }
    return n
}
joined(int n) {
    t = thread.start(work, n)
    return thread.join(t)
}
grouped(int n) {
    thread.scope { thread.start(work, n) }
    return n
}
"""

    def test_dependent_methods_refinement_cast_and_text_join_results(self):
        source = """
generic T, N
struct Packet {
    T xs[N]
    size() { return N }
    write(T value) { xs[N-1] = value }
    last() { return xs[N-1] }
}
generic T, N
inspect(Packet(T,N) p) { return p.last(),p.size() }
mutate(Packet(int,3) p) { p.write(9); return p.last() }
type Name = str where self.len() > 0 && self.len() <= 8
greet(Name n) { return f"<{n.upper()}> {n.len()} " + n + "!" }
read(str s) { return (Name)s }
length(str s) { return f"label={s}".len() }
widen(str s) { return utf16(f"label={s}") }
union Choice { A(); B(int value) }
tag(Choice c) { return c.tag() }
print(inspect(Packet([1,2])),inspect(Packet([3,4,5])),mutate(Packet([1,2,3])))
print(greet("ana"),read("bee"),length("xyz"),tag(B(7)),widen("xyz"))
match read("") {ok(v)=>print(v) panic(InvariantFailed _)=>print("empty refused")}
"""
        self.source(source)
        expected = b"(2, 2) (5, 3) 9\n<ANA> 3 ana! bee 9 1 label=xyz\nempty refused\n"
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,expected)
        report = self.command("check","--require-algebraic-result","--inference-all").stdout
        for result in (b"inspect: algebraic result (int, int)",b"mutate: algebraic result int",
                       b"greet: algebraic result str",b"read: algebraic result Name",
                       b"length: algebraic result int",b"tag: algebraic result uint8",b"widen: algebraic result utf16"):
            self.assertIn(result,report)
        self.command("build","--no-type-seed","--no-cache")
        old=(self.work/"main").read_bytes()
        self.command("build","--require-algebraic-result","--no-cache")
        self.assertEqual((self.work/"main").read_bytes(),old)
        prefix=source.split("generic T, N\ninspect",1)[0]
        self.source(prefix + 'bad(){p=Packet([1,2]);p.write("wrong")}\nbad()')
        self.command("check","--require-algebraic-result",status=1)
        self.source(prefix + 'bad(){let p=Packet([1,2]);p.write(3)}\nbad()')
        self.command("check","--require-algebraic-result",status=1)

    def test_methods_of_constructed_generic_values_keep_exact_storage(self):
        source = """
generic T
class Deque {
    list(T) values
    int capacity
    Deque(int capacity = 0) { values = []; this.capacity = capacity }
    push(T item) { values.append(item) }
    pop() { return values.pop() }
}
generic T, N
class Buffer {
    T cells[N]
    Buffer(T values[N]) { cells = values }
    size() { return N }
    put(T values[N]) { cells = values }
}
"""
        self.source(source + """
q = Deque(capacity=4)
q.push(12)
q.push(5)
p = q.pop()
s = Deque()
s.push("ok")
a = Buffer([2, 4])
b = Buffer(uint8,3)([1, 2, 3])
b.put([9, 8, 7])
print(q.values, p, q.capacity, s.values)
print(a.size(), a.cells, b.size(), b.cells)
""")
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,
                         b"[12] 5 4 [ok]\n2 [2, 4] 3 [9, 8, 7]\n")
        report = self.command("check","--require-algebraic-result","--inference-all").stdout
        for result in (b"push: algebraic result void",b"pop: algebraic result int",
                       b"size: algebraic result int",b"put: algebraic result void"):
            self.assertIn(result,report)
        self.command("build","--no-type-seed","--no-cache")
        old = (self.work/"main").read_bytes()
        self.command("build","--require-algebraic-result","--no-cache")
        self.assertEqual((self.work/"main").read_bytes(),old)
        for bad in ('q=Deque(int)();q.push("wrong")',
                    'b=Buffer(int,2)([1,2]);b.put([3,4,5])',
                    'let b=Buffer([1,2]);b.put([3,4])'):
            self.source(source + "bad(){"+bad+"}\nbad()")
            self.command("check","--require-algebraic-result",status=1)

    def test_read_join_of_identically_laid_out_text_piece_alternatives(self):
        self.source("""
noinline choose(tainted str a,str b,bool left) {
    if left {return a.split(",")}
    return b.split(",")
}
noinline measure(tainted str a,str b,bool left) {
    p=choose(a,b,left)
    print(p[0],p.join("|"))
    return p.len()
}
print(measure(read_line(stdin),"x,y",true))
print(measure("abc,def","x,y",false))
""")
        self.assertEqual(self.command("run","--require-algebraic-result",stdin=b"abc,def\n").stdout,
                         b"abc abc|def\n2\nx x|y\n2\n")
        report=self.command("check","--require-algebraic-result","--inference-all").stdout
        self.assertIn(b"measure: algebraic result tainted int",report)
        self.assertIn(b"choose: algebraic result tainted list(str_view)",report)
        self.source(r"""
noinline choose(tainted utf16 a,utf16 b,bool left) {
    if left {return a[1:].lines()}
    return b[1:].lines()
}
noinline relay(tainted utf16 a,utf16 b,bool left) {return choose(a,b,left)}
run() {
    a=utf16(read_line(stdin))+utf16("\nβ")
    b=utf16("yq\nrs")
    p=relay(a,b,true)
    q=relay(a,b,false)
    print(p[0],p[1],q[0],q[1],p.len(),q.len())
}
run()
""")
        self.assertEqual(self.command("run","--require-algebraic-result",stdin=b"xabc\n").stdout,
                         "abc β q rs 2 2\n".encode())
        self.assertIn(b"run: algebraic result void",
                      self.command("check","--require-algebraic-result","--inference-all").stdout)

    def test_nominal_interface_members_and_declaration_constraints(self):
        source = """
explicit interface Account { bool withdraw(int n) }
sealed interface Tagged { int id }
class Savings implements Account, Tagged {
    int id
    bool withdraw(int n) { return n > 0 }
}
class Inventory { int id; bool withdraw(int n) { return true } }
generic T
class Item implements Tagged { int id; T value }
pay(Account x) { return x.withdraw(8) }
identify(Tagged t) { return t.id }
ignore(Account x) { return 7 }
"""
        self.source(source + """
print(pay(Savings(3)), identify(Savings(9)), ignore(Savings(0)))
print(identify(Item(1,"a")),identify(Item(2,3)))
""")
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,
                         b"true 9 7\n1 2\n")
        report=self.command("check","--require-algebraic-result","--inference-all").stdout
        for result in (b"pay: algebraic result bool",b"identify: algebraic result int",
                       b"ignore: algebraic result int"):
            self.assertIn(result,report)
        self.assertIn(b"<: Account",self.command("lower","--principal","pay").stdout)
        self.assertIn(b"<: Tagged",self.command("lower","--principal","identify").stdout)
        self.command("build","--no-type-seed","--no-cache")
        old=(self.work/"main").read_bytes()
        self.command("build","--require-algebraic-result","--no-cache")
        self.assertEqual((self.work/"main").read_bytes(),old)
        for expression, rule in (("pay(Inventory(3))","Account"),
                                 ("identify(Inventory(3))","Tagged"),
                                 ("ignore(Inventory(3))","Account")):
            self.source(source+"print("+expression+")")
            self.assertIn(("must declare implements "+rule).encode(),
                          self.command("check","--require-algebraic-result",status=1).stderr)
        (self.work/"types.q").write_text("sealed interface Closed { int id }\n")
        self.source('#from "types.q" import Closed\nclass External implements Closed { int id }\nprint(0)')
        self.assertIn(b"only be implemented in its declaring file",
                      self.command("check","--require-algebraic-result",status=1).stderr)

    def test_ordinary_chaos_preserves_exact_unreachable_branch_inference(self):
        source = """
faulty() {
    if chaos("special fault",1) { panic("fault handler marker") }
    return 31
}
choose() {
    if chaos("other fault",0.5) { return "not an integer" }
    else { return 42 }
}
print(faulty(),choose())
"""
        self.source(source)
        self.assertEqual(self.command("run", "--require-algebraic-result").stdout,b"31 42\n")
        self.command("build", "--require-algebraic-result", "--no-cache")
        image = (self.work / "main").read_bytes()
        self.assertNotIn(b"special fault", image)
        self.assertNotIn(b"fault handler marker", image)
        self.assertNotIn(b"other fault", image)
        self.assertNotIn(b"not an integer", image)
        self.assertNotIn(b"outcomes panic", self.report(source,"faulty").stdout)
        self.assertIn(b"fault probability",self.report('bad() { return chaos("bad",2) }',"bad",1).stderr)
        self.source('chaos(str label,int n) { return true }\nchoose() { if chaos("x",1) { return 7 } return 8 }\nprint(choose())')
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"7\n")

    def test_literal_and_empty_spreads_into_known_typed_rest(self):
        source = """
generic T
show(T ...xs) { print(xs) }
generic T
prefixed(int prefix, T ...xs) { print(prefix,xs) }
work() heap(0,static) {
    show(...[1,2])
    show(3,...[4,5])
    show(...[],7)
    prefixed(8,...[],9)
    prefixed(10,...[11,12])
}
work()
"""
        self.source(source)
        self.assertEqual(self.command("run", "--require-algebraic-result").stdout,
                         b"[1, 2]\n[3, 4, 5]\n[7]\n8 [9]\n10 [11, 12]\n")
        self.command("build", "--no-type-seed", "--no-cache")
        original = (self.work / "main").read_bytes()
        self.command("build", "--require-algebraic-result", "--no-cache")
        self.assertEqual(original, (self.work / "main").read_bytes())

    def test_generic_constructor_result_binds_explicit_types_and_sizes(self):
        source = """
generic T
class Item {
    T value
    Item(T x) { value=x }
    T item() { return value }
}
make(int n) { return Item(n) }
tiny() { return Item(int8)(5) }
generic T
explicit_item(T x) { return Item(T)(x) }
generic T
class Items {
    list(T) values
    int capacity
    Items(int capacity=0) { values=[]; this.capacity=capacity }
}
make_many(int n) { return Items(int8)(n) }
generic N
class Packet {
    int xs[N]
    Packet(int a[N]) { this.xs=a }
}
pack(int a[3]) { return Packet(3)(a) }
reset(list(int) values) { values=[]; return values.len() }
print(make(3).item(),tiny().item(),make_many(12).capacity)
print(explicit_item("hi").item(), pack([1,2,3]).xs[1], reset([1,2]))
"""
        self.source(source)
        self.assertEqual(self.command("run", "--require-algebraic-result").stdout,
                         b"3 5 12\nhi 2 0\n")
        self.command("build", "--no-type-seed", "--no-cache")
        reference = (self.work / "main").read_bytes()
        self.command("build", "--require-algebraic-result", "--no-cache")
        self.assertEqual(reference, (self.work / "main").read_bytes())
        for name, shape in (("tiny", b"Item(int8)"), ("make_many", b"Items(int8)"), ("pack", b"Packet(3)")):
            self.assertIn(shape, self.report(source, name).stdout)
        invalid = source.split("make(int n)")[0] + "bad() { return Item(int8)(130) }"
        error = self.report(invalid, "bad", 1).stderr
        self.assertIn(b"literal does not fit int8", error)

    def test_custom_constructor_calls_constrain_fields_defaults_and_outcomes(self):
        source = """
class Pair {
    list(int) xs
    int count
    Pair(int n, int extra=1) {
        xs = [n]
        if n < 0 { err("negative") }
        if n == 0 { count = 1; return }
        this.xs.append(n + extra)
        this.count = xs.len()
    }
}
produce(int n) { return Pair(extra=3,n=n) }
fallback(int n) {
    match produce(n) { ok(v) => return v.count err(_) => return -1 }
}
print(produce(0),produce(5),fallback(-5),fallback(9))
"""
        self.source(source)
        self.assertEqual(self.command("run", "--require-algebraic-result").stdout,
                         b"Pair(xs=[0], count=1) Pair(xs=[5, 8], count=2) -1 2\n")
        self.command("build", "--no-type-seed", "--no-cache")
        reference = (self.work / "main").read_bytes()
        self.command("build", "--require-algebraic-result", "--no-cache")
        self.assertEqual(reference, (self.work / "main").read_bytes())
        self.assertIn(b"Pair", self.report(source, "produce").stdout)
        (self.work / "types.q").write_text("""
class Secret {
    str _name
    private Secret(str name) { _name = name }
    get name() { return _name }
}
create(str name) { return Secret(name) }
""")
        self.source('#import "types.q" as t\np=t.create("abc")\nprint(p.name)')
        self.assertEqual(self.command("run", "--require-algebraic-result").stdout, b"abc\n")
        self.source('#import "types.q" as t\nprint(t.Secret("abc"))')
        self.assertIn(b"private constructor", self.command("check", "--require-algebraic-result", status=1).stderr)

    def test_metered_label_blocks_and_nominal_tail_methods(self):
        source = """
run() {
    apply (budget = Fuel(4)) {
again:
        print(1)
        goto [again,stop][0]
stop:
        return
    }
}
dataclass X {
    int x
    y(int n) { return x+n }
    go(int n) { become this.y(n) }
}
match run() { err(OverBudget e) => print(e) }
a = X(4)
print(a.go(10))
"""
        self.source(source)
        self.assertEqual(self.command("run", "--require-algebraic-result").stdout,
                         b"1\n1\nOverBudget\n14\n")
        self.command("build", "--no-type-seed", "--no-cache")
        reference = (self.work / "main").read_bytes()
        self.command("build", "--require-algebraic-result", "--no-cache")
        self.assertEqual(reference, (self.work / "main").read_bytes())
        report = self.report(source, "run").stdout
        self.assertIn(b"OverBudget", report)

    def test_goto_selectors_and_label_flow_have_algebraic_constraints(self):
        source = """
generic T
pick(T n) {
    goto [one,two][n]
one: return 11
two: return 22
}
choose(int n) {
    if n >= 0 && n < 3 {
        goto [first, middle, last][n]
    }
    return 0
first: return 11
middle: return 22
last: return 33
}
back(int n) {
    total=0
again:
    if n <= 0 { goto done }
    total += n
    n--
    goto again
done:
    return total
}
int64 union Op { Add() = -23; Sub() = 0; End() = 9223372036854775807 }
step(Op op, int value) {
    goto [add, sub, stop][op]
add: return value + 1
sub: return value - 1
stop: return value
}
print(pick((uint64)1),choose(-1),choose(2),back(4))
match pick(3) {ok(v)=>print(v) panic(e)=>print(e)}
print(step(Add(),5),step(Sub(),7),step(End(),99))
"""
        self.source(source)
        expected = b"22 0 33 10\nOutOfBounds\n6 6 99\n"
        self.assertEqual(self.command("run", "--require-algebraic-result").stdout, expected)
        self.command("build", "--no-type-seed", "--no-cache")
        reference = (self.work / "main").read_bytes()
        self.command("build", "--require-algebraic-result", "--no-cache")
        self.assertEqual(reference, (self.work / "main").read_bytes())
        self.assertIn(b"goto selector", self.report(source, "pick").stdout)
        self.assertIn(b"OutOfBounds", self.report(source, "choose").stdout)
        union_report = self.report(source, "step").stdout
        self.assertNotIn(b"OutOfBounds", union_report)
        self.assertNotIn(b"OverBudget", union_report)
        self.assertIn(b"OverBudget", self.report(source, "back").stdout)
        for invalid, diagnostic in (
            ("bad(bool n) { goto [one][n]\none: return 1 }", b"checked integer index"),
            ("bad(wrap int n) { goto [one][n]\none: return 1 }", b"checked integer index"),
            ("union Mode { A(); B() }\nbad(Mode op) { goto [one][op]\none: return 1 }", b"one label per variant"),
            ("union Mode { A(int n); B() }\nbad(Mode op) { goto [one,two][op]\none: return 1\ntwo: return 2 }", b"payloads"),
        ):
            with self.subTest(invalid=invalid):
                self.assertIn(diagnostic, self.report(invalid, "bad", 1).stderr)

    def test_join_preserves_text_encoding_and_owns_the_result(self):
        source = r"""
narrow(utf8 text) { return text.lines().join("|") }
wide(utf16 text) { return text.lines().join("!") }
raw(str text) { return text.split(",").join() }
sliced(utf8 text) { return narrow(text[1:]) }
empty(list(str) xs) { return xs.join() }
sets(set(str) xs) { return xs.join("|") }
dicts(dict(int,str) xs) { return xs.join() }
print(narrow("a\nb"),wide("a\u{2028}b"),raw("a,b"),sliced("xa\nb"),empty([]),sets({"s"}),dicts({1:"d"}),sep="/")
"""
        self.source(source)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"a|b/a!b/ab/a|b//s/d\n")
        report=self.command("lower","--inference-all").stdout
        self.assertIn(b"wide: algebraic result utf16",report)
        self.assertIn(b"narrow: algebraic result utf8",report)
        self.assertIn(b"dicts: algebraic result str",report)
        self.command("build","--no-type-seed","--no-cache")
        reference=(self.work/"main").read_bytes()
        self.command("build","--require-algebraic-result","--no-cache")
        self.assertEqual(reference,(self.work/"main").read_bytes())
        bad="bad(list(int) xs) { return xs.join() }"
        self.assertIn(b"join requires a collection of strings", self.report(bad,"bad",1).stderr)
        self.assertIn(b"at most one positional argument", self.report(
            'bad(list(str) xs) { return xs.join(",", "|") }',"bad",1).stderr)

    def test_iteration_writes_constrain_existing_storage_and_cursor_values(self):
        source = """
change(int n) {
    xs=[i for i in 1..n]
    for x in xs { x*=2 }
    for x in xs { x=x+1 }
    return xs
}
scan() heap(0,static) {
    g=(n*2 for n in 1..6 if n%2==0)
    seen=0
    for v in g { v+=1; seen+=v }
    return seen+(g.next() ?? 0)
}
next_word(word) { for x in word { x++ }; return word }
upgrade(mutable(ascii) word) { for x in word { x++ }; return word }
s="abcd"
r=s[:]
mutable(ascii) a="xyz"
print(change(4),scan(),next_word(copy(r)),upgrade(a),s,r,a)
"""
        self.source(source)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"[3, 5, 7, 9] 27 bcde yz{ abcd abcd xyz\n")
        self.command("build","--no-type-seed","--no-cache")
        reference=(self.work/"main").read_bytes()
        self.command("build","--require-algebraic-result","--no-cache")
        self.assertEqual(reference,(self.work/"main").read_bytes())
        self.assertIn(b"store ",self.report(source,"change").stdout)
        self.source('bad(word) { for x in word { x++ }; return word }\ns="abc"\nprint(bad(s[:]))')
        self.command("check","--require-algebraic-result",status=1)
        self.source('bad() { let xs=[1,2]; for x in xs { x++ }; return xs }\nprint(bad())')
        self.command("check","--require-algebraic-result",status=1)

    def test_dependent_cast_resolves_the_instantiated_target(self):
        source = """
generic T
inspect(T x) { T n=(T)1; return x,n,sizeof(T),alignof(T) }
generic T
identity(T value) { return (T)value }
generic T
narrow(T hint,int value) { return (T)value }
uint64 x=9
int8 y=-8
print(inspect(x),inspect(y),identity("text"),narrow(y,127))
match narrow(y,300) { ok(v)=>print(v) panic(e)=>print(e) }
"""
        self.source(source)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,
                         b"(9, 1, 8, 8) (-8, 1, 1, 1) text 127\nCastOutOfRange\n")
        self.assertIn(b"narrow: algebraic result int8",self.command("lower","--inference-all").stdout)
        self.command("build","--no-type-seed","--no-cache")
        reference=(self.work/"main").read_bytes()
        self.command("build","--require-algebraic-result","--no-cache")
        self.assertEqual(reference,(self.work/"main").read_bytes())

    def test_large_constraint_graph_keeps_sparse_high_term_edges(self):
        updates="\n".join(f"x += {i}" for i in range(721))
        source=f"grow(bool skip, wrap int x) {{ if !skip {{ {updates} }}; return x }}\nprint(grow(true,3),grow(false,7))"
        self.source(source)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"3 259567\n")
        self.command("build","--no-type-seed","--no-cache")
        reference=(self.work/"main").read_bytes()
        self.command("build","--require-algebraic-result","--no-cache")
        self.assertEqual(reference,(self.work/"main").read_bytes())
        count=1024
        source="\n".join([f"noinline step{i}(int x) {{ return x+{i} }}" for i in range(count)]+
            ["main() {","x=0"]+[f"x += step{i}(0)" for i in range(count)]+["print(x)","}"])
        self.source(source)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"523776\n")
        self.command("build","--no-type-seed","--no-cache")
        reference=(self.work/"main").read_bytes()
        self.command("build","--require-algebraic-result","--no-cache")
        self.assertEqual(reference,(self.work/"main").read_bytes())

    def test_long_binary_spine_preserves_left_to_right_constraints(self):
        count=64
        params=", ".join(f"int x{i}" for i in range(count))
        args=", ".join(str(i+1) for i in range(count))
        expr=" + ".join(f"x{i} * {i+3}" for i in range(count))
        self.source(f"noinline add({params}) {{ return {expr} }}\nprint(add({args}))")
        expected=f"{sum((i+1)*(i+3) for i in range(count))}\n".encode()
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,expected)
        self.command("build","--no-type-seed","--no-cache")
        reference=(self.work/"main").read_bytes()
        self.command("build","--require-algebraic-result","--no-cache")
        self.assertEqual(reference,(self.work/"main").read_bytes())
        self.source("noinline checked(int x) { return x+1-1 }\n"
                    "match checked(2147483647) { ok(v)=>print(v) panic(e)=>print(e) }")
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"IntegerOverflow\n")

    def test_large_label_table_uses_one_flat_return_join(self):
        labels = [f"item{j}" for j in range(367)]
        arms = "\n".join(f"{label}: return {j + 1234}" for j, label in enumerate(labels))
        self.source(f"choose(uint64 n) {{ goto [{', '.join(labels)}][n]\n{arms}\n}}\nprint(choose(0),choose(366))")
        self.assertEqual(self.command("run", "--require-algebraic-result").stdout, b"1234 1600\n")

    def test_comptime_expression_has_no_runtime_evaluation_effects(self):
        source = """
tile() { return comptime isqrt(target.cache.l2.size / (3 * sizeof(float))) }
dynamic() { return cpu.here.page.size + cpu.page.size }
main() { print(tile(), dynamic()) }
"""
        self.source(source)
        for cpu, tile in (("zen5", 295), ("generic", 104), ("icelake", 209), ("alderlake", 330)):
            with self.subTest(cpu=cpu):
                expected = f"{tile} 8192\n".encode()
                self.assertEqual(self.command("run", "--require-algebraic-result", "--cpu=" + cpu).stdout, expected)
                self.command("build", "--no-type-seed", "--no-cache", "--cpu=" + cpu)
                reference = (self.work / "main").read_bytes()
                self.command("build", "--require-algebraic-result", "--no-cache", "--cpu=" + cpu)
                self.assertEqual(reference, (self.work / "main").read_bytes())
        report = self.report(source, "tile").stdout
        self.assertIn(b"uint64", report)
        self.assertNotIn(b"effects", report)
        self.assertNotIn(b"reasons", report)
        self.source("bad(int n) { return comptime n+1 }\nprint(bad(1))")
        self.assertIn(b"deterministic constant", self.command("check", status=1).stderr)

    def test_legacy_thread_handle_has_distinct_join_contract(self):
        source="""
#from <thread> import start,join
noinline worker(int n) { return [n,n+1] }
noinline run(int n) {
    w=start(worker,n)
    return join(w)
}
print(run(7))
"""
        self.source(source)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"[7, 8]\n")
        self.assertIn(b"run: algebraic result list(int)",self.command("lower","--inference").stdout)
        self.command("build","--no-type-seed","--no-cache")
        reference=(self.work/"main").read_bytes()
        self.command("build","--require-algebraic-result","--no-cache")
        self.assertEqual(reference,(self.work/"main").read_bytes())
        self.source("""
noinline worker(int n) { return n+1 }
noinline run(int n) {
    thread.scope { thread.start(worker,n) }
    t=thread.start(worker,n)
    return thread.join(t)
}
print(run(7))
""")
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"8\n")
        self.assertIn(b"join expects a thread handle",self.report(
            "worker(int n) { return n }\nbad(int n) { t=spawn worker(n); return join(t) }","bad",1).stderr)
        self.assertIn(b"await expects a task",self.report(
            "worker(int n) { return n }\nbad(int n) { t=thread.start(worker,n); return await t }","bad",1).stderr)

    def test_imported_builtin_signatures_respect_lexical_resolution(self):
        direct="""
#from <stdio> import print,read_int,stdin
#from <stdlib> import rand
run() { print(read_int(stdin),rand()) }
apply (rand=(){return 41}) { run() }
"""
        qualified="""
#import <stdio> as io
#import <stdlib> as std
run() { io.print(io.read_int(stdin),std.rand()) }
apply (rand=(){return 41}) { run() }
"""
        for source in (direct,qualified):
            self.source(source)
            self.assertEqual(self.command("run","--require-algebraic-result",stdin=b"7\n").stdout,b"7 41\n")
            self.assertIn(b"run: algebraic result void",self.command("lower","--inference").stdout)
            self.command("build","--no-type-seed","--no-cache")
            reference=(self.work/"main").read_bytes()
            self.command("build","--require-algebraic-result","--no-cache")
            self.assertEqual(reference,(self.work/"main").read_bytes())
        self.source("rand() { return false }\nrun() { return rand() }\nprint(run())")
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"false\n")

    def test_disjoint_predicate_constrains_pointer_arguments(self):
        source="""
noinline swap(restrict int *a,restrict int *b) { x=*a; *a=*b; *b=x }
noinline relay(int *a,int *b) { assert disjoint(a,b); swap(a,b) }
x=1
y=2
relay(&x,&y)
print(x,y)
match relay(&x,&x) { panic(e)=>print(e) }
"""
        self.source(source)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"2 1\nAssertionFailed\n")
        self.assertIn(b"relay: algebraic result void",self.command("lower","--inference").stdout)
        self.assertIn(b"disjoint pointer constraint",self.report("test_ptr(a,b) { return disjoint(a,b) }","test_ptr").stdout)
        self.assertIn(b"disjoint expects two pointers",self.report("bad(int a,int b) {return disjoint(a,b)}","bad",1).stderr)

    def test_stream_store_constrains_writable_native_cell_types(self):
        source="""
noinline write(xs,n,value) { stream(xs[n],value); return xs }
print(write([1,2,3],1,99))
match write([1,2,3],3,99) { ok(v)=>print(v) panic(e)=>print(e) }
"""
        self.assertIn(b"stream storage constraint",self.report(source,"write").stdout)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"[1, 99, 3]\nOutOfBounds\n")
        self.command("build","--no-type-seed","--no-cache")
        reference=(self.work/"main").read_bytes()
        self.command("build","--require-algebraic-result","--no-cache")
        self.assertEqual(reference,(self.work/"main").read_bytes())
        invalid="bad(list(int8) xs) { stream(xs[0],1); return xs }"
        self.assertIn(b"stream requires a list of 32-bit or 64-bit integers or floats",
                      self.report(invalid,"bad",1).stderr)
        self.source("stream(int a,int b) { return a+b }\nrun(int n) { return stream(n,2) }\nprint(run(4))")
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"6\n")

    def test_work_allowance_lexical_linear_constraints(self):
        source = """
noinline work(int n) {
    b=Budget(fuel=Fuel(n))
    consumed=0
    apply (budget=b) { for i in 1..2 { consumed+=i } }
    apply (budget=b) { consumed++ }
    return consumed
}
for n in [1,2,3] {
    match work(n) { ok(v)=>print(v) err(e)=>print(e) }
}
"""
        self.source(source)
        expected = b"OverBudget\n4\n4\n"
        self.assertEqual(self.command("run", "--require-algebraic-result").stdout, expected)
        self.command("build", "--no-type-seed", "--no-cache")
        reference = (self.work / "main").read_bytes()
        self.command("build", "--require-algebraic-result", "--no-cache")
        self.assertEqual(reference, (self.work / "main").read_bytes())
        report = self.report(source, "work").stdout
        self.assertIn(b"store int into int64", report)
        self.assertIn(b"OverBudget", report)
        for body, diagnostic in (
            ("b=Fuel(n); return b", b"only be used with apply"),
            ("b=Fuel(n); apply (budget=b) { apply (budget=b) { return 1 } }", b"already active"),
            ("b=n; apply (budget=b) { return 1 }", b"budget needs a Fuel or Budget binding"),
            ("b=Fuel(true); apply (budget=b) { return 1 }", b"incompatible types"),
            ("mut b=Fuel(n); return 1", b"new immutable binding"),
            ("b=Fuel(n); c=Budget(fuel=b); return 1", b"cannot copy a work allowance"),
        ):
            with self.subTest(body=body):
                self.assertIn(diagnostic, self.report("bad(int n) { "+body+" }", "bad", 1).stderr)
        self.source("Fuel(int n) { return n+1 }\nwork(int n) { x=Fuel(n); return x }\nprint(work(3))")
        self.assertEqual(self.command("run", "--require-algebraic-result").stdout, b"4\n")

    def test_linked_node_pool_allocators_and_nullable_head_constraints(self):
        source = """
struct Node { int val; Node *? next; Node *? prev; links next <-> prev }
struct Ring { pool(Node) nodes; Node *? head }
noinline standalone(int x) {
    nodes = pool(Node)
    a = new(nodes) Node{val=x,next=none}
    result = a->val
    free(a)
    return result
}
noinline region(int x) {
    owner = arena()
    a = new(owner) Node{x}
    return a->val
}
noinline push(Ring *r, int v) {
    n = new(r->nodes) Node{v}
    h = r->head
    if h == none {
        n->next = n
        r->head = n
    } else {
        p = h->prev
        if p != none {
            p->next = n
            n->next = h
        }
    }
}
noinline remove(Ring *r, Node *n) {
    p = n->prev
    q = n->next
    if p != none && p != n { p->next = q }
    if r->head == n { r->head = q if q != n else none }
    free(n)
}
ring = Ring()
push(&ring, 10)
push(&ring, 20)
for i in 1..2 {
    n = ring.head
    if n != none { print(n->val); remove(&ring,n) }
}
print(ring.head == none,standalone(42),region(19))
noinline cycles(int count) heap(1KiB) {
    r=Ring()
    for i in 1..count {
        push(&r,i)
        h=r.head
        if h != none { assert h->val == i; remove(&r,h) }
    }
    return r.head == none
}
print(cycles(20))
"""
        self.source(source)
        expected = b"10\n20\ntrue 42 19\ntrue\n"
        self.assertEqual(self.command("run", "--require-algebraic-result").stdout, expected)
        self.command("build", "--no-type-seed", "--no-cache")
        reference = (self.work / "main").read_bytes()
        self.command("build", "--require-algebraic-result", "--no-cache")
        self.assertEqual(reference, (self.work / "main").read_bytes())
        self.assertIn(b"OutOfMemory", self.report(source, "push").stdout)
        self.assertNotIn(b"outcomes none", self.report(source, "remove").stdout)
        # The algebraic conversion never authorizes an unchecked nullable
        # pointer: the normal static presence checker must reject this.
        self.source(source + "\nbad(Ring *r) { h=r->head; remove(r,h) }\nbad(&ring)")
        self.assertIn(b"cannot convert Node *? to Node *", self.command("check", status=1).stderr)
        invalid = """
struct Node { Node *? next; Node *? prev; links next <-> prev }
struct Other { Other *? next; Other *? prev; links next <-> prev }
bad() { nodes=pool(Node); n=new(nodes) Other{}; free(n) }
"""
        self.assertIn(b"node type does not match its pool", self.report(invalid,"bad",1).stderr)

    def test_vector_lane_types_arithmetic_masks_and_intrinsics_infer(self):
        self.source("""
work(float4 a, float4 b) {
    c = fma(b, float4(2, 2, 2, 2), a)
    m = c > 5.0
    d = select(m, c, float4(w=0, y=0, x=0, z=0))
    return d.sum(), m.any(), m.all(), a.dot(b), a.x
}
quotient(int2 a) { return a / int2(2, 4) }
print(work(float4(1,2,3,4), float4(2,2,2,2)), quotient(int2(8,12)).sum())
""")
        self.assertEqual(self.command("run", "--require-algebraic-result").stdout, b"(21.0, true, false, 20.0, 1.0) 7.0\n")
        self.command("build", "--no-type-seed", "--no-cache")
        reference = (self.work / "main").read_bytes()
        self.command("build", "--require-algebraic-result", "--no-cache")
        self.assertEqual(reference, (self.work / "main").read_bytes())

    def test_cpu_profile_specializations_and_internal_library_functions_infer_results(self):
        self.source("""
bits(int n) { return popcount(n) }
scaled(int n) { return target.vector.bytes + (uint64)bits(n) }
leaf(int n) target(v4, v3, v2, default) { return scaled(n) }
identity() { return target.arch == "x86_64" && target.os == "linux" }
print(dispatch(v4, v3, v2, default) { scaled(1) }, leaf(3), identity())
""")
        for level, expected in ((1, b"17 18 true\n"), (3, b"33 34 true\n")):
            with self.subTest(level=level):
                target = f"--target=x86-64-v{level}"
                self.assertEqual(self.command("run", target, "--require-algebraic-result").stdout, expected)
                self.command("build", target, "--no-type-seed", "--no-cache")
                reference = (self.work / "main").read_bytes()
                self.command("build", target, "--require-algebraic-result", "--no-cache")
                self.assertEqual(reference, (self.work / "main").read_bytes())
        self.source("""
private identity(int x) { return x }
int api(int x) { return identity(x) }
""")
        self.command("build", "--lib", "shared", "main.q", "-o", "libapi.so", "--require-algebraic-result")
        self.assertIn(b"identity: algebraic result int", self.command(
            "build", "--lib", "shared", "main.q", "-o", "libapi.so", "--inference-all").stdout)

    def test_scalar_math_intrinsics_constrain_width_and_outcomes(self):
        self.source("""
#import <math>
counts(uint64 x) { return popcount(x), math.lzcnt(x), tzcnt(x) }
arithmetic(int8 x) { return saturating_add(x, 3), wrapping_add(x, 2), checked_add(x, 3) ?? (int8)0 }
roots(double x) { return sqrt(x), isqrt(x) ?? 0 }
choose(bool flag, uint16 x) { return select(flag, x, 0) }
product(uint64 x, uint64 y) { return mulhi(x, y) }
print(counts(16), arithmetic(126), roots(9.0), choose(false, 17), product(4294967296, 4294967296))
""")
        expected = b"(1, 59, 4) (127, -128, 0) (3.0, 3) 0 1\n"
        self.assertEqual(self.command("run", "--require-algebraic-result").stdout, expected)
        self.command("build", "--no-type-seed", "--no-cache")
        reference = (self.work / "main").read_bytes()
        self.command("build", "--require-algebraic-result", "--no-cache")
        self.assertEqual(reference, (self.work / "main").read_bytes())
        report = self.report("try_add(int8 x) { return checked_add(x, 1) }", "try_add").stdout
        self.assertIn(b"deferred reasons none", report)

    def test_closed_scalar_summaries_preserve_typed_and_builtin_outcomes(self):
        self.source("""
struct Bad { int code }
leaf(int x) {
    if x < 0 { return err(Bad(x)) }
    if x == 0 { return none }
    return x
}
relay(int x) { return leaf(x) }
consume(int x) {
    return match relay(x) {
        ok(n) => n
        none => 17
        err(Bad e) => e.code
    }
}
emit(int x) { print(x); return x }
quiet(int x) {
    return match emit(x) { ok(n) => n, err(WriteFailed) => -1 }
}
print(consume(-2), consume(0), consume(9), quiet(5))
""")
        self.assertEqual(self.command("run", "--require-algebraic-result").stdout, b"5\n-2 17 9 5\n")
        self.command("build", "--no-type-seed", "--no-cache")
        reference = (self.work / "main").read_bytes()
        self.command("build", "--require-algebraic-result", "--no-cache")
        self.assertEqual(reference, (self.work / "main").read_bytes())

    def test_machine_selection_and_placement_directives_keep_lexical_types(self):
        self.source("""
divide(int x) { isel {avoid:[div]} { return floordiv(x, 7) } }
pinned(int x) {
    temp1 int k = x + 1
    release k
    return isel(lea) k + 4
}
sum(list(int) xs, int x, bool plus) {
    total = 0
    unswitch(plus) for v in xs {
        value = hoist(x*x)
        if plus { total += value + v } else { total -= value + v }
    }
    return total
}
print(divide(42), pinned(6), sum([1,2,3], 2, true))
""")
        self.assertEqual(self.command("run", "--require-algebraic-result").stdout, b"6 11 18\n")
        self.command("build", "--no-type-seed", "--no-cache")
        reference = (self.work / "main").read_bytes()
        self.command("build", "--require-algebraic-result", "--no-cache")
        self.assertEqual(reference, (self.work / "main").read_bytes())

    def test_inference_report_reuses_command_analysis_without_execution(self):
        self.source("""
inc(int x) { return x + 1 }
print(inc(4))
""")
        for command in ("lower", "build", "run", "check"):
            with self.subTest(command=command):
                report = self.command(command, "--inference-all").stdout
                self.assertIn(b"inc: algebraic result int", report)
                self.assertIn(b"inference report complete: 1 instances", report)
                self.assertNotIn(b"\n5\n", report)
                self.assertFalse((self.work / "main").exists())
        self.source("""
inc(int x) { return x + 1 }
test "inc" { assert inc(4) == 5 }
""")
        report = self.command("test", "--inference-all").stdout
        self.assertIn(b"inc: algebraic result int", report)
        self.assertNotIn(b"PASS inc", report)
        self.assertIn(b"inference report complete: 1 instances", report)

    def test_default_contextual_choice_preserves_native_width(self):
        self.source("""
uint8? maybe(bool present) { return (uint8)7 if present else none }
read(bool present) { return maybe(present) ?? 0 }
choose(bool flag, uint8 n) { return n if flag else 0 }
print(read(true), read(false), choose(true, 9), choose(false, 9))
""")
        report = self.command("lower", "--inference").stdout
        for name in (b"read", b"choose"):
            self.assertIn(name + b": algebraic result uint8", report)
        self.assertEqual(self.command("run").stdout, b"7 0 9 0\n")
        self.command("build", "--no-type-seed")
        reference = (self.work / "main").read_bytes()
        self.command("build", "--no-cache")
        self.assertEqual(reference, (self.work / "main").read_bytes())

    def test_principal_results_with_scheduler_and_apply_contexts(self):
        source = """
identity(x) {return x}
work(int n) {
    apply (budget=Fuel(100)) {
        mut i=0
        while i<n {i++}
        return i
    }
}
pair(int n) {
    first=spawn identity(n)
    second=spawn identity(true)
    return await first,await second
}
apply (sched=Scheduler(threads=2)) {print(pair(5),work(3))}
apply (sched=Scheduler(threads=3)) {print(pair(6),work(4))}
"""
        self.source(source)
        report=self.command("lower","--inference-all","--require-algebraic-result").stdout
        for entry in (b"identity: algebraic result int", b"identity: algebraic result bool",
                      b"pair: algebraic result (int, bool)",b"work: algebraic result int"):
            self.assertIn(entry,report)
        self.assertIn(b"inference instance:",report)
        self.assertNotIn(b"inference gap:",report)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"(5, true) 3\n(6, true) 4\n")
        self.command("build","--no-type-seed","--require-algebraic-result",status=1)

    def test_principal_refinement_guards_inherited_fields_and_record_interpolation(self):
        source = """
type Port = int where self > 0
listen(Port p) {return p+1}
checked(int n) {if n>0 {return listen(n)};return 0}
dyn class Carrier {price(int n) {return n}}
dataclass Bike extends Carrier {int fee;price(int n) {return this.fee+n}}
dataclass Sensor {str name;list(int) readings}
describe(Sensor item) {return f"sensor {item}"}
parse(str duration) {print(int(ms).parse(duration))}
print(checked(7),checked(0),Bike(4).price(3))
print(describe(Sensor("a",[1,2])))
parse("25ms")
"""
        self.source(source)
        report=self.command("lower","--inference-all","--require-algebraic-result").stdout
        for entry in (b"checked: algebraic result int",b"price: algebraic result int",
                      b"describe: algebraic result str",b"parse: algebraic result void"):
            self.assertIn(entry,report)
        self.assertIn(b"effects ...",self.report(source,"checked").stdout)
        result=self.command("run","--require-algebraic-result").stdout
        self.assertIn(b"8 0 7\n",result)
        self.assertIn(b"sensor Sensor(name=a, readings=[1, 2])",result)
        self.assertIn(b"25ms",result)
        (self.work / "main").unlink(missing_ok=True)
        self.reject('type Port = int where self>0\nlisten(Port p){return p}\n'
                    'bad(){return listen(0)}\nprint(bad())',"does not meet the condition")

    def test_principal_default_inherited_and_invariant_aggregates(self):
        source="""
dataclass Span { int start; int end; invariant start<=end }
dataclass Limited extends Span { int limit; invariant end<=limit }
struct Positive { int n; prove invariant n>=0 }
make(int start,int end,int limit) { return Limited(start,end,limit) }
positive(int n) { if n<0 { return Positive(0) }; return Positive(n) }
dyn class Carrier { price(int n) { return n } }
dataclass Bike extends Carrier { int fee; price(int n) { return fee+n } }
choose(bool flag) { return Bike(3) if flag else Bike(4) }
print(make(1,2,4),positive(-1),positive(2),choose(true).price(5))
match make(5,2,4) { panic(InvariantFailed e)=>print(e) ok(_)=>assert false }
match make(1,5,4) { panic(InvariantFailed e)=>print(e) ok(_)=>assert false }
"""
        self.source(source)
        report=self.command("lower","--inference-all","--require-algebraic-result").stdout
        for entry in (b"make: algebraic result Limited",b"positive: algebraic result Positive",
                      b"choose: algebraic result Bike"):
            self.assertIn(entry,report)
        self.assertNotIn(b"inference gap:",report)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,
                         b"Limited(start=1, end=2, limit=4) Positive(n=0) Positive(n=2) 8\nInvariantFailed\nInvariantFailed\n")
        self.command("build","--no-type-seed")
        image=(self.work/"main").read_bytes()
        self.command("build","--no-cache")
        self.assertEqual(image,(self.work/"main").read_bytes())
        self.source(source.replace("if n<0 { return Positive(0) }; ",""))
        rejected=self.command("check","--require-algebraic-result",status=1)
        self.assertIn(b"proof-only clause",rejected.stderr)

    def test_principal_local_catalog_and_restricted_reader_keep_separate_types(self):
        source="""
#import <db>
dataclass Row { int n }
dataclass Other { int flag }
read(store,int id) { return store.get(Row,id).n }
insert(store) { store.put("rows",1,Row(9)) }
create(store) {
    local=db.memory()
    insert(local)
    return read(local,1)+read(store,1)
}
bool first(int id) { return id==1 }
bool second(int id) { return id==2 }
limited(store) heap(0) {
    base=store.only(Db.get).restrict(get=first)
    match base.restrict(get=second) { err(OutOfMemory _) => return read(base,1) }
    return -1
}
shop=db.memory()
shop.put("rows",1,Row(4))
shop.put("rows",2,Row(6))
apply(alloc=arena) { print(create(shop)) }
apply(alloc=pool(8KiB)) { print(create(shop)) }
print(limited(shop),read(shop,2))
"""
        self.source(source)
        report=self.command("lower","--require-algebraic-result","--inference-all").stdout
        self.assertEqual(report.count(b"create: algebraic result int"),2)
        self.assertIn(b"limited: algebraic result int",report)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"13\n13\n4 6\n")
        self.command("build","--no-type-seed")
        binary=(self.work/"main").read_bytes()
        self.command("build","--no-cache")
        self.assertEqual(binary,(self.work/"main").read_bytes())
        self.source(source.replace("insert(local)", 'insert(local); local.put("rows",1,Other(2))'))
        self.command("check","--require-algebraic-result",status=1)
        self.source(source.replace("base=store.only(Db.get).restrict(get=first)", 'base=store.only(Db.get).restrict(get=first); base.put("rows",1,Row(99))'))
        self.command("check","--require-algebraic-result",status=1)
        self.source(source.replace("return id==1", 'print(id); return id==1'))
        self.command("check","--require-algebraic-result",status=1)

    def test_principal_contextual_io_provider_effects_follow_selected_signature(self):
        provider=self.work/"memory.q"
        provider.write_text('print(int x) { assert x==27 }\nread_line(int max=50) { return "27" }\n')
        source="""
#import "memory.q" as memory
load() { return int.parse(read_line(stdin,max=3)) }
effects(panic) show() { print(load()) }
apply(io=memory) { show() }
print("ok")
"""
        self.source(source)
        report=self.command("lower","--require-algebraic-result","--inference-all").stdout
        self.assertIn(b"show: algebraic result void",report)
        self.assertIn(b"load: algebraic result int",report)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"ok\n")
        self.command("build","--no-type-seed")
        binary=(self.work/"main").read_bytes()
        self.command("build","--no-cache")
        self.assertEqual(binary,(self.work/"main").read_bytes())
        provider.write_text('print(int x) { assert x==27 }\nread_line(int max=50) { return str(max) }\n')
        self.command("check","--require-algebraic-result",status=1)
        provider.write_text('print(int x) { assert x==27 }\nread_line(int max=50) { return 27 }\n')
        self.command("check","--require-algebraic-result",status=1)

    def test_principal_dispatch_checks_only_selected_compile_time_profile_branches(self):
        source="""
work(float4 a) {
    dispatch(avx512vl,default) {
        comptime if target.vector.bytes > 16 {
            encoding(evex) { return (a*3).sum() }
        } else { return a.sum() }
    }
}
print(work(float4(1,2,3,4)))
"""
        self.source(source)
        for target,expected in (("v1",b"10.0\n"),("v3",b"10.0\n"),("v4",None)):
            report=self.command("lower","--inference-all","--require-algebraic-result","--target="+target).stdout
            self.assertIn(b"work: algebraic result float",report)
            if expected is not None:
                self.assertEqual(self.command("run","--require-algebraic-result","--target="+target).stdout,expected)
            self.command("build","--target="+target,"--no-type-seed")
            binary=(self.work/"main").read_bytes()
            self.command("build","--target="+target,"--no-cache")
            self.assertEqual(binary,(self.work/"main").read_bytes())
        self.source(source.replace("(a*3).sum()","missing_name"))
        self.assertEqual(self.command("run","--require-algebraic-result","--target=v1").stdout,b"10.0\n")
        self.command("check","--require-algebraic-result","--target=v4",status=1)
        self.source(source.replace("avx512vl","avx512f"))
        self.command("build","--target=v4",status=1)

    def test_principal_move_closure_call_borrows_stored_mutable_capture(self):
        source="""
apply_twice(f,x) { return f(f(x)) }
run() {
    let k=5
    mut acc=0
    mut add=move (int v) { acc+=v+k; return acc }
    print(add(1),add(2),acc,apply_twice(add,1),add(0))
}
run()
"""
        self.source(source)
        report=self.command("lower","--inference-all","--require-algebraic-result").stdout
        self.assertIn(b"apply_twice: algebraic result int",report)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"6 13 0 43 18\n")
        self.command("build","--no-type-seed")
        binary=(self.work/"main").read_bytes()
        self.command("build","--no-cache")
        self.assertEqual(binary,(self.work/"main").read_bytes())
        self.source(source.replace("mut add=move", "let add=move"))
        self.command("check","--require-algebraic-result",status=1)

    def test_principal_implicit_receiver_borrow_matches_explicit_address(self):
        source="""
struct Box {
    int x
    update() {
        p=&this.x
        q=&x
        *p+=3
        *q*=2
        assert p==q
    }
}
a=Box(1)
a.update()
print(a)
"""
        self.source(source)
        report=self.command("lower","--inference-all","--require-algebraic-result").stdout
        self.assertIn(b"update: algebraic result void",report)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"Box(x=8)\n")
        self.command("build","--no-type-seed")
        binary=(self.work/"main").read_bytes()
        self.command("build","--no-cache")
        self.assertEqual(binary,(self.work/"main").read_bytes())
        self.source("""
struct Box { int X; write() { p=&X; *p=2 } }
a=Box(1)
a.write()
""")
        self.command("check","--require-algebraic-result",status=1)
        self.source("""
class Box { int x; operator ==(Box other) { p=&this.x; *p=4; return x==other.x } }
print(Box(1)==Box(1))
""")
        self.command("check","--require-algebraic-result",status=1)

    def test_principal_nominal_union_equality_checks_payloads_and_overloads(self):
        source="""
union Flag { Off(); On() }
union Payload { Words(list(str) items, str label); Number(int n); Empty() }
class Modulo { int n; operator ==(Modulo other) { return n % 8 == other.n % 8 } }
generic T
count(list(T) items,T value) {
    mut total=0
    for x in items { if x==value { total+=1 } }
    return total
}
compare(Payload a,Payload b) { return a==b,a!=b }
custom(Modulo a,Modulo b) { return a==b }
print(count([On(),Off(),On()],On()),compare(Words(["a"],"x"),Words(["a"],"x")),compare(Number(1),Empty()),custom(Modulo(1),Modulo(9)))
"""
        self.source(source)
        report=self.command("lower","--inference-all","--require-algebraic-result").stdout
        self.assertIn(b"count: algebraic result int",report)
        self.assertIn(b"compare: algebraic result (bool, bool)",report)
        self.assertIn(b"custom: algebraic result bool",report)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"2 (true, false) (false, true) true\n")
        self.command("build","--no-type-seed")
        binary=(self.work/"main").read_bytes()
        self.command("build","--no-cache")
        self.assertEqual(binary,(self.work/"main").read_bytes())
        self.source("dataclass Button { fn(int) -> int panic action }; bad(Button a,Button b) { return a == b }; print(bad(Button((x) { return x }),Button((x) { return x })))")
        self.command("check","--require-algebraic-result",status=1)

    def test_principal_captured_callable_list_preserves_borrowed_nominal_layout(self):
        source="""
inc(int x) { return x+1 }
dbl(int x) { return x*2 }
let list(fn(int) -> int panic) stages=[inc,dbl]
let all=(x) { mut v=x; for f in stages { v=f(v) }; return v }
let first=(x) { return stages[0](x)+stages.len() }
print(all(3),first(3))
"""
        self.source(source)
        report=self.command("lower","--inference-all","--require-algebraic-result").stdout
        self.assertEqual(report.count(b"lambda: algebraic result int"),2)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"8 6\n")
        self.command("build","--no-type-seed")
        binary=(self.work/"main").read_bytes()
        self.command("build","--no-cache")
        self.assertEqual(binary,(self.work/"main").read_bytes())
        self.source("""
inc(int x) { return x+1 }
make() { let list(fn(int) -> int panic) fs=[inc]; return (x) { return fs[0](x) } }
print(make()(1))
""")
        self.command("check","--require-algebraic-result",status=1)

    def test_principal_callable_field_assignment_preserves_declared_arrow(self):
        source="""
dataclass Button { str label; fn(int) -> int panic action }
class Panel { Button left; Button right; int total }
inc(int x) { return x + 1 }
work() {
    mut b=Button("left",inc)
    b.action=(n) { return n - 2 }
    mut p=Panel(b,Button("right",inc),0)
    p.total += p.left.action(12) + p.right.action(3)
    return p.total
}
print(work())
"""
        self.source(source)
        report=self.command("lower","--inference-all","--require-algebraic-result").stdout
        self.assertIn(b"work: algebraic result int",report)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"14\n")
        self.command("build","--no-type-seed")
        binary=(self.work/"main").read_bytes()
        self.command("build","--no-cache")
        self.assertEqual(binary,(self.work/"main").read_bytes())
        for replacement in ('(n) { return "bad" }','(bool n) { return 1 }','(n) { print(n); return n }'):
            self.source(source.replace('(n) { return n - 2 }',replacement))
            self.command("check","--require-algebraic-result",status=1)

    def test_principal_interface_labels_and_defaults_follow_contract(self):
        source="""
interface Price { int cost(int units=7) }
class Item { int cost(int units=9) { return units } }
bill(dyn Price p) { return p.cost(),p.cost(units=11) }
print(bill(Item()),Item().cost())
"""
        self.source(source)
        report=self.command("lower","--inference-all","--require-algebraic-result").stdout
        self.assertIn(b"bill: algebraic result (int, int)",report)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"(7, 11) 9\n")
        self.command("build","--no-type-seed")
        image=(self.work/"main").read_bytes()
        self.command("build","--no-cache")
        self.assertEqual(image,(self.work/"main").read_bytes())
        for invalid in (source.replace("units=11","other=11"),source.replace("units=11",'units="wrong"')):
            self.source(invalid)
            self.command("check","--require-algebraic-result",status=1)

    def test_principal_linear_receiver_field_read_preserves_ownership_checks(self):
        source="""
interface Speaker { str speak() }
linear(close,fail=cleanup) struct Dog { str name; speak() { return this.name } }
close(Dog x) { _=destruct x }
cleanup(Dog x) { _=destruct x }
d=Dog("Rex")
list(dyn Speaker) pets=[d,d]
name=pets[0].speak()
close(d)
print(name)
"""
        self.source(source)
        report=self.command("lower","--inference-all","--require-algebraic-result").stdout
        self.assertIn(b"speak: algebraic result str",report)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"Rex\n")
        self.source(source.replace("name=pets[0].speak()\nclose(d)","close(d)\nname=pets[0].speak()"))
        rejected=self.command("check","--require-algebraic-result",status=1)
        self.assertIn(b"use of moved value",rejected.stderr)

    def test_principal_property_setter_has_declared_input_and_transactional_outcome(self):
        source="""
class A {
    int x
    set radius(int n) { x=n; err("failed") }
    set missing(int n) { x=n; return none }
    void panic set checked(int n) requires n>=0 { x=n }
}
fail(A a) { a.radius=9; return a }
absent(A a) { a.missing=9; return a }
change() { a=A(1); a.checked=-5; return a }
a=A(-1)
match fail(a) { ok(_)=>assert false err(e)=>print(e,a) }
match absent(a) { ok(_)=>assert false none=>print("absent",a) }
match change() { ok(_)=>assert false panic(e)=>print(e) }
"""
        self.source(source)
        report=self.command("lower","--inference-all","--require-algebraic-result").stdout
        for name in (b"fail",b"absent",b"change"):
            self.assertIn(name+b": algebraic result A",report)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,
                         b"failed A(x=-1)\nabsent A(x=-1)\nPreconditionFailed\n")
        self.source(source.replace("a.radius=9",'a.radius="wrong"'))
        self.command("check","--require-algebraic-result",status=1)

    def test_principal_mock_call_keeps_original_success_contract(self):
        source="""
read(bool valid) { if !valid { return err("invalid") }; return 42 }
double_read(bool valid) { return read(valid)+read(valid) }
test "injected" {
    mock read(valid) { return err("injected") }
    match double_read(true) { ok(_)=>assert false err(e)=>assert e=="injected" }
}
test "baseline" { assert double_read(true)==84 }
print(double_read(true))
"""
        self.source(source)
        result=self.command("test","--require-algebraic-result").stdout
        self.assertIn(b"PASS injected",result)
        self.assertIn(b"PASS baseline",result)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"84\n")
        self.source(source.replace('mock read(valid) { return err("injected") }',
                                   'mock read(valid) { return "wrong" }'))
        self.command("test","--require-algebraic-result",status=1)

    def test_principal_generic_projection_with_fixed_fields_and_properties(self):
        source="""
generic T
dataclass Box { T value }
generic T
worker(Box(T) xs[2]) { return xs[1].value }
generic T
class Count {
    T current
    T get value() { return current }
    operator +(T v) { return Count(current+v) }
    operator +(Count(T) other) { return Count(current+other.current) }
}
Box(str) xs[2]=[Box("x"),Box("y"+"z")]
h=thread.start(worker,xs)
x=Count(int8)(3)
print(thread.join(h),(x+2).value,(x+Count(int8)(5)).value)
"""
        self.source(source)
        report=self.command("lower","--inference-all","--require-algebraic-result").stdout
        self.assertIn(b"worker: algebraic result str",report)
        self.assertGreaterEqual(report.count(b"add: algebraic result Count(int8)"),2)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"yz 5 8\n")
        self.command("build","--no-type-seed")
        image=(self.work/"main").read_bytes()
        self.command("build","--no-cache")
        self.assertEqual(image,(self.work/"main").read_bytes())

    def test_principal_view_list_literal_borrows_each_nominal_receiver(self):
        source="""
interface Entry { int id() }
class A { id() { return 1 } }
class B { id() { return 2 } }
empty() heap(0,static) { list(dyn Entry) xs=[]; return xs.len() }
one() heap(0) { a=A(); list(dyn Entry) xs=[a]; return xs.len() }
both() {
    a=A()
    b=B()
    list(dyn Entry) xs=[a,b,a]
    return xs[0].id()+xs[1].id()+xs[-1].id()
}
duplicate(dyn Entry v) { list(dyn Entry) xs=[v,v]; return xs[0].id()+xs[1].id() }
a=A()
print(empty(),both(),duplicate(a))
match one() { err(OutOfMemory e)=>print(e) ok(_)=>assert false }
"""
        self.source(source)
        report=self.command("lower","--inference-all","--require-algebraic-result").stdout
        for name in (b"empty",b"one",b"both",b"duplicate"):
            self.assertIn(name+b": algebraic result int",report)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"0 4 2\nOutOfMemory\n")
        self.command("build","--no-type-seed")
        image=(self.work/"main").read_bytes()
        self.command("build","--no-cache")
        self.assertEqual(image,(self.work/"main").read_bytes())
        for invalid in (source.replace("class B { id() { return 2 } }",'class B { id() { return "x" } }'),
                        source.replace("xs=[a,b,a]","xs=[A(),b,a]"),
                        source.replace("list(dyn Entry) xs=[a,b,a]","mut list(dyn Entry) xs=[a,b,a]")):
            self.source(invalid)
            self.command("check","--require-algebraic-result",status=1)

    def test_principal_true_bounded_loop_has_no_normal_fallthrough(self):
        source="""
waitfree claim(atomic int *p) {
    while true bound(4) {
        n=p->load()
        if p->cas(n,n+1) { return n }
    }
}
escape(bool flag) {
    while true bound(4) {
        if flag { break }
        return 3
    }
    return 7
}
waitfree seek(bool flag) { while true bound(2) { if flag { return 3 } } }
main() {
    atomic int cell
    print(claim(&cell),claim(&cell),cell.load(),escape(true),escape(false),seek(true))
    match seek(false) { panic(LoopBoundExceeded e)=>print(e) ok(_)=>assert false }
}
"""
        self.source(source)
        report=self.command("lower","--inference-all","--require-algebraic-result").stdout
        for entry in (b"claim: algebraic result int",b"main: algebraic result void",b"escape: algebraic result int",b"seek: algebraic result int"):
            self.assertIn(entry,report)
        self.assertNotIn(b"inference gap:",report)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"0 1 2 7 3 3\nLoopBoundExceeded\n")
        self.command("build","--no-type-seed")
        image=(self.work/"main").read_bytes()
        self.command("build","--no-cache")
        self.assertEqual(image,(self.work/"main").read_bytes())

    def test_principal_dependent_method_satisfies_structural_bound(self):
        source="""
generic T
class Box { T value; T get() { return value } }
generic T = { int get() }
read(T x) { return x.get() }
print(read(Box(4)))
"""
        self.source(source)
        report=self.command("lower","--inference-all","--require-algebraic-result").stdout
        self.assertIn(b"read: algebraic result int",report)
        self.assertNotIn(b"inference gap:",report.split(b"get: checked result",1)[0])
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"4\n")
        self.command("build","--no-type-seed")
        image=(self.work/"main").read_bytes()
        self.command("build","--no-cache")
        self.assertEqual(image,(self.work/"main").read_bytes())
        for invalid in (source.replace("Box(4)",'Box("wrong")'),
                        source.replace("T get()","T get(int n)")):
            self.source(invalid)
            self.command("check","--require-algebraic-result",status=1)

    def test_principal_invariant_field_projection_is_nominal(self):
        source="""
struct Span { int start; int end; invariant start<=end }
change(int n) { r=Span(0,1); r.start=n; return r }
read(Span r) { return r.start+r.end }
print(change(1),read(Span(1,2)))
match change(5) { panic(InvariantFailed e)=>print(e) ok(_)=>assert false }
"""
        self.source(source)
        report=self.command("lower","--inference-all","--require-algebraic-result").stdout
        self.assertIn(b"change: algebraic result Span",report)
        self.assertIn(b"read: algebraic result int",report)
        self.assertNotIn(b"inference gap:",report)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,
                         b"Span(start=1, end=1) 3\nInvariantFailed\n")
        self.source(source.replace("r.start=n",'r.start="x"'))
        result=self.command("check","--require-algebraic-result",status=1)
        self.assertIn(b"incompatible",result.stderr)

    def test_principal_refinement_storage_preserves_proof_obligations(self):
        source = """
type Port = int where 1<=self && self<=65535
type Small = int where self<100
type Name = str where self.len()>0
check(int n, str s) {
    if n>0 && n<50 && s.len()>0 {
        let Port a=n
        let Small b=a
        let Name word=s
        print(word)
        mut Port p=80
        p+=1
        return a+b+p
    }
    return 0
}
pick(bool b) { let Port p=80; return p if b else 0 }
print(check(7,"ok"),check(0,""),pick(true),pick(false))
"""
        self.source(source)
        report=self.command("lower","--inference-all","--require-algebraic-result").stdout
        for entry in (b"check: algebraic result int",b"pick: algebraic result int"):
            self.assertIn(entry,report)
        self.assertNotIn(b"inference gap:",report)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"ok\n95 0 80 0\n")
        self.command("build","--no-type-seed")
        image=(self.work/"main").read_bytes()
        self.command("build","--no-cache")
        self.assertEqual(image,(self.work/"main").read_bytes())
        for invalid, message in (
            (source.replace("n>0 && n<50","n<50"),b"cannot prove"),
            (source.replace("mut Port p=80","mut Port p=65535"),b"cannot prove"),
            (source.replace("type Port =","distinct type Port ="),b"algebraic inference"),
        ):
            self.source(invalid)
            result=self.command("check","--require-algebraic-result",status=1)
            self.assertIn(message,result.stderr)

    def test_returned_index_constraints_and_mutable_reborrow_remain_principal(self):
        source = """
make_lookup(list(int) allowed) { return (v) { return v in allowed } }
make_read(dict(str,int) stock) { return (k) { return stock[k] ?? -1 } }
has=make_lookup([2,4,8])
read=make_read({"pen":3})
print(has(4),has(5),read("pen"),read("cap"))
n=1
double_it=() {
    twice=() { n*=2 }
    twice()
    n+=1
}
double_it()
print(n)
"""
        self.source(source)
        report=self.command("lower","--inference-all","--require-algebraic-result").stdout
        self.assertIn(b"make_lookup: algebraic result lambda",report)
        self.assertIn(b"make_read: algebraic result lambda",report)
        self.assertNotIn(b"inference gap:",report)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"true false 3 -1\n3\n")
        self.command("build","--no-type-seed")
        reference=(self.work/"main").read_bytes()
        self.command("build","--no-cache")
        self.assertEqual(reference,(self.work/"main").read_bytes())
        for invalid in (source.replace("has(4)",'has("x")'),source.replace('read("pen")','read(5)')):
            self.source(invalid)
            result=self.command("check","--require-algebraic-result",status=1)
            self.assertIn(b"incompatible store type in algebraic inference",result.stderr)

    def test_returned_closure_layout_is_principal_not_concrete_fallback(self):
        source = """
make(int offset) {return (int x,step=offset+x) {return x+step}}
box(value) {return () {return value}}
counter(int first) {
    mut next=first
    return move () {next+=1;return next-1}
}
linear(close) struct Lease {int id}
close(Lease lease) {id=destruct lease;print(id)}
finish_later(Lease lease) {return () {close(lease)}}
print(make(7)(3),box(4)(),box(true)())
mut take=counter(20)
print(take(),take())
let done=finish_later(Lease(9))
done()
"""
        self.source(source)
        report=self.command("lower","--inference-all","--require-algebraic-result").stdout
        for function in (b"make",b"box",b"counter",b"finish_later"):
            self.assertIn(function+b": algebraic result lambda",report)
        self.assertNotIn(b"inference gap:",report)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"13 4 true\n20 21\n9\n")
        self.command("build","--no-type-seed")
        reference=(self.work/"main").read_bytes()
        self.command("build","--no-cache")
        self.assertEqual(reference,(self.work/"main").read_bytes())

    def test_default_authoritative_generic_capture_method_and_builtin_results(self):
        self.source("""
generic T
struct Box { T value }
make(x) { return Box(x) }
dataclass Score { int value
    adjusted(int delta) { return value + delta }
}
sum2(int n) {
    offset = 3
    f = (x) { return x + offset }
    return f(n)
}
wide(str text) { return utf16(text) }
parse(str text) { return int.parse(text) }
repeat(str text, int n) { return text*n }
same(list(int) a, list(int) b) { return a==b }
print(make(5), Score(10).adjusted(3), sum2(7), wide("abc"), parse("42"), repeat("ab",2), same([1],[1]))
""")
        report = self.command("lower", "--inference").stdout
        for signature in (b"make: algebraic result Box(int)", b"adjusted: algebraic result int",
                          b"lambda: algebraic result int", b"sum2: algebraic result int",
                          b"wide: algebraic result utf16", b"parse: algebraic result int",
                          b"repeat: algebraic result str", b"same: algebraic result bool"):
            self.assertIn(signature, report)
        self.assertEqual(self.command("run").stdout, b"Box(value=5) 13 10 abc 42 abab true\n")
        self.command("build", "--no-type-seed")
        reference = (self.work / "main").read_bytes()
        self.command("build", "--no-cache")
        self.assertEqual(reference, (self.work / "main").read_bytes())

    def test_default_inference_for_linear_destruct_dispatch_and_consuming_loops(self):
        self.source("""
linear(close) struct Lease { int id }
close(Lease lease) { id = destruct lease; print(id) }
use(int id) { reservation = Lease(id); close(reservation) }
interface Sensor { int read() }
class Gauge { int level; read() { return this.level } }
read_sensor(dyn Sensor sensor) { return sensor.read() }
class Fixed { read() { return 7 } }
choose(int n) {
    if n<0 { print("low"); return }
    else if n>0 { print("high") }
    else { print("zero") }
}
pairs(list(int) xs) {
    for a,b in ((x,y) for x in xs for y in xs if x<y) { return a+b }
    return -1
}
replace(str text) { return text.replace("a","z") }
union Op { Push(int value); Add() }
count(list(Op) ops) {
    n=0
    for op in ops { match op { Push(_) => n+=1; Add() => continue } }
    return n
}
use(3)
print(read_sensor(Gauge(4)), read_sensor(Fixed()), pairs([1,2]), replace("ab"), count([Push(3),Add()]))
choose(-1); choose(0); choose(1)
""")
        report = self.command("lower", "--inference").stdout
        for signature in (b"read: algebraic result int", b"read_sensor: algebraic result int",
                          b"count: algebraic result int", b"replace: algebraic result str",
                          b"pairs: algebraic result int", b"choose: algebraic result void",
                          b"use: algebraic result void", b"close: algebraic result void"):
            self.assertIn(signature, report)
        self.assertNotIn(b"inference gap:", report)
        self.assertEqual(self.command("run").stdout, b"3\n4 7 3 zb 1\nlow\nzero\nhigh\n")

    def test_inference_report_labels_explicit_disabled_fallback(self):
        self.source("int declared(int n) { return n }\ninferred(n) { return declared(n) }\nprint(inferred(1))")
        report = self.command("lower", "--inference", "--no-type-seed").stdout
        self.assertIn(b"explicitly declared result, not inferred", report)
        self.assertIn(b"disabled by --no-type-seed", report)

    def test_default_nonreturning_statement_and_forwarding(self):
        self.source("""
stop() { panic("stop") }
relay() { stop() }
match relay() { panic(reason) => print(reason) }
""")
        report = self.command("lower", "--inference").stdout
        for name in (b"stop", b"relay"):
            self.assertIn(name + b": algebraic result never", report)
        self.assertEqual(self.command("run").stdout, b"stop\n")

    def test_range_membership_uses_two_comparison_constraints(self):
        source = """
between(x,lo,hi) { return x in lo..hi }
price(int age) { return 2 if age in 0..12 else 7 }
print(between(3,1,4),between(1.5,1.0,2.0),between(4,5,2),price(8))
"""
        for name in ("between", "price"):
            self.assertIn(b"bool", self.report(source,name).stdout)
            self.assertEqual(self.command("run","--check-principal",name).stdout,b"true true false 2\n")
        self.assertIn(b"membership does not chain",self.report("bad() { return 2 in 1..3 in [true] }","bad",1).stderr)

    def test_contains_method_membership_uses_method_inference(self):
        source = """
dataclass Span { int lo; int hi
    contains(int v) { return lo <= v && v < hi }
}
dataclass Grid { int w; int h
    contains((int,int) p) { return p.0 in 0..w-1 && p.1 in 0..h-1 }
}
has(c,x) { return x in c }
test_span(Span s,int n) { return has(s,n) }
inside(Grid g,(int,int) p) { return has(g,p) }
print(test_span(Span(2,5),3),test_span(Span(2,5),5),has([1,2],1),inside(Grid(3,2),(2,1)))
"""
        for name in ("has","test_span","inside"):
            self.assertIn(b"bool",self.report(source,name).stdout)
            self.assertEqual(self.command("run","--check-principal",name).stdout,b"true false true true\n")
        bad = """
class Bad { contains(int v) { return 1 } }
wrong(Bad b,int n) { return n in b }
"""
        self.assertIn(b"incompatible types",self.report(bad,"wrong",1).stderr)

    def test_text_and_tainted_contains_membership(self):
        source = """
dataclass Limit { int low
    contains(tainted int n) { return n>=low }
}
has(Limit c,tainted int n) { return n in c }
bytes(str s) { return "bc" in s && 97 in s }
wide(utf16 s,utf16 part) { return part in s }
print(has(Limit(2),3),bytes("abc"),wide(utf16("abc"),utf16("bc")))
"""
        self.assertIn(b"tainted bool",self.report(source,"has").stdout)
        self.assertEqual(self.command("run","--check-principal","has").stdout,b"true true true\n")
        for name in ("bytes","wide"):
            self.assertIn(b"bool",self.report(source,name).stdout)
            self.assertEqual(self.command("run","--check-principal",name).stdout,b"true true true\n")
        bad="bad(utf16 s) { return \"abc\" in s }"
        self.assertIn(b"mixing utf16",self.report(bad,"bad",1).stderr)

    def test_explicit_string_formatting_in_stored_generators(self):
        source = """
formatted(int n) { return str(n) }
from_view(str s) { return str(s[:]) }
invoice(int count) {
    let lines=("line "+str(n) for n in 1..count)
    print(lines.next()??"empty")
    for line in lines { print(line) }
}
print(formatted(12),from_view("abc"))
invoice(3)
"""
        for name in ("formatted","from_view","invoice"):
            out=self.report(source,name).stdout
            if name=="formatted": self.assertIn(b"str",out)
            if name=="from_view": self.assertIn(b"str_view",out)
            self.assertEqual(self.command("run","--check-principal",name).stdout,b"12 abc\nline 1\nline 2\nline 3\n")

    def test_uncalled_function_keeps_both_branch_bounds(self):
        out = self.report("choose(flag, left, right) { return left if flag else right }", "choose").stdout
        self.assertEqual(out, b"choose(flag: t0, left: t1, right: t2) -> t3\n"
                              b"  t0 <: tainted bool\n  t1 <: t3\n  t2 <: t3\n"
                              b"  conditional join if (t1, t2; predicate t0) -> t3\n")
        self.assertEqual(out, self.command("lower", "--principal", "choose", "--no-cache", "-j4").stdout)

    def test_implicit_typed_bindings_and_reassignments_share_storage_type(self):
        source = """
run(int count) {
    int total=0
    for i in 1..count { total+=i }
    int total=total+1
    return total
}
infer(value) { local=value; int local=3; return local }
"""
        self.assertIn(b"run(count: int) -> int",self.report(source,"run").stdout)
        inferred=self.report(source,"infer").stdout
        self.assertIn(b"t0 <: int",inferred)
        self.assertIn(b"int <: t0",inferred)
        self.source(source+"print(run(4),infer(7))")
        self.assertEqual(self.command("run","--check-principal","run").stdout,b"11 3\n")
        self.assertEqual(self.command("run","--check-principal","infer").stdout,b"11 3\n")
        bad="wrong() { int64 total=1; int total=2; return total }"
        self.assertIn(b"incompatible types",self.report(bad,"wrong",1).stderr)

    def test_immutable_string_view_storage_and_readonly_argument(self):
        bad = """
bad(str source) {
    mut str result = ""
    result = source[:]
    return result
}
"""
        self.assertIn(b"string view cannot replace a whole string binding",
                      self.report(bad,"bad",1).stderr)
        self.assertIn(b"-> str", self.report(bad.replace("source[:]", "copy(source[:])"), "bad").stdout)
        readonly = """
read(str value) { return value.len() }
pass_view(str source) { return read(source[:]) }
"""
        report = self.report(readonly,"pass_view").stdout
        self.assertIn(b"str_view <:", report)
        self.assertIn(b"int <: t1", report)
        self.source(readonly + 'print(pass_view("abc"))')
        self.assertEqual(self.command("run", "--check-principal", "pass_view").stdout, b"3\n")

    def test_callable_fields_in_nominal_records_and_tuple_lists(self):
        source = """
dataclass Item { str label; fn(int) -> int panic action }
inc(int n) { return n+1 }
trigger(Item item, int n) { return item.action(n) }
chain(list(Item) items, int n) {
    mut result = n
    for item in items { result = item.action(result) }
    return result
}
tuple_chain(list((str, fn(int) -> int panic)) items, int n) {
    mut result = n
    for label, action in items { result = action(result) }
    return result
}
let list(Item) items = [Item("one",inc), Item("two",inc)]
let list((str, fn(int) -> int panic)) pair = [("one",inc), ("two",inc)]
print(trigger(items[0],5),chain(items,5),tuple_chain(pair,5))
"""
        for name in ("trigger", "chain", "tuple_chain"):
            with self.subTest(name=name):
                out = self.report(source,name).stdout
                self.assertNotIn(b"method action",out)
                self.assertIn(b"int",out)
                self.assertEqual(self.command("run","--check-principal",name).stdout,b"6 7 7\n")

    def test_callable_fields_preserve_nested_argument_and_result_arrows(self):
        source = """
dataclass Ops { fn(fn(int) -> int panic, int) -> int panic run }
dataclass Factory { fn() -> fn(int) -> int panic make }
inc(int x) { return x+1 }
call_with(fn(int) -> int panic f,int x) { return f(x) }
fn(int) -> int panic make() { return inc }
execute(Ops ops,int x) { return ops.run(inc,x) }
factory_call(Factory f,int x) { return f.make()(x) }
print(execute(Ops(call_with),4),factory_call(Factory(make),8))
"""
        for name in ("execute","factory_call"):
            with self.subTest(name=name):
                self.assertIn(b"int",self.report(source,name).stdout)
                self.assertEqual(self.command("run","--check-principal",name).stdout,b"5 9\n")

    def test_callable_field_constraints_reject_invalid_application(self):
        prefix = "dataclass Item { fn(int) -> int panic action }\n"
        self.assertIn(b"expects 1 arguments",
                      self.report(prefix+"bad(Item x) { return x.action() }","bad",1).stderr)
        self.assertIn(b"incompatible types",
                      self.report(prefix+"bad(Item x) { return x.action(true) }","bad",1).stderr)

    def test_stored_generator_captures_and_owned_closure_principal(self):
        source = """
pull(list(int) xs,int k) {
    g=(x*k for x in xs if x>0)
    return g.next() ?? -1
}
counter(int start) {
    mut n=start
    return move () { n += 1; return n }
}
twice(int start) { mut c=counter(start); return c(),c() }
print(pull([0,2,3],7),twice(1))
"""
        for name in ("pull","counter","twice"):
            with self.subTest(name=name):
                self.assertIn(b"int",self.report(source,name).stdout)
                self.assertEqual(self.command("run","--check-principal",name).stdout,b"14 (2, 3)\n")

    def test_readonly_members_of_one_parameter_are_combined(self):
        out = self.report("choose(flag, row) { return row.id if flag else row.code }", "choose").stdout
        self.assertIn(b"t1 <: {id: t2}\n", out)
        self.assertIn(b"t1 <: {code: t3}\n", out)
        self.assertIn(b"t2 <: t4\n", out)
        self.assertIn(b"t3 <: t4\n", out)

    def test_open_generic_table_layouts_and_nested_constructor_fields(self):
        source="""
generic K,V
lookup_or(dict(K,V) items,K key,V fallback) { return items[key] ?? fallback }
generic K,V
dict(K,V) err singleton(K key,V value) {mut dict(K,V) out=dict(K,V)(); out[key]=value; return out}
generic T
contains(set(T) items,T key) { return key in items }
generic K,V
values(FlatDict(K,V) input) { return input.values() }
generic K,V
struct Directory { dict(K,V) entries }
generic K,V
lookup(Directory(K,V) info,K key,V fallback) {return info.entries[key] ?? fallback}
make(dict(int,str) source) {return Directory(source)}
print(lookup_or({"x":3},"x",9),lookup_or({1:true},2,false),singleton("a",4)["a"]??0,contains({1,2},2))
let FlatDict(int,int) table={1:2,3:4}
print(values(table).sum(),lookup(make({1:"a"}),1,"none"))
"""
        self.assertIn(b"items: dict(t0, t1)",self.report(source,"lookup_or").stdout)
        self.assertIn(b"-> dict(t0, t1)",self.report(source,"singleton").stdout)
        self.assertIn(b"items: set(t0)",self.report(source,"contains").stdout)
        self.assertIn(b"flat dict(t0, t1)",self.report(source,"values").stdout)
        self.assertIn(b"Directory(t0, t1)",self.report(source,"lookup").stdout)
        for name in ("lookup_or","singleton","contains","values","lookup","make"):
            with self.subTest(name=name):
                self.assertEqual(self.command("run","--check-principal",name).stdout,b"3 false 4 true\n6 a\n")
        wrong=source+'\nbad() { return lookup_or({1:2},"x",0) }\n'
        self.assertIn(b"incompatible types", self.report(wrong,"bad",1).stderr)

    def test_generic_set_and_table_methods_preserve_storage_and_outcomes(self):
        source = """
generic T
set(T) err unique(T x) { mut set(T) m=set(T)(); m.add(x); return m }
generic T
changes(set(T) src,set(T) more,T x,T y) {
    mut set(T) m=src
    m.add(x); m.discard(y); m.remove(x); m.update(more); m.clear()
    return m.len()
}
generic T
combine(set(T) a,set(T) b) { return a.union(b).intersection(a).difference(b) }
generic K,V
change_dict(dict(K,V) src,dict(K,V) more,K key,V fallback) {
    mut dict(K,V) m=src
    m.update(more); let value=m.pop(key)??fallback; m.clear()
    return value,m.len()
}
generic K,V
flat_change(FlatDict(K,V) src,FlatDict(K,V) more,K key,V fallback) {
    mut FlatDict(K,V) m=src
    m.update(more); let value=m.pop(key)??fallback; m.clear()
    return value,m.len()
}
FlatDict(int,int) a={1:2}
FlatDict(int,int) b={3:4}
print(1 in unique(1), "y" in unique("x"), changes({1,2},{4},3,2),
      combine({1,2},{2,3}),change_dict({1:2},{3:4},3,0),flat_change(a,b,3,0))
"""
        report = self.report(source,"unique").stdout
        self.assertIn(b"store t0 into t0", report)
        self.assertIn(b"err(OutOfMemory) err(RandomFailed)", report)
        self.assertNotIn(b"method add", report)
        report = self.report(source,"changes").stdout
        self.assertIn(b"outcomes none err", report)
        self.assertIn(b"store set(t0) into set(t0)", report)
        report = self.report(source,"combine").stdout
        for method in (b"method union", b"method intersection", b"method difference"):
            self.assertNotIn(method, report)
        for name in ("unique","changes","combine","change_dict","flat_change"):
            with self.subTest(name=name):
                self.assertEqual(self.command("run","--check-principal",name).stdout,
                                 b"true false 0 {1} (4, 0) (4, 0)\n")
        immutable = 'generic T\nbad(set(T) src,T x) { let set(T) frozen=src; frozen.add(x) }'
        self.assertIn(b"immutable table storage",self.report(immutable,"bad",1).stderr)
        bad_key = 'bad() { mut set(int) values={1}; values.add("x") }'
        self.assertIn(b"incompatible store type",self.report(bad_key,"bad",1).stderr)
        incompatible = 'bad() { FlatSet(int) a={1}; return a.union({2}) }'
        self.assertIn(b"incompatible store type",self.report(incompatible,"bad",1).stderr)

    def test_default_recursive_seed_infers_open_generic_table_results(self):
        source="""
generic K,V
dict(K,V) err singleton(K key,V value) {mut dict(K,V) out=dict(K,V)(); out[key]=value; return out}
generic K,V
recur(int n,K key,V value) { if n>0 {return recur(n-1,key,value)}; return singleton(key,value) }
print(recur(3,"a",7)["a"]??0,recur(2,1,true)[1]??false)
"""
        self.source(source)
        self.assertEqual(self.command("run","--no-cache").stdout,b"7 true\n")
        out=self.command("lower","--inference").stdout
        self.assertIn(b"recur: recursive seed result dict(str, int)",out)
        self.assertIn(b"recur: recursive seed result dict(int, bool)",out)
        self.assertIn(b"recursive result is unresolved",self.command("check","--no-type-seed",status=1).stderr)
        self.assertEqual(self.command("run","--check-principal","recur").stdout,b"7 true\n")

    def test_open_callable_defaults_contravariance_and_exact_generic_result(self):
        source = """
generic T, U
apply(T x, fn(T) -> U panic f) { return f(x) }
int panic shift(int x, int by=3) { return x+by }
bool positive(int n) { return n>0 }
good(uint8 n) { return apply(n,positive) }
print(apply(4,shift),good(1),good(0))
"""
        out=self.report(source,"apply").stdout
        self.assertIn(b"f: (t0) -> t1",out)
        self.assertEqual(self.command("run","--check-principal","apply").stdout,b"7 true false\n")
        self.assertEqual(self.command("run","--check-principal","good").stdout,b"7 true false\n")
        bad="""
generic T, U
apply(T x, fn(T) -> U f, U witness) { return f(x) }
uint8 small(int n) { return 1 }
bad() { return apply(1,small,2) }
"""
        self.assertIn(b"incompatible types in algebraic inference",self.report(bad,"bad",1).stderr)

    def test_explicit_discard_preserves_constraints_and_rejects_linear_owners(self):
        source="""
ignore(v) { _=v; return 3 }
worker(int x) {return x+1}
consume(list(int) xs) {
    _=xs.pop()
    _=ignore(xs[0])
    t=thread.start(worker,4)
    _=join(t)
    return xs.len()
}
print(ignore("abc"),consume([1,2,3]))
"""
        self.source(source)
        report=self.command("lower","--inference-all","--require-algebraic-result").stdout
        self.assertIn(b"ignore: algebraic result int",report)
        self.assertIn(b"consume: algebraic result int",report)
        self.assertNotIn(b"inference gap:",report)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"3 2\n")
        self.assertIn(b"discardable t0",self.report(source,"ignore").stdout)
        for invalid in (
            "worker(int x){return x}\nbad(){_=thread.start(worker,1)}",
            "ignore(v){_=v}\nworker(int x){return x}\nbad(){ignore(thread.start(worker,1))}",
        ):
            self.assertIn(b"cannot discard a linear value",self.report(invalid,"bad",1).stderr)

    def test_closure_created_outside_apply_keeps_its_solved_nominal_layout(self):
        source="""
supply(int value){print(value);return value}
fixed(){return 7}
make(int base) {
    return (int x=supply(base),int y=supply(x+base),int z=supply(rand()+base)) {return x,y,z}
}
f=make(3)
apply (rand=fixed) {
    print(f(z=supply(20)))
    print(f(5))
    print(f(6,7,8))
}
"""
        self.source(source)
        report=self.command("lower","--inference-all","--require-algebraic-result").stdout
        self.assertIn(b"make: algebraic result lambda",report)
        self.assertNotIn(b"inference gap:",report)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,
                         b"20\n3\n6\n(3, 6, 20)\n8\n10\n(5, 8, 10)\n(6, 7, 8)\n")
        self.command("build","--no-cache","--no-type-seed")
        baseline=(self.work/"main").read_bytes()
        self.command("build","--no-cache","--require-algebraic-result")
        self.assertEqual((self.work/"main").read_bytes(),baseline)
        self.source("make(){apply (alloc=arena){return (){xs=[1,2,3];return xs.len()}}}\nprint(make()())")
        self.assertIn(b"a function value cannot leave the apply block",self.command("check",status=1).stderr)
        self.source("""
make() {
    xs=[1,2,3]
    return (int x){return xs[0]+x}
}
forward(f,int x){return f(x)}
identity(f){return f}
apply (alloc=arena) {
    f=make()
    g=identity(f)
    print(forward(g,5))
}
""")
        report=self.command("lower","--inference-all","--require-algebraic-result").stdout
        self.assertIn(b"make: algebraic result lambda",report)
        self.assertIn(b"identity: algebraic result lambda",report)
        self.assertIn(b"forward: algebraic result int",report)
        self.assertNotIn(b"inference gap:",report)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"6\n")
        self.command("build","--no-type-seed","--no-cache")
        baseline=(self.work/"main").read_bytes()
        self.command("build","--require-algebraic-result","--no-cache")
        self.assertEqual((self.work/"main").read_bytes(),baseline)

    def test_returned_closure_materializes_nested_callable_captures(self):
        source="""
make(int offset) {
    step=(int v){return v+offset}
    return (fn(int) -> int panic callback){return callback(step(offset))}
}
deep(int offset) {
    inner=(int x){return x+offset}
    middle=(int x){return inner(x)*2}
    return (int x){return middle(x)+inner(x)}
}
first=make(7)
second=make(8)
triple=(v){return v*3}
f=deep(2)
g=deep(4)
print(first(triple),second(triple),f(3),g(3))
"""
        self.source(source)
        report=self.command("lower","--inference-all","--require-algebraic-result").stdout
        self.assertIn(b"make: algebraic result lambda",report)
        self.assertIn(b"deep: algebraic result lambda",report)
        self.assertNotIn(b"inference gap:",report)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"42 48 15 21\n")
        self.command("build","--no-type-seed","--no-cache")
        baseline=(self.work/"main").read_bytes()
        self.command("build","--require-algebraic-result","--no-cache")
        self.assertEqual((self.work/"main").read_bytes(),baseline)

    def test_dynamic_view_upcasts_preserve_receiver_and_readonly_list_contract(self):
        source="""
dyn class A {str name(){return "A"}}
dyn class B extends A {str name(){return "B"};int age(){return 3}}
class C extends B {str name(){return "C"};int age(){return 5}}
show(dyn A x){return x.name()}
forward(dyn B y){return y.age(),show(y)}
read_all(list(dyn A) xs){return xs[0].name()}
forward_all(list(dyn B) xs){return read_all(xs)}
from_owner(C c){return show(c)}
c=C()
b=B()
dyn B primary=c
dyn A alias=primary
print(forward(c),forward(b),primary.age(),alias.name(),forward_all([c,b]),from_owner(c))
"""
        self.source(source)
        report=self.command("lower","--inference-all","--require-algebraic-result").stdout
        self.assertIn(b"forward: algebraic result (int, str)",report)
        self.assertIn(b"forward_all: algebraic result str",report)
        self.assertIn(b"from_owner: algebraic result str",report)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"(5, C) (3, B) 5 C C C\n")
        self.assertIn(b"borrow view list",self.report(source,"forward_all").stdout)
        self.command("build","--no-cache","--no-type-seed")
        baseline=(self.work/"main").read_bytes()
        self.command("build","--no-cache","--require-algebraic-result")
        self.assertEqual((self.work/"main").read_bytes(),baseline)
        head="dyn class A{}\ndyn class B extends A{int bar(){return 2}}\n"
        scalar=head+"read(dyn B x){return x.bar()}\nbad(dyn A y){return read(y)}"
        self.assertIn(b"cannot borrow",self.report(scalar,"bad",1).stderr)
        owner=head+"read(dyn B x){return x.bar()}\nbad(A y){return read(y)}"
        self.assertIn(b"cannot borrow",self.report(owner,"bad",1).stderr)
        lists=head+"read(list(dyn B) xs){return xs[0].bar()}\nbad(list(dyn A) ys){return read(ys)}"
        self.assertIn(b"cannot borrow this dynamic view list",self.report(lists,"bad",1).stderr)

    def test_property_reads_use_the_shared_accessor_contract(self):
        source="""
interface Measure { int get value() }
class A { int x; get value() { return x } }
class B { get value() { return 9 } }
read(dyn Measure m) { return m.value }
both(list(dyn Measure) ms) { return ms[0].value, read(ms[1]) }
dyn class Item {
    int x
    int panic get twice() ensures result == old(x) + old(this).x { return x + x }
}
twice(dyn Item a) {return a.twice}
class Plain {int x;get triple(){return this.x*3}}
plain(Plain p){return p.triple,p.x}
a=A(3)
b=B()
print(both([a,b]),both([b,a]),twice(Item(4)),plain(Plain(3)))
"""
        self.source(source)
        report=self.command("lower","--inference-all","--require-algebraic-result").stdout
        for entry in (b"read: algebraic result int",b"both: algebraic result (int, int)",
                      b"twice: algebraic result int",b"plain: algebraic result (int, int)"):
            self.assertIn(entry,report)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"(3, 9) (9, 3) 8 (9, 3)\n")
        self.command("build","--no-cache","--no-type-seed")
        baseline=(self.work/"main").read_bytes()
        self.command("build","--no-cache","--require-algebraic-result")
        self.assertEqual((self.work/"main").read_bytes(),baseline)
        invalid="class A {int x;set value(int v){this.x=v}}\nbad(A a){return a.value}"
        self.assertIn(b"write-only property",self.report(invalid,"bad",1).stderr)

    def test_dynamic_method_default_keeps_contract_representation(self):
        source="""
dyn class Reader { read(int pos=1) {return pos} }
class Local extends Reader {
    read(int pos=3) {if pos<0 {return err("invalid")};return pos}
}
default_read(dyn Reader r) {return r.read()}
checked(dyn Reader r,int pos) {return match r.read(pos) {ok(n)=>n err(_)=>-1}}
print(Local().read(),default_read(Local()),checked(Local(),-5),checked(Reader(),-5))
"""
        self.source(source)
        report=self.command("lower","--inference-all","--require-algebraic-result").stdout
        self.assertIn(b"default_read: algebraic result int",report)
        self.assertNotIn(b"inference gap:",report)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"3 1 -1 -5\n")
        self.command("build","--no-cache","--no-type-seed")
        baseline=(self.work/"main").read_bytes()
        self.command("build","--no-cache","--require-algebraic-result")
        self.assertEqual((self.work/"main").read_bytes(),baseline)
        invalid="class R {read(uint8 pos=256){return pos}}\nbad(R r){return r.read()}"
        self.assertIn(b"literal does not fit uint8",self.report(invalid,"bad",1).stderr)

    def test_observations_are_typed_without_runtime_effects(self):
        source="""
positive(int n) {return n>0}
observe(int n) {
    sim.track(n)
    sim.track((n,positive(n)))
    target max(n) by positive(n) until 4
    return n
}
print(observe(1))
"""
        self.source(source)
        report=self.command("lower","--inference-all","--require-algebraic-result").stdout
        self.assertIn(b"observe: algebraic result int",report)
        self.assertNotIn(b"inference gap:",report)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"1\n")
        projection=self.report(source,"observe").stdout
        for requirement in (b"observable",b"numeric objective",b"observation key"):
            self.assertIn(requirement,projection)
        self.assertNotIn(b"effects io",projection)
        self.command("build","--no-cache","--require-algebraic-result")
        measured=(self.work/"main").read_bytes()
        self.source(source.replace("sim.track(n)","").replace("sim.track((n,positive(n)))","").replace("target max(n) by positive(n) until 4",""))
        self.command("build","--no-cache","--require-algebraic-result")
        self.assertEqual((self.work/"main").read_bytes(),measured)
        for invalid,reason in (
            ("bad(){target true}",b"target expects a numeric expression"),
            ("bad(){sim.track((1,2,3,4,5,6,7,8,9))}",b"at most 8 fields"),
            ('bad(){target 1 by "key"}',b"scalar projection"),
        ):
            self.assertIn(reason,self.report(invalid,"bad",1).stderr)

    def test_row_layout_annotations_keep_logical_list_constraints(self):
        source = """
dataclass Entry {int8 x; int y; int8 z}
gather() {
    soa xs=[Entry(1,2,3),Entry(4,5,6)]
    return xs
}
empty() {
    aos list(Entry) xs=[]
    xs.append(Entry(1,2,3))
    return xs[0].y
}
generic T
relayout(list(T) xs) { aosoa(8) rows=xs; return rows }
print(gather()[1].z,empty(),relayout(gather())[1].y)
"""
        self.source(source)
        report=self.command("lower","--inference-all","--require-algebraic-result").stdout
        self.assertIn(b"gather: algebraic result list(Entry)",report)
        self.assertIn(b"empty: algebraic result int",report)
        self.assertIn(b"relayout: algebraic result list(Entry)",report)
        self.assertNotIn(b"inference gap:",report)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"6 2 5\n")
        self.assertIn(b"row list",self.report(source,"relayout").stdout)
        self.assertIn(b"layout annotation requires a list of records or tuples",
                      self.report("bad(){ soa xs=[1,2];return xs }","bad",1).stderr)
        self.assertIn(b"layout annotation requires a new binding",
                      self.report("dataclass R {int x}\nbad(){ xs=[R(1)];soa xs=[R(2)] }","bad",1).stderr)

    def test_generic_defaults_use_supplied_type_witness(self):
        source = """
generic T
T choose(T x, T y=2) { return y }
narrow(fn(uint8) -> uint8 f, uint8 x) { return f(x) }
direct(uint8 x) { return choose(x) }
generic U
relay(U x) { return choose(x) }
generic T
T select(T x=2,T y=3) {return x}
leading(uint8 n) {return select(y=n)}
generic T
T from_list(list(T) xs,T y=2) {return y}
list_default(list(uint8) xs) {return from_list(xs)}
generic T
defaulted(T x=2) {return x}
list(uint8) xs=[1,2]
print(narrow(choose,10),direct(10),relay((uint8)10),leading(7),list_default(xs),defaulted())
"""
        self.source(source)
        report=self.command("lower","--inference-all","--require-algebraic-result").stdout
        for name in (b"narrow",b"direct",b"relay",b"leading",b"list_default"):
            self.assertIn(name+b": algebraic result uint8",report)
        self.assertIn(b"defaulted: algebraic result int",report)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"2 2 2 2 2 2\n")
        self.assertIn(b"store int into",self.report(source,"relay").stdout)
        self.command("build","--no-type-seed","--no-cache")
        baseline=(self.work/"main").read_bytes()
        self.command("build","--require-algebraic-result","--no-cache")
        self.assertEqual((self.work/"main").read_bytes(),baseline)
        invalid="""
generic T
T bad_default(T x,T y=256) {return y}
bad(uint8 n) {return bad_default(n)}
"""
        self.assertIn(b"literal does not fit uint8",self.report(invalid,"bad",1).stderr)

    def test_default_recursive_seed_handles_open_callable_result(self):
        source="""
generic T,U
recur(int n,T x,fn(T) -> U panic f) {
    if n>0 { return recur(n-1,x,f) }
    return f(x)
}
int panic plus(int x) {return x+1}
bool flag(int x) {return x>0}
print(recur(3,7,plus),recur(2,-1,flag))
"""
        self.source(source)
        self.assertEqual(self.command("run","--no-cache").stdout,b"8 false\n")
        out=self.command("lower","--inference").stdout
        self.assertIn(b"recur: recursive seed result int",out)
        self.assertIn(b"recur: recursive seed result bool",out)
        self.assertIn(b"recursive result is unresolved",self.command("check","--no-type-seed",status=1).stderr)
        self.assertEqual(self.command("run","--check-principal","recur").stdout,b"8 false\n")

    def test_callable_requirements_propagate_back_through_a_join(self):
        out = self.report("apply_either(flag, f, g, arg) { return (f if flag else g)(arg) }",
                          "apply_either").stdout
        self.assertIn(b"t1 <: (t3) -> t5\n", out)
        self.assertIn(b"t2 <: (t3) -> t5\n", out)

    def test_incompatible_lower_and_upper_bounds_are_rejected(self):
        result = self.report("bad(flag, f, arg) { return (f if flag else false)(arg) }", "bad", 1)
        self.assertIn(b"incompatible types in algebraic inference", result.stderr)
        self.assertEqual(result.stdout, b"")

    def test_named_functions_instantiate_independently(self):
        out = self.report("""
identity(x) { return x }
choose(flag, candidate) { return identity(candidate) if flag else identity(false) }
""", "choose").stdout
        self.assertIn(b"t0 <: tainted bool", out)
        self.assertNotIn(b"t1 <: bool", out)
        self.assertIn(b"bool <: ", out)

    def test_wrong_arity_and_recursive_calls_fail_closed(self):
        bad = self.report("id(x) { return x }\nrun(x) { return id(x, x) }", "run", 1)
        self.assertIn(b"too many arguments", bad.stderr)
        cycle = self.report("first(x) { return second(x) }\nsecond(x) { return first(x) }", "first", 1)
        self.assertIn(b"recursive principal inference", cycle.stderr)

    def test_recursive_constraint_cycles_share_active_function_bounds(self):
        source = """
first(flag, value) { if flag { return value }; return second(true, value) }
second(flag, value) { return first(flag, value) }
"""
        for name in ("first", "second"):
            out = self.report(source, name).stdout
            self.assertIn(f"{name}(flag: t0, value: t1) -> t".encode(), out)
            self.assertIn(b"t0 <: tainted bool", out)
            self.assertIn(b"t1 <: t", out)
        self.source(source + "print(first(false, 7), first(true, false))")
        self.assertEqual(self.command("run", "--check-principal", "first").stdout, b"7 false\n")
        self.source("""
flag_or_recur(flag, value) {
    if flag { return value }
    return flag_or_recur(value, false)
}
print(flag_or_recur(false, 7))
""")
        bad = self.command("check", "--check-principal", "flag_or_recur", status=1)
        self.assertIn(b"incompatible types in algebraic inference", bad.stderr)

    def test_grounded_recursion_can_infer_before_lowering_the_base_case(self):
        self.source("""
first(flag, value) {
    if flag { return second(false, value) }
    return value
}
second(flag, value) { return first(flag, value) }
print(first(true, 7), second(true, false))
""")
        report = self.command("lower", "--inference").stdout
        self.assertRegex(report, rb"first: (recursive seed|seedable) result int")
        self.assertRegex(report, rb"second: (recursive seed|seedable) result bool")
        self.assertEqual(self.command("run", "--no-cache").stdout, b"7 false\n")
        old = self.command("check", "--no-type-seed", status=1)
        self.assertIn(b"recursive result is unresolved", old.stderr)

    def test_default_recursive_solver_infers_lists_records_and_text_without_annotation(self):
        source = """
struct Box { int n }
total(list(int) xs, int n) {
    if n > 0 { return xs[n-1] + total(xs,n-1) }
    return 0
}
record_total(Box box, int n) {
    if n > 0 { return box.n + record_total(box,n-1) }
    return 0
}
repeat(str text, int n) {
    if n > 0 { return text + repeat(text,n-1) }
    return ""
}
build(list(int) xs, int n) {
    if n > 0 {
        mut tail = build(xs,n-1)
        tail.append(xs[n-1])
        return tail
    }
    let list(int) empty = []
    return empty
}
print(total([1,2,3],3),record_total(Box(4),3),repeat("ab",3),build([1,2,3],3))
"""
        self.source(source)
        report = self.command("lower", "--inference").stdout
        for name, type in ((b"total", b"int"), (b"record_total", b"int"),
                           (b"repeat", b"str"), (b"build", b"list(int)")):
            self.assertIn(name + b": recursive seed result " + type, report)
        self.assertEqual(self.command("run", "--no-cache").stdout, b"6 12 ababab [1, 2, 3]\n")
        self.assertIn(b"recursive result is unresolved", self.command("check", "--no-type-seed", status=1).stderr)

    def test_default_recursive_solver_handles_mutual_collection_input_and_fails_closed(self):
        self.source("""
first(list(int) xs,int n) {
    if n > 0 { return xs[n-1] + second(xs,n-1) }
    return 0
}
second(list(int) xs,int n) {
    if n > 0 { return xs[n-1] + first(xs,n-1) }
    return 0
}
print(first([1,2,3,4],4))
""")
        self.assertEqual(self.command("run").stdout, b"10\n")
        self.source("bad(list(int) xs) { return bad(xs)+1 }\nprint(bad([1]))")
        self.assertIn(b"recursive result is unresolved", self.command("check", status=1).stderr)
        self.source("""
bad(list(int) xs,int n) {
    if n > 0 { return xs[n-1]+bad(xs,n-1) }
    if n == 0 { return 0 }
    return true
}
print(bad([1],1))
""")
        self.assertIn(b"recursive result is unresolved", self.command("check", status=1).stderr)

    def test_recursive_results_after_the_base_case_match_existing_binaries(self):
        self.source("""
first(flag, value) {
    if flag { return value }
    return first(true, value)
}
flag = int.parse(read_line(stdin)) == 0
print(first(flag, 41), first(flag, true))
""")
        self.command("build", "--no-type-seed")
        reference = (self.work / "main").read_bytes()
        self.command("build", "--no-cache", "-j4")
        self.assertEqual(reference, (self.work / "main").read_bytes())
        self.assertEqual(self.command("run", stdin=b"1\n").stdout, b"41 true\n")

    def test_recursive_result_can_be_rechecked_as_an_argument(self):
        self.source("""
loop(flag, value) {
    if flag { return value }
    return loop(true, loop(true, value))
}
print(loop(false, 6))
""")
        self.assertIn(b"loop: recursive seed result int", self.command("lower", "--inference").stdout)
        self.assertEqual(self.command("run").stdout, b"6\n")

    def test_recursive_operation_can_use_an_independent_return_anchor(self):
        self.source("""
first(flag, value, step) {
    if flag { return second(false, value, step) + step }
    return value
}
second(flag, value, step) { return first(flag, value, step) }
print(first(true, 7, 5))
""")
        report = self.command("lower", "--inference").stdout
        self.assertIn(b"first: recursive seed result int", report)
        self.assertEqual(self.command("run", "--no-cache").stdout, b"12\n")
        old = self.command("check", "--no-type-seed", status=1)
        self.assertIn(b"recursive result is unresolved", old.stderr)

    def test_recursive_result_can_flow_through_an_inferred_local(self):
        self.source("""
compute(flag, value, step) {
    if flag {
        let saved = compute(false, value, step)
        return saved + step
    }
    return value
}
print(compute(true, 7, 5))
""")
        self.assertIn(b"compute: recursive seed result int", self.command("lower", "--inference").stdout)
        self.assertEqual(self.command("run", "--no-cache").stdout, b"12\n")

    def test_recursive_cycle_can_include_distinct_concrete_specializations(self):
        self.source("""
swap(flag, left, right) {
    if flag { return swap(false, right, left) }
    return true
}
print(swap(true, 7, false))
""")
        self.assertEqual(self.command("run", "--no-cache").stdout, b"true\n")
        old = self.command("check", "--no-type-seed", status=1)
        self.assertIn(b"recursive result is unresolved", old.stderr)

    def test_recursive_replay_rejects_conflicting_and_ungrounded_results(self):
        for source in ("""
mismatch(flag, value) {
    if flag { return mismatch(false, value) == value }
    return value
}
print(mismatch(true, 7))
""", """
unanchored(value) { return unanchored(value) + value }
print(unanchored(7))
"""):
            self.source(source)
            bad = self.command("check", "--no-cache", status=1)
            self.assertIn(b"recursive result is unresolved", bad.stderr)

    def test_real_calls_keep_types_and_emitted_bytes(self):
        self.source("""
identity(x) { return x }
print(identity(17), identity(true))
""")
        self.command("build", "--no-cache")
        expected = (self.work / "main").read_bytes()
        for jobs in ("-j1", "-j4", "-j4"):
            self.command("build", "--check-principal", "identity", jobs)
            self.assertEqual(expected, (self.work / "main").read_bytes())
        self.assertEqual(self.command("run", "--check-principal", "identity").stdout, b"17 true\n")

    def test_real_readonly_projection_accepts_additional_fields(self):
        self.source("""
class Item { int id; bool active }
class Other { int id; int count }
get_id(x) { return x.id }
print(get_id(Item(7, true)), get_id(Other(8, 0)))
""")
        self.assertEqual(self.command("run", "--check-principal", "get_id").stdout, b"7 8\n")

    def test_real_call_rejects_bad_primitive_or_projected_type(self):
        self.source("""
pick(flag, yes, no) { return yes if flag else no }
print(pick(3, 4, 5))
""")
        bad = self.command("check", "--check-principal", "pick", status=1)
        self.assertIn(b"incompatible types in algebraic inference", bad.stderr)
        self.source("""
class Item { int id }
get_active(x) { return x.active }
print(get_active(Item(7)))
""")
        missing = self.command("check", "--check-principal", "get_active", status=1)
        self.assertIn(b"algebraic inference requires field 'active'", missing.stderr)
        self.source("""
class Item { int active }
pick(x, yes, no) { return yes if x.active else no }
print(pick(Item(7), 8, 9))
""")
        wrong = self.command("check", "--check-principal", "pick", status=1)
        self.assertIn(b"incompatible types in algebraic inference", wrong.stderr)

    def test_real_call_check_refuses_to_claim_an_unused_function(self):
        self.source("identity(x) { return x }")
        unused = self.command("check", "--check-principal", "identity", status=1)
        self.assertIn(b"--check-principal requires a concrete use", unused.stderr)

    def test_supported_scalar_results_use_algebraic_inference_by_default(self):
        self.source("""
identity(x) { return x }
pick(flag, a, b) { return a if flag else b }
flag = int.parse(read_line(stdin)) == 0
print(identity(7), identity(true), pick(flag, 8, 9))
""")
        report = self.command("lower", "--inference").stdout
        self.assertIn(b"identity: algebraic result int\n", report)
        self.assertIn(b"identity: algebraic result bool\n", report)
        self.assertIn(b"pick: algebraic result int\n", report)
        self.assertNotIn(b"algebraic result", self.command("lower", "--inference", "--no-type-seed").stdout)
        self.command("build", "--no-type-seed")
        reference = (self.work / "main").read_bytes()
        for flags in (("--no-cache", "-j1"), ("-j4",), ("-j4",)):
            self.command("build", *flags)
            self.assertEqual(reference, (self.work / "main").read_bytes())
        self.assertEqual(self.command("run", stdin=b"1\n").stdout, b"7 true 9\n")

    def test_other_programs_keep_existing_inference_and_diagnostics(self):
        source = """
pick(flag, a, b) { return a if flag else b }
print(pick(read_line(stdin).len() == 0, 7, 8.5))
"""
        self.source(source)
        self.assertIn(b"pick: algebraic result tainted double", self.command("lower", "--inference").stdout)
        before = self.command("run", "--no-type-seed", stdin=b"text\n")
        after = self.command("run", stdin=b"text\n")
        self.assertEqual((before.stdout, before.stderr), (after.stdout, after.stderr))
        self.source("pick(flag, a, b) { return a if flag else b }\nprint(pick(9, 1, 2))")
        old = self.command("check", "--no-type-seed", status=1)
        new = self.command("check", status=1)
        self.assertEqual(old.stderr, new.stderr)

    def test_tainted_predicates_keep_boolean_bounds_and_choice_qualifiers(self):
        source = """
noinline select(tainted bool flag,int a,double b) { return a if flag else b }
noinline branch(tainted bool flag,int a,int b) { if flag { return a }; return b }
noinline relay(tainted str text,tainted bool flag) {
    value=text
    if flag { value="7" }
    return int.parse(value)
}
run() {
    text=read_line(stdin)
    flag=text.len()>2
    print(select(flag,4,2.5),branch(flag,4,2),relay(text,flag))
}
run()
"""
        self.source(source)
        for data, expected in ((b"12\n",b"2.5 2 12\n"), (b"123\n",b"4.0 4 7\n")):
            self.assertEqual(self.command("run","--require-algebraic-result",stdin=data).stdout,expected)
        report=self.command("lower","--inference").stdout
        self.assertIn(b"select: algebraic result tainted double",report)
        self.assertIn(b"branch: algebraic result int",report)
        self.assertIn(b"relay: algebraic result int",report)
        self.command("build","--no-type-seed","--no-cache")
        reference=(self.work/"main").read_bytes()
        self.command("build","--require-algebraic-result","--no-cache")
        self.assertEqual(reference,(self.work/"main").read_bytes())
        self.source("bad(tainted bool flag) { int result=1 if flag else 2; return result }\nprint(bad(true))")
        self.assertIn(b"tainted",self.command("check",status=1).stderr)

    def test_scalar_widths_and_conditions_match_previous_inference(self):
        kinds = ["int8", "uint8", "int16", "uint16", "int", "uint32", "int64", "uint64", "float", "double"]
        declarations = "pick(flag, a, b) { return a if flag else b }\n"
        declarations += "flag = int.parse(read_line(stdin)) == 0\n"
        for kind in kinds:
            declarations += f"print(pick(flag, ({kind}) 12, ({kind}) 3))\n"
        self.source(declarations + "print(pick(flag, false, true))\n")
        for stdin in (b"0\n", b"1\n"):
            actual = self.command("run", stdin=stdin)
            expected = self.command("run", "--no-type-seed", stdin=stdin)
            self.assertEqual((actual.stdout, actual.stderr), (expected.stdout, expected.stderr))

    def test_nested_record_reads_and_direct_calls_use_algebraic_results(self):
        self.source("""
class Reading { int value }
class Row { bool valid; Reading reading }
choose(row, other) { return row.reading.value if row.valid else other }
relay(row, other) { return choose(row, other) }
print(relay(Row(true, Reading(17)), 8), relay(Row(false, Reading(17)), 9))
""")
        report = self.command("lower", "--inference").stdout
        self.assertIn(b"choose: algebraic result int\n", report)
        self.assertIn(b"relay: algebraic result int\n", report)
        self.command("build", "--no-type-seed")
        reference = (self.work / "main").read_bytes()
        self.command("build", "--no-cache", "-j4")
        self.assertEqual(reference, (self.work / "main").read_bytes())
        self.assertEqual(self.command("run").stdout, b"17 9\n")

    def test_named_function_application_keeps_argument_types_independent(self):
        self.source("""
id(value) { return value }
relay(flag, value) { return id(value) if id(flag) else id(value) }
print(relay(true, 15), relay(false, false))
""")
        report = self.command("lower", "--inference").stdout
        self.assertIn(b"relay: algebraic result int\n", report)
        self.assertIn(b"relay: algebraic result bool\n", report)
        self.assertEqual(self.command("run").stdout, b"15 false\n")

    def test_effectful_callees_and_unresolved_recursion_keep_effect_checks(self):
        self.source("""
observe(value) { print(value); return value }
relay(value) { return observe(value) }
print(relay(4))
""")
        report = self.command("lower", "--inference").stdout
        self.assertIn(b"relay: algebraic result int\n", report)
        self.assertEqual(self.command("run").stdout, b"4\n4\n")
        self.source("left(x) { return right(x) }\nright(x) { return left(x) }\nprint(left(1))")
        old = self.command("check", "--no-type-seed", status=1)
        new = self.command("check", status=1)
        self.assertEqual(old.stderr, new.stderr)

    def test_explicit_immutable_locals_work_in_report_and_default(self):
        out = self.report("""
pick(flag, row, other) {
    let member = row.id
    let chosen = member if flag else other
    return chosen
}
""", "pick").stdout
        self.assertIn(b"t1 <: {id: t3}", out)
        self.assertIn(b"t3 <: t4", out)
        self.source("""
class Reading { int id }
read(row) { return row.id }
pick(flag, row, other) {
    let member = read(row)
    let chosen = member if flag else other
    return chosen
}
flag = int.parse(read_line(stdin)) == 0
print(pick(flag, Reading(17), 8))
""")
        self.assertIn(b"pick: algebraic result int", self.command("lower", "--inference").stdout)
        self.command("build", "--no-type-seed")
        reference = (self.work / "main").read_bytes()
        self.command("build", "--no-cache", "-j4")
        self.assertEqual(reference, (self.work / "main").read_bytes())
        for data, value in ((b"0\n", b"17\n"), (b"1\n", b"8\n")):
            expected = self.command("run", "--no-type-seed", stdin=data)
            self.assertEqual(self.command("run", stdin=data).stdout, expected.stdout)
            self.assertEqual(expected.stdout, value)

    def test_generated_binding_chains_match_legacy_across_scalar_widths(self):
        kinds = ("int8", "uint8", "int16", "uint16", "int", "uint32", "int64", "uint64",
                 "float", "double", "bool")
        source = ["echo(x) { return x }", "flag = int.parse(read_line(stdin)) == 0"]
        for i, kind in enumerate(kinds):
            first, second = ("true", "false") if kind == "bool" else (f"({kind}) 12", f"({kind}) 3")
            source.extend((
                f"pick{i}(flag, left, right) {{ let a = echo(left); let b = echo(right); "
                "let c = a if flag else b; return c }",
                f"print(pick{i}(flag, {first}, {second}))",
            ))
        self.source("\n".join(source))
        report = self.command("lower", "--inference").stdout
        for i, kind in enumerate(kinds):
            self.assertIn(f"pick{i}: algebraic result {kind}\n".encode(), report)
        for data in (b"0\n", b"1\n"):
            before = self.command("run", "--no-type-seed", "--no-cache", stdin=data)
            after = self.command("run", "--no-cache", stdin=data)
            self.assertEqual((before.stdout, before.stderr), (after.stdout, after.stderr))

    def test_mutable_locals_keep_the_initializer_type_across_branches(self):
        source = """
change(flag, initial, replacement) {
    mut value = initial
    if flag { value = replacement }
    return value
}
"""
        out = self.report(source, "change").stdout
        self.assertIn(b"change(flag: t0, initial: t1, replacement: t2) -> t1", out)
        self.assertIn(b"store t2 into t1", out)
        self.source(source + """
flag = int.parse(read_line(stdin)) == 0
print(change(flag, 5, 8), change(flag, false, true))
""")
        report = self.command("lower", "--inference").stdout
        self.assertIn(b"change: algebraic result int", report)
        self.assertIn(b"change: algebraic result bool", report)
        self.command("build", "--no-type-seed")
        reference = (self.work / "main").read_bytes()
        self.command("build", "--no-cache", "-j4")
        self.assertEqual(reference, (self.work / "main").read_bytes())
        self.assertEqual(self.command("run", "--check-principal", "change", stdin=b"0\n").stdout, b"8 true\n")
        self.assertEqual(self.command("run", stdin=b"1\n").stdout, b"5 false\n")

    def test_writes_do_not_widen_or_replace_the_storage_type(self):
        source = "change(a, b) { mut value = a; value = b; return value }"
        self.source(source + "\nprint(change(7, false))")
        old = self.command("check", "--no-type-seed", status=1)
        new = self.command("check", status=1)
        self.assertEqual(old.stderr, new.stderr)
        check = self.command("check", "--check-principal", "change", status=1)
        self.assertIn(b"incompatible store type in algebraic inference", check.stderr)

        self.source(source + "\nprint(change((int64) 7, (int8) 3))")
        self.assertEqual(self.command("run", "--check-principal", "change").stdout, b"3\n")
        self.assertIn(b"change: algebraic result int64", self.command("lower", "--inference").stdout)

    def test_explicit_scalar_parameter_types_constrain_the_result(self):
        source = """
change(bool flag, int64 first, int64 replacement) {
    mut value = first
    if flag { value = replacement }
    return value
}
"""
        out = self.report(source, "change").stdout
        self.assertIn(b"change(flag: bool, first: int64, replacement: int64) -> int64", out)
        self.assertIn(b"store int64 into int64", out)
        self.source(source + """
relay(flag, left, right) { return change(flag, left, right) }
print(relay(true, (int64) 7, (int64) 8), relay(false, (int64) 3, (int64) 4))
""")
        report = self.command("lower", "--inference").stdout
        self.assertIn(b"change: algebraic result int64", report)
        self.assertIn(b"relay: algebraic result int64", report)
        self.assertEqual(self.command("run", "--check-principal", "change").stdout, b"8 3\n")

    def test_scalar_annotations_fix_local_storage_before_subsequent_writes(self):
        source = "change(a, b) { mut int64 value = a; value = b; let int64 result = value; return result }"
        out = self.report(source, "change").stdout
        self.assertIn(b"change(a: t0, b: t1) -> int64", out)
        self.assertIn(b"store t0 into int64", out)
        self.assertIn(b"store t1 into int64", out)
        self.source(source + "\nprint(change((int64) 9, (int64) 3))")
        self.assertIn(b"change: algebraic result int64", self.command("lower", "--inference").stdout)
        self.assertEqual(self.command("run", "--check-principal", "change").stdout, b"3\n")
        self.source(source + "\nprint(change((int8) 9, (int8) 3))")
        self.assertIn(b"change: algebraic result int64", self.command("lower", "--inference").stdout)
        self.assertEqual(self.command("run", "--check-principal", "change").stdout, b"3\n")

    def test_implicit_call_conversion_stays_with_ordinary_argument_rules(self):
        self.source("""
view(bool flag, int64 v) { return v if flag else v }
relay(flag, v) { return view(flag, v) }
print(relay(true, (int8) 4))
""")
        self.assertIn(b"relay: algebraic result int64", self.command("lower", "--inference").stdout)
        self.assertEqual(self.command("run").stdout, b"4\n")

    def test_compound_writes_share_operator_and_store_constraints(self):
        self.source("""
change(x, y) { mut value = x; value |= y; return value }
print(change(5, 8))
""")
        self.assertIn(b"change: algebraic result int", self.command("lower", "--inference").stdout)
        self.assertEqual(self.command("run", "--check-principal", "change").stdout, b"13\n")

    def test_value_parameter_storage_uses_algebraic_write_constraints(self):
        self.source("""
noinline calc(wrap int a,wrap int b,int n) {
    for i in 1..n {
        a=a*3+b
        b^=a
    }
    return a+b
}
noinline add(x) {x=x+1;return x}
noinline swap(int a,int b) {a,b=b,a;return (a,b)}
a,b=swap(3,7)
print(calc(1,2,2),add(5),a,b)
""")
        report=self.command("lower","--inference-all","--require-algebraic-result").stdout
        for name in (b"calc: algebraic result wrap int",b"add: algebraic result int",b"swap: algebraic result"):
            self.assertIn(name,report)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"39 6 7 3\n")
        self.source("""
edit(text) {text += "b";return text}
forward(text) {return edit(text)}
growable(str) s="a"
print(forward(s),s)
""")
        report=self.command("lower","--inference-all","--require-algebraic-result").stdout
        self.assertIn(b"edit: algebraic result",report)
        self.assertIn(b"forward: algebraic result",report)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"ab a\n")

    def test_duplicate_or_immutable_reassignment_preserves_diagnostics(self):
        for statements in ("let x = true", "let y = x; let y = false",
                           "let y = x; y = false"):
            with self.subTest(statements=statements):
                self.source(f"bad(x) {{ {statements}; return x }}\nprint(bad(true))")
                before = self.command("check", "--no-type-seed", status=1)
                after = self.command("check", status=1)
                self.assertEqual(before.stderr, after.stderr)

    def test_statement_branches_join_every_return_and_leave_local_scopes(self):
        source = """
select(flag, nested, left, center, right) {
    if flag {
        let candidate = left
        if nested { return candidate }
        return center
    }
    let candidate = right
    return candidate
}
"""
        out = self.report(source, "select").stdout
        self.assertIn(b"t0 <: tainted bool", out)
        self.assertIn(b"t1 <: tainted bool", out)
        for param in (2, 3, 4):
            self.assertIn(f"t{param} <: t".encode(), out)
        self.source(source + """
flag = int.parse(read_line(stdin)) == 0
print(select(flag, true, 1, 3, 5), select(flag, false, 2, 4, 6))
""")
        self.assertIn(b"select: algebraic result int", self.command("lower", "--inference").stdout)
        self.command("build", "--no-type-seed")
        reference = (self.work / "main").read_bytes()
        self.command("build", "--no-cache", "-j4")
        self.assertEqual(reference, (self.work / "main").read_bytes())
        self.assertEqual(self.command("run", stdin=b"0\n").stdout, b"1 4\n")
        self.assertEqual(self.command("run", stdin=b"1\n").stdout, b"5 6\n")

    def test_statement_branches_keep_mixed_joins_and_missing_paths(self):
        self.source("""
select(flag, a, b) { if flag { return a } else { return b } }
print(select(int.parse(read_line(stdin)) == 0, 7, 8.5))
""")
        self.assertIn(b"select: algebraic result double", self.command("lower", "--inference").stdout)
        self.assertEqual(self.command("run", stdin=b"0\n").stdout, b"7.0\n")
        self.source("select(flag, a) { if flag { return a } }\nprint(select(true, 7))")
        before = self.command("check", "--no-type-seed", status=1)
        after = self.command("check", status=1)
        self.assertEqual(before.stderr, after.stderr)
        self.assertIn(b"missing return", after.stderr)
        self.source("select(flag, a) { if flag { let local = a }; return local }\nprint(select(true, 7))")
        before = self.command("check", "--no-type-seed", status=1)
        after = self.command("check", status=1)
        self.assertEqual(before.stderr, after.stderr)

    def test_imported_calls_and_transitive_edits_preserve_inference(self):
        leaf = self.work / "leaf.q"
        leaf.write_text("select(flag, left, right) { return left if flag else right }\n")
        (self.work / "helper.q").write_text(
            '#from "leaf.q" import select\nrelay(flag, a, b) { return select(flag, a, b) }\n'
        )
        self.source("""
#import "helper.q" as helper
#from "leaf.q" import select
qualified(flag, a, b) { return helper.relay(flag, a, b) }
direct(flag, a, b) { return select(flag, a, b) }
flag = int.parse(read_line(stdin)) == 0
print(qualified(flag, 7, 8), direct(flag, false, true))
""")
        report = self.command("lower", "--inference").stdout
        self.assertIn(b"qualified: algebraic result int", report)
        self.assertIn(b"direct: algebraic result bool", report)
        out = self.command("lower", "--principal", "qualified").stdout
        self.assertIn(b"t0 <: tainted bool", out)
        self.command("build", "--no-type-seed")
        reference = (self.work / "main").read_bytes()
        self.command("build", "-j4")
        self.assertEqual(reference, (self.work / "main").read_bytes())
        self.assertEqual(self.command("run", stdin=b"0\n").stdout, b"7 false\n")
        leaf.write_text("select(flag, left, right) { return right if flag else left }\n")
        self.assertEqual(self.command("run", stdin=b"0\n").stdout, b"8 true\n")

    def test_qualified_imports_do_not_accept_private_members(self):
        (self.work / "hidden.q").write_text("_hidden(x) { return x }\n")
        self.source('#import "hidden.q" as h\ncall(x) { return h._hidden(x) }\nprint(call(7))')
        before = self.command("check", "--no-type-seed", status=1)
        after = self.command("check", status=1)
        self.assertEqual(before.stderr, after.stderr)
        self.assertIn(b"private", after.stderr)

    def test_checked_bounds_cover_non_scalar_values_and_effectful_functions(self):
        self.source("""
recordout(flag, a, b) {
    if flag { return a }
    print(false)
    return b
}
listout(flag, a, b) {
    if flag { return a }
    return b
}
wordout(flag, a, b) {
    if flag { return a }
    return b
}
class Pair { int key; bool valid }
flag = int.parse(read_line(stdin)) == 0
print(recordout(flag, Pair(1, true), Pair(2, false)).key)
print(listout(flag, [3, 4], [5, 6]))
print(wordout(flag, "aa", "bb"))
""")
        report = self.command("lower", "--inference").stdout
        self.assertIn(b"recordout: algebraic result Pair", report)
        self.assertIn(b"listout: algebraic result list(int)", report)
        self.assertIn(b"wordout: algebraic result", report)
        for data, expected in ((b"0\n", b"1\n[3, 4]\naa\n"),
                               (b"1\n", b"false\n2\n[5, 6]\nbb\n")):
            self.assertEqual(self.command("run", stdin=data).stdout, expected)

    def test_concrete_lower_bound_joins_keep_integer_representations(self):
        self.source("""
choose(flag, a, b) { if flag { return a }; return b }
flag = int.parse(read_line(stdin)) == 0
print(choose(flag, (int8) -12, (uint8) 250))
print(choose(flag, (int16) -1000, (uint16) 57000))
""")
        report = self.command("lower", "--inference").stdout
        self.assertIn(b"choose: algebraic result int16", report)
        self.assertIn(b"choose: algebraic result int", report)
        self.assertEqual(self.command("run", stdin=b"0\n").stdout, b"-12\n-1000\n")
        self.assertEqual(self.command("run", stdin=b"1\n").stdout, b"250\n57000\n")

    def test_solver_accepts_wide_functions_records_and_local_scopes(self):
        names = ", ".join(f"arg{i}" for i in range(64))
        values = ", ".join(str(i) for i in range(64))
        self.source(f"wide({names}) {{ return arg63 }}\nprint(wide({values}))")
        report = self.command("lower", "--principal", "wide").stdout
        self.assertIn(b"arg63: t63) -> t63", report)
        self.assertEqual(self.command("run", "--check-principal", "wide").stdout, b"63\n")
        names = "; ".join(f"int field{i}" for i in range(18))
        values = ", ".join(str(i) for i in range(18))
        aliases = "; ".join(f"let alias{i} = arg" for i in range(18))
        self.source(f"class Wide {{ {names} }}\nread(arg) {{ {aliases}; return alias17.field17 }}\n"
                    f"print(read(Wide({values})))")
        report = self.command("lower", "--principal", "read").stdout
        self.assertIn(b"t0 <: {field17: t1}", report)
        self.assertEqual(self.command("run", "--check-principal", "read").stdout, b"17\n")

    def test_principal_effect_rows_flow_through_direct_and_recursive_calls(self):
        source = """
first(flag, value) {
    if flag { print(value); return value }
    return second(true, value)
}
second(flag, value) { return first(flag, value) }
"""
        for name in ("first", "second"):
            self.assertIn(b"effects io.write\n", self.report(source, name).stdout)
        self.source(source + "print(second(false, true))")
        self.assertEqual(self.command("run", "--check-principal", "second").stdout, b"true\ntrue\n")

    def test_resource_guards_are_deferred_and_handlers_remove_them(self):
        source = """
bool panic(StackOverflow) limited(bool flag) stack(1024) { return flag }
bool plain(bool flag) heap(0, static) { return flag }
bool err(TooDeep) recurse(bool flag) recursion(2) {
    if flag { return true }
    return recurse(flag)
}
bool wrapped(bool flag) { return limited(flag) }
bool handled(bool flag) {
    match limited(flag) { ok(value)=>{ return value } panic(StackOverflow _)=>{ return false } }
}
"""
        report=self.report(source,"limited").stdout
        self.assertIn(b"deferred reasons panic(StackOverflow)",report)
        self.assertNotIn(b"  outcomes",report)
        self.assertIn(b"deferred reasons err(OutOfMemory)",self.report(source,"plain").stdout)
        self.assertIn(b"deferred reasons err(TooDeep)",self.report(source,"recurse").stdout)
        self.assertIn(b"deferred reasons panic(StackOverflow)",self.report(source,"wrapped").stdout)
        report=self.report(source,"handled").stdout
        self.assertNotIn(b"deferred reasons",report)
        self.assertNotIn(b"  effects",report)
        self.source(source+"print(plain(true),wrapped(true),handled(false),recurse(true))\nmatch recurse(false) {err(e)=>print(e)}")
        self.assertEqual(self.command("run","--check-principal","recurse").stdout,b"true true false true\nTooDeep\n")
        self.assertEqual(self.command("run","--check-principal","limited").stdout,b"true true false true\nTooDeep\n")
        self.assertEqual(self.command("run","--check-principal","plain").stdout,b"true true false true\nTooDeep\n")
        self.assertEqual(self.command("run","--check-principal","handled").stdout,b"true true false true\nTooDeep\n")
        # An unresolved symbolic guard does not bypass the native resource proof.
        self.source("int small() stack(0) {return 1}\nprint(small())")
        self.assertIn(b"panic",self.command("check","--check-principal","small",status=1).stderr)

    def test_effect_rows_do_not_execute_or_charge_a_returned_function_value(self):
        source = """
observe(flag) { print(flag); return flag }
keep(callback) { return callback }
obtain() { return keep(observe) }
"""
        report = self.report(source, "obtain").stdout
        self.assertNotIn(b"  effects", report)
        self.assertIn(b"effects io.write", self.report(source, "observe").stdout)

    def test_higher_order_calls_check_named_values_and_captured_lambdas(self):
        self.source("""
invoke_cb(callback, flag) { return callback(flag) }
saved = true
closure = (flag) { print(flag); return saved if flag else false }
plain(flag) { return flag }
print(invoke_cb(closure, true), invoke_cb(plain, false))
""")
        report = self.command("lower", "--principal", "invoke_cb").stdout
        self.assertIn(b"  effects ...\n", report)
        self.assertEqual(self.command("run", "--check-principal", "invoke_cb").stdout, b"true\ntrue false\n")

    def test_declared_effect_bound_rejects_transitive_known_output(self):
        result = self.report("""
observe(flag) { print(flag); return flag }
pure bad(flag) { return observe(flag) }
""", "bad", 1)
        self.assertIn(b"effect 'io.write' exceeds the principal effect bound", result.stderr)
        self.source("""
pure invoke_cb(f, x) { return f(x) }
show(x) { print(x); return x }
print(invoke_cb(show, true))
""")
        error = self.command("check", "--check-principal", "invoke_cb", status=1).stderr
        self.assertIn(b"effect 'io.write' exceeds the principal effect bound", error)

    def test_contracts_constrain_parameters_and_the_success_result(self):
        source = """
guarded(flag) prove requires flag prove ensures result == old(flag) { return flag }
"""
        report = self.report(source, "guarded").stdout
        self.assertIn(b"t0 <: ", report)
        self.assertNotIn(b"effects", report)
        self.assertNotIn(b"outcomes", report)
        self.source(source + "print(guarded(true))")
        self.assertEqual(self.command("run", "--check-principal", "guarded").stdout, b"true\n")
        bad = self.report("f(x) prove requires 2 { return x }", "f", 1)
        self.assertIn(b"incompatible types", bad.stderr)
        bad = self.report("f(x) requires old(x) { return x }", "f", 1)
        self.assertIn(b"old is only valid in a postcondition", bad.stderr)
        bad = self.report("f(x) ensures old(y) { return x }", "f", 1)
        self.assertIn(b"old requires a function parameter", bad.stderr)

    def test_runtime_contracts_keep_possible_failures_open(self):
        source = """
bool panic(PreconditionFailed | PostconditionFailed) validate(bool flag) requires flag ensures result { return flag }
"""
        report = self.report(source, "validate").stdout
        self.assertIn(b"effects ...", report)
        self.assertNotIn(b"outcomes", report)
        self.source(source + "print(validate(true))")
        self.assertEqual(self.command("run", "--check-principal", "validate").stdout, b"true\n")

    def test_a_failing_result_does_not_execute_postconditions(self):
        source = 'bool err(str) fail() ensures false { return err("expected") }'
        out = self.report(source, "fail").stdout
        self.assertIn(b"reasons err(str)", out)
        self.assertNotIn(b"PostconditionFailed", out)
        self.source(source + '\nprint(match fail() { ok(x) => x, err(str _) => true })')
        self.assertEqual(self.command("run", "--check-principal", "fail").stdout, b"true\n")

    def test_assertions_and_loop_invariants_share_predicate_typing(self):
        source = """
guard(bool flag) {
    while false invariant flag {
        assert flag
    }
    return flag
}
"""
        report = self.report(source, "guard").stdout
        self.assertIn(b"effects ...", report)
        self.source(source + "print(guard(true))")
        self.assertEqual(self.command("run", "--check-principal", "guard").stdout, b"true\n")
        bad = self.report("f() { while false invariant 2 {}; return true }", "f", 1)
        self.assertIn(b"incompatible types", bad.stderr)
        bad = self.report("bool bad() { assert false; return true }", "bad", 1)
        self.assertIn(b"panic(AssertionFailed)", bad.stderr)

    def test_bare_returns_and_fallthrough_have_void_shape(self):
        source = """
f(bool flag) { if flag { return }; return }
g() { assert true }
h() {}
"""
        for function in ("f", "g", "h"):
            self.assertIn(b" -> void", self.report(source, function).stdout)
        self.source(source + "f(true)\ng()\nh()\nprint(true)")
        self.assertEqual(self.command("run", "--check-principal", "h").stdout, b"true\n")

    def test_annotated_results_and_typed_callable_views_seed_shape_constraints(self):
        report = self.report("int64 accept(int8 value) { return value }", "accept").stdout
        self.assertIn(b"accept(value: int8) -> int64", report)
        source = """
invoke_cb(fn(bool) -> bool callback, bool x) { return callback(x) }
identity(bool x) { return x }
"""
        out = self.report(source, "invoke_cb").stdout
        self.assertIn(b"invoke_cb(callback: (bool) -> bool, x: bool)", out)
        self.assertIn(b"effects ...", out)
        self.source(source + "print(invoke_cb(identity, false))")
        self.assertEqual(self.command("run", "--check-principal", "invoke_cb").stdout, b"false\n")

    def test_principal_literals_adapt_to_a_concrete_context_but_locals_stay_typed(self):
        parts = "int8 narrow(int8 x) { return x }\n"
        out = self.report(parts + "choose() { return narrow(-12) }", "choose").stdout
        self.assertIn(b"int8 <: ", out)
        self.source(parts + "choose() { let int8 x = 3; return narrow(x) }\nprint(choose())")
        self.assertEqual(self.command("run", "--check-principal", "choose").stdout, b"3\n")
        invalid = self.report(parts + "bad() { return narrow(500) }", "bad", 1)
        self.assertIn(b"literal does not fit int8", invalid.stderr)
        invalid = self.report(parts + "bad() { let x = 3; return narrow(x) }", "bad", 1)
        self.assertIn(b"incompatible types in algebraic inference", invalid.stderr)

    def test_random_provider_slot_has_integer_result_and_contextual_effects(self):
        report = self.report("draw() { return rand() }", "draw").stdout
        self.assertIn(b"draw() -> int", report)
        self.assertIn(b"effects rand", report)
        self.assertIn(b"RandomFailed", report)
        self.source("""
#import <stdlib>
first() { return 11 }
second() { return 22 }
read() { return rand()+stdlib.rand() }
through() { return read() }
named() { apply parser (rand=first) { return through() } }
apply (rand=second) {
    print(through(),named())
    apply (parser.rand=second) { print(named()) }
}
""")
        self.assertEqual(self.command("run", "--require-algebraic-result").stdout, b"44 22\n44\n")
        self.command("build", "--no-type-seed", "--no-cache")
        reference = (self.work / "main").read_bytes()
        self.command("build", "--require-algebraic-result", "--no-cache")
        self.assertEqual(reference, (self.work / "main").read_bytes())

    def test_implicit_receiver_collection_methods_use_local_field_rights(self):
        self.source("""
struct Buffer {
    list(int) values
    push(int n) { values.append(n); return values.len() }
}
generic T
struct GenericBuffer {
    list(T) values
    push(T n) { values.append(n); return values.len() }
}
b=Buffer([2,3])
g=GenericBuffer([4,5])
x=b.push(8)
y=g.push(9)
print(x,y,b.values,g.values)
""")
        self.assertEqual(self.command("run", "--require-algebraic-result").stdout, b"3 3 [2, 3, 8] [4, 5, 9]\n")
        self.command("build", "--no-type-seed", "--no-cache")
        reference = (self.work / "main").read_bytes()
        self.command("build", "--require-algebraic-result", "--no-cache")
        self.assertEqual(reference, (self.work / "main").read_bytes())
        self.source("struct Buffer { list(int) VALUES; push(int n) { VALUES.append(n); return VALUES.len() } }\nb=Buffer([2,3])\nprint(b.push(8))")
        self.assertIn(b"cannot change immutable list storage",
                      self.command("run", "--require-algebraic-result", status=1).stderr)

    def test_generic_mutable_receiver_fields_keep_invariant_storage(self):
        self.source("""
generic T, N
struct Packet {
    T xs[N]
    write(T value) { xs[N-1] = value; return xs[N-1] }
}
generic K,V
struct Store {
    dict(K,V) values
    put(K key,V item) { values[key]=item; return values[key] }
}
p=Packet([1,2,3])
w=p.write(5)
t=Store({"a":6})
v=t.put("b",8)
print(w,p.xs[2],v,t.values["b"])
""")
        self.assertEqual(self.command("run", "--require-algebraic-result").stdout, b"5 5 8 8\n")
        self.command("build", "--no-type-seed", "--no-cache")
        reference = (self.work / "main").read_bytes()
        self.command("build", "--require-algebraic-result", "--no-cache")
        self.assertEqual(reference, (self.work / "main").read_bytes())

    def test_text_literals_inherit_adjacent_encoding_in_principal_operations(self):
        self.source("""
wide(utf16 text) { return "é"+text+"!", text == "abc", "abc"==text }
utf16 text="abc"
print(wide(text))
""")
        self.assertEqual(self.command("run", "--require-algebraic-result").stdout, "(éabc!, true, true)\n".encode())
        self.command("build", "--no-type-seed", "--no-cache")
        reference = (self.work / "main").read_bytes()
        self.command("build", "--require-algebraic-result", "--no-cache")
        self.assertEqual(reference, (self.work / "main").read_bytes())
        self.source('bad(utf16 a,str b) { return a+b }\nutf16 a="a"\nprint(bad(a,"b"))')
        self.command("run", "--require-algebraic-result", status=1)

    def test_implicit_receiver_writes_constrain_only_the_target_fields(self):
        self.source("""
struct Tile {
    int xs[3]
    int x
    update(int n) { xs[0] = n; x += n; return xs[0] + x }
    read() { return xs[1] + x }
}
run() {
    t = Tile([1,2,3], 10)
    updated = t.update(9)
    return updated, t.xs[0], t.x, t.read()
}
print(run())
""")
        self.assertEqual(self.command("run", "--require-algebraic-result").stdout, b"(28, 9, 19, 21)\n")
        self.command("build", "--no-type-seed", "--no-cache")
        reference = (self.work / "main").read_bytes()
        self.command("build", "--require-algebraic-result", "--no-cache")
        self.assertEqual(reference, (self.work / "main").read_bytes())
        self.source("struct Cell { int8 x; bad() { x = 300; return x } }\nc = Cell(1)\nprint(c.bad())")
        self.assertIn(b"literal does not fit int8",
                      self.command("run", "--require-algebraic-result", status=1).stderr)

    def test_iteration_value_bindings_keep_their_types_when_updated(self):
        self.source("""
noinline walk(int8 lo, int8 hi) {
    int total = 0
    for x in lo..hi {
        x = 0
        total += x
    }
    return total
}
noinline other(int high) {
    total = 0
    for x in (i for i in 1..high) {
        if x == 2 { continue }
        x += 10
        total += x
    }
    for x in [1,2,3].reverse_iter() {
        x += 100
        total += x
    }
    return total
}
print(walk(-2,2),other(3))
""")
        self.assertEqual(self.command("run", "--require-algebraic-result").stdout, b"0 330\n")
        self.command("build", "--no-type-seed", "--no-cache")
        reference = (self.work / "main").read_bytes()
        self.command("build", "--require-algebraic-result", "--no-cache")
        self.assertEqual(reference, (self.work / "main").read_bytes())
        self.source("bad(int8 lo,int8 hi) { for x in lo..hi { x = 300 }; return 0 }\nprint(bad(1,2))")
        self.assertIn(b"literal does not fit int8", self.command("run", "--require-algebraic-result", status=1).stderr)
        self.source("bad() { for X in 1..2 { X = 0 }; return 0 }\nprint(bad())")
        self.command("run", "--require-algebraic-result", status=1)

    def test_prefetch_and_split_reduction_are_principal_constraints(self):
        self.source("""
noinline total(xs, int n) {
    prefetch(xs)
    prefetch(xs[n], locality=2)
    return sum(xs, split 4) + xs.sum(split(4))
}
noinline floating(list(double) xs) {
    return sum(xs, split 2, reassociate)
}
print(total([1,2,3,4],1), floating([1.0,2.0,3.0]))
""")
        self.assertEqual(self.command("run", "--require-algebraic-result").stdout, b"20 6.0\n")
        self.command("build", "--no-type-seed", "--no-cache")
        reference = (self.work / "main").read_bytes()
        self.command("build", "--require-algebraic-result", "--no-cache")
        self.assertEqual(reference, (self.work / "main").read_bytes())
        for body, diagnostic in (
            ("prefetch(1); return 0", b"prefetch requires a list or string"),
            ("prefetch([1], locality=4); return 0", b"prefetch locality must be a constant integer"),
            ("prefetch([1][false]); return 0", b"expected a checked integer index"),
            ("return sum([1], split 0)", b"split requires a constant integer"),
            ("return sum([1.0], split 2)", b"a split floating reduction requires reassociate"),
            ("return sum([1], reassociate)", b"reassociate requires split(n)"),
        ):
            with self.subTest(body=body):
                self.source(f"bad() {{ {body} }}\nprint(bad())")
                result = self.command("run", "--require-algebraic-result", status=1)
                self.assertIn(diagnostic, result.stderr)

    def test_full_unsigned_literal_range_requires_a_context(self):
        self.source("""
uint64 identity(uint64 x) { return x }
choose(uint64 x, int n) {
    uint64 top = 0xffff_ffff_ffff_ffff
    a = match n { 0 => 9223372036854775808 1 => 18446744073709551615 _ => x }
    b = match n { 0 => x 1 => 0x8000_0000_0000_0000 _ => 18446744073709551615 }
    return a, b, top == identity(18446744073709551615)
}
wrap uint64 wrapped(wrap uint64 x, bool b) {
    return match b { true => 18446744073709551615 false => x }
}
outcomes(uint64 x) {
    a = match ilog2(x) { none => 18446744073709551615 ok(v) => v }
    b = match ilog2(x) { ok(v) => v none => 0xffff_ffff_ffff_ffff }
    return a, b
}
annotated(bool b) {
    uint64 a = match b { true => 18446744073709551615 false => 0 }
    uint64 c = 18446744073709551615 if b else 0
    return a, c
}
print(choose(9,0), choose(9,1), choose(9,2), wrapped(7,true), wrapped(7,false))
print(outcomes(0), outcomes(16), annotated(true), annotated(false))
""")
        expected = (b"(9223372036854775808, 9, true) (18446744073709551615, 9223372036854775808, true) "
                    b"(9, 18446744073709551615, true) 18446744073709551615 7\n"
                    b"(18446744073709551615, 18446744073709551615) (4, 4) "
                    b"(18446744073709551615, 18446744073709551615) (0, 0)\n")
        self.assertEqual(self.command("run", "--require-algebraic-result").stdout, expected)
        self.command("build", "--no-type-seed", "--no-cache")
        reference = (self.work / "main").read_bytes()
        self.command("build", "--require-algebraic-result", "--no-cache")
        self.assertEqual(reference, (self.work / "main").read_bytes())
        for expression, diagnostic in (
            ("18446744073709551615", b"does not fit int64"),
            ("18446744073709551616", b"outside the 64-bit range"),
            ("-9223372036854775809", b"does not fit int64"),
            ("18446744073709551615 + 1", b"does not fit int64"),
        ):
            with self.subTest(expression=expression):
                self.source(f"bad() {{ return {expression} }}\nprint(bad())")
                result = self.command("run", "--require-algebraic-result", status=1)
                self.assertIn(diagnostic, result.stderr)
        self.source("""
bad(bool b) {
    x = 18446744073709551615 if b else 0
    uint64 y = x
    return y
}
print(bad(true))
""")
        self.assertIn(b"does not fit int64", self.command(
            "run", "--require-algebraic-result", status=1).stderr)

    def test_principal_text_literals_and_declared_string_results(self):
        source = """
speak(str input) {
    print("input:", input)
    return "done"
}
"""
        declared = self.report('str speak(str input) { return "done" }', "speak").stdout
        self.assertIn(b"speak(input: str) -> str", declared)
        report = self.report(source, "speak").stdout
        self.assertIn(b"speak(input: str) -> str", report)
        self.assertIn(b"effects io.write", report)
        self.source(source + 'print(speak("hello"))')
        self.assertEqual(self.command("run", "--check-principal", "speak").stdout, b"input: hello\ndone\n")
        self.source("str " + source.lstrip() + 'print(speak("hello"))')
        error = self.command("check", "--check-principal", "speak", status=1).stderr
        self.assertIn(b"outcome exceeds the principal outcome bound: err(WriteFailed)", error)

    def test_principal_operator_constraints_solve_after_argument_types_arrive(self):
        source = "combine(x) { return (x + 3) * x }"
        report = self.report(source, "combine").stdout
        self.assertIn(b"operator + (t0, int)", report)
        self.assertIn(b"operator *", report)
        self.source(source + "\nprint(combine((int8) 2), combine(4.5))")
        self.assertEqual(self.command("run", "--check-principal", "combine").stdout, b"10 33.75\n")
        self.source(source + "\nprint(combine(true))")
        invalid = self.command("check", "--check-principal", "combine", status=1)
        self.assertIn(b"incompatible types", invalid.stderr)

    def test_checked_comparisons_and_arithmetic_can_seed_a_recursive_result(self):
        self.source("""
reduce(a, b, zero) {
    if b != zero { return reduce(b, a % b, zero) }
    return a
}
print(reduce(21, 14, 0), reduce(48, 18, 0))
""")
        report = self.command("lower", "--inference").stdout
        self.assertIn(b"reduce: recursive seed result int", report)
        self.assertEqual(self.command("run", "--check-principal", "reduce").stdout, b"7 6\n")

    def test_boolean_flow_composes_with_comparisons(self):
        self.source("""
between(lower, value, upper) { return lower <= value && !(value > upper) }
print(between(1, 4, 6), between(1, 7, 6))
""")
        self.assertEqual(self.command("run", "--check-principal", "between").stdout, b"true false\n")

    def test_principal_index_constraints_infer_plain_list_element_types(self):
        report = self.report("peek(items, i) { return items[i] }", "peek").stdout
        self.assertIn(b"t0 <: readable[t1] -> t2", report)
        self.source("peek(items, i) { return items[i] }\nprint(peek([2, 5], 1), peek([false, true], 0))")
        self.assertEqual(self.command("run", "--check-principal", "peek").stdout, b"5 false\n")

    def test_indexed_writes_keep_the_element_storage_type(self):
        source = """
replace(xs, i, value) {
    mut data = xs
    data[i] = value
    return data[i]
}
"""
        report = self.report(source, "replace").stdout
        self.assertIn(b"t0 <: writable[t1] = t2 -> t3", report)
        self.source(source + "print(replace([(int8) 1, (int8) 2], 1, (int8) 9))")
        self.assertEqual(self.command("run", "--check-principal", "replace").stdout, b"9\n")
        self.source(source + "print(replace([(int8) 1, (int8) 2], 1, (int64) 512))")
        error = self.command("check", "--check-principal", "replace", status=1).stderr
        self.assertIn(b"incompatible store type in algebraic inference", error)

    def test_indexed_access_does_not_discharge_wrong_indexes_or_immutable_stores(self):
        bad = self.report("bad(list(int) xs, bool i) { return xs[i] }", "bad", 1)
        self.assertIn(b"index must be an integer", bad.stderr)
        bad = self.report("bad(xs, i, v) { let saved = xs; saved[i] = v; return saved[i] }", "bad", 1)
        self.assertIn(b"indexed assignment target", bad.stderr)

    def test_declared_overload_results_use_the_ordinary_candidate_order(self):
        source = """
class Measure {
    int value
    int panic operator +(int k) { return value + k }
    double operator +(double k) { return value + k }
}
total(item, extra) { return item + extra }
"""
        self.source(source + "print(total(Measure(4), 3), total(Measure(4), 1.5))")
        self.assertEqual(self.command("run", "--check-principal", "total").stdout, b"7 5.5\n")
        self.source(source + "print(total(Measure(4), true))")
        error = self.command("check", "--check-principal", "total", status=1).stderr
        self.assertIn(b"unresolved operator", error)

    def test_operator_result_inference_keeps_string_concatenation(self):
        self.source('merge(a, b) { return a + b }\nprint(merge("quick", "sand"))')
        self.assertEqual(self.command("run", "--check-principal", "merge").stdout, b"quicksand\n")

    def test_principal_outcome_handlers_remove_only_the_handled_outcomes(self):
        source = """
bool err maybe(flag) { return true if flag else err("missing") }
bool recover(flag) { return match maybe(flag) { ok(value) => value, err(_) => false } }
"""
        report = self.report(source, "maybe").stdout
        self.assertIn(b"maybe(flag: t0) -> bool", report)
        self.assertIn(b"  outcomes err\n", report)
        report = self.report(source, "recover").stdout
        self.assertNotIn(b"  outcomes", report)
        self.source(source + "print(recover(true), recover(false))")
        self.assertEqual(self.command("run", "--check-principal", "recover").stdout, b"true false\n")
        invalid = self.report(source + "bool bad(flag) { return maybe(flag) }", "bad", 1)
        self.assertIn(b"an outcome exceeds the principal outcome bound", invalid.stderr)
        invalid = self.report(source + """
bool bad(flag) { return match maybe(flag) { ok(value) => value, err(_) => err("replacement") } }
""", "bad", 1)
        self.assertIn(b"an outcome exceeds the principal outcome bound", invalid.stderr)

    def test_exact_panic_labels_survive_unrelated_handlers(self):
        source = """
bool panic(str) fail(bool flag) { return true if flag else panic("broken") }
bool panic(str) missed(bool flag) {
    return match fail(flag) { ok(value) => value, panic(DivisionByZero _) => false }
}
pure bool recovered(bool flag) {
    return match missed(flag) { ok(value) => value, panic(str message) => message == "different" }
}
"""
        out = self.report(source, "missed").stdout
        self.assertIn(b"  effects panic\n", out)
        self.assertIn(b"  reasons panic(str)\n", out)
        out = self.report(source, "recovered").stdout
        self.assertNotIn(b"  outcomes", out)
        self.assertNotIn(b"  effects panic", out)
        self.source(source + "print(recovered(true), recovered(false))")
        self.assertEqual(self.command("run", "--check-principal", "recovered").stdout, b"true false\n")

    def test_typed_declared_failure_is_an_upper_bound_on_specific_reasons(self):
        err = self.report('bool err(InvalidEncoding) wrong() { return err("bad") }', "wrong", 1)
        self.assertIn(b"an outcome exceeds the principal outcome bound: err(str)", err.stderr)
        err = self.report('bool panic(DivisionByZero) wrong() { return panic("bad") }', "wrong", 1)
        self.assertIn(b"an outcome exceeds the principal outcome bound: panic(str)", err.stderr)
        err = self.report("""
bool err(str) fail() { return err("bad") }
bool wrong() {
    return match fail() { ok(x) => x, err(str _) => err("from the handler") }
}
""", "wrong", 1)
        self.assertIn(b"an outcome exceeds the principal outcome bound: err(str)", err.stderr)

    def test_outcome_catchall_handles_errors_but_needs_separate_absence_or_panic(self):
        source = """
bool err(str) maybe(bool flag) { return true if flag else err("bad") }
bool safe(bool flag) { return match maybe(flag) { ok(x) => x, _ => false } }
"""
        self.assertNotIn(b"  outcomes", self.report(source, "safe").stdout)
        self.source(source + "print(safe(true), safe(false))")
        self.assertEqual(self.command("run", "--check-principal", "safe").stdout, b"true false\n")
        for failure, outcome, reason in (("none", "?", b"none"), ('panic("bad")', " panic(str)", b"panic(str)")):
            with self.subTest(failure=failure):
                bad = self.report(f"""
bool{outcome} maybe(bool flag) {{ return true if flag else {failure} }}
bool safe(bool flag) {{ return match maybe(flag) {{ _ => false }} }}
""", "safe", 1)
                self.assertIn(b"an outcome exceeds the principal outcome bound: " + reason, bad.stderr)

    def test_outcome_statement_binds_payloads_and_infers_returns(self):
        source = """
try_pair(bool flag) { return (true, false) if flag else err("retry") }
choose(bool flag) {
    match try_pair(flag) {
        ok((first, second)) => { return first || second }
        err(str message) => { return message == "done" }
    }
}
"""
        self.assertNotIn(b"  outcomes", self.report(source, "choose").stdout)
        self.source(source + "print(choose(true), choose(false))")
        self.assertEqual(self.command("run", "--check-principal", "choose").stdout, b"true false\n")

    def test_outcome_statement_without_success_arm_can_fall_through(self):
        source = """
bool err(str) maybe(bool flag) { return true if flag else err("bad") }
bool check_flag(bool flag) {
    mut saved = false
    match saved = maybe(flag) { err(str _) => { return false } }
    return saved
}
"""
        self.assertNotIn(b"  outcomes", self.report(source, "check_flag").stdout)
        self.source(source + "print(check_flag(true), check_flag(false))")
        self.assertEqual(self.command("run", "--check-principal", "check_flag").stdout, b"true false\n")

    def test_typed_outcome_rows_keep_alternatives_and_filter_exact_matches(self):
        source = """
struct BadOffset { int offset }
struct RetryLater { int delay }
int err(BadOffset | RetryLater) produce(int n) {
    if n < 0 { return err(BadOffset(n)) }
    if n == 0 { return err(RetryLater(12)) }
    return n
}
int? err(RetryLater | BadOffset) relay(int n) {
    if n == 2 { return none }
    return produce(n)
}
consume(int n) {
    return match relay(n) {
        ok(v) => v
        none => -1
        err(BadOffset e) => e.offset
        err(RetryLater e) => e.delay
    }
}
"""
        produced = self.report(source, "produce").stdout
        relayed = self.report(source, "relay").stdout
        for name in (b"err(BadOffset)", b"err(RetryLater)"):
            self.assertIn(name, produced)
            self.assertIn(name, relayed)
        self.assertIn(b"outcomes none err", relayed)
        self.assertNotIn(b"  outcomes", self.report(source, "consume").stdout)
        missing = self.report(source.replace("err(RetryLater | BadOffset)", "err(RetryLater)"), "relay", 1)
        self.assertIn(b"an outcome exceeds the principal outcome bound: err(BadOffset)", missing.stderr)
        partial = source.replace("        err(RetryLater e) => e.delay\n", "")
        report = self.report(partial, "consume").stdout
        self.assertIn(b"err(RetryLater)", report)
        self.assertNotIn(b"err(BadOffset)", report)
        duplicate = source.replace("err(BadOffset | RetryLater)", "err(BadOffset | BadOffset)")
        self.assertIn(b"duplicate outcome type", self.report(duplicate, "produce", 1).stderr)

    def test_principal_optional_outcomes_preserve_the_success_type(self):
        source = """
bool? maybe(flag) { return true if flag else none }
bool recover(flag) { return match maybe(flag) { ok(value) => value, none => false } }
"""
        self.assertIn(b"  outcomes none", self.report(source, "maybe").stdout)
        self.source(source + "print(recover(false))")
        self.assertEqual(self.command("run", "--check-principal", "recover").stdout, b"false\n")

    def test_explicit_generic_binders_are_fresh_at_each_call(self):
        source = """
generic T
T choose(T left, T right) { return left }
both(flag, n) { return choose(n, 2) if choose(flag, false) else choose(3, 4) }
"""
        report = self.report(source, "choose").stdout
        self.assertIn(b"choose(left: t0, right: t0) -> t0", report)
        out = self.report(source, "both").stdout
        self.assertIn(b"t0 <: bool", out)
        self.source(source + "print(both(true, 9), both(false, 9))")
        self.assertEqual(self.command("run", "--check-principal", "both").stdout, b"9 3\n")

    def test_declared_generic_result_cannot_widen_a_rigid_parameter(self):
        source = "generic T\nT wrong(T value) { return true }\nprint(wrong(3))"
        self.source(source)
        error = self.command("check", "--check-principal", "wrong", status=1).stderr
        self.assertIn(b"incompatible types", error)

    def test_explicit_generic_record_parameters_instantiate_at_each_call(self):
        source = """
generic U
struct Box { U item }
generic T
T unwrap(Box(T) box) { return box.item }
generic T
T pick(Box(T) first, Box(T) second) { return first.item }
generic T
T relay(Box(T) box) { return unwrap(box) }
show(Box(int) count, Box(bool) ready) {
    print(relay(count), relay(ready), pick(count, count))
}
show(Box(12), Box(true))
"""
        unwrap = self.report(source, "unwrap").stdout
        self.assertIn(b"unwrap(box: Box(t0)) -> t0", unwrap)
        self.assertEqual(self.command("lower", "--principal", "unwrap", "--no-cache", "-j4").stdout, unwrap)
        pick = self.report(source, "pick").stdout
        self.assertIn(b"pick(first: Box(t0), second: Box(t0)) -> t0", pick)
        relay = self.report(source, "relay").stdout
        self.assertIn(b"relay(box: Box(t0)) -> t0", relay)
        self.report(source, "show")
        self.assertEqual(self.command("run").stdout, b"12 true 12\n")
        self.assertEqual(self.command("run", "--check-principal", "show").stdout, b"12 true 12\n")

    def test_generic_record_parameters_share_arguments_and_require_the_nominal_model(self):
        source = """
generic U
struct Box { U item }
generic U
struct Other { U item }
generic T
T pick(Box(T) first, Box(T) second) { return first.item }
"""
        mixed = "bad(Box(int) a, Box(bool) b) { return pick(a, b) }"
        different = "bad(Box(int) a, Other(int) b) { return pick(a, b) }"
        self.assertIn(b"incompatible types", self.report(source + mixed, "bad", 1).stderr)
        self.assertIn(b"incompatible generic record applications", self.report(source + different, "bad", 1).stderr)

    def test_nested_generic_record_arguments_and_results_preserve_the_model(self):
        source = """
generic U
struct Box { U item }
generic T
T nested(Box(Box(T)) box) { return box.item.item }
generic T
Box(T) keep_box(Box(T) box) { return box }
show(Box(Box(int)) count, Box(Box(bool)) ready) {
    print(nested(count), nested(ready), keep_box(count).item.item)
}
show(Box(Box(12)), Box(Box(true)))
"""
        nested = self.report(source, "nested").stdout
        self.assertIn(b"nested(box: Box(Box(t0))) -> t0", nested)
        kept = self.report(source, "keep_box").stdout
        self.assertIn(b"keep_box(box: Box(t0)) -> Box(t0)", kept)
        self.assertEqual(self.command("lower", "--principal", "keep_box", "--no-cache", "-j4").stdout, kept)
        self.assertEqual(self.command("run").stdout, b"12 true 12\n")
        self.assertEqual(self.command("run", "--check-principal", "show").stdout, b"12 true 12\n")

    def test_nested_generic_records_reject_wrong_inner_models_or_result_types(self):
        source = """
generic U
struct Box { U item }
generic U
struct Other { U item }
generic T
T nested(Box(Box(T)) box) { return box.item.item }
"""
        cases = (
            "bad(Box(Other(int)) box) { return nested(box) }",
            "generic T\nBox(T) bad(Box(T) box) { return false }",
            "generic T\nBox(Box(T)) bad(Box(T) box) { return box }\ncall_bad(Box(int) box) { return bad(box) }",
        )
        for body, name in zip(cases, ("bad", "bad", "call_bad")):
            with self.subTest(body=body):
                self.assertIn(b"incompatible generic record applications", self.report(source + body, name, 1).stderr)

    def test_principal_nested_generic_fields_substitute_the_models_type_arguments(self):
        source = """
generic A, B
struct Pair { A first; B second }
generic X, Y
struct Envelope { Pair(Y,X) content }
generic X, Y
X original_first(Envelope(X,Y) envelope) { return envelope.content.second }
generic X, Y
Y original_second(Envelope(X,Y) envelope) { return envelope.content.first }
generic X, Y
Pair(Y,X) unwrap(Envelope(X,Y) envelope) { return envelope.content }
show(Envelope(int,bool) envelope) {
    print(original_first(envelope), original_second(envelope), unwrap(envelope).second)
}
show(Envelope(Pair(true, 12)))
"""
        first = self.report(source, "original_first").stdout
        self.assertIn(b"original_first(envelope: Envelope(t0, t1)) -> t0", first)
        self.assertIn(b"Pair(t1, t0)", first)
        second = self.report(source, "original_second").stdout
        self.assertIn(b"original_second(envelope: Envelope(t0, t1)) -> t1", second)
        self.assertIn(b"unwrap(envelope: Envelope(t0, t1)) -> Pair(t1, t0)", self.report(source, "unwrap").stdout)
        self.assertEqual(self.command("run").stdout, b"12 true 12\n")
        self.assertEqual(self.command("run", "--check-principal", "show").stdout, b"12 true 12\n")
        wrong = source + """
generic X, Y
Pair(X,Y) wrong(Envelope(X,Y) envelope) { return envelope.content }
bad(Envelope(int,bool) envelope) { return wrong(envelope) }
"""
        self.assertIn(b"incompatible types", self.report(wrong, "bad", 1).stderr)

    def test_generic_aggregate_construction_infers_fields_and_fresh_nominal_arguments(self):
        source = """
generic T
struct Box { T item; int serial }
make(x, int serial) { return Box(item = x, serial = serial) }
generic T
T unwrap(Box(T) box) { return box.item }
generic T
T relay(T value) { return unwrap(make(value, 7)) }
result(int n, bool flag) {
    print(relay(n), unwrap(make(flag, 2)), make(n, 3).serial)
}
result(12, true)
"""
        report = self.report(source, "make").stdout
        self.assertIn(b"make(x: t0, serial: int) -> Box(t0)", report)
        self.assertEqual(self.command("lower", "--principal", "make", "--no-cache", "-j4").stdout, report)
        self.assertEqual(self.command("run").stdout, b"12 true 3\n")
        self.assertEqual(self.command("run", "--check-principal", "result").stdout, b"12 true 3\n")

    def test_generic_constructor_infers_nested_applications_lists_and_literals(self):
        source = """
generic T
struct Box { T item }
generic T
struct Envelope { Box(T) content; T key }
generic T
struct Batch { list(T) items; T first }
make(box, key) { return Envelope(content=box, key=key) }
make_list(items, first) { return Batch(items,first) }
literal() { return Box(42) }
show(int n, bool flag, list(int) numbers) {
    print(make(Box(n), n).content.item, make(Box(flag), flag).key, literal().item)
    print(make_list(numbers,n).first, make_list(numbers,n).items[1])
}
show(12, true, [12,34])
"""
        report = self.report(source, "make").stdout
        self.assertIn(b"make(box: t0, key: t1) -> Envelope(t2)", report)
        self.assertIn(b"t0 <: Box(t2)", report)
        self.assertIn(b"same t1 = t2", report)
        report = self.report(source, "make_list").stdout
        self.assertIn(b"make_list(items: t0, first: t1) -> Batch(t2)", report)
        self.assertIn(b"t0 <: list(t2)", report)
        self.assertIn(b"literal() -> Box(int)", self.report(source, "literal").stdout)
        self.assertEqual(self.command("run").stdout, b"12 true 42\n12 34\n")
        self.assertEqual(self.command("run", "--check-principal", "show").stdout, b"12 true 42\n12 34\n")

    def test_generic_constructor_compound_constraints_reject_mismatches(self):
        source = """
generic T
struct Box { T item }
generic T
struct Other { T item }
generic T
struct Envelope { Box(T) content; T key }
generic T
struct Batch { list(T) items; T first }
"""
        for body, diagnostic in (
            ("bad(Box(bool) box, int key) { return Envelope(box,key) }", b"incompatible types"),
            ("bad(Other(int) box, int key) { return Envelope(box,key) }", b"incompatible generic record applications"),
            ("bad(list(bool) items, int first) { return Batch(items,first) }", b"incompatible types"),
        ):
            with self.subTest(body=body):
                self.assertIn(diagnostic, self.report(source + body, "bad", 1).stderr)

    def test_generic_constructor_contextual_shared_literals_do_not_widen_fields(self):
        source = """
generic T
struct Pair { T first; T second }
make(x) { return Pair(1,x) }
backwards(x) { return Pair(second=x,first=2) }
literal() { return Pair(1,2) }
real_pair() { return Pair(1,2.5) }
show(uint8 n) {
    print(make(n).first, make(n).second, backwards(n).first, literal().second, real_pair().first)
}
show(7)
"""
        self.assertIn(b"make(x: t0) -> Pair(t0)", self.report(source, "make").stdout)
        self.assertIn(b"store int into t0", self.report(source, "make").stdout)
        self.assertIn(b"literal() -> Pair(int)", self.report(source, "literal").stdout)
        self.assertIn(b"real_pair() -> Pair(double)", self.report(source, "real_pair").stdout)
        self.assertEqual(self.command("run").stdout, b"1 7 2 2 1.0\n")
        self.assertEqual(self.command("run", "--check-principal", "show").stdout, b"1 7 2 2 1.0\n")
        bad = "generic T\nstruct Pair { T first; T second }\nbad(uint8 x) { return Pair(256,x) }"
        self.assertIn(b"literal does not fit uint8", self.report(bad, "bad", 1).stderr)

    def test_generic_aggregate_construction_rejects_invalid_fields_and_nominal_mismatch(self):
        source = """
generic T
struct Box { T item; int serial }
generic T
struct Other { T item; int serial }
generic T
T other(Other(T) box) { return box.item }
"""
        for body, diagnostic in (
            ("bad(x) { return Box(x, false) }", b"incompatible types"),
            ("bad(x) { return Box(item = x, item = x) }", b"duplicate field"),
            ("bad(x) { return Box(x) }", b"missing field"),
            ("bad(x) { return other(Box(x, 1)) }", b"incompatible generic record applications"),
        ):
            with self.subTest(body=body):
                self.assertIn(diagnostic, self.report(source + body, "bad", 1).stderr)

    def test_generic_aggregate_construction_shares_formals_and_freshens_calls(self):
        source = """
generic T
struct Pair { T first; T second }
make(a, b) { return Pair(a, b) }
backwards(a, b) { return Pair(second=b, first=a) }
same(x) { return Pair(x, x) }
show(int a, int b, bool p, bool q) {
    print(make(a,b).first, make(a,b).second, backwards(p,q).first, backwards(p,q).second, same(a).second)
}
show(12,34,true,false)
"""
        report = self.report(source, "make").stdout
        self.assertIn(b"make(a: t0, b: t1) -> Pair(t0)", report)
        self.assertIn(b"same t1 = t0", report)
        self.assertIn(b"t1 <: t0", report)
        self.assertIn(b"t0 <: t1", report)
        self.assertEqual(self.command("lower", "--principal", "make", "--no-cache", "-j4").stdout, report)
        self.assertIn(b"backwards(a: t0, b: t1) -> Pair(t1)", self.report(source, "backwards").stdout)
        self.assertIn(b"same(x: t0) -> Pair(t0)", self.report(source, "same").stdout)
        self.assertEqual(self.command("run").stdout, b"12 34 true false 12\n")
        self.assertEqual(self.command("run", "--check-principal", "show").stdout, b"12 34 true false 12\n")

    def test_generic_aggregate_construction_rejects_unequal_shared_formals(self):
        source = """
generic T
struct Pair { T first; T second }
make(a, b) { return Pair(a, b) }
"""
        for body in (
            "bad(int a, bool b) { return Pair(a,b) }",
            "bad(int a, bool b) { return Pair(second=b, first=a) }",
            "bad(int a, bool b) { return make(a,b) }",
            "bad(int a, uint8 b) { return make(a,b) }",
        ):
            self.assertIn(b"incompatible types", self.report(source + body, "bad", 1).stderr)
            self.source(source + body + ("\nprint(bad(12,3).first)" if "uint8" in body else "\nprint(bad(12,true).first)"))
            self.assertIn(b"requires the same type", self.command("run", status=1).stderr)

    def test_generic_aggregate_construction_accepts_a_boolean_type_term(self):
        source = """
generic T
struct Pair { T first; T second }
make() { return Pair(true, false) }
print(make().first, make().second)
"""
        self.assertIn(b"make() -> Pair(bool)", self.report(source, "make").stdout)
        self.assertEqual(self.command("run").stdout, b"true false\n")
        self.assertEqual(self.command("run", "--check-principal", "make").stdout, b"true false\n")

    def test_generic_aggregate_construction_contextual_literals(self):
        for declaration, inferred in (("make() { return Box(4) }", b"make() -> Box(int)"),
                                     ("Box(uint8) make() { return Box(4) }", b"make() -> Box(uint8)")):
            source = "generic T\nstruct Box { T item }\n" + declaration + "\nprint(make().item)"
            self.assertIn(inferred, self.report(source, "make").stdout)
            self.assertEqual(self.command("run").stdout, b"4\n")
            self.assertEqual(self.command("run", "--check-principal", "make").stdout, b"4\n")
        source = """
generic T
struct Box { T item }
accept(Box(uint8) box) { return box.item }
make() { return accept(Box(4)) }
print(make())
"""
        self.assertIn(b"uint8", self.report(source, "make").stdout)
        self.assertEqual(self.command("run", "--check-principal", "make").stdout, b"4\n")
        bad = "generic T\nstruct Box { T item }\nBox(uint8) bad() { return Box(256) }"
        self.assertIn(b"literal does not fit uint8", self.report(bad, "bad", 1).stderr)

    def test_principal_generic_record_size_parameters(self):
        source = """
generic T, N
struct Packet { T items[N] }
generic T, N
length(Packet(T,N) packet) { return N }
generic T, N
first(Packet(T,N) packet) { return packet.items[0] }
make() { return Packet([1,2,3]) }
relay() { return length(make()), first(make()) }
print(relay(), length(Packet([true,false])))
"""
        self.source(source)
        expected = b"(3, 1) 2\n"
        self.assertEqual(self.command("run").stdout, expected)
        self.assertIn(b"-> int", self.report(source, "length").stdout)
        for name in ("make", "relay", "length", "first"):
            self.assertEqual(self.command("run", "--check-principal", name).stdout, expected)

    def test_principal_same_size_bounds_and_fixed_field_projection(self):
        source = """
generic T,N
struct Packet { T items[N] }
generic T,N
same(Packet(T,N) a, Packet(T,N) b) { return N }
generic T,N
repack(Packet(T,N) p) { return Packet(p.items) }
make() { return same(repack(Packet([1,2,3])), Packet([4,5,6])) }
print(make())
"""
        self.source(source)
        self.assertEqual(self.command("run").stdout, b"3\n")
        self.assertEqual(self.command("run", "--check-principal", "make").stdout, b"3\n")
        bad = """
generic T,N
struct Packet { T items[N] }
generic T,N
same(Packet(T,N) a, Packet(T,N) b) { return N }
bad() { return same(Packet([1,2]), Packet([3,4,5])) }
"""
        self.assertIn(b"incompatible generic sizes", self.report(bad, "bad", 1).stderr)
        bad = "generic T,N\nstruct Packet { T items[N] }\nbad(list(int) xs) { return Packet(xs) }"
        self.assertIn(b"generic size requires a fixed array", self.report(bad, "bad", 1).stderr)

    def test_principal_shared_and_nested_fixed_sizes(self):
        source = """
generic T,N
struct Packet { T items[N] }
generic T,N
struct Pair { T a[N]; T b[N] }
generic T,N
struct Envelope { Packet(T,N) content; T key }
generic T,N
length(Envelope(T,N) frame) { return N }
make() { return length(Envelope(Packet([1,2,3]),4)) }
pair() { return Pair([1,2],[3,4]) }
Packet(uint8,3) err narrowed() { return Packet([1,2,3]) }
print(make(),pair().a[1],narrowed().items[2])
"""
        self.source(source)
        expected = b"3 2 3\n"
        self.assertEqual(self.command("run").stdout, expected)
        for name in ("make", "pair", "narrowed"):
            self.assertEqual(self.command("run", "--check-principal", name).stdout, expected)
        bad = "generic T,N\nstruct Pair { T a[N]; T b[N] }\nbad() { return Pair([1],[2,3]) }"
        self.assertIn(b"incompatible generic sizes", self.report(bad, "bad", 1).stderr)
        bad = "generic T,N\nstruct Packet { T items[N] }\nPacket(uint8,3) err bad() { return Packet([1,2]) }"
        self.assertIn(b"incompatible generic sizes", self.report(bad, "bad", 1).stderr)
        bad = "generic T,N\nstruct Packet { T items[N] }\nPacket(uint8,3) err bad() { return Packet([1,2,256]) }"
        self.assertIn(b"literal does not fit uint8", self.report(bad, "bad", 1).stderr)

    def test_principal_concrete_fixed_record_fields(self):
        source = """
struct Fixed { int values[3] }
get(Fixed p) { return p.values[1] }
make() { return Fixed([1,2,3]) }
print(get(make()))
"""
        self.source(source)
        self.assertEqual(self.command("run", "--check-principal", "get").stdout, b"2\n")
        self.assertEqual(self.command("run", "--check-principal", "make").stdout, b"2\n")
        bad = "struct Fixed { int values[3] }\nbad() { return Fixed([1,2]) }"
        self.assertIn(b"incompatible generic sizes", self.report(bad, "bad", 1).stderr)

    def test_principal_fixed_byte_field_initializers(self):
        source = """
dataclass R { char bytes[4]; str text }
dataclass P { R value; str[5] name }
make() {
    soa P xs[2] = [P(R("hi", "aaa"), "a"), P(R("xx", "bbb"), "b")]
    return xs[0].value.bytes[:]
}
dynamic(str input) { return R(input, "text").bytes[:] }
print(make(), dynamic("a"))
match dynamic("excess") { panic(_)=>print("too long") ok(_)=>assert false }
"""
        self.source(source)
        result = self.command("lower", "--inference-all", "--require-algebraic-result").stdout
        for name in (b"make", b"dynamic"):
            self.assertIn(name + b": algebraic result list(uint8)", result)
        self.assertEqual(self.command("run", "--require-algebraic-result").stdout,
                         b"[104, 105, 0, 0] [97, 0, 0, 0]\ntoo long\n")
        self.command("build", "--no-type-seed")
        binary = (self.work / "main").read_bytes()
        self.command("build", "--no-cache")
        self.assertEqual(binary, (self.work / "main").read_bytes())
        self.source(source.replace('R("hi", "aaa")', 'R("excess", "aaa")'))
        self.command("check", "--require-algebraic-result", status=1)
        self.source(source.replace('char bytes[4]', 'int bytes[4]'))
        self.command("check", "--require-algebraic-result", status=1)

    def test_principal_boolean_list_sorting_and_sorted_copy(self):
        source="""
work(bool flag) {
    bool values[3]=[flag,true,false]
    ordered=values.sorted()
    values.sort()
    return values,ordered
}
print(work(true))
"""
        self.source(source)
        report=self.command("lower","--inference-all","--require-algebraic-result").stdout
        self.assertIn(b"work: algebraic result",report)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,
                         b"([false, true, true], [false, true, true])\n")

    def test_principal_fixed_source_slices_have_dynamic_extent(self):
        source="""
noinline cut(int start) {
    int values[4]=[1,2,3,4]
    int part[2]=values[start:]
    return part[0]
}
make() {
    int values[4]=[1,2,3,4]
    return values[1:]
}
print(cut(2),make())
match cut(1) { ok(v) => print(v) panic(e) => print(e) }
"""
        self.source(source)
        report=self.command("lower","--inference-all","--require-algebraic-result").stdout
        self.assertIn(b"cut: algebraic result int",report)
        self.assertIn(b"make: algebraic result list(int)",report)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"3 [2, 3, 4]\nOutOfBounds\n")
        bad="""generic N
extent(int values[N]) { return N }
bad() { int values[4]=[1,2,3,4]; return extent(values[1:]) }
"""
        self.assertIn(b"generic size requires a fixed array",self.report(bad,"bad",1).stderr)

    def test_principal_fixed_generic_parameters(self):
        source = """
generic T,N
first(T values[N]) { return values[0] }
generic N
length(int values[N]) { return N }
generic T,N
same(T a[N], T b[N]) { return N }
call() { return first([true,false]),length([1,2,3]),same([1,2],[3,4]) }
print(call(),length([1,2]),first(["a","b"]))
"""
        self.source(source)
        expected = b"(true, 3, 2) 2 a\n"
        self.assertEqual(self.command("run").stdout, expected)
        for name in ("call", "first", "length", "same"):
            self.assertEqual(self.command("run", "--check-principal", name).stdout, expected)
        bad = "generic N\nsame(int a[N], int b[N]) { return N }\nbad() { return same([1],[2,3]) }"
        self.assertIn(b"incompatible generic sizes", self.report(bad, "bad", 1).stderr)
        bad = "generic N\nlength(int values[N]) { return N }\nbad(list(int) values) { return length(values) }"
        self.assertIn(b"generic size requires a fixed array", self.report(bad, "bad", 1).stderr)

    def test_principal_fixed_parameters_project_from_record(self):
        source = """
generic T,N
struct Packet { T items[N] }
generic T,N
first(T values[N]) { return values[0] }
generic T,N
call(Packet(T,N) packet) { return first(packet.items) }
int chosen(int values[3]) { return values[1] }
relay() { return chosen([1,2,3]) }
print(call(Packet([8,9])), relay())
"""
        self.source(source)
        expected = b"8 2\n"
        self.assertEqual(self.command("run").stdout, expected)
        for name in ("call", "relay", "chosen"):
            self.assertEqual(self.command("run", "--check-principal", name).stdout, expected)
        bad = "int chosen(int values[3]) { return values[0] }\nbad() { return chosen([1,2]) }"
        self.assertIn(b"incompatible generic sizes", self.report(bad, "bad", 1).stderr)

    def test_principal_constant_fixed_parameter_guard_has_caller_outcome(self):
        source = """
int chosen(int values[3]) { return values[1] }
caller(list(int) values) { return chosen(values) }
print(caller([1,2,3]))
match caller([1,2]) { panic(e) => print(e) ok(v) => print(v) }
"""
        self.source(source)
        self.assertEqual(self.command("run").stdout, b"2\nOutOfBounds\n")
        self.assertIn(b"OutOfBounds", self.report(source, "caller").stdout)
        self.assertEqual(self.command("run", "--check-principal", "caller").stdout, b"2\nOutOfBounds\n")
        bad = "int chosen(int values[3]) { return values[1] }\nint bad(list(int) values) { return chosen(values) }"
        self.assertIn(b"an outcome exceeds the principal outcome bound", self.report(bad, "bad", 1).stderr)

    def test_principal_fixed_size_defaults(self):
        source = """
generic N
size(int values[N], n=N) { return n }
call() { return size([1,2,3]), size([1,2],n=7) }
print(call())
"""
        self.source(source)
        self.assertEqual(self.command("run").stdout, b"(3, 7)\n")
        self.assertEqual(self.command("run", "--check-principal", "call").stdout, b"(3, 7)\n")

    def test_principal_fixed_string_capacities_are_not_lengths(self):
        source = """
generic N
size(str[N] text) { return N,text.len() }
generic N
wide_size(utf16[N] text) { return N,text.len() }
call() { return size("hé"),wide_size("A𐐨") }
str[16] buffer = "hi"
print(call(),size(buffer))
"""
        self.source(source)
        expected = b"((3, 3), (3, 3)) (16, 2)\n"
        self.assertEqual(self.command("run").stdout, expected)
        for name in ("call", "size", "wide_size"):
            self.assertEqual(self.command("run", "--check-principal", name).stdout, expected)
        bad = "generic N\nsize(str[N] text) { return N }\nbad(str text) { return size(text) }"
        self.assertIn(b"generic size requires a fixed string", self.report(bad, "bad", 1).stderr)

    def test_principal_fixed_string_guard_and_record_capacity(self):
        source = """
small(str[3] text) { return text.len() }
caller(str text) { return small(text) }
generic N
struct Label { str[N] text }
generic N
width(Label(N) item) { return N }
make() { return width(Label("hé")) }
print(caller("xy"),make())
match caller("long") { panic(e) => print(e) ok(v) => print(v) }
"""
        self.source(source)
        expected = b"2 3\nOutOfBounds\n"
        self.assertEqual(self.command("run").stdout, expected)
        for name in ("caller", "make", "width", "small"):
            self.assertEqual(self.command("run", "--check-principal", name).stdout, expected)
        self.assertIn(b"OutOfBounds", self.report(source, "caller").stdout)
        bad = 'small(str[3] text) { return text.len() }\nbad() { return small("long") }'
        self.assertIn(b"string literal exceeds fixed capacity", self.report(bad, "bad", 1).stderr)

    def test_principal_fixed_string_layout_and_unevaluated_operand(self):
        source = """
generic N
fill(str[N] text) { return N,text.len(),sizeof text,alignof text }
generic T,N
pair(T xs[N]) { return N,sizeof xs,sizeof(T) }
uint64 measure() { return sizeof(7 / 0) }
str[16] buffer = "hi"
print(fill(buffer),fill("hi"),pair([1,2,3]),measure())
"""
        self.source(source)
        expected = b"(16, 2, 32, 8) (2, 2, 16, 8) (3, 12, 4) 8\n"
        self.assertEqual(self.command("run").stdout, expected)
        for name in ("fill", "pair", "measure"):
            self.assertEqual(self.command("run", "--check-principal", name).stdout, expected)
        bad = "bad() { return sizeof(void) }"
        self.assertIn(b"void has no value layout", self.report(bad, "bad", 1).stderr)

    def test_principal_fixed_text_capacity_guard_uses_storage_not_length(self):
        source = """
small(str[3] text) { return text.len() }
big(str[8] input) { return small(input) }
small_input(str[2] input) { return small(input) }
print(big("xy"),small_input("ab"))
match big("long") { panic(e) => print(e) ok(v) => print(v) }
"""
        self.source(source)
        expected = b"2 2\nOutOfBounds\n"
        self.assertEqual(self.command("run").stdout, expected)
        for name in ("big", "small_input"):
            self.assertEqual(self.command("run", "--check-principal", name).stdout, expected)
        self.assertIn(b"OutOfBounds", self.report(source, "big").stdout)
        self.assertNotIn(b"OutOfBounds", self.report(source, "small_input").stdout)

    def test_principal_fixed_local_storage_and_reassignment(self):
        source = """
local(int x) {
    int values[3] = [x,2,3]
    values = [4,x,6]
    int zeros[3]
    zeros[1] = x
    str[8] label = "hi"
    label = "hello"
    return sizeof values, values[1],zeros[1],label.len()
}
print(local(9))
"""
        self.source(source)
        expected = b"(12, 9, 9, 5)\n"
        self.assertEqual(self.command("run").stdout, expected)
        self.assertEqual(self.command("run", "--check-principal", "local").stdout, expected)
        bad = "bad() { int values[2] = [1,2,3]; return values }"
        self.assertIn(b"incompatible generic sizes", self.report(bad,"bad",1).stderr)

    def test_principal_dependent_fixed_local_storage(self):
        source = """
generic N
pad(str[N] text) {
    char bytes[N + 1] = text
    return bytes,N,sizeof bytes
}
generic N
scratch(int xs[N]) {
    int values[floordiv(N * 2, 2)] = xs
    return values[0],sizeof values
}
print(pad("xyz"),scratch([9,8,7]))
"""
        self.source(source)
        expected = b"([120, 121, 122, 0], 3, 4) (9, 12)\n"
        self.assertEqual(self.command("run").stdout, expected)
        for name in ("pad", "scratch"):
            self.assertEqual(self.command("run", "--check-principal", name).stdout, expected)
        self.assertIn(b"(checked positive integer)", self.report(source, "scratch").stdout)

    def test_principal_fixed_sizes_from_immutable_local_constants(self):
        source = """
generic N
scratch(int values[N]) {
    const extra = 2
    let capacity = N + extra
    mut int buffer[capacity] = 0
    buffer[0] = values[0]
    return buffer.len(),buffer[0]
}
local() { const n = 257; int values[n+1] = 0; return sizeof values }
print(scratch([9,8,7]),local())
"""
        self.source(source)
        expected = b"(5, 9) 1032\n"
        self.assertEqual(self.command("run").stdout, expected)
        for name in ("scratch", "local"):
            self.assertEqual(self.command("run", "--check-principal", name).stdout, expected)
        bad = "bad(int n) { let capacity=n; mut int values[capacity]=0; return values }"
        self.assertIn(b"compile-time expression", self.report(bad,"bad",1).stderr)

    def test_principal_computed_fixed_size_errors(self):
        for expression in ("2 - 2", "floordiv(1, 0)", "2147483647 + 1"):
            source = f"bad() {{ int values[{expression}] = 0; return values }}"
            with self.subTest(expression=expression):
                self.assertIn(b"fixed size", self.report(source,"bad",1).stderr)

    def test_principal_lambda_values_and_nested_captures(self):
        source = """
invoke_once(f, x) { return f(x) }
make(int offset) {
    let first = (v) { return v + offset }
    let second = (int v) { return first(v) * 2 }
    return invoke_once(second,3),(() { return offset })()
}
print(make(4))
"""
        self.source(source)
        expected = b"(14, 4)\n"
        self.assertEqual(self.command("run").stdout, expected)
        self.assertEqual(self.command("run","--check-principal","make").stdout,expected)
        self.assertIn(b"make(",self.report(source,"make").stdout)
        bad = "bad() { let f=(int n) { return n+1 }; return f(true) }"
        self.assertIn(b"incompatible types",self.report(bad,"bad",1).stderr)

    def test_principal_returned_and_immediately_applied_lambda(self):
        source = """
adder(int offset) { return (int x) { return offset+x } }
call(int x) { return adder(3)(x),((v) { return v*2 })(x) }
print(call(6))
"""
        self.source(source)
        expected = b"(9, 12)\n"
        self.assertEqual(self.command("run").stdout,expected)
        self.assertEqual(self.command("run","--check-principal","call").stdout,expected)
        self.assertIn(b"->",self.report(source,"adder").stdout)

    def test_principal_returned_fixed_array_capture_cache(self):
        source = """
factory(int n) {
    let int xs[4] = [n,n+1,n+2,n+3]
    let last = xs[-1]
    return () { return last }
}
first = factory(2)
second = factory(9)
print(first(),second(),first())
"""
        expected = b"5 12 5\n"
        self.source(source)
        self.assertEqual(self.command("run","--check-principal","factory").stdout,expected)
        self.command("build")
        scalar_image = (self.work/"main").read_bytes()
        self.source(source.replace("    let last = xs[-1]\n","").replace("return last","return xs[-1]"))
        self.assertEqual(self.command("run").stdout,expected)
        self.command("build")
        captured_image=(self.work/"main").read_bytes()
        self.assertNotEqual(scalar_image,captured_image)
        self.command("build","--no-cache")
        self.assertEqual((self.work/"main").read_bytes(),captured_image)
        self.assertEqual(self.command("run","--no-cache","--check-principal","factory").stdout,expected)

    def test_principal_known_lambda_default_arguments_and_fresh_uses(self):
        source = """
make(int offset) { return (int x, y=offset+x) { return x+y } }
inspect(int offset) {
    let next = (int x, step=offset) { return x+step }
    let identity = (x) { return x }
    return next(3),next(3,step=7),identity(1),identity(true),make(offset)(2)
}
print(inspect(4))
"""
        self.source(source)
        expected = b"(7, 10, 1, true, 8)\n"
        self.assertEqual(self.command("run").stdout,expected)
        self.assertEqual(self.command("run","--check-principal","inspect").stdout,expected)
        self.assertIn(b"inspect(",self.report(source,"inspect").stdout)

    def test_higher_order_callable_instantiates_each_application(self):
        source = """
use(f) {
    return f(2)+1, 0 if f(true) else 1
}
run() {
    let identity = (x) { return x }
    return use(identity)
}
print(run())
"""
        self.source(source)
        expected = b"(3, 0)\n"
        self.assertEqual(self.command("run").stdout,expected)
        self.assertEqual(self.command("run","--check-principal","run").stdout,expected)
        self.assertIn(b"run(", self.report(source,"run").stdout)

    def test_higher_order_callable_defaults_come_from_lexical_capture(self):
        source = """
apply_one(f,x) { return f(x) }
apply_two(f,x) { return f(x),f(x,9) }
make(int offset) { return (int x, step=offset+x) {return x+step} }
run(int offset) {
    let add = make(offset)
    return apply_one(add,3),apply_two(add,2)
}
print(run(7))
"""
        self.source(source)
        expected=b"(13, (11, 11))\n"
        self.assertEqual(self.command("run").stdout,expected)
        self.assertEqual(self.command("run","--check-principal","run").stdout,expected)
        self.assertIn(b"run(",self.report(source,"run").stdout)

    def test_higher_order_callable_effects_close_only_when_all_origins_known(self):
        source = """
apply_cb(f,x) { return f(x) }
identity(x) { return x }
observe(x) { print(x); return x }
pure clean(bool b) { return apply_cb(identity,b) }
visible(bool b) { return apply_cb(observe,b) }
choice(bool flag, f) { return apply_cb(f if flag else identity,flag) }
"""
        self.assertNotIn(b"effects",self.report(source,"clean").stdout)
        visible=self.report(source,"visible").stdout
        self.assertIn(b"effects io.write",visible)
        self.assertNotIn(b"...",visible)
        self.assertIn(b"effects ...",self.report(source,"apply_cb").stdout)
        self.assertIn(b"effects ...",self.report(source,"choice").stdout)
        self.source(source+"print(clean(true),visible(false))")
        self.assertEqual(self.command("run","--check-principal","clean").stdout,b"false\ntrue false\n")

    def test_higher_order_callable_missing_and_wrong_arguments_rejected(self):
        source = """
apply_cb(f,x) { return f(x) }
run() {
    let add = (int x, int y) {return x+y}
    return apply_cb(add,3)
}
"""
        self.assertIn(b"missing argument",self.report(source,"run",1).stderr)
        source = """
apply_cb(f,x) { return f(x) }
run() {
    let add = (int x, step=2) {return x+step}
    return apply_cb(add,true)
}
"""
        self.assertIn(b"incompatible types",self.report(source,"run",1).stderr)

    def test_higher_order_named_and_deferred_spread_application(self):
        source = """
apply_named(f,x) { return f(step=5,x=x),f(...(x=x,step=1),step=7),f(x=x) }
inc(int x, step=2) { return x+step }
identity(x) { return x }
apply_poly(f) { return f(x=3),f(x=true) }
combine(int x,int y) { return x+y }
apply_tuple(f, values) { return f(...values) }
sum_rest(int ...xs) { return xs.sum() }
apply_rest(f,list(int) values) { return f(...values) }
run(int x) { return apply_named(inc,x),apply_poly(identity),apply_tuple(combine,(x,9)),apply_rest(sum_rest,[x,2,3]) }
print(run(3))
"""
        self.source(source)
        expected=b"((8, 10, 5), (3, true), 12, 8)\n"
        self.assertEqual(self.command("run").stdout,expected)
        self.assertEqual(self.command("run","--check-principal","run").stdout,expected)
        names=self.report(source,"apply_named").stdout
        self.assertIn(b"step=int, x=",names)
        self.assertIn(b"...step=int, step=int",names)
        self.assertIn(b"...t1",self.report(source,"apply_tuple").stdout)
        self.assertIn(b"...",self.report(source,"apply_rest").stdout)

    def test_higher_order_label_and_spread_mismatches_fail_closed(self):
        for expression, diagnostic in (
            ("f(wrong=3)", b"unknown"),
            ("f(x=true)", b"incompatible types"),
            ("f(x=1,x=2)", b"supplied twice"),
        ):
            source=f"apply_cb(f) {{ return {expression} }}\ninc(int x) {{ return x+1 }}\nrun() {{ return apply_cb(inc) }}"
            self.assertIn(diagnostic,self.report(source,"run",1).stderr)
        source="""
apply_tuple(f, values) { return f(...values) }
combine(int x,int y) { return x+y }
run() { return apply_tuple(combine,(1,2,3)) }
"""
        self.assertNotEqual(self.report(source,"run",1).stderr,b"")

    def test_principal_named_function_value_can_use_default(self):
        source = """
inc(int x, step=2) { return x+step }
caller(int n) { let f=inc; return f(n),f(n,step=5) }
print(caller(3))
"""
        self.source(source)
        expected = b"(5, 8)\n"
        self.assertEqual(self.command("run").stdout,expected)
        self.assertEqual(self.command("run","--check-principal","caller").stdout,expected)

    def test_principal_scalar_capture_update_and_managed_rejection(self):
        source = """
counter(int start) {
    mut value = start
    let next = () { value += 1; return value }
    return next(),next()
}
print(counter(5))
"""
        self.source(source)
        expected = b"(6, 7)\n"
        self.assertEqual(self.command("run").stdout,expected)
        self.assertEqual(self.command("run","--check-principal","counter").stdout,expected)
        bad = 'bad() { mut text = "a"; let next=() { text += "b"; return text }; return next() }'
        self.assertIn(b"captured value",self.report(bad,"bad",1).stderr)

    def test_nominal_generic_values_keep_the_same_layout(self):
        self.source("""
class Item { int id }
generic T
T keep(T x) { return x }
print(keep(Item(9)).id)
""")
        self.assertEqual(self.command("run", "--check-principal", "keep").stdout, b"9\n")

    def test_principal_dynamic_dispatch_uses_the_public_interface_signature(self):
        source = """
interface Speaker { str speak() }
class Dog { str name; speak() { return this.name } }
class Cat { speak() { return "cat" } }
show(dyn Speaker x) { return x.speak() }
"""
        self.assertIn(b"show(x: dyn Speaker)", self.report(source, "show").stdout)
        self.source(source + 'print(show(Dog("dog")), show(Cat()))')
        self.assertEqual(self.command("run", "--check-principal", "show").stdout, b"dog cat\n")

    def test_inferred_dynamic_methods_and_callable_adapters_have_algebraic_results(self):
        self.source("""
dyn class Carrier {
    price(int grams) { return grams }
}
dataclass Air extends Carrier {
    int rate
    price(int grams) { return grams * this.rate }
}
quote(dyn Carrier carrier, int grams) { return carrier.price(grams) + 5 }
flat(int grams) { return 500 }
fire(list(fn(int) -> int panic) handlers, int grams) {
    total = 0
    for handler in handlers { total += handler(grams) }
    return total
}
let Air air = Air(3)
let dyn Carrier carrier = air
mut list(fn(int) -> int panic) handlers = [flat]
handlers.append((grams) { return carrier.price(grams) })
handlers.append((grams) { return 10 })
print(quote(air, 40), fire(handlers, 40))
""")
        self.assertEqual(self.command("run", "--require-algebraic-result").stdout, b"125 630\n")
        self.command("build", "--no-type-seed", "--no-cache")
        reference = (self.work / "main").read_bytes()
        self.command("build", "--require-algebraic-result", "--no-cache")
        self.assertEqual(reference, (self.work / "main").read_bytes())

    def test_print_outcome_is_constrained_in_expression_and_statement_positions(self):
        source = """
show(str text) { print(text) }
quiet(str text) { match print(text) { err(_) => {} } }
"""
        self.assertIn(b"reasons err(WriteFailed)", self.report(source, "show").stdout)
        quiet = self.report(source, "quiet").stdout
        self.assertNotIn(b"err(WriteFailed)", quiet)
        self.assertIn(b"effects io.write", quiet)
        self.source(source + 'show("one")\nquiet("two")')
        self.assertEqual(self.command("run", "--require-algebraic-result").stdout, b"one\ntwo\n")

    def test_contextual_print_does_not_require_the_system_writer_outcome(self):
        (self.work / "memory.q").write_text("print(int x) { }\n")
        self.source("""
#import "memory.q" as memory
pure emit(int n) { print(n); return n }
load() { apply (io = memory) { return emit(7) } }
print(load())
""")
        self.assertEqual(self.command("run", "--require-algebraic-result").stdout, b"7\n")

    def test_parallel_loop_and_private_reduction_worker_infer_exact_result(self):
        self.source("""
positive_sum(list(int) data, int offset) {
    long total = 0
    par for det(grain=2) (i = 0; i < data.len(); i++) reduce(+) {
        adjusted = data[i] - offset
        if adjusted > 0 { total += adjusted }
    }
    return total
}
scale(list(int) data) {
    mut list(int) result = [0 for x in data]
    par for (i = 0; i < data.len(); i++) { result[i] = data[i] * 2 }
    return result
}
data = [-2, 1, 4, 2, 7]
print(positive_sum(data, 1), positive_sum(data[:0], 1), positive_sum(data[:1], 1), scale(data))
""")
        expected = b"10 0 0 [-4, 2, 8, 4, 14]\n"
        self.assertEqual(self.command("run", "--require-algebraic-result").stdout, expected)
        report = self.command("lower", "--inference").stdout
        self.assertIn(b"positive_sum: algebraic result int64", report)
        self.assertIn(b"positive_sum.par1: algebraic result int64", report)
        self.assertIn(b"scale.par1: algebraic result void", report)
        self.command("build", "--no-type-seed", "--no-cache")
        reference = (self.work / "main").read_bytes()
        self.command("build", "--require-algebraic-result", "--no-cache")
        self.assertEqual(reference, (self.work / "main").read_bytes())
        self.source("""
bad(list(int) data) {
    mut list(int) result = [0 for x in data]
    par for (i = 0; i < data.len(); i++) { result[0] = data[i] }
    return result
}
print(bad([1,2,3]))
""")
        self.assertIn(b"parallel write is not disjoint", self.command("check", "--require-algebraic-result", status=1).stderr)

    def test_linked_pointer_projections_preserve_nullability_constness_and_liveness(self):
        node = """
struct Node {
    int value
    Node *? next
    Node *? prev
    links next <-> prev
}
"""
        self.source(node + """
total(const Node *? head) {
    mut const Node *? cursor = head
    mut int sum = 0
    while cursor != none {
        sum += cursor->value
        cursor = cursor->next
    }
    return sum
}
remove(Node *node) {
    p = node->prev
    q = node->next
    if p != none { p->next = q }
    free(node)
}
a = new Node{5}
b = new Node{7}
c = new Node{11}
a->next = b
b->next = c
print(total(a))
remove(b)
print(total(a))
free(a)
free(c)
""")
        self.assertEqual(self.command("run", "--require-algebraic-result").stdout, b"23\n16\n")
        self.command("build", "--no-type-seed", "--no-cache")
        reference = (self.work / "main").read_bytes()
        self.command("build", "--require-algebraic-result", "--no-cache")
        self.assertEqual(reference, (self.work / "main").read_bytes())
        for body, signature, diagnostic in (
            ("return p->value", "Node *? p", b"must be checked against none"),
            ("p->value = 7", "const Node *p", b"const pointer"),
            ("q = p->next; if q != none { q->value = 7 }", "const Node *p", b"const pointer"),
            ("free(p); return p->value", "Node *p", b"use of moved value"),
        ):
            with self.subTest(body=body):
                self.source(node + f"bad({signature}) {{ {body} }}\na = new Node{{1}}\nbad(a)")
                self.assertIn(diagnostic, self.command("check", "--require-algebraic-result", status=1).stderr)

    def test_database_transaction_constrains_capability_schema_result_and_outcomes(self):
        source = """
#import <db>
dataclass Item { int count }
write(tx, int key, int count) { tx.put("items", key, Item(count)) }
read(tx, int key) { return tx.get(Item, key).count }
change(store) {
    return store.transaction(body=tx => {
        old = read(tx, 1)
        if old >= 6 { return none }
        write(tx, 1, old + 1)
        return old + 1
    }, isolation=serializable)
}
store = db.memory()
store.put("items", 1, Item(5))
print(change(store), change(store) ?? -1, store.get(Item, 1).count)
"""
        self.source(source)
        self.assertEqual(self.command("run", "--require-algebraic-result").stdout, b"6 -1 6\n")
        report = self.command("lower", "--inference-all").stdout
        for name in (b"change", b"body", b"read"):
            self.assertIn(name + b": algebraic result int", report)
        self.assertIn(b"write: algebraic result void", report)
        self.command("build", "--no-type-seed", "--no-cache")
        reference = (self.work / "main").read_bytes()
        self.command("build", "--require-algebraic-result", "--no-cache")
        self.assertEqual(reference, (self.work / "main").read_bytes())
        declarations = """
#import <db>
dataclass Item { int count }
dataclass Other { int count }
store = db.memory()
store.put("items", 1, Item(5))
"""
        for body, diagnostic in (
            ('return tx.get(Other, 1).count', b"row type mismatch"),
            ('print(1); return 2', b"irreversible effect"),
            ('return tx', b"cannot escape"),
        ):
            with self.subTest(body=body):
                self.source(declarations + f"store.transaction(isolation=serializable, body=tx=>{{ {body} }})")
                self.assertIn(diagnostic, self.command("check", "--require-algebraic-result", status=1).stderr)

    def test_database_syntax_does_not_steal_ordinary_put_methods(self):
        self.source("""
class Writer {
    put(str name, int key, int count) { return key + count + name.len() }
}
relay(writer) { return writer.put("items", 1, 2) }
print(relay(Writer()))
""")
        self.assertEqual(self.command("run", "--require-algebraic-result").stdout, b"8\n")

    def test_principal_dynamic_methods_check_arguments_and_declared_defaults(self):
        source = """
interface Price { int cost(int units = 7) }
class Seller { cost(int units) { return units } }
direct(dyn Price p, n) { return p.cost(n) }
omitted(dyn Price p) { return p.cost() }
"""
        self.source(source + "print(direct(Seller(), 9), omitted(Seller()))")
        self.assertEqual(self.command("run", "--check-principal", "direct").stdout, b"9 7\n")
        self.assertEqual(self.command("run", "--check-principal", "omitted").stdout, b"9 7\n")
        self.source(source + "print(direct(Seller(), false))")
        self.assertEqual(self.command("check", "--check-principal", "direct", status=1).returncode, 1)

    def test_while_flow_keeps_storage_types_and_the_fallthrough_result(self):
        self.source("""
reduce(current, step, stop) {
    mut value = current
    while value > stop {
        value -= step
        if value == stop { break } else { continue }
    }
    return value
}
print(reduce(9, 2, 1), reduce(0, 1, 0))
""")
        self.assertEqual(self.command("run", "--check-principal", "reduce").stdout, b"1 0\n")
        report = self.command("lower", "--inference").stdout
        self.assertIn(b"reduce: algebraic result int", report)

    def test_generic_record_projections_keep_concrete_field_types(self):
        self.source("""
generic T
class Box { T item }
unwrap(box) { return box.item }
print(unwrap(Box(4)), unwrap(Box(true)))
""")
        self.assertEqual(self.command("run", "--check-principal", "unwrap").stdout, b"4 true\n")

    def test_public_fields_of_imported_records_can_supply_structural_bounds(self):
        (self.work / "model.q").write_text("class Item { int id }\n")
        self.source('#import "model.q" as model\nread(row) { return row.id }\nprint(read(model.Item(7)))')
        self.assertEqual(self.command("run", "--check-principal", "read").stdout, b"7\n")

    def test_named_and_default_arguments_constrain_the_application(self):
        self.source("""
choose(flag, first = true, second = first) { return first if flag else second }
relay(x) { return choose(second = x, flag = false) }
fallback(x) { return choose(false, first = x) }
print(relay(false), fallback(true))
""")
        self.assertEqual(self.command("run", "--check-principal", "relay").stdout, b"false true\n")
        self.assertEqual(self.command("run", "--check-principal", "fallback").stdout, b"false true\n")
        bad = self.report("id(x) { return x }\nrelay() { return id(unknown = false) }", "relay", 1)
        self.assertIn(b"unknown argument 'unknown'", bad.stderr)

    def test_positional_builtin_spreads_share_structural_arity_constraints(self):
        source = """
quotient(...args) { return floordiv(...args) }
numerator(args, int divisor) { return floordiv(...args, divisor) }
denominator(int value, args) { return floordiv(value, ...args) }
format(args) { return str(...args) }
wide(args) { return utf16(...args) }
total(args) { return sum(...args) }
clone(args) { return copy(...args) }
print(quotient(-7,3), numerator((29,),4), denominator(29,(4,)))
print(format((5,)), wide(("xy",)), total(([1,2,3],)), clone(([7],)))
"""
        self.source(source)
        self.assertEqual(self.command("run", "--require-algebraic-result").stdout,
                         b"-3 7 7\n5 xy 6 [7]\n")
        self.command("build", "--no-type-seed", "--no-cache")
        reference = (self.work / "main").read_bytes()
        self.command("build", "--require-algebraic-result", "--no-cache")
        self.assertEqual(reference, (self.work / "main").read_bytes())
        for bad in (
            "bad() { return floordiv(...(1,2,3)) }",
            "bad() { return floordiv(...(x=1,y=2)) }",
            "bad() { return copy(...([1],[2])) }",
            "bad() { return str(...(x=1,)) }",
            "bad() { return sum(...([1],[2])) }",
        ):
            with self.subTest(bad=bad):
                self.assertIn(b"positional", self.report(bad, "bad", 1).stderr)
        self.assertIn(b"incompatible types", self.report("bad() { return floordiv(...[1,2]) }", "bad", 1).stderr)

    def test_literal_tuple_spreads_keep_argument_order(self):
        self.source("""
choose(flag, a, b) { return a if flag else b }
relay(x, y) { return choose(...(false, x, y)) }
print(relay(2, 7))
""")
        self.assertEqual(self.command("run", "--check-principal", "relay").stdout, b"7\n")

    def test_list_construction_and_indexing_compose_in_the_constraint_graph(self):
        self.source("""
build(a, b) { return [a, b] }
tail(a, b) { return build(a, b)[1] }
print(tail(3, 9), tail(true, false))
""")
        report = self.command("lower", "--principal", "build").stdout
        self.assertIn(b"-> list(t2)", report)
        self.assertEqual(self.command("run", "--check-principal", "tail").stdout, b"9 false\n")

    def test_unannotated_list_literal_freezes_its_existing_element_type(self):
        source = """
accept(list(int8) xs) { return xs[0] }
attempt() { let xs = [1, 2]; return accept(xs) }
"""
        bad = self.report(source, "attempt", 1)
        self.assertIn(b"incompatible types", bad.stderr)
        self.source("accept(list(int8) xs) { return xs[0] }\n"
                    "caller() { let list(int8) xs = [3, 4]; return accept(xs) }\nprint(caller())")
        self.assertEqual(self.command("run", "--check-principal", "caller").stdout, b"3\n")

    def test_typed_rest_and_list_spread_share_the_declared_element_type(self):
        source = """
first(int ...xs) { return xs[0] }
spread() { return first(...[4, 9]) }
print(spread())
"""
        self.source(source)
        self.assertEqual(self.command("run", "--check-principal", "spread").stdout, b"4\n")
        self.assertEqual(self.command("run", "--check-principal", "first").stdout, b"4\n")

    def test_untyped_rest_and_keyword_fields_principal_shapes(self):
        source = """
pack(...args) { return args }
relay(...args) { return pack(...args) }
choose(..kw opts) { return opts.x }
forward(..kw opts) { return choose(...opts) }
mixed(...args, bool flag=false, ..kw opts) { return args,flag,opts }
run(x) {
    a=pack(x,"tag")
    b=relay(x,true)
    c=choose(x=7)
    d=forward(x=x)
    e=mixed(x,"text",flag=true,...(width=2,height=3),width=x)
    return a,b,c,d,e
}
"""
        report=self.report(source,"run").stdout
        self.assertNotIn(b"deferred spread",report)
        self.assertIn(b"(t0, str)",report)
        self.assertIn(b"(x: t0)",report)
        self.assertIn(b"(width: t0, height: int)",report)
        self.assertEqual(report,self.command("lower","--principal","run","--no-cache","-j4").stdout)
        self.source(source+"print(run(5))")
        expected=b"((5, tag), (5, true), 7, 5, ((5, text), true, (width=5, height=3)))\n"
        self.assertEqual(self.command("run","--check-principal","run").stdout,expected)

    def test_principal_rest_parameters_keep_distinct_open_tuple_kinds(self):
        source = """
pack(...args) { return args }
options(..kw opts) { return opts }
both(...args,..kw opts) { return args,opts }
"""
        positional=self.report(source,"pack").stdout
        self.assertIn(b"pack(...args: t0)",positional)
        self.assertIn(b"t0 <: positional rest tuple",positional)
        keywords=self.report(source,"options").stdout
        self.assertIn(b"options(..kw opts: t0)",keywords)
        self.assertIn(b"t0 <: keyword rest tuple",keywords)
        both=self.report(source,"both").stdout
        self.assertIn(b"t0 <: positional rest tuple",both)
        self.assertIn(b"t1 <: keyword rest tuple",both)

    def test_untyped_rest_and_keyword_call_shapes_are_independent(self):
        source = """
pack(...args) { return args }
opts(..kw fields) { return fields }
invoke(f,value) { return f(value,flag=true) }
mixed(...args,..kw fields) { return args,fields }
run() { return pack(),pack(1,"s"),opts(),opts(value=3),invoke(mixed,7) }
"""
        self.assertIn(b"run() ->",self.report(source,"run").stdout)
        self.source(source+"print(run())")
        self.assertEqual(self.command("run","--check-principal","run").stdout,
                         b"((), (1, s), (), (value=3,), ((7,), (flag=true,)))\n")

    def test_keyword_fallback_is_inferred_only_when_missing(self):
        source = """
fallback() { print("fallback"); return 3 }
get(..kw opts) { return opts.value ?? fallback() }
nested(int base,..kw opts) { return opts.one ?? (opts.two ?? base) }
present() { return get(value="present") }
absent() { return get() }
run() { return present(),absent(),nested(9),nested(9,two=false),nested(9,one="first") }
"""
        open_scheme=self.report(source,"get").stdout
        self.assertIn(b"keyword {value?: ",open_scheme)
        present=self.report(source,"present").stdout
        self.assertIn(b"str <: ",present)
        self.assertNotIn(b"io.write",present)
        missing=self.report(source,"absent").stdout
        self.assertIn(b"int <: ",missing)
        self.assertIn(b"effects io.write",missing)
        self.source(source+"print(run())")
        self.assertEqual(self.command("run","--check-principal","run").stdout,
                         b"fallback\n(present, 3, 9, false, first)\n")

    def test_keyword_fallback_never_evaluates_unselected_expression(self):
        source = """
get(..kw opts) { return opts.value ?? missing_name }
present() { return get(value=7) }
absent() { return get() }
"""
        self.assertIn(b"int <: ",self.report(source,"present").stdout)
        self.assertIn(b"unknown parameter",self.report(source,"absent",1).stderr)
        self.source(source.replace("absent() { return get() }", "")+"print(present())")
        self.assertEqual(self.command("run","--check-principal","present").stdout,b"7\n")

    def test_keyword_return_fallback_preserves_independent_result_types(self):
        source = """
get(..kw opts) {
    return opts.value ?? return 3
}
present() { return get(value="ok") }
absent() { return get() }
run() { return present(),absent() }
"""
        self.assertIn(b"str <: ",self.report(source,"present").stdout)
        self.assertIn(b"int <: ",self.report(source,"absent").stdout)
        self.source(source+"print(run())")
        self.assertEqual(self.command("run","--check-principal","run").stdout,b"(ok, 3)\n")

    def test_keyword_loop_control_fallback(self):
        source = """
count(..kw opts) {
    int n=0
    for i in 1..3 {
        n++
        opts.value ?? break
    }
    return n
}
run() { return count(),count(value=5) }
"""
        self.assertIn(b"run() ->",self.report(source,"run").stdout)
        self.source(source+"print(run())")
        self.assertEqual(self.command("run","--check-principal","run").stdout,b"(1, 3)\n")

    def test_recursive_keyword_fallback_can_resolve_after_outer_body_inference(self):
        source = """
fallback(..kw opts) { return opts.answer ?? fallback(answer=42) }
run() { return fallback() }
"""
        self.assertIn(b"int <: ",self.report(source,"run").stdout)
        self.source(source+"print(run())")
        self.assertEqual(self.command("run","--check-principal","run").stdout,b"42\n")

    def test_principal_print_spreads_preserve_options_and_effects(self):
        source = """
relay(...args,..kw opts) { print(...args,...opts) }
run() {
    relay("hi",2,sep="-")
    relay()
    print(...(1,2),...(sep="-",end="!"),sep="+")
}
"""
        open_report=self.report(source,"relay").stdout
        self.assertIn(b"deferred spread print",open_report)
        self.assertIn(b"effects io.write",open_report)
        report=self.report(source,"run").stdout
        self.assertNotIn(b"deferred spread",report)
        self.assertIn(b"effects io.write",report)
        self.source(source+"run()")
        self.assertEqual(self.command("run","--check-principal","run").stdout,b"hi-2\n\n1+2!")

    def test_principal_print_spread_checks_options_and_printable_types(self):
        for source,diagnostic in (
            ("bad() { print(...(unknown=1,)) }", b"unknown print option"),
            ("relay(..kw opts) { print(...opts) }\nbad() { relay(sep=1) }", b"incompatible types"),
            ('bad() { print(sep="x",sep="y") }', b"duplicate print option"),
            ("bad() { print(...[1,2]) }", b"typed rest"),
            ("relay(x) { print(x) }\nidentity(x) { return x }\nbad() { relay(identity) }", b"cannot print a function"),
        ):
            self.assertIn(diagnostic,self.report(source,"bad",1).stderr)

    def test_untyped_rest_and_keyword_call_reject_invalid_spreads(self):
        for source,diagnostic in (
            ("f(..kw opts) { return opts.x }\nwrong() { return f(y=1) }", b"tuple requires field 'x'"),
            ("f(..kw opts) { return opts }\nwrong() { return f(x=1,x=2) }", b"supplied twice"),
            ("f(...args) { return args }\nwrong() { return f(...[1,2]) }", b"spread"),
            ("f(...args) { return args }\nwrong() { return f(label=1) }", b"unknown argument"),
        ):
            self.assertIn(diagnostic,self.report(source,"wrong",1).stderr)

    def test_principal_spread_from_values_and_typed_rest(self):
        source = """
sum_rest(int ...xs) { return xs.sum() }
combine(int a, int b, int c) { return a+b+c }
make(int a, int b) { return a,b }
relay(list(int) xs) { return sum_rest(3,...xs,7) }
pair(int x, int y) {
    let values = (x,y)
    return combine(1,...values)
}
spread_result(int x, int y) { return combine(...make(x,y), 4) }
print(relay([1,2]), pair(8,9), spread_result(2,3))
"""
        self.source(source)
        expected = b"13 18 9\n"
        self.assertEqual(self.command("run").stdout, expected)
        for name in ("relay", "pair", "spread_result"):
            self.assertEqual(self.command("run", "--check-principal", name).stdout, expected)
        source = """
first(int ...xs) { return xs[0] }
relay(xs) { return first(...xs) }
print(relay([8,9]), relay((6,7)))
"""
        self.source(source)
        self.assertIn(b"typed rest spread", self.report(source, "relay").stdout)
        self.assertEqual(self.command("run", "--check-principal", "relay").stdout, b"8 6\n")

    def test_principal_generic_rest_retains_element_constraints(self):
        source = """
generic T
first(T ...xs) { return xs[0] }
relay(list(uint8) values) { return first(...values) }
let list(uint8) values = [3,7]
print(relay(values), first(true,false))
"""
        self.source(source)
        self.assertEqual(self.command("run").stdout, b"3 true\n")
        self.assertEqual(self.command("run", "--check-principal", "relay").stdout, b"3 true\n")
        source = """
generic T
first(T ...xs) { return xs[0] }
generic T
pair(T x, T ...xs) { return x,xs[0] }
mixed() { return first(1,2.5) }
narrow(uint8 n) { return first(1,n,2) }
shared() { return pair(1,2.5) }
print(mixed(),narrow(3),shared())
"""
        self.source(source)
        expected = b"1.0 1 (1.0, 2.5)\n"
        for name in ("mixed", "narrow", "shared"):
            self.assertEqual(self.command("run", "--check-principal", name).stdout, expected)
        bad_literal = "generic T\nfirst(T ...xs) { return xs[0] }\nwrong(uint8 n) { return first(256,n) }"
        self.assertIn(b"literal does not fit uint8", self.report(bad_literal, "wrong", 1).stderr)
        bad = "first(int ...xs) { return xs[0] }\nwrong(list(bool) flags) { return first(...flags) }"
        self.assertIn(b"incompatible types", self.report(bad, "wrong", 1).stderr)
        bad = "first(int ...xs) { return xs[0] }\nwrong(int flag) { return first(...flag) }"
        self.assertIn(b"a rest spread requires a tuple, list or slice", self.report(bad, "wrong", 1).stderr)

    def test_principal_named_spread_override_uses_final_binding(self):
        source = """
generic T
identity(T x) { return x }
call() { return identity(...(x=1,), x=false) }
print(call())
"""
        self.source(source)
        self.assertEqual(self.command("run").stdout, b"false\n")
        self.assertEqual(self.command("run", "--check-principal", "call").stdout, b"false\n")

    def test_absence_fallback_consumes_only_absence(self):
        source = """
bool? choose(flag) { return true if flag else none }
bool recover(flag) { return choose(flag) ?? false }
"""
        out = self.report(source, "recover").stdout
        self.assertNotIn(b"outcomes none", out)
        self.source(source + "print(recover(false))")
        self.assertEqual(self.command("run", "--check-principal", "recover").stdout, b"false\n")

    def test_variant_patterns_project_and_join_shared_payload_names(self):
        source = """
union Item { First(int value); Second(int value); Empty() }
read(Item item) {
    return match item {
        First(value) | Second(value) if value > 0 => value
        First(_) | Second(_) => 0
        Empty() => 1
    }
}
"""
        report = self.report(source, "read").stdout
        self.assertIn(b"read(item: Item)", report)
        self.source(source + "print(read(First(7)), read(Second(-1)), read(Empty()))")
        self.assertEqual(self.command("run", "--check-principal", "read").stdout, b"7 0 1\n")

    def test_value_patterns_do_not_coerce_incompatible_shared_payloads(self):
        source = """
union Mixed { Number(int n); Text(str s) }
read(item) { return match item { Number(v) | Text(v) => v } }
print(read(Number(9)))
"""
        self.source(source)
        error = self.command("check", "--check-principal", "read", status=1).stderr
        self.assertIn(b"incompatible types", error)

    def test_boolean_value_patterns_recheck_exhaustiveness(self):
        self.source("choose(flag) { return match flag { true => 1; false => 2 } }\nprint(choose(false))")
        self.assertEqual(self.command("run", "--check-principal", "choose").stdout, b"2\n")
        self.source("choose(flag) { return match flag { true => 1 } }\nprint(choose(false))")
        self.assertIn(b"exhaustive", self.command("check", "--check-principal", "choose", status=1).stderr)

    def test_principal_tuple_construction_projection_and_destructuring(self):
        self.source("""
pair(x, flag) { return (x, flag) }
unpack(x, flag) {
    let number, selected = pair(x, flag)
    return number if selected else pair(x, flag).0
}
typed((int, bool) value) { return value.0 }
print(unpack(17, true), unpack(5, false), typed((8, true)))
""")
        proof = self.command("lower", "--principal", "pair").stdout
        self.assertIn(b"-> (t0, t1)", proof)
        self.assertEqual(self.command("run", "--check-principal", "unpack").stdout, b"17 5 8\n")
        self.assertEqual(self.command("run", "--check-principal", "typed").stdout, b"17 5 8\n")

    def test_named_tuple_symbols_projection_destructuring_and_spread(self):
        self.source("""
pair(x, flag) { return (value=x, chosen=flag) }
unpack(x, flag) {
    let result = pair(x, flag)
    let number, selected = result
    return result.value if selected else number
}
typed((int value, bool chosen) argument) { return argument.value }
plain((int, bool) argument) { return argument.0 }
combine(int x, int y=9) { return x*10+y }
spread(int n) {
    let opts=(y=n,x=2)
    return combine(...opts, x=7)
}
invoke_named(f, int n) {
    let opts=(y=n,x=2)
    return f(...opts, x=7)
}
options(int n) { return (y=n,x=2) }
computed(int n) { return combine(...options(n), x=7) }
forward_opts(values) { return combine(...values, x=7) }
relay(int n) { return forward_opts(options(n)) }
print(unpack(17,true),unpack(5,false),typed((value=8,chosen=true)),
      plain((value=6,chosen=false)),spread(3),invoke_named(combine,4),computed(5),forward_opts((y=6,x=2)),relay(7))
""")
        proof = self.command("lower", "--principal", "pair").stdout
        self.assertIn(b"-> (value: t0, chosen: t1)", proof)
        pending=self.command("lower","--principal","forward_opts").stdout
        self.assertIn(b"deferred spread combine",pending)
        self.assertIn(b"effects ...",pending)
        expected=b"17 5 8 6 73 74 75 76 77\n"
        for name in ("unpack","typed","plain","spread","invoke_named","computed","forward_opts","relay"):
            self.assertEqual(self.command("run", "--check-principal", name).stdout, expected)

    def test_named_result_bindings_definite_assignment_and_positional_return(self):
        self.source("""
(int lo, int hi) bounds(int n) {
    lo = 0
    if n > 0 { hi = n; return }
    hi = lo
}
(int x, int y) origin(int n) {
    if n < 0 { return 0, 0 }
    if n == 0 { x = 1 } else { x = n }
    y = x
}
(str left, str right) labels(bool flip) {
    left,right="a","b"
    if flip { left,right=right,left }
}
((int x, int y) point, int n) nested() {
    point=(x=1,y=2)
    point.x=4
    n=point.y
}
type Range = (int lo, int hi)
Range reverse(int n) { lo=n; hi=0 }
print(bounds(5),bounds(-1),origin(-1),origin(0),origin(5),labels(false),labels(true),nested(),reverse(7))
""")
        expected=b"(lo=0, hi=5) (lo=0, hi=0) (x=0, y=0) (x=1, y=1) (x=5, y=5) (left=a, right=b) (left=b, right=a) (point=(x=4, y=2), n=2) (lo=7, hi=0)\n"
        self.assertEqual(self.command("run").stdout,expected)
        for name in ("bounds","origin","labels","nested","reverse"):
            self.assertEqual(self.command("run","--check-principal",name).stdout,expected)
            self.assertIn(b"->",self.command("lower","--principal",name).stdout)

    def test_named_results_outcome_branches_and_missing_branches(self):
        self.source("""
int? maybe(bool flag) { return 4 if flag else none }
(int lo, int hi) panic select(bool flag) {
    match maybe(flag) {
        ok(v) => { lo=v; hi=v+1 }
        none => { lo=0; hi=0 }
    }
}
(int lo, int hi) err fail_or_value(bool flag) {
    if flag { return err("failed") }
    lo=2
    hi=3
}
print(select(true),select(false))
match fail_or_value(true) { err(message) => print(message) }
print(fail_or_value(false))
""")
        expected=b"(lo=4, hi=5) (lo=0, hi=0)\nfailed\n(lo=2, hi=3)\n"
        for name in ("select","fail_or_value"):
            self.assertEqual(self.command("run","--check-principal",name).stdout,expected)
        bad="""
int? maybe(bool flag) { return 4 if flag else none }
(int lo, int hi) select(bool flag) {
    match maybe(flag) { ok(v) => { lo=v; hi=v } none => { hi=0 } }
}
"""
        self.assertIn(b"named result 'lo' may be uninitialized",self.report(bad,"select",1).stderr)
        bad="(int lo, int hi) wrong() { return (hi=1,lo=2) }"
        self.assertIn(b"tuple field names differ",self.report(bad,"wrong",1).stderr)

    def test_named_results_coalescing_early_return(self):
        self.source("""
int? maybe(bool flag) { return 4 if flag else none }
(int lo, int hi) bounds(bool flag) {
    lo=0
    hi=1
    let got=maybe(flag) ?? return
    hi=got
}
(int x,int y) other(bool flag) {
    let value=maybe(flag) ?? return 2,3
    x=value
    y=0
}
print(bounds(true),bounds(false),other(true),other(false))
""")
        expected=b"(lo=0, hi=4) (lo=0, hi=1) (x=4, y=0) (x=2, y=3)\n"
        for name in ("bounds","other"):
            self.assertEqual(self.command("run","--check-principal",name).stdout,expected)
        bad=self.report("int? maybe(bool flag) { return 4 if flag else none }\n"
                        "(int lo,int hi) bad(bool flag) { lo=0; let got=maybe(flag) ?? return; hi=got }", "bad",1)
        self.assertIn(b"named result 'hi' may be uninitialized",bad.stderr)

    def test_named_result_match_assignment(self):
        self.source("""
int? maybe(bool flag) { return 4 if flag else none }
int panic broken(bool flag) { if flag { panic("bad") }; return 5 }
(int lo, int hi) bounds(bool flag) {
    match lo = maybe(flag) { none => lo=0 }
    hi=lo
}
(int lo, int hi) recovered(bool flag) {
    lo=3
    match lo = broken(flag) {
        ok(_) => hi=lo
        panic(_) => { lo=0; hi=lo }
    }
}
print(bounds(true),bounds(false),recovered(true),recovered(false))
""")
        result=b"(lo=4, hi=4) (lo=0, hi=0) (lo=0, hi=0) (lo=5, hi=5)\n"
        for name in ("bounds","recovered"):
            self.assertEqual(self.command("run","--check-principal",name).stdout,result)
        rejects=(
            ('int? maybe(bool flag) { return 4 if flag else none }',
             "match lo=maybe(flag) { none => {} }; hi=lo"),
            ('int panic broken(bool flag) { if flag { panic("bad") }; return 5 }',
             "lo=3; match lo=broken(flag) { panic(_) => {} }; hi=lo"),
            ('int err fail(bool flag) { if flag { err("bad") }; return 5 }',
             "match lo=fail(flag) { _ => hi=lo }"),
        )
        for prefix,body in rejects:
            with self.subTest(body=body):
                self.assertIn(b"named result 'lo' may be uninitialized",self.report(
                    prefix+f"\n(int lo,int hi) wrong(bool flag) {{ {body} }}","wrong",1).stderr)

    def test_tuple_binding_requires_exact_arity(self):
        for body in ("let x,y=(1,2,3); return x", "let x,y,z=(1,2); return x"):
            self.assertIn(b"tuple shapes have different arities",
                          self.report(f"wrong() {{ {body} }}", "wrong", 1).stderr)
        for body in ("lo,hi=(1,2,3)", "lo,hi=(1,)"):
            self.assertIn(b"tuple shapes have different arities",
                          self.report(f"(int lo,int hi) wrong() {{ {body} }}", "wrong", 1).stderr)
        self.source("unpack(value) { let x,_=value; return x }\nprint(unpack((7,true)))")
        self.assertEqual(self.command("run","--check-principal","unpack").stdout,b"7\n")
        self.assertIn(b"tuple shapes have different arities",self.report(
            "unpack(value) { let x,_=value; return x }\nwrong() { return unpack((1,2,3)) }", "wrong", 1).stderr)

    def test_named_result_output_mask_capacity(self):
        fields = ", ".join(f"int x{i}" for i in range(64))
        assignments = "; ".join(f"x{i}={i}" for i in range(64))
        self.assertIn(b"int x63", self.report(f"({fields}) many() {{ {assignments} }}", "many").stdout)
        missing = self.report(f"({fields}) many() {{ {assignments.rsplit(';', 1)[0]} }}", "many", 1)
        self.assertIn(b"named result 'x63' may be uninitialized", missing.stderr)

    def test_named_result_symbolic_rejects_missing_or_early_read(self):
        for body in (
            "hi=n",
            "if n > 0 { lo=1 }; hi=n",
            "while n > 0 { lo=n; break }; hi=n",
            "for x in 1..n { lo=x }; hi=n",
            "if n < 0 { return }; lo=0; hi=n",
            "hi=lo; lo=n",
            "lo += 1; hi=n",
            "lo,hi=n,lo",
            "let addr = &lo; lo=n; hi=n",
        ):
            with self.subTest(body=body):
                result=self.report(f"(int lo, int hi) bounds(int n) {{ {body} }}","bounds",1)
                self.assertIn(b"named result 'lo' may be uninitialized",result.stderr)

    def test_named_tuple_symbolic_labels_reject_mismatch(self):
        for code, diagnostic in (
            ("bad(x) { return (value=x, chosen=true).missing }", b"tuple requires field 'missing'"),
            ("bad(x) { return (value=x, value=true) }", b"duplicate tuple field"),
            ("bad(x) { return (value=x, true) }", b"positional argument after named argument"),
        ):
            with self.subTest(source=code):
                result=self.report(code, "bad", 1)
                self.assertIn(diagnostic,result.stderr)
        self.source("""
expect((int first, int second) value) { return value.first }
bad(int x) { return expect((second=x,first=2)) }
print(bad(3))
""")
        self.assertIn(b"tuple field names differ",self.command("check","--check-principal","bad",status=1).stderr)

    def test_principal_tuple_positions_are_checked(self):
        out = self.report("bad(x) { return (x, true).2 }", "bad", 1)
        self.assertIn(b"tuple position out of range", out.stderr)

    def test_principal_casts_keep_explicit_result_representation(self):
        self.source("convert_it(x) { return (double) x }\nprint(convert_it(3))")
        self.assertEqual(self.command("run", "--check-principal", "convert_it").stdout, b"3.0\n")

    def test_principal_aggregate_and_variant_construction_checks_payload_types(self):
        source = """
union Reply { Value(int id); Missing() }
class Item { int id; bool active }
make(x) { return Item(id = x, active = true) }
pack_item(x) { return Value(make(x).id) }
unwrap(answer) { return match answer { Value(n) => n; Missing() => 0 } }
go(x) { return unwrap(pack_item(x)) }
print(go(11))
"""
        self.source(source)
        self.assertEqual(self.command("run", "--check-principal", "go").stdout, b"11\n")
        self.source(source.replace("go(11)", "go(false)"))
        self.assertIn(b"incompatible types", self.command("check", "--check-principal", "go", status=1).stderr)

    def test_principal_interpolation_tracks_text_and_formatted_holes(self):
        self.source('display_it(x, name) { return f"value {x}: {name}" }\nprint(display_it(3, "sample"))')
        self.assertEqual(self.command("run", "--check-principal", "display_it").stdout, b"value 3: sample\n")

    def test_generator_constraints_flow_through_ranges_filters_and_reductions(self):
        self.source("""
total(limit) { return sum(x * x for x in 0..limit if x > 0) }
print(total(4))
""")
        proof = self.command("lower", "--principal", "total").stdout
        self.assertIn(b"range ..", proof)
        self.assertEqual(self.command("run", "--check-principal", "total").stdout, b"30\n")

    def test_list_comprehensions_and_generator_materialization_share_item_bounds(self):
        self.source("""
collect(limit) { return list(x + 1 for x in 0..limit) }
select(limit) { return [x * x for x in 0..limit if x > 0] }
print(collect(3), select(4))
""")
        self.assertEqual(self.command("run", "--check-principal", "collect").stdout, b"[1, 2, 3, 4] [1, 4, 9, 16]\n")
        self.assertEqual(self.command("run", "--check-principal", "select").stdout, b"[1, 2, 3, 4] [1, 4, 9, 16]\n")

    def test_for_each_keeps_iteration_bindings_lexical(self):
        self.source("""
last(xs, fallback) {
    mut result = fallback
    for item in xs { result = item }
    return result
}
print(last([4, 6], 0), last([false, true], false))
""")
        self.assertEqual(self.command("run", "--check-principal", "last").stdout, b"6 true\n")

    def test_principal_counted_for_uses_one_scoped_storage_type(self):
        self.source("""
visit(count) {
    mut total = 0
    for (mut cursor = count; cursor > 0; cursor -= 1) { total += cursor }
    return total
}
print(visit(4), visit(0))
""")
        self.assertEqual(self.command("run", "--check-principal", "visit").stdout, b"10 0\n")

    def test_principal_table_construction_and_lookup_share_key_value_constraints(self):
        self.source("""
build(x) { return {"answer": x} }
read(table, key) { return table[key] ?? 0 }
relay(x) { return read(build(x), "answer") }
print(relay(13), read(build(7), "missing"))
""")
        self.assertIn(b"dict(", self.command("lower", "--principal", "build").stdout)
        self.assertEqual(self.command("run", "--check-principal", "relay").stdout, b"13 0\n")
        self.assertEqual(self.command("run", "--check-principal", "read").stdout, b"13 0\n")

    def test_set_membership_accepts_only_the_inferred_key_type(self):
        source = 'contains_it(key) { let values = {"alpha", "beta"}; return key in values }'
        self.source(source + '\nprint(contains_it("alpha"), contains_it("omega"))')
        self.assertEqual(self.command("run", "--check-principal", "contains_it").stdout, b"true false\n")
        self.source(source + "\nprint(contains_it(42))")
        self.assertIn(b"incompatible store type",
                      self.command("check", "--check-principal", "contains_it", status=1).stderr)

    def test_declared_table_layouts_preserve_flatness_and_value_storage(self):
        self.source("""
replace(key, value) {
    mut FlatDict(str, int) table = FlatDict()
    table[key] = value
    return table[key] ?? 0
}
print(replace("apple", 8))
""")
        self.assertEqual(self.command("run", "--check-principal", "replace").stdout, b"8\n")
        self.source(self.path.read_text().replace('replace("apple", 8)', 'replace("apple", false)'))
        self.assertIn(b"incompatible store type", self.command("check", "--check-principal", "replace", status=1).stderr)

    def test_generic_borrowed_pointer_patterns_constrain_the_pointee(self):
        source = '''generic T
update(T *p, T v) { *p=v; return *p }
generic T
put(T v, T *p) { *p=v; return *p }
generic T
next(T *p) { T *q=p; *q+=1; return *q }
generic T
swap(restrict T *a,T *b) { tmp=*a; *a=*b; *b=tmp; return *a }
int8 x=2
xs=[10,20]
print(update(&x,3),put(4,&x),next(&x),next(&xs[0]))
y=8
print(swap(&y,&xs[0]),swap(&xs[0],&xs[1]),y,xs)
'''
        self.source(source)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"3 4 5 11\n11 20 11 [20, 8]\n")
        self.command("build","--no-type-seed","--no-cache")
        reference=(self.work/"main").read_bytes()
        self.command("build","--require-algebraic-result","--no-cache")
        self.assertEqual(reference,(self.work/"main").read_bytes())
        self.assertIn(b"pointer(",self.report(source,"next").stdout)
        self.assertIn(b"cannot write through a const pointer",self.report(
            "generic T\nbad(const T *p) { *p=1; return *p }","bad",1).stderr)
        self.source("generic T\nput(T *p,T v) { *p=v; return *p }\nint8 x=1\nprint(put(&x,256))")
        self.command("check","--require-algebraic-result",status=1)
        self.source("generic T\nswap(restrict T *a,T *b) { tmp=*a; *a=*b; *b=tmp; return *a }\nx=1\nprint(swap(&x,&x))")
        self.assertIn(b"disjoint",self.command("check","--require-algebraic-result",status=1).stderr)

    def test_generic_record_pointer_patterns_project_invariant_arguments(self):
        source = '''generic T
struct Box { T x }
generic T
read(const Box(T) *p) { return p->x }
generic T
write(Box(T) *p,T v) { p->x=v; return p->x }
generic T
part(Box(T) *p) { return &p->x }
generic T
leaf(Box(Box(T)) *p) { return &p->x.x }
caller(b) { return write(&b,4) }
generic T
pass(T *p) { return p }
b=Box((int8)3)
xs=[Box((int8)5)]
print(caller(b), read(&b), write(&xs[0],6))
r=pass(part(&b))
q=pass(part(&xs[0]))
*r+=7
*q+=9
nested=Box(Box(3))
*leaf(&nested)*=2
print(b.x,xs[0].x,nested.x.x)
'''
        self.source(source)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"4 3 6\n10 15 6\n")
        self.command("build","--no-type-seed","--no-cache")
        reference=(self.work/"main").read_bytes()
        self.command("build","--require-algebraic-result","--no-cache")
        self.assertEqual(reference,(self.work/"main").read_bytes())
        bad="generic T\nstruct Box { T x }\ngeneric T\nbad(const Box(T) *p) { p->x=1; return p->x }"
        self.assertIn(b"cannot write through a const pointer", self.report(bad,"bad",1).stderr)
        self.source("generic T\npass(T *p){return p}\nxs=[1,2]\np=pass(&xs[0])\nxs.append(3)\nprint(*p)")
        self.assertIn(b"borrowed element may have moved",self.command("check","--require-algebraic-result",status=1).stderr)

    def test_principal_borrowed_writes_keep_the_pointee_type(self):
        source = """
put(int *p, int replacement) { *p = replacement; return *p }
caller(start, replacement) { mut storage = start; return put(&storage, replacement) }
print(caller(5, 13))
"""
        self.source(source)
        self.assertIn(b"store int into", self.command("lower", "--principal", "put").stdout)
        self.assertEqual(self.command("run", "--check-principal", "caller").stdout, b"13\n")
        self.assertEqual(self.command("run", "--check-principal", "put").stdout, b"13\n")
        error = self.report("illegal(const int *p) { *p = 1; return *p }", "illegal", 1).stderr
        self.assertIn(b"cannot write through a const pointer", error)

    def test_principal_stable_address_projections(self):
        self.source("""
struct Pair { int left; int right }
struct Box { int id; Pair nested }
put(int *p,int value) { *p=value; return *p }
param(value, next) { return put(&value,next) }
field(initial, next) {
    mut storage=initial
    put(&storage.nested.right,next)
    return storage.nested.right
}
whole(Pair initial) {
    p=&initial
    p->right+=2
    return p->right
}
element(values,index,next) {
    mut storage=values
    return put(&storage[index],next)
}
int *project(Pair *p) { return &p->right }
const int *project_const(const Pair *p) { return &p->right }
print(param(4,9),field(Box(1,Pair(2,3)),10),whole(Pair(5,7)),element([1,2,3],1,11))
p=Pair(4,8)
print(put(project(&p),12),*project_const(&p))
""")
        expected = b"9 10 9 11\n12 12\n"
        for function in ("param", "field", "whole", "element", "project", "project_const"):
            with self.subTest(function=function):
                self.assertEqual(self.command("run", "--check-principal", function).stdout, expected)

    def test_principal_borrow_projections_respect_const_and_index_constraints(self):
        const = """
struct Pair { int first; int second }
bad(const Pair *p) { x=&p->second; *x=9; return *x }
"""
        self.assertIn(b"cannot write through a const pointer", self.report(const, "bad", 1).stderr)
        self.source("""
bad(values) { return *(&values[0]) }
print(bad({1:2}))
""")
        self.assertIn(b"flat list or array", self.command("check", "--check-principal", "bad", status=1).stderr)
        self.source("""
read(values,index) { return *(&values[index]) }
print(read([1,2,3],true))
""")
        self.assertIn(b"index must be an integer", self.command("check", "--check-principal", "read", status=1).stderr)
        self.source("""
bad(value) { return &value }
print(*bad(9))
""")
        self.assertIn(b"cannot return a pointer into local value", self.command("check", "--check-principal", "bad", status=1).stderr)

    def test_copy_parameter_constraints_and_call_site_effects(self):
        source = """
scalar(copy int n=4) { return n }
use_default() { return scalar() }
invoke_fn(f,x) { return f(x) }
identity(copy x) { return x }
through(int x) { return invoke_fn(identity,x) }
change(copy list(int) values,int next) {
    values[0]=next
    return values
}
caller(list(int) values) { return change(values,9) }
direct(int x) { return copy(x) }
"""
        self.assertNotIn(b"effects ...",self.report(source,"use_default").stdout)
        self.assertNotIn(b"effects ...",self.report(source,"direct").stdout)
        self.assertIn(b"effects ...",self.report(source,"caller").stdout)
        self.source(source + """
values=[1,2]
print(use_default(),through(7),direct(8),caller(values),values)
""")
        expected = b"4 7 8 [9, 2] [1, 2]\n"
        for name in ("use_default","through","direct","caller","change","identity"):
            with self.subTest(name=name):
                self.assertEqual(self.command("run","--check-principal",name).stdout,expected)

    def test_generic_copy_default_named_spread_and_plain_layout(self):
        source = """
struct Pair { int x; int y }
generic T
T duplicate(copy T value) { return value }
from_spread() { return duplicate(...(value=false,), value=Pair(2,3)) }
from_default(copy list(int) values=[3,4]) { return values }
call_default() { return from_default() }
scalar(copy int n) { return n }
"""
        self.source(source + "print(from_spread(),call_default(),scalar(7))")
        expected = b"Pair(x=2, y=3) [3, 4] 7\n"
        for function in ("from_spread","call_default","duplicate","from_default","scalar"):
            self.assertEqual(self.command("run","--check-principal",function).stdout,expected)
        self.assertNotIn(b"effects ...",self.report(source,"from_spread").stdout)
        self.assertIn(b"effects ...",self.report(source,"call_default").stdout)
        self.source("noinline scalar(copy int n) { return n }\nprint(scalar(7))")
        self.command("build","--no-cache")
        copied=(self.work / "main").read_bytes()
        self.source("noinline scalar(int n) { return n }\nprint(scalar(7))")
        self.command("build","--no-cache")
        self.assertEqual((self.work / "main").read_bytes(),copied)

    def test_copy_argument_snapshot_precedes_later_default_mutation(self):
        self.source("""
modify(int *p) { *p=9; return 0 }
choose(copy int first,int *p,int ignored=modify(p)) { return first }
x=5
print(choose(x,&x),x)
""")
        self.assertEqual(self.command("run","--no-cache").stdout,b"5 9\n")

    def test_copy_plain_argument_stays_independent_of_overlapping_pointer(self):
        self.source("""
struct Large { int a; int b; int c; int d; int e }
read_copy(copy Large item,int *p) { *p=9; return item.a }
item=Large(1,2,3,4,5)
print(read_copy(item,&item.a),item.a)
""")
        self.assertEqual(self.command("run","--no-cache").stdout,b"1 9\n")
        self.assertEqual(self.command("run","--check-principal","read_copy").stdout,b"1 9\n")

    def test_copy_constraint_rejects_linear_storage(self):
        source = """
linear(close) struct Handle { int id }
close(Handle h) { _ = destruct h }
bad(Handle h) { return copy(h) }
"""
        self.assertIn(b"cannot copy a linear value",self.report(source,"bad",1).stderr)

    def test_nominal_field_writes_use_the_existing_field_type(self):
        source = """
struct Point { int x; int y }
change(initial, amount) {
    mut p = initial
    p.x += amount
    return p.x
}
print(change(Point(3, 8), 6))
"""
        self.source(source)
        self.assertEqual(self.command("run", "--check-principal", "change").stdout, b"9\n")

    def test_generator_table_comprehensions_infer_shape_and_preserve_order(self):
        source = """
int err(WriteFailed) produce(int n) { print("item", n); return n }
collect(int limit) { return {x: x + 1 for x in (produce(n) for n in 1..limit) if x > 1} }
keys(int limit) { return {x % 2 for x in (n for n in 1..limit)} }
"""
        report = self.report(source, "collect").stdout
        self.assertIn(b"-> dict(", report)
        self.assertIn(b"io.write", report)
        self.assertIn(b"-> set(", self.report(source, "keys").stdout)
        self.source(source + "d = collect(3)\nprint(d[2], d[3], d.len(), keys(3).len())")
        expected = b"item 1\nitem 2\nitem 3\n3 4 2 2\n"
        for command in ((), ("--check-principal", "collect"), ("--check-principal", "keys")):
            self.assertEqual(self.command("run", *command).stdout, expected)

    def test_table_comprehensions_do_not_swallow_lazy_producer_failures(self):
        source = """
int err(str | WriteFailed) produce(int n) {
    if n == 2 { return err("producer") }
    print("item", n)
    return n
}
collect(int limit) { return {x: x for x in (produce(n) for n in 1..limit) if x > 2} }
"""
        report = self.report(source, "collect").stdout
        self.assertIn(b"reasons err(WriteFailed) err(str)", report)
        self.source(source + "match collect(3) { ok(d) => print(d.len()), err(e) => print(e) }")
        self.assertEqual(self.command("run", "--check-principal", "collect").stdout,
                         b"item 1\nproducer\n")

    def test_destructured_generator_bindings_constrain_yield_arity(self):
        source = """
collect(int limit) {
    return [right for left, right in ((n, n + 1) for n in 1..limit) if left > 1]
}
reduce(int limit) {
    mut total = 0
    for _, right in ((n, n + 1) for n in 1..limit) { total += right }
    return total
}
"""
        self.assertIn(b"-> list(", self.report(source, "collect").stdout)
        self.source(source + "print(collect(3), reduce(3))")
        for function in ("collect", "reduce"):
            self.assertEqual(self.command("run", "--check-principal", function).stdout, b"[3, 4] 9\n")
        bad = self.report("""
bad(int limit) { return [third for first, second, third in ((n, n) for n in 1..limit)] }
""", "bad", 1)
        self.assertIn(b"tuple shapes have different arities", bad.stderr)

    def test_inferred_table_layouts_can_feed_key_iteration_without_annotation(self):
        source = """
transform(int n) {
    let source = {x: x + 1 for x in 1..n}
    return {key for key in source if key > 1}
}
"""
        self.assertIn(b"-> set(", self.report(source, "transform").stdout)
        self.source(source + "print(transform(3).len())")
        self.assertEqual(self.command("run", "--check-principal", "transform").stdout, b"2\n")

    def test_principal_open_variables_retain_finite_type_bounds(self):
        source = """
type Allowed = int | str
generic T = Allowed
T identity(T value) { return value }
"""
        self.assertIn(b"t0 <: Allowed", self.report(source, "identity").stdout)
        self.source(source + 'print(identity(5), identity("ok"))')
        self.assertEqual(self.command("run", "--check-principal", "identity").stdout, b"5 ok\n")
        self.source(source + "print(identity(false))")
        self.assertIn(b"not accepted by type list Allowed",
                      self.command("check", "--check-principal", "identity", status=1).stderr)

    def test_structural_generic_field_bounds_are_preserved(self):
        source = """
generic T = { int id }
int read(T value) { return value.id }
class Item { int id; bool ready }
"""
        proof = self.report(source, "read").stdout
        self.assertIn(b"<: {id:", proof)
        self.source(source + "print(read(Item(7, true)))")
        self.assertEqual(self.command("run", "--check-principal", "read").stdout, b"7\n")

    def test_structural_method_bounds_type_calls_before_concrete_layouts(self):
        source = """
interface Reader { int id; int read(int index) }
generic T = Reader
int panic(IntegerOverflow) read_at(T receiver, int index) { return receiver.id + receiver.read(index) }
class Item {
    int id
    read(int index) { return index }
}
answer(Item value) { return read_at(value, 2) }
"""
        out = self.report(source, "read_at").stdout
        self.assertIn(b"method read (t0, int)", out)
        self.assertIn(b"<: {id:", out)
        self.source(source + "print(answer(Item(4)))")
        self.assertEqual(self.command("run", "--check-principal", "answer").stdout, b"6\n")
        self.assertEqual(self.command("run", "--check-principal", "read_at").stdout, b"6\n")

    def test_structural_method_bound_rejects_bad_calls_without_a_receiver_instance(self):
        for call, diagnostic in (("reader.read(false)", b"incompatible types"),
                                 ("reader.read()", b"missing argument 'index'")):
            source = f"""
interface Reader {{ int read(int index) }}
generic T = Reader
bad(T reader) {{ return {call} }}
"""
            self.assertIn(diagnostic, self.report(source, "bad", 1).stderr)

    def test_inline_method_contract_is_checked_even_if_not_called(self):
        source = """
ignore({ int read(int index) } reader) { return true }
class Good { int read(int index) { return index } }
class Bad {}
"""
        self.assertNotIn(b"effects", self.report(source, "ignore").stdout)
        self.source(source + "print(ignore(Good()))")
        self.assertEqual(self.command("run", "--check-principal", "ignore").stdout, b"true\n")
        self.source(source + "print(ignore(Bad()))")
        self.command("check", "--check-principal", "ignore", status=1)

    def test_known_implementations_obey_method_bounds_before_lowering(self):
        source = """
interface Reader { int read(int index) }
generic T = Reader
ignore(T reader) { return true }
class Missing {}
class Renamed { int read(int position) { return position } }
class Narrow { int read(int index) requires index > 0 { return index } }
"""
        for kind in ("Missing", "Renamed", "Narrow"):
            with self.subTest(kind=kind):
                out = self.report(source + f"use() {{ return ignore({kind}()) }}", "use", 1)
                self.assertIn(b"does not satisfy the method bound 'read'", out.stderr)

    def test_structural_bounds_accept_the_existing_builtin_length_contract(self):
        source = """
int length({ int len() } value) { return value.len() }
print(length("abcd"), length([1, 2]), length((1, 2, 3)))
"""
        self.source(source)
        self.assertEqual(self.command("run", "--check-principal", "length").stdout, b"4 2 3\n")

    def test_generic_list_and_scalar_positions_share_the_element_type(self):
        source = """
generic T
list(T) err panic prepend(list(T) xs, T first) { return [first, xs[0]] }
"""
        out = self.report(source, "prepend").stdout
        self.assertIn(b"prepend(xs: list(t0), first: t0) -> list(t0)", out)
        self.source(source + 'print(prepend([2, 3], 1), prepend(["b"], "a"))')
        self.assertEqual(self.command("run", "--check-principal", "prepend").stdout, b"[1, 2] [a, b]\n")
        self.source(source + 'print(prepend([2, 3], "wrong"))')
        self.assertIn(b"cannot convert str to int", self.command("check", "--check-principal", "prepend", status=1).stderr)

    def test_principal_infers_selected_overload_bodies_without_annotations(self):
        source = """
struct Meter {
    int reading
    operator +(int delta) { return this.reading + delta }
}
combine(m, n) {
    let first = m + n
    return first + (m + n)
}
print(combine(Meter(5), 2))
"""
        self.source(source)
        self.assertEqual(self.command("run", "--check-principal", "combine").stdout, b"14\n")

    def test_principal_infers_concrete_method_results_from_the_body(self):
        self.source("""
struct Meter {
    int n
    number(int delta) { return this.n + delta }
}
call_it(x) { return x.number(3) * x.number(1) }
print(call_it(Meter(5)))
""")
        self.assertEqual(self.command("run", "--check-principal", "call_it").stdout, b"48\n")

    def test_principal_builtin_collection_methods_use_the_receiver_type(self):
        self.source("""
read_it(table, key) { return table.get(key) ?? table.len() }
count_it(xs) { return xs.len() + xs.sum() }
print(read_it({"x": 12}, "x"), read_it({"x": 12}, "y"), count_it([2, 4]))
""")
        expected = b"12 1 8\n"
        self.assertEqual(self.command("run", "--check-principal", "read_it").stdout, expected)
        self.assertEqual(self.command("run", "--check-principal", "count_it").stdout, expected)

    def test_atomic_cells_infer_storage_inputs_results_and_effects(self):
        source = """
atomic bool ready
swap_local(seed, next) {
    atomic int16 n = seed
    n.store(next, order = release)
    return n.swap(n.load(acquire), acq_rel)
}
publish(value) { return ready.cas(false, value, release) }
print(swap_local((int16) 1, (int16) 42), publish(true), ready.load())
"""
        out = self.report(source, "swap_local").stdout
        self.assertIn(b") -> int16", out)
        self.assertIn(b"t0 <: int16", out)
        self.assertIn(b"t1 <: int16", out)
        self.assertIn(b"  effects thread.atomic\n", out)
        self.assertEqual(out, self.command("lower", "--principal", "swap_local", "-j4", "--no-cache").stdout)
        out = self.report(source, "publish").stdout
        self.assertIn(b") -> bool", out)
        self.assertIn(b"t0 <: bool", out)
        self.assertIn(b"  effects thread.atomic\n", out)
        self.assertEqual(self.command("run", "--check-principal", "swap_local").stdout, b"42 true true\n")
        self.assertEqual(self.command("run", "--check-principal", "publish").stdout, b"42 true true\n")

    def test_atomic_effects_flow_through_calls_and_distinguish_wrapping(self):
        source = """
atomic int8 checked
atomic wrap uint8 wrapped = 255
increment() { return checked.fetch_add(1) }
wrap_next() { return wrapped.add(1) }
forward() { return increment() }
"""
        out = self.report(source, "forward").stdout
        self.assertIn(b"  effects panic thread.atomic\n", out)
        self.assertIn(b"IntegerOverflow", out)
        out = self.report(source, "wrap_next").stdout
        self.assertIn(b"  effects thread.atomic\n", out)
        self.assertNotIn(b"IntegerOverflow", out)
        result = self.report("atomic int n\npure bad() { return n.load() }", "bad", 1)
        self.assertIn(b"thread.atomic", result.stderr)

    def test_atomic_inference_checks_invalid_operands_orders_and_access(self):
        for body, diagnostic in (
            ("return n", b"atomic operation"),
            ("return n.load(release)", b"invalid memory order"),
            ("return n.add(true)", b"incompatible types"),
            ("return n.cas(1)", b"expects 2 positional values"),
            ("return n.some_other_method()", b"unknown atomic operation"),
            ("atomic int initial = true; return initial.load()", b"incompatible types"),
            ("atomic bool flag; return flag.fetch_sub(false)", b"atomic arithmetic needs an integer"),
        ):
            with self.subTest(body=body):
                result = self.report(f"atomic int n\nbad() {{ {body} }}", "bad", 1)
                self.assertIn(diagnostic, result.stderr)
                self.assertEqual(result.stdout, b"")

    def test_slice_shape_is_polymorphic_over_sequence_layouts(self):
        source = """
sample(xs, start, stop) { return xs[start:stop][0] }
print(sample([10, 20, 30, 40], 1, 2), sample("abcdef", 2, 4))
"""
        out = self.report(source, "sample").stdout
        self.assertIn(b"t0 <: slice[t1:t2] -> ", out)
        self.assertIn(b"readable[", out)
        self.assertEqual(self.command("lower", "--principal", "sample", "--no-cache", "-j4").stdout, out)
        self.assertEqual(self.command("run", "--check-principal", "sample").stdout, b"20 99\n")

    def test_slice_preserves_element_width_and_string_encoding(self):
        source = """
window(xs, start, stop) { return xs[start:stop] }
head(utf16 text) { return text[1:][0] }
utf16 text = "aéz"
print(window(text, 1, 2), head(text))
"""
        self.assertIn(b"uint16 <: ", self.report(source, "head").stdout)
        self.assertEqual(self.command("run", "--check-principal", "head").stdout, "é 233\n".encode())
        self.assertEqual(self.command("run", "--check-principal", "window").stdout, "é 233\n".encode())

    def test_slice_checks_bounds_zero_steps_and_unsupported_receiver_layouts(self):
        for source, diagnostic in (
            ("bad(xs) { return xs[::0] }", b"slice steps are not supported"),
            ("bad(xs) { return xs[-0:] }", b"negative zero"),
            ("bad(xs) { return xs[true:] }", b"integer with checked arithmetic"),
            ("bad(utf8 xs) { return xs[::-1] }", b"slice steps are not supported"),
            ("bad(utf16 xs) { return xs[::2] }", b"slice steps are not supported"),
            ("bad() { return {1: 2}[:] }", b"this sliced sequence"),
        ):
            with self.subTest(source=source):
                self.assertIn(diagnostic, self.report(source, "bad", 1).stderr)

    def test_comparison_chain_uses_one_middle_operand_and_preserves_short_circuit(self):
        source = """
atomic wrap int calls
next_value(int value) { calls.add(1); return value }
run_chain(lo, hi) { return lo < next_value(2) < next_value(hi) }
print(run_chain(3, 4), calls.load())
print(run_chain(1, 4), calls.load())
"""
        out = self.report(source, "run_chain").stdout
        self.assertIn(b"  predicate < (", out)
        self.assertIn(b"thread.atomic", out)
        self.assertEqual(self.command("run", "--check-principal", "run_chain").stdout, b"false 1\ntrue 3\n")

    def test_comparison_chain_shares_the_middle_type_variable(self):
        out = self.report("in_range(low, value, high) { return low <= value < high }", "in_range").stdout
        self.assertIn(b"operator <= (t0, t1)", out)
        self.assertIn(b"operator < (t1, t2)", out)
        self.assertIn(b"predicate <", out)
        self.assertEqual(self.command("lower", "--principal", "in_range", "-j4", "--no-cache").stdout, out)

    def test_comparison_chain_checks_each_link_and_keeps_taint(self):
        result = self.report("bad(int x) { return 0 < x < false }", "bad", 1)
        self.assertIn(b"incompatible", result.stderr)
        source = """
check_chain(int low, int mid, tainted int high) { return low <= mid < high }
"""
        out = self.report(source, "check_chain").stdout
        self.assertIn(b"tainted bool <: ", out)

    def test_comparison_chain_in_a_proof_clause(self):
        source = """
int accept(int n) prove requires 0 <= n < 10 { return n }
print(accept(3))
"""
        out = self.report(source, "accept").stdout
        self.assertIn(b"accept(n: int)", out)
        self.assertEqual(self.command("run", "--check-principal", "accept").stdout, b"3\n")

    def test_coalescing_return_separates_the_present_type_and_preserves_failures(self):
        source = """
bool? err(str) available(int mode) {
    if mode == 0 { return none }
    if mode == 1 { return err("original") }
    return true
}
int err(str) score(int mode) {
    let present = available(mode) ?? return 99
    return 7 if present else 0
}
print(score(0), score(2))
match score(1) { ok(x) => print(x), err(e) => print(e) }
"""
        out = self.report(source, "score").stdout
        self.assertIn(b"reasons err(str)", out)
        self.assertNotIn(b"none", out)
        self.assertEqual(self.command("run", "--check-principal", "score").stdout, b"99 7\noriginal\n")

    def test_principal_implicit_local_declarations_have_mutable_storage(self):
        self.source("""
relay(value) {
    saved=value
    saved=value
    return saved
}
twice(int n) { base=n; base+=n; return base }
unpack(value, flag) {
    a,b=(value,flag)
    a,c=(a,b)
    return a,c
}
print(relay(3),relay(true),twice(4),unpack(5,true),unpack(6,false))
""")
        for name in ("relay","twice","unpack"):
            self.assertEqual(self.command("run","--check-principal",name).stdout,b"3 true 8 (5, true) (6, false)\n")
        for body in ("let known=n; hidden=n; return hidden",
                     "if n>0 { hidden=n }; return hidden"):
            self.report(f"bad(int n) {{ {body} }}","bad",1)
        self.assertIn(b"assignment to this binding",self.report(
            "bad(int n) { LIMIT=n; LIMIT=1; return LIMIT }","bad",1).stderr)
        self.assertIn(b"overlapping tuple assignment",self.report(
            "bad() { a,a=1,2; return a }","bad",1).stderr)

    def test_principal_quantity_arithmetic_and_parsing(self):
        self.source("""
unit ticks
unit group=4 ticks
combine(x,y) { return x+y,x-y,x*y,floordiv(x,y),x>y }
add_zero(x) { return 0+x,x+0,x>0 }
round_it(int64(ms) value) { return (int64)value.to(s,round) }
deferred_scale(value) { return value.to(s,round) }
computed_scale(value) { return (value+500ms).to(s,floor) }
parse(tainted str value) { return int(ms).parse(value) }
widths() { return sizeof 1ms, int(min).parse("4min") }
print(combine(9ticks,2group),add_zero(3ticks),round_it(2500ms),parse("42ms"),widths(),
      deferred_scale(2500ms),computed_scale(1750ms))
""")
        expected=self.command("run").stdout
        for name in ("combine","add_zero","round_it","parse","widths","deferred_scale","computed_scale"):
            with self.subTest(name=name):
                self.assertEqual(self.command("run","--check-principal",name).stdout,expected)
        self.assertIn(b"reasons err(InvalidInteger)",self.command("lower","--principal","parse").stdout)
        self.assertIn(b"unit conversion s",self.command("lower","--principal","deferred_scale").stdout)
        source="unit ticks\nunit bins\nbad(int(ticks) a,int(bins) b) { return a+b }"
        self.assertIn(b"incompatible units",self.report(source,"bad",1).stderr)
        bad=self.report("bad(int(ms) v) { return v.to(s) }","bad",1)
        self.assertIn(b"lossy unit conversion",bad.stderr)

    def test_principal_quantity_conversion_rules_and_unit_method_shadowing(self):
        self.source("""
unit road = km/h
int(ms) panic seconds_to_ms(int(s) t) { return t }
generic_scale(x) { return x.to(m/s) }
struct Widget { int v; int panic to(int s) { return v+s } }
call_method(w, int s) { return w.to(s) }
message(int(ms) t) { return f"value={t}" }
print(seconds_to_ms(2s),generic_scale(3.6road),call_method(Widget(4),2),message(3ms))
""")
        actual=self.command("run").stdout
        for name in ("seconds_to_ms","generic_scale","call_method","message"):
            self.assertEqual(self.command("run","--check-principal",name).stdout,actual)
        self.assertIn(b"unit conversion",self.command("lower","--principal","generic_scale").stdout)
        self.assertIn(b"effects ...",self.command("lower","--principal","seconds_to_ms").stdout)
        for code,diagnostic in (
            ("bad(int(ms) t) { return t+3kg }",b"incompatible units"),
            ("bad(Instant a,Instant b) { return a+b }",b"cannot add two points"),
            ("bad(Instant a) { return -a }",b"a point cannot be negated"),
            ("bad(int(ms) x) { return x+1 }",b"quantity requires a unit"),
        ):
            with self.subTest(code=code):
                self.assertIn(diagnostic,self.report(code,"bad",1).stderr)

    def test_principal_task_results_and_worker_outcomes(self):
        self.source("""
identity(x) { return x }
int? maybe(bool flag) { return 7 if flag else none }
task_pair(int n) {
    a=spawn identity(n)
    b=spawn identity(true)
    return await a, await b
}
recover(bool flag) {
    a=spawn maybe(flag)
    return await a ?? 0
}
apply (sched=Scheduler()) {
    print(task_pair(5),recover(true),recover(false))
}
""")
        expected=b"(5, true) 7 0\n"
        self.assertEqual(self.command("run").stdout,expected)
        for name in ("task_pair","recover"):
            self.assertEqual(self.command("run","--check-principal",name).stdout,expected)
        self.assertNotIn(b"reasons none",self.command("lower","--principal","recover").stdout)
        self.assertIn(b"await expects a task",self.report("bad() { return await 42 }","bad",1).stderr)

    def test_principal_task_worker_and_argument_failure_rows(self):
        self.source("""
int err(str) worker(bool flag) { if flag { err("worker") }; return 8 }
bool err(str) argument(bool flag) { if flag { err("argument") }; return false }
launch(bool flag) {
    a=spawn worker(argument(flag))
    return match await a { ok(v)=>v, err(_)=>0 }
}
recovered(bool flag) {
    a=spawn worker(flag)
    return match await a { ok(v)=>v, err(_)=>0 }
}
closure(int n) {
    let f=(int x) { return x+n }
    let a=spawn f(2)
    return await a
}
apply (sched=Scheduler()) {
    print(launch(false),recovered(true),recovered(false),closure(3))
    match launch(true) { err(e)=>print(e) }
}
""")
        expected=b"8 0 8 5\nargument\n"
        self.assertEqual(self.command("run").stdout,expected)
        for name in ("launch","recovered","closure"):
            self.assertEqual(self.command("run","--check-principal",name).stdout,expected)
        self.assertIn(b"reasons err(str)",self.command("lower","--principal","launch").stdout)
        self.assertNotIn(b"reasons err(str)",self.command("lower","--principal","recovered").stdout)

    def test_nested_outcome_handlers_separate_successful_returns_and_handled_failures(self):
        source = """
bool? find(bool present) { return true if present else none }
bool? select(bool present) { return (find(present) ?? return none) ?? false }
int? number(bool present) { return 7 if present else none }
int successful(bool present) { return (number(present) ?? return 42) ?? 99 }
int err(str) fail(bool present) { return (number(present) ?? return err("bad")) ?? 99 }
int recovered(bool present) {
    return match (number(present) ?? return err("bad")) { ok(x) => x, err(_) => 9 }
}
int leave(bool present) {
    return match (number(present) ?? return 42) { ok(x) => x }
}
print(select(false),select(true),successful(false),successful(true))
match fail(false) { err(e) => print(e) }
print(fail(true),recovered(false),recovered(true),leave(false),leave(true))
"""
        self.source(source)
        expected=b"false true 42 7\nbad\n7 9 7 42 7\n"
        self.assertEqual(self.command("run").stdout,expected)
        for name in ("select","successful","fail","recovered","leave"):
            self.assertEqual(self.command("run","--check-principal",name).stdout,expected)
        self.assertNotIn(b"reasons none",self.command("lower","--principal","select").stdout)
        self.assertIn(b"reasons err(str)",self.command("lower","--principal","fail").stdout)
        self.assertNotIn(b"reasons err(str)",self.command("lower","--principal","recovered").stdout)

    def test_early_coalescing_return_constrains_the_function_result(self):
        bad = self.report("""
bool? find(bool present) { return true if present else none }
int bad(bool present) {
    let hit = find(present) ?? return false
    return 1 if hit else 0
}
""", "bad", 1)
        self.assertIn(b"incompatible types", bad.stderr)

    def test_precheck_binds_options_in_order_and_converts_only_absence(self):
        source = """
int? err(str) maybe(int mode) {
    if mode == 0 { return none }
    if mode == 1 { return err("original") }
    return 7
}
take(int mode) {
    precheck (first = maybe(mode), second = maybe(first), second == 7) { return second }
}
print(take(2))
match take(0) { panic(reason) => print(reason) }
match take(1) { err(reason) => print(reason) }
"""
        out = self.report(source, "take").stdout
        self.assertIn(b"PrecheckFailed", out)
        self.assertIn(b"err(str)", out)
        self.assertNotIn(b"reasons none", out)
        self.assertEqual(self.command("run", "--check-principal", "take").stdout,
                         b"7\nPrecheckFailed\noriginal\n")

    def test_precheck_rejects_non_boolean_predicates_and_keeps_bindings_local(self):
        bad = self.report("bad() { precheck (10) { return true } }", "bad", 1)
        self.assertIn(b"incompatible types", bad.stderr)
        bad = self.report("""
int? maybe() { return none }
bad() {
    precheck (choice = maybe()) { print(choice) }
    return choice
}
""", "bad", 1)
        self.assertIn(b"unknown parameter or local-module function", bad.stderr)

    def test_become_joins_recursive_and_sibling_result_constraints(self):
        source = """
step(int n, int value) {
    if n <= 0 { return value }
    become step(n - 1, value + 1)
}
forward(int n) { become step(n, 5) }
print(forward(100000))
"""
        self.assertIn(b"forward(n: int)", self.report(source, "forward").stdout)
        self.assertEqual(self.command("run", "--check-principal", "forward").stdout, b"100005\n")
        self.assertIn(b"tail loop step", self.command("lower").stdout)

    def test_become_cannot_bypass_a_postcondition(self):
        result = self.report("""
int done(int n) { return n }
int invalid(int n) ensures result == n { become done(n) }
""", "invalid", 1)
        self.assertIn(b"become is not in tail position before a postcondition", result.stderr)

    def test_coalescing_loop_exits_keep_invariant_checks(self):
        for control in ("break", "continue"):
            with self.subTest(control=control):
                source = f"""
int? lookup(bool present) {{ return 7 if present else none }}
scan(bool present) {{
    mut i = 0
    while i == 0 invariant i == 0 {{
        i = 1
        let value = lookup(present) ?? {control}
        i = 0
        return value
    }}
    return i
}}
print(scan(true))
match scan(false) {{ ok(x) => print(x), panic(reason) => print(reason) }}
"""
                out = self.report(source, "scan").stdout
                self.assertNotIn(b"reasons none", out)
                self.assertEqual(self.command("run", "--check-principal", "scan").stdout,
                                 b"7\nInvariantFailed\n")

    def test_coalescing_continue_runs_the_counted_loop_increment(self):
        source = """
int? value(int i) { return i if i != 1 else none }
collect() {
    mut total = 0
    for (mut i = 0; i < 4; i += 1) {
        let next = value(i) ?? continue
        total += next
    }
    return total
}
print(collect())
"""
        out = self.report(source, "collect").stdout
        self.assertNotIn(b"reasons none", out)
        self.assertEqual(self.command("run", "--check-principal", "collect").stdout, b"5\n")

    def test_coalescing_loop_exits_reject_use_outside_the_loop_body(self):
        for control in ("break", "continue"):
            source = f"bad() {{ return none ?? {control} }}"
            self.assertIn(b"requires an enclosing loop body", self.report(source, "bad", 1).stderr)

    def test_dictionary_item_iteration_preserves_distinct_key_and_value_types(self):
        source = """
count(table) {
    mut total = 0
    for key, value in table.items() {
        if key { total += value }
    }
    return total
}
print(count({false: 100, true: 7}))
"""
        out = self.report(source, "count").stdout
        self.assertIn(b"t0 <: dictionary items -> ", out)
        self.assertEqual(self.command("run", "--check-principal", "count").stdout, b"7\n")
        self.assertEqual(self.command("lower", "--principal", "count", "-j4", "--no-cache").stdout, out)

    def test_dictionary_projection_lists_and_comprehensions(self):
        source = """
keys(table) { return table.keys() }
values(table) { return table.values() }
select_values(table) { return [v + 10 for k, v in table.items() if k] }
table = {false: 1, true: 2}
print(keys(table).len(), values(table).len(), select_values(table))
"""
        for name in ("keys", "values", "select_values"):
            with self.subTest(name=name):
                self.source(source)
                self.assertEqual(self.command("run", "--check-principal", name).stdout, b"2 2 [12]\n")

    def test_dictionary_reads_distinguish_absence_from_projection_failure(self):
        source = """
lookup(dict(str,int) table, str key) { return table.get(key) }
indexed(dict(str,int) table, str key) { return table[key] }
key_list(dict(str,int) table) { return table.keys() }
value_list(dict(str,int) table) { return table.values() }
member(dict(str,int) table, str key) { return key in table }
with_fallback(dict(str,int) table, str key) { return table.get(key) ?? value_list(table).len() }
checked(FlatDict(str,int) table, str key) { return table.get(key) }
deny(dict(str,int) table) heap(0) { return value_list(table) }
find(dict(str,int) table, str key) {
    return (indexed(table, key) ?? 0) + (lookup(table, key) ?? 0)
}
table = {"west": 3, "east": 7}
print(find(table, "east"), find(table, "north"), member(table, "east"))
print(key_list(table), value_list(table))
match deny(table) {
    ok(unexpected) => print(unexpected)
    err(OutOfMemory _) => print("no memory", table)
}
"""
        for name in ("lookup", "indexed", "checked"):
            with self.subTest(name=name):
                report = self.report(source, name).stdout
                self.assertIn(b"outcomes none", report)
                self.assertNotIn(b"effects alloc", report)
        for name in ("key_list", "value_list"):
            with self.subTest(name=name):
                report = self.report(source, name).stdout
                self.assertIn(b"effects alloc", report)
                self.assertIn(b"reasons err(OutOfMemory)", report)
        for name in ("find", "member"):
            self.assertNotIn(b"outcomes none", self.report(source, name).stdout)
        fallback = self.report(source, "with_fallback").stdout
        self.assertNotIn(b"outcomes none", fallback)
        self.assertIn(b"reasons err(OutOfMemory)", fallback)
        expected = b"14 0 true\n[west, east] [3, 7]\nno memory {west: 3, east: 7}\n"
        self.assertEqual(self.command("run").stdout, expected)
        self.assertEqual(self.command("run", "--check-principal", "find").stdout, expected)
        self.assertEqual(self.command("run", "--check-principal", "value_list").stdout, expected)

    def test_dictionary_reads_require_declared_outcomes_and_compatible_keys(self):
        for method in ('table.get("a")', 'table["a"]'):
            source = f"int bad(dict(str,int) table) {{ return {method} }}"
            self.assertIn(b"principal outcome bound", self.report(source, "bad", 1).stderr)
        for method in ("keys", "values"):
            source = f"bad(dict(str,int) table) {{ return table.{method}(1) }}"
            self.assertIn(b"expected no arguments", self.report(source, "bad", 1).stderr)
        source = 'bad(dict(str,int) table) { return table.get(false) }'
        self.assertIn(b"incompatible store type", self.report(source, "bad", 1).stderr)

    def test_dictionary_items_require_a_dictionary_and_exactly_two_bindings(self):
        for source, diagnostic in (
            ("bad() { for k, v in {1, 2}.items() { print(k, v) } }", b"requires a dictionary"),
            ("bad(d) { for k, v, w in d.items() { print(k, v, w) } }", b"requires a key and a value"),
            ("bad(d) { for k, v in d.items() { k = true; print(v) } }", b"assignment to this binding"),
        ):
            with self.subTest(source=source):
                self.assertIn(diagnostic, self.report(source, "bad", 1).stderr)

    def test_dictionary_value_writeback_retains_the_previous_copy(self):
        source = """
adjust(key) {
    mut table = {"x": 1, "y": 2}
    let saved = copy(table)
    for k, v in table.items() {
        if k == key { v += 5 }
        else { v = 8 }
    }
    return table["x"] ?? 0, table["y"] ?? 0, saved["x"] ?? 0, saved["y"] ?? 0
}
print(adjust("x"))
"""
        self.assertIn(b"store", self.report(source, "adjust").stdout)
        self.assertEqual(self.command("run", "--check-principal", "adjust").stdout, b"(6, 8, 1, 2)\n")

    def test_flat_dictionary_value_writeback_checks_narrow_storage(self):
        source = """
adjust(int8 replacement) {
    mut FlatDict(str, int8) table = FlatDict()
    table["x"] = (int8) 5
    for k, value in table.items() { value = replacement }
    return table["x"] ?? (int8) 0
}
print(adjust((int8) 7))
"""
        self.source(source)
        self.assertEqual(self.command("run", "--check-principal", "adjust").stdout, b"7\n")
        bad = self.report(source.replace("int8 replacement", "int replacement"), "adjust", 1)
        self.assertIn(b"incompatible store type", bad.stderr)

    def test_dictionary_writeback_keeps_keys_read_only_and_rejects_insertions(self):
        bind = 'mut table = {"x": 1}'
        for statement, expected in (
            ('k = "y"; print(v)', b"assignment to this binding"),
            ('v = 4; print(k)', b"assignment to this binding"),
        ):
            assignment = bind if statement.startswith("k ") else bind.replace("mut ", "let ")
            bad = self.report(f"change() {{ {assignment}; for k, v in table.items() {{ {statement} }} }}",
                              "change", 1)
            self.assertIn(expected, bad.stderr)
        self.source(f'change() {{ {bind}; for k, v in table.items() {{ table["other"] = v; print(k) }} }}\nchange()')
        result = self.command("check", "--check-principal", "change", status=1)
        self.assertIn(b"borrowed", result.stderr)

    def test_logical_composition_preserves_tainted_booleans(self):
        source = """
tainted bool both(tainted bool left, bool right) { return left && right }
tainted bool either(bool left, tainted bool right) { return left || right }
"""
        for name in ("both", "either"):
            with self.subTest(name=name):
                out = self.report(source, name).stdout
                self.assertIn(b"-> tainted bool", out)
        bad = self.report("bool bad(tainted bool a) { return a || false }", "bad", 1)
        self.assertIn(b"incompatible types", bad.stderr)
        bad = self.report("bad() { return true && 2 }", "bad", 1)
        self.assertIn(b"incompatible types", bad.stderr)

    def test_logical_composition_preserves_runtime_short_circuiting(self):
        source = """
atomic wrap int calls
bool tested() { calls.add(1); return true }
gate(bool first) { return first && tested() }
combine(bool first) { return first || tested() }
print(gate(false), combine(true), calls.load())
print(gate(true), combine(false), calls.load())
"""
        self.source(source)
        for name in ("gate", "combine"):
            with self.subTest(name=name):
                expected = b"false true 0\ntrue true 2\n"
                self.assertEqual(self.command("run", "--check-principal", name).stdout, expected)

    def test_statement_patterns_share_guarded_variant_bindings_and_return_bounds(self):
        source = """
union Reading { First(int amount); Second(int amount); Missing() }
read(Reading input) {
    match input {
        First(amount) | Second(amount) if amount > 0 => { return amount }
        First(_) | Second(_) => { return 0 }
        Missing() => { return -1 }
    }
}
print(read(First(8)), read(Second(-2)), read(Missing()))
"""
        out = self.report(source, "read").stdout
        self.assertIn(b"read(input: Reading)", out)
        self.assertIn(b"<: bind amount:", out)
        self.assertEqual(self.command("run", "--check-principal", "read").stdout, b"8 0 -1\n")

    def test_statement_pattern_nonreturning_arms_rejoin_later_statements(self):
        source = """
choose(bool flag) {
    mut selected = 4
    match flag {
        true => { selected = 6 }
        false => { return 2 }
    }
    return selected
}
print(choose(true), choose(false))
"""
        self.report(source, "choose")
        self.assertEqual(self.command("run", "--check-principal", "choose").stdout, b"6 2\n")

    def test_statement_matches_still_require_native_exhaustiveness_and_lexical_scope(self):
        self.source("""
choose(bool flag) {
    match flag { true => { return 1 } }
}
print(choose(false))
""")
        self.assertIn(b"non-exhaustive", self.command("check", "--check-principal", "choose", status=1).stderr)
        result = self.report("""
union Reading { First(int amount); Missing() }
read(Reading input) {
    match input { First(amount) => { print(amount) }; Missing() => { print(0) } }
    return amount
}
""", "read", 1)
        self.assertIn(b"unknown parameter or local-module function", result.stderr)

    def test_refined_arithmetic_keeps_nominal_values_at_call_boundaries(self):
        source = """
distinct type UserId = int where self > 0
type Port = int where self > 0
relay(UserId id) { return id }
label(UserId id) { return id + 1 }
promote(long long value) { return value }
score(UserId id, Port port) { return promote(label(relay(id))) + promote(port) }
print(score((UserId) 7, (Port) 22))
"""
        report = self.report(source, "score").stdout
        self.assertIn(b"score(id: UserId, port: Port)", report)
        self.assertIn(b"int64 <: ", report)
        self.assertEqual(self.command("run", "--check-principal", "score").stdout, b"30\n")

    def test_refined_cast_retains_the_target_and_native_check(self):
        source = """
distinct type Ratio = double where 0.0 <= self && self <= 1.0
measure(double value) { return (Ratio) value }
scaled(Ratio value) { return value * 4.0 }
print(scaled(measure(0.5)))
match measure(2.0) {
    ok(v) => print(v)
    panic(InvariantFailed _) => print("invalid ratio")
}
"""
        self.assertIn(b"Ratio <: ", self.report(source, "measure").stdout)
        self.assertEqual(self.command("run", "--check-principal", "measure").stdout,
                         b"2.0\ninvalid ratio\n")

    def test_refined_boundaries_reject_implicit_identity_changes(self):
        kinds = """
distinct type UserId = int where self > 0
distinct type OrderId = int where self > 0
relay(UserId value) { return value }
accept(OrderId value) { return value }
"""
        for body in ("return accept(relay(value))", "return accept(7)",
                     "mut UserId id = value; id = value + 1; return id"):
            with self.subTest(body=body):
                bad = self.report(kinds + "bad(UserId value) { " + body + " }", "bad", 1)
                self.assertIn(b"incompatible", bad.stderr)

    def test_sequence_search_specializes_from_the_receiver(self):
        source = """
occurrences(values, needle) { return values.count(needle) }
position(values, needle) { return values.index(needle) }
work(list(int8) values, str text) {
    let int8 target = 4
    let first = position(values, target) ?? -1
    let absent = position(text, "missing") ?? -1
    return occurrences(values, target) + occurrences(text, "ab") + first + absent
}
print(work([2, 4, 4], "abab"))
print(work([], ""))
"""
        report = self.report(source, "work").stdout
        self.assertNotIn(b"outcomes none", report)
        self.assertEqual(self.command("run", "--check-principal", "work").stdout, b"4\n-2\n")

    def test_sequence_search_propagates_only_index_absence(self):
        source = """
find(list(int8) values, int8 item) { return values.index(item) }
count_matches(list(int8) values, int8 item) { return values.count(item) }
"""
        self.assertIn(b"outcomes none", self.report(source, "find").stdout)
        self.assertNotIn(b"outcomes none", self.report(source, "count_matches").stdout)
        cases = [("values.index()", b"expected one positional argument"),
                 ("values.count(2, 3)", b"expected one positional argument"),
                 ("values.count(128)", b"literal does not fit int8"),
                 ('values.index("2")', b"incompatible types")]
        for expression, diagnostic in cases:
            with self.subTest(expression=expression):
                bad = self.report("bad(list(int8) values) { return " + expression + " }", "bad", 1)
                self.assertIn(diagnostic, bad.stderr)

    def test_sequence_search_preserves_text_taint_and_ordinary_method_dispatch(self):
        source = """
tainted int count_input(tainted str text) { return text.count("x") }
class Fixed { int value; int index(int bias) { return this.value } }
lookup(Fixed value) { return value.index(3) }
print(lookup(Fixed(4)), count_input("xx"))
"""
        self.assertIn(b"-> tainted int", self.report(source, "count_input").stdout)
        self.assertNotIn(b"outcomes none", self.report(source, "lookup").stdout)
        self.assertEqual(self.command("run", "--check-principal", "lookup").stdout, b"4 2\n")
        bad = self.report('int bad(tainted str text) { return text.count("x") }', "bad", 1)
        self.assertIn(b"incompatible types", bad.stderr)

    def test_principal_list_mutators_preserve_storage_and_effects(self):
        self.source("""
change(int n) {
    mut data = [1,2]
    data.append(n)
    data.extend([4,5])
    data.insert(1,9)
    let old = data.remove(1)
    let last = data.pop()
    data.reverse()
    data.sort()
    print(data,old,last)
    data.clear()
    return data.len()
}
print(change(3))
""")
        report = self.command("lower", "--principal", "change").stdout
        self.assertIn(b"err(OutOfMemory)", report)
        self.assertIn(b"panic(OutOfBounds)", report)
        self.assertEqual(self.command("run", "--check-principal", "change").stdout, b"[1, 2, 3, 4] 9 5\n0\n")
        self.source("bad(list(int8) xs) { mut data = xs; data.append((int64)256); return data }\nprint(bad([(int8)1]))")
        self.assertIn(b"incompatible store type", self.command("check", "--check-principal", "bad", status=1).stderr)
        self.source("bad(list(int) xs) { let data = xs; data.append(1); return data }\nprint(bad([1]))")
        self.assertIn(b"immutable list storage", self.command("check", "--check-principal", "bad", status=1).stderr)

    def test_sorted_preserves_narrow_layout_and_leaves_source_unchanged(self):
        source = """
copy_sorted(list(int8) values) { return values.sorted() }
int8 panic smallest(list(int8) values) { return values[0] }
deny(list(int8) values) heap(0) { return copy_sorted(values) }
let list(int8) original = [4, -1, 4, 2]
let result = copy_sorted(original)
print(smallest(result), result, original)
match deny(original) {
    ok(unexpected) => print(unexpected)
    err(OutOfMemory _) => print("no memory", original)
}
"""
        report = self.report(source, "copy_sorted").stdout
        self.assertIn(b"list(int8) <: ", report)
        self.assertIn(b"effects alloc", report)
        self.assertIn(b"reasons err(OutOfMemory)", report)
        self.assertEqual(self.command("run", "--check-principal", "copy_sorted").stdout,
                         b"-1 [-1, 2, 4, 4] [4, -1, 4, 2]\nno memory [4, -1, 4, 2]\n")

    def test_generic_record_collections_preserve_invariant_arguments(self):
        source = """
generic T
dataclass Box { T item }
generic T
first(list(Box(T)) boxes) { return boxes[0].item }
generic T
nested(list(list(Box(T))) boxes) { return boxes[0][0].item }
print(first([Box(7)]), first([Box("hello")]), nested([[Box(9)]]))
"""
        for name in ("first", "nested"):
            self.assertIn(b"Box", self.report(source,name).stdout)
            self.assertEqual(self.command("run", "--check-principal", name).stdout,b"7 hello 9\n")
        self.source("""
generic T
dataclass Box { T item }
generic T
bad(list(Box(T)) boxes, T item) { return boxes[0].item + item }
print(bad([Box(1)], "text"))
""")
        bad = self.command("check", "--check-principal", "bad", status=1)
        self.assertIn(b"cannot convert str to int", bad.stderr)

    def test_fixed_rows_keep_principal_types_independent_of_physical_layout(self):
        for layout in ("aos", "soa", "aosoa(8)"):
            with self.subTest(layout=layout):
                self.source(f"""
dataclass R {{ int xs[3]; str[5] id; int z }}
work() heap(0, static) {{
    {layout} R rows[2] = [R([1,2,3], "a", 8), R([3,4,5], "b", 11)]
    rows[0].xs[1] = 7
    return rows[0].xs[1] + rows[1].z
}}
print(work())
""")
                self.assertEqual(self.command("run", "--check-principal", "work").stdout, b"18\n")
        bad = self.report("bad() { soa int xs[2] = [1,2]; return xs[0] }", "bad", 1)
        self.assertIn(b"layout annotation requires a list of records or tuples", bad.stderr)
        bad = self.report("dataclass R { int x }; bad() { soa R xs[2] = [R(1)]; return xs[0].x }", "bad", 1)
        self.assertIn(b"incompatible generic sizes", bad.stderr)

    def test_principal_keyed_order_uses_element_callback_and_preserves_layout(self):
        source="""
dataclass Item { int weight; str name }
work(list(Item) items) {
    mut ascending=copy(items)
    ascending.sort(key=(x) { return x.weight })
    let descending=items.sorted(reverse=true,key=(x) { return x.weight })
    return ascending[0].name,descending[0].name,items[0].name
}
print(work([Item(2,"b"),Item(1,"a"),Item(3,"c")]))
"""
        self.source(source)
        report=self.command("lower","--inference-all","--require-algebraic-result").stdout
        self.assertIn(b"work: algebraic result (str, str, str)",report)
        self.assertEqual(self.command("run","--require-algebraic-result").stdout,b"(a, c, b)\n")
        self.command("build","--no-type-seed")
        binary=(self.work/"main").read_bytes()
        self.command("build","--no-cache")
        self.assertEqual(binary,(self.work/"main").read_bytes())
        for bad in ('(int x) { return x }','(x,y) { return 0 }','(x) { return x.not_found }'):
            self.source(source.replace('(x) { return x.weight }',bad,1))
            self.command("check","--require-algebraic-result",status=1)

    def test_principal_sort_reverse_option_preserves_layout_and_effects(self):
        source = """
descending(list(int8) values) { return values.sorted(reverse=true) }
mutate(list(int8) values) {
    mut data = copy(values)
    data.sort(reverse=true)
    return data
}
list(int8) values = [3,1,2]
print(descending(values), mutate(values), values)
"""
        for name in ("descending", "mutate"):
            report = self.report(source, name).stdout
            self.assertIn(b"effects alloc", report)
            self.assertIn(b"reasons err(OutOfMemory)", report)
            self.assertEqual(self.command("run", "--check-principal", name).stdout,
                             b"[3, 2, 1] [3, 2, 1] [3, 1, 2]\n")
        self.source("bad(list(int) values, bool direction) { return values.sorted(reverse=direction) }\nprint(bad([1,2],true))")
        self.assertIn(b"reverse must be true or false at compile time", self.command("check", status=1).stderr)

    def test_sorted_preserves_allocations_and_checks_ordering(self):
        bad = self.report("list(int) bad(list(int) values) { return values.sorted() }", "bad", 1)
        self.assertIn(b"an outcome exceeds the principal outcome bound", bad.stderr)
        source = "bad(list(int) values) { return values.sorted(reverse = 7) }"
        self.assertIn(b"incompatible types", self.report(source, "bad", 1).stderr)
        source = "bad(list(list(int)) rows) { return rows.sorted() }\nprint(bad([[2], [1]]))"
        self.source(source)
        rejected = self.command("check", "--check-principal", "bad", status=1)
        self.assertIn(b"this unresolved method in principal inference", rejected.stderr)

    def test_user_sorted_method_does_not_acquire_builtin_effects(self):
        source = """
class Order { int value; int sorted() { return this.value } }
read_order(Order item) { return item.sorted() }
print(read_order(Order(7)))
"""
        report = self.report(source, "read_order").stdout
        self.assertNotIn(b"alloc", report)
        self.assertNotIn(b"outcomes err", report)
        self.assertEqual(self.command("run", "--check-principal", "read_order").stdout, b"7\n")

    def test_atomic_borrow_inference_tracks_forwarding_and_cell_effects(self):
        source = """
sample(atomic int *cell) { return cell->load(acquire) }
change(atomic int *cell, int next) {
    cell->store(next, release)
    return sample(cell)
}
atomic int status = 9
demo() {
    atomic int count = 6
    print(change(&count, 18), count.load(), change(&status, 21), status.load())
}
demo()
"""
        for name in ("sample", "change", "demo"):
            with self.subTest(name=name):
                report = self.report(source, name).stdout
                self.assertIn(b"thread.atomic", report)
                if name != "demo":
                    self.assertIn(b"cell: atomic int *", report)
                self.assertEqual(self.command("run", "--check-principal", name).stdout, b"18 18 21 21\n")

    def test_atomic_borrow_inference_rejects_wrong_storage_and_escape(self):
        read = "read(atomic int *p) { return p->load() }\n"
        for bad, diagnostic in (
            ("bad() { atomic uint32 n; return read(&n) }", "expected a pointer to atomic int"),
            ("bad() { atomic wrap int n; return read(&n) }", "expected a pointer to atomic int"),
            ("bad() { let n = 2; return read(&n) }", "expected an atomic address"),
            ("bad() { atomic int n; return read(n) }", "use '&'"),
            ("bad(atomic int *n) { return read(&n) }", "address of an atomic pointer"),
            ("bad(atomic int *n) { return n }", "use an atomic operation"),
            ("bad(atomic int *n) { return n.load() }", "use '->'"),
            ("bad(atomic int *n) { return read }", "atomic borrower as a first-class callable"),
            ("bad() { atomic int n; become read(&n) }", "borrowed arguments"),
        ):
            with self.subTest(bad=bad):
                result = self.report(read + bad, "bad", 1)
                self.assertIn(diagnostic.encode(), result.stderr)

    def test_multiple_iteration_clauses_share_lexical_bounds(self):
        source = """
pairs(list(int) counts) {
    return [x * y for x in counts if x > 0 for y in 1..x if y < x]
}
total(list(int) counts) {
    return sum(x * y for x in counts if x > 0 for y in 1..x if y < x)
}
mapping(list(int) counts) {
    return {x * 10 + y: y for x in counts if x > 0 for y in 1..x}
}
print(pairs([0, 1, 3]), total([0, 1, 3]), mapping([0, 1, 3])[32])
print(pairs([]), total([]))
"""
        for name in ("pairs", "total", "mapping"):
            with self.subTest(name=name):
                self.report(source, name)
                self.assertEqual(self.command("run", "--check-principal", name).stdout,
                                 b"[3, 6] 9 2\n[] 0\n")

    def test_multiple_iteration_clauses_keep_filter_order_and_inner_effects(self):
        source = """
atomic wrap int attempts
seen(int n) { attempts.add(1); return n }
total(list(int) counts) {
    return sum(y for x in counts if x > 0 for y in 1..seen(x) if y > 1)
}
print(total([0, 3, -2, 2]), attempts.load())
"""
        self.assertIn(b"thread.atomic", self.report(source, "total").stdout)
        self.assertEqual(self.command("run", "--check-principal", "total").stdout, b"7 2\n")

    def test_stored_multiple_iteration_clauses_preserve_dependent_bounds_and_outcomes(self):
        source = """
pairs(int sides, int target) heap(0, static) {
    let rolls = ((a,b) for a in 1..sides for b in a..sides if a+b == target)
    print(rolls.next() ?? (0,0))
    for roll in rolls { print(roll) }
}
pairs(6,7)
pairs(0,7)
"""
        report = self.report(source, "pairs").stdout
        self.assertNotIn(b"effects alloc", report)
        self.assertEqual(self.command("run", "--check-principal", "pairs").stdout,
                         b"(1, 6)\n(2, 5)\n(3, 4)\n(0, 0)\n")
        bad = self.report("bad() { let rolls = (y for x in 1..3 if y > 0 for y in 1..x); return rolls.next() }", "bad", 1)
        self.assertIn(b"unknown parameter", bad.stderr)

    def test_multiple_iteration_clauses_require_valid_scope_and_consumers(self):
        for source, diagnostic in (
            ("bad() { return [y for x in [1] if x for y in [x]] }", b"incompatible types"),
            ("bad() { return sum(y for x in [1] if y > 0 for y in [x]) }", b"unknown parameter"),
            ("bad() { return list(y for y in [x] for x in [1]) }", b"unknown parameter"),
        ):
            with self.subTest(source=source):
                self.assertIn(diagnostic, self.report(source, "bad", 1).stderr)
        self.assertIn(b"list(", self.report("good() { return list(y for x in [1] for y in [x]) }", "good").stdout)

    def test_text_methods_preserve_encoding_and_allocation_outcomes(self):
        source = """
matches(utf16 text, utf16 begin, utf16 end) {
    return text.startswith(begin) && text.endswith(end)
}
normalize(utf16 text, utf16 trim) {
    return text.strip(trim).upper().lower()
}
denied(utf16 text, utf16 trim) heap(0) { return normalize(text, trim) }
let utf16 value = "éß𐐨é"
let utf16 decoration = "é"
let utf16 suffix = "𐐨é"
print(matches(value, decoration, suffix), normalize(value, decoration), value)
match denied(value, decoration) {
    ok(v) => print(v)
    err(OutOfMemory _) => print("no memory", value)
}
"""
        predicates = self.report(source, "matches").stdout
        self.assertNotIn(b"alloc", predicates)
        self.assertNotIn(b"outcomes err", predicates)
        transforms = self.report(source, "normalize").stdout
        self.assertIn(b"utf16 <: ", transforms)
        self.assertIn(b"reasons err(OutOfMemory)", transforms)
        expected = "true ss𐐨 éß𐐨é\nno memory éß𐐨é\n".encode()
        for name in ("matches", "normalize"):
            with self.subTest(name=name):
                self.assertEqual(self.command("run", "--check-principal", name).stdout, expected)

    def test_text_methods_preserve_taint_and_validate_arguments(self):
        source = 'tainted bool starts(tainted str text) { return text.lstrip().startswith("x") }'
        self.assertIn(b"-> tainted bool", self.report(source, "starts").stdout)
        for source, diagnostic in (
            ('bool bad(tainted str text) { return text.endswith("x") }', b"incompatible types"),
            ('bad(utf16 text, str pattern) { return text.startswith(pattern) }', b"incompatible types"),
            ('bad(str text) { return text.endswith() }', b"expected one positional argument"),
            ('bad(str text) { return text.strip("x", "y") }', b"expected at most one positional argument"),
            ('bad(str text) { return text.lower("x") }', b"expected no arguments"),
        ):
            with self.subTest(source=source):
                self.assertIn(diagnostic, self.report(source, "bad", 1).stderr)

    def test_list_reductions_report_native_absence_and_overflow(self):
        source = """
lowest(list(int8) samples) { return samples.min() }
highest(list(int8) samples) { return samples.max() }
total(list(int8) samples) { return samples.sum() }
wrapping(list(wrap int8) samples) { return samples.sum() }
render(list(int8) samples) {
    print(lowest(samples) ?? -1, highest(samples) ?? -1)
}
render([2, -5, 4])
render([])
match total([100, 100]) {
    ok(v) => print(v)
    panic(IntegerOverflow _) => print("overflow")
}
print(wrapping([100, 100]), total([]))
"""
        for name in ("lowest", "highest"):
            self.assertIn(b"outcomes none", self.report(source, name).stdout)
        self.assertIn(b"reasons panic(IntegerOverflow)", self.report(source, "total").stdout)
        self.assertNotIn(b"reasons panic", self.report(source, "wrapping").stdout)
        self.assertNotIn(b"outcomes none", self.report(source, "render").stdout)
        expected = b"-5 4\n-1 -1\noverflow\n-56 0\n"
        self.assertEqual(self.command("run", "--check-principal", "render").stdout, expected)
        invalid = self.report("int8 bad(list(int8) xs) { return xs.min() }", "bad", 1)
        self.assertIn(b"principal outcome bound", invalid.stderr)

    def test_streaming_sum_tracks_accumulator_overflow_at_the_element_width(self):
        source = """
checked_sum(list(int8) samples) { return sum(x for x in samples if x > 0) }
wrapping_sum(list(wrap int8) samples) { return sum(x for x in samples) }
floating_sum(list(double) samples) { return sum(x for x in samples) }
print(checked_sum([12, -3, 4]), checked_sum([]))
match checked_sum([100, 100]) {
    ok(v) => print(v)
    panic(IntegerOverflow _) => print("overflow")
}
print(wrapping_sum([100, 100]), floating_sum([1.5, 2.5]) == 4.0)
"""
        checked = self.report(source, "checked_sum").stdout
        self.assertIn(b"reasons panic(IntegerOverflow)", checked)
        self.assertNotIn(b"effects alloc", checked)
        self.assertNotIn(b"reasons panic", self.report(source, "wrapping_sum").stdout)
        self.assertNotIn(b"reasons panic", self.report(source, "floating_sum").stdout)
        expected = b"16 0\noverflow\n-56 true\n"
        self.assertEqual(self.command("run").stdout, expected)
        for name in ("checked_sum", "wrapping_sum", "floating_sum"):
            self.assertEqual(self.command("run", "--check-principal", name).stdout, expected)

    def test_streaming_sum_keeps_yield_failures_and_checks_numeric_results(self):
        source = """
count(dict(str,int8) table, list(str) keys) {
    return sum(table.get(key) for key in keys)
}
let dict(str,int8) table = {"east": 7, "west": 3}
print(count(table, ["east", "west"]) ?? -1, count(table, ["east", "north"]) ?? -1)
"""
        report = self.report(source, "count").stdout
        self.assertIn(b"outcomes none panic", report)
        self.assertIn(b"reasons panic(IntegerOverflow)", report)
        self.assertEqual(self.command("run", "--check-principal", "count").stdout, b"10 -1\n")
        bad = self.report("int8 bad(list(int8) xs) { return sum(x for x in xs) }", "bad", 1)
        self.assertIn(b"principal outcome bound: panic(IntegerOverflow)", bad.stderr)
        bad = self.report("bad(list(bool) xs) { return sum(x for x in xs) }", "bad", 1)
        self.assertIn(b"sum over a generator requires numeric values", bad.stderr)

    def test_principal_multi_index_operator_and_contextual_literals(self):
        report = self.report("parts(xs) { return xs[1, 2] }", "parts")
        self.assertIn(b"readable[int, int]", report.stdout)
        self.source("""
struct Grid {
    list(int) cells
    int width
    get operator [](uint8 row, uint8 col) { return cells[(int)row * width + (int)col] }
}
parts(xs) { return xs[1,1] }
print(parts(Grid([0,1,2,3],2)))
""")
        self.assertEqual(self.command("run", "--check-principal", "parts").stdout, b"3\n")
        self.source("""
struct Grid {
    int value
    int get operator [](uint8 row, uint8 col) { return value }
}
parts(xs) { return xs[1,2] }
print(parts(Grid(7)))
""")
        self.assertEqual(self.command("run", "--check-principal", "parts").stdout, b"7\n")

    def test_principal_index_setter_and_compound_update(self):
        source = """
class Grid {
    list(int) cells
    int width
    get operator [](int row, int col) { return cells[row * width + col] }
    set operator [](int row, int col, value) { cells[row * width + col] = value }
}
change(int n) {
    mut g = Grid([0,1,2,3],2)
    g[1,1] = n
    g[1,1] += 1
    return g[1,1]
}
print(change(7))
"""
        self.source(source)
        self.assertEqual(self.command("run", "--check-principal", "change").stdout, b"8\n")
        self.source("""
struct Sink {
    int value
    set operator [](int position, bool flag) { value = 1 if flag else 0 }
}
change(bool flag) {
    mut sink = Sink(0)
    sink[0] = flag
    return sink.value
}
print(change(true),change(false))
""")
        self.assertEqual(self.command("run", "--check-principal", "change").stdout, b"1 0\n")
        self.source("""
struct Sink {
    int value
    set operator [](int position, bool flag) { value = 1 if flag else 0 }
}
change(int n) {
    mut sink = Sink(0)
    sink[0] = n
    return sink.value
}
print(change(1))
""")
        self.assertIn(b"unresolved set operator []",
                      self.command("check", "--check-principal", "change", status=1).stderr)
        self.source("bad(list(int) xs) { mut data = xs; data[0] = true; return data[0] }\nprint(bad([1]))")
        self.assertIn(b"incompatible store type",
                      self.command("check", "--check-principal", "bad", status=1).stderr)

    def test_principal_string_index_writes_use_the_native_unit_type(self):
        self.source("""
edit(str text, uint8 unit) {
    mut value = text
    value[1] = unit
    return value
}
print(edit("abc",(uint8)88))
""")
        self.assertEqual(self.command("run", "--check-principal", "edit").stdout, b"aXc\n")
        self.source("""
edit(utf16 text, uint16 unit) {
    mut value = text
    value[1] = unit
    return value
}
utf16 text = "abc"
print(edit(text,(uint16)88))
""")
        self.assertEqual(self.command("run", "--check-principal", "edit").stdout, b"aXc\n")
        self.source("""
edit(str text, uint16 unit) {
    mut value = text
    value[1] = unit
    return value
}
print(edit("abc",(uint16)256))
""")
        self.assertIn(b"incompatible store type",
                      self.command("check", "--check-principal", "edit", status=1).stderr)

    def test_principal_single_index_operator_and_wrong_builtin_arity(self):
        self.source("""
struct Box {
    int value
    get operator [](uint8 n) { print("read"); return value + (int)n }
}
get(x) { return x[2] }
print(get(Box(8)))
""")
        self.assertEqual(self.command("run", "--check-principal", "get").stdout, b"read\n10\n")
        self.source("parts(xs) { return xs[1, 2] }\nprint(parts([1,2,3]))")
        self.assertIn(b"built-in indexing requires exactly one index",
                      self.command("check", "--check-principal", "parts", status=1).stderr)
        self.output("increment(x) { return x + 1 }\nprint(increment(4))", "5\n")

    def test_text_failures_from_scopes_tasks_and_threads_have_known_bindings(self):
        self.solved("""
noinline work(int n) {
    if n > 3 { return err("big") }
    return n
}
awaited(int n) {
    apply (sched=Scheduler(threads=2)) {
        h = spawn work(n)
        return await h
    }
}
joined(int n) {
    t = thread.start(work, n)
    return thread.join(t)
}
placed(int n) {
    apply (alloc=arena) { return work(n) }
}
charged(int n) {
    apply (budget=Fuel(100)) { return work(n) }
}
first(int n) { return match awaited(n) { ok(v) => str(v) err(e) => e } }
second(int n) { return match joined(n) { ok(v) => str(v) err(e) => e } }
third(int n) { return match placed(n) { ok(v) => str(v) err(e) => e } }
fourth(int n) { return match charged(n) { ok(v) => str(v) err(e) => e } }
print(first(2), second(2), third(2), fourth(2))
print(first(5), second(5), third(5), fourth(5))
""", "2 2 2 2\nbig big big big\n")

    def test_typed_failures_bind_where_a_task_or_thread_reports_them(self):
        self.solved(self.TASKS + """
code(e) { return e.code }
awaited(int n) {
    apply (sched=Scheduler()) {
        h = spawn work(n)
        match await h {
            ok(v) => { return v }
            err(e) => { return code(e) * 10 }
        }
    }
}
show(int n) {
    match scoped(n) {
        ok(v) => print("scoped", v)
        err(Bad b) => print("scoped bad", b.code)
        err(e) => print(e.len())
    }
    match joined(n) {
        ok(v) => print("joined", v)
        err(Bad b) => print("joined bad", b.code)
        err(e) => print(e.len())
    }
    match grouped(n) {
        ok(v) => print("grouped", v)
        err(Bad b) => print("grouped bad", b.code)
        err(e) => print(e.len())
    }
}
print(awaited(2), awaited(5))
show(2)
show(5)
apply (sched=Scheduler()) { print(held(3)) }
""", "2 50\nscoped 2\njoined 2\ngrouped 2\nscoped bad 5\njoined bad 5\ngrouped bad 5\n3\n")

    def test_schemes_say_which_failures_reach_the_caller_and_which_the_scheduler(self):
        left = b"reasons left to the scheduler err(Bad)\n"
        for name, reasons, deferred, tasks in (
            ("work", b"  reasons err(Bad)\n", b"", b""),
            ("leave", b"", b"err(OutOfMemory) err(Denied) (", left),
            ("held", b"  reasons err(Bad)\n", b"err(OutOfMemory) err(Denied) (", b""),
            ("scoped", b"", b"err(OutOfMemory) err(Denied) err(Bad) (", b""),
            ("joined", b"  reasons err(Bad)\n", b"err(OutOfMemory) err(Denied) err(Panicked) (", b""),
            ("grouped", b"", b"err(OutOfMemory) err(Denied) err(Panicked) err(Bad) (", b""),
        ):
            with self.subTest(name=name):
                scheme = self.report(self.TASKS, name).stdout
                self.assertEqual(b"\n  reasons err" in scheme, bool(reasons))
                self.assertIn(reasons, scheme)
                self.assertEqual(b"deferred reasons" in scheme, bool(deferred))
                self.assertIn(deferred, scheme)
                self.assertEqual(b"left to the scheduler" in scheme, bool(tasks))
                self.assertIn(tasks, scheme)

    def test_a_task_nobody_awaits_reports_past_the_handlers_around_its_spawn(self):
        self.solved(self.TASKS + """
struct Halt { int why }
noinline stop(int n) {
    if n > 4 { panic(Halt(n)) }
    return n
}
quiet(int n) {
    match leave(n) {
        ok(v) => { return v }
        err(e) => { return -1 }
    }
}
both(int n) {
    apply (sched=Scheduler()) {
        spawn stop(n)
        return quiet(n)
    }
}
last(int n) {
    match both(n) {
        ok(v) => { return v }
        err(Bad b) => { return b.code * 10 }
        panic(Halt h) => { return h.why * 100 }
        err(e) => { return e.len() }
    }
}
print(last(1), last(4), last(5))
apply (sched=Scheduler()) { print(held(3)) }
print(joined(1), grouped(1))
""", "1 40 500\n3\n1 1\n")

    def test_a_recursive_call_keeps_the_failures_of_the_whole_function(self):
        self.source("""
struct Bad { int code }
noinline walk(int n) {
    if n == 0 { return err(Bad(1)) }
    match walk(n - 1) {
        ok(v) => { return v }
        err(Bad b) => { return b.code }
    }
}
code_of(x) { return x.code }
show(int n) {
    match walk(n) {
        ok(v) => { return v }
        err(e) => { return code_of(e) }
        panic(_) => { return 0 }
    }
}
print(show(0), show(3))
""")
        self.assertEqual(self.command("run", "--require-algebraic-result").stdout, b"1 1\n")

    def test_settings_add_their_failures_only_where_they_apply(self):
        code = """
struct Bad { int code }
noinline work(int n) {
    if n > 3 { return err(Bad(n)) }
    return n
}
code(e) { return e.code }
text(e) { return e.len() }
free(int n) {
    match work(n) {
        ok(v) => { return v }
        err(e) => { return code(e) }
    }
}
"""
        self.solved(code + """
charged(int n) {
    apply (budget=Fuel(100)) {
        match work(n) {
            ok(v) => { return v }
            err(Bad b) => { return b.code + 10 }
            err(e) => { return text(e) }
        }
    }
}
print(free(2), free(5), charged(2), charged(5))
""", "2 5 2 15\n")
        self.source(code + """
charged(int n) {
    apply (budget=Fuel(100)) { return free(n) }
}
print(charged(2))
""")
        self.assertIn(b"expected a tuple or record receiver", self.command("check", status=1).stderr)

    def test_providers_and_simulations_answer_with_failures_of_their_own(self):
        self.solved("""
struct Dry { int seen }
noinline int err(Dry) fixed() { return err(Dry(4)) }
seen(e) { return e.seen }
draw() {
    match rand() {
        ok(v) => { return v }
        err(e) => { return seen(e) }
    }
}
apply (rand=fixed) { print(draw()) }
""", "4\n")
        self.source("""
struct Bad { int code }
noinline work(int n) {
    print("working")
    if n > 3 { return err(Bad(n)) }
    return n
}
code(e) { return e.code }
noinline judge(int n) {
    h = spawn work(n)
    match await h {
        ok(v) => { return v }
        err(e) => { return code(e) * 10 }
    }
}
test "simulated" (sched=Sim(threads=2)) {
    assert judge(2) == 2
    assert judge(5) == 50
}
""")
        self.assertIn(b"PASS simulated", self.command("test", "--require-algebraic-result").stdout)
