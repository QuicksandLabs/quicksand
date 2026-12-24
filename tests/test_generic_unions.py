import json

from support import CompilerCase


OPTION = """
generic T
union Option { Some(T value); Empty() }
"""


class GenericUnions(CompilerCase):
    def test_inferred_payloads_and_empty_variant_context(self):
        self.output(OPTION + """
Option(int) x = Empty()
Option(uint8) y = Some(5)
print(x, y, Some(4), Some("abc"))
""", "Empty() Some(value=5) Some(value=4) Some(value=abc)\n")

    def test_specialized_return_context_reaches_all_arms(self):
        self.output(OPTION + """
generic T
Option(T) maybe(T value, bool present) {
    if present { return Some(value) }
    return Empty()
}
generic T
T choose(Option(T) item, T alternative) {
    return match item { Some(x) => x Empty() => alternative }
}
print(choose(maybe(42,true),0), choose(maybe("x",false),"other"))
""", "42 other\n")

    def test_extra_payload_types_are_inferred_independently(self):
        self.output("""
generic T,U
union Pair { Found(T left, U right); Absent() }
Pair(int,str) a = Absent()
b = Found(3,"abc")
print(a)
match b { Found(x, y) => print(x, y) Absent() => {} }
""", "Absent()\n3 abc\n")

    def test_empty_and_partial_inference_need_an_argument_source(self):
        self.reject(OPTION + "x = Empty()", "cannot infer type argument")
        self.reject("""
generic T, U
union Either { Left(T left); Right(U right) }
x = Left(1)
""", "cannot infer type argument 'U'")
        self.output("""
generic T, U
union Either { Left(T left); Right(U right) }
Either(int,str) x = Left(1)
x = Right("hello")
print(x)
""", "Right(right=hello)\n")

    def test_non_exhaustive_and_mismatched_patterns(self):
        self.reject(OPTION + """
x = Some(1)
match x { Some(n) => print(n) }
""", "non-exhaustive match")
        self.reject(OPTION + """
x = Some(1)
match x { Some() => {} Empty() => {} }
""", "needs 1 fields")
        self.reject(OPTION + 'x = Some(1)\nx = Some("str")', "cannot convert str to int")

    def test_merged_tags_preserve_first_payload_word(self):
        source = """
generic T
union Atom { Number(T value); Zero() }
generic T
union Nested { Box(Atom(T) item); Nothing() }
x = Box(Number(VALUE))
print(x)
match x { Box(Number(n)) => print(n) Box(Zero()) => {} Nothing() => {} }
"""
        for value, text in (("42", "42"), ('"abc"', "abc"), ("[3,4]", "[3, 4]")):
            with self.subTest(value=value):
                self.output(source.replace("VALUE", value), f"Box(item=Number(value={text}))\n{text}\n")
                self.assertIn(b"merged 1 low bits", self.command("layout").stdout)

    def test_merged_tags_keep_all_payload_words(self):
        self.output("""
generic T
union Leaf { Present(T value, int index); Missing() }
generic T
union Branch { Left(Leaf(T) item); Right(Leaf(T) item) }
generic T
union Root { First(Branch(T) branch); Last(Branch(T) branch) }
x = Last(Right(Present([1,2],7)))
print(x)
match x { Last(Right(Present(n,i))) => print(n, i) _ => {} }
""", "Last(branch=Right(item=Present(value=[1, 2], index=7)))\n[1, 2] 7\n")

    def test_fixed_tags_and_per_type_layout(self):
        self.output("""
generic T
packed uint16 union Kind { A(T x)=4; B()=8 }
Kind(int) x = B()
print(x, A(2), sizeof(Kind(uint8)))
""", "B() A(x=2) 3\n")
        layout = self.command("layout").stdout
        self.assertIn(b"union Kind(int) packed", layout)
        self.assertIn(b"union Kind(uint8) packed", layout)
        self.assertNotIn(b"class A(", layout)
        self.assertNotIn(b"class B(", layout)

    def test_fixed_array_variant_layout_and_escaping_copy(self):
        self.output("""
generic T,N
union Kind { A(T data[N]); B() }
Kind(int,2) empty = B()
make() { return A([4,2]) }
v = make()
w = copy(v)
print(empty, w, sizeof(Kind(int,2)))
match w { A(xs) => print(xs[0]) B() => {} }
""", "B() A(data=[4, 2]) 12\n4\n")

    def test_principal_variant_payloads_bind_generic_arguments(self):
        self.source("""
generic T,N
union Kind { A(T data[N]); B() }
make() { return A([4,2]) }
generic T,N
first(Kind(T,N) item, T alt) {
    return match item { A(xs)=>xs[0] B()=>alt }
}
generic T
union Option { Some(T value); Empty() }
generic T
Option(T) maybe(T value, bool present) {
    if present { return Some(value) }
    return Empty()
}
generic T
choose(Option(T) item, T alt) {
    return match item { Some(x)=>x Empty()=>alt }
}
print(first(make(),0),choose(maybe(42,true),0),choose(maybe("x",false),"other"))
""")
        self.assertEqual(self.command("run").stdout,b"4 42 other\n")
        report=self.command("check","--inference-all").stdout
        for result in (b"make: algebraic result Kind(int, 2)",b"first: algebraic result int",
                       b"choose: algebraic result int",b"choose: algebraic result str"):
            self.assertIn(result,report)

    def test_partial_variant_join_supplies_invariant_result_arguments(self):
        self.source("""
generic T,U
union Either { Left(T value); Right(U value) }
branch(bool b) { if b { return Left(1) }; return Right("x") }
match_join(bool b) { return match b { true=>Left(2) false=>Right("y") } }
parameter(Either(int,str) e,bool b) { if b {return e}; return Left(9) }
generic T
union Option { Some(T value); Empty() }
generic T
maybe(T value, bool present) { if present {return Some(value)}; return Empty() }
print(branch(true),branch(false),match_join(true),match_join(false),parameter(Right("z"),false))
print(maybe(1,true),maybe("x",false))
""")
        self.assertEqual(self.command("run").stdout,b"Left(value=1) Right(value=x) Left(value=2) Right(value=y) Left(value=9)\nSome(value=1) Empty()\n")
        report=self.command("check","--require-algebraic-result","--inference-all").stdout
        for result in (b"branch: algebraic result Either(int, str)",b"match_join: algebraic result Either(int, str)",
                       b"parameter: algebraic result Either(int, str)",b"maybe: algebraic result Option(int)",b"maybe: algebraic result Option(str)"):
            self.assertIn(result,report)
        self.reject(OPTION + "make(){return Empty()}\nprint(make())", "cannot infer type argument")
        self.reject(OPTION + 'make(bool b){if b {return Some(1)}; return Some("x")}\nprint(make(true))',
                    "incompatible types")

    def test_recursive_and_conflicting_layouts(self):
        self.reject("""
generic T
union Tree { Branch(Tree(T) left, Tree(T) right); Leaf(T x) }
print(Leaf(2))
""", "recursive record")
        self.reject("""
generic T
union Invalid { Size(int xs[T]); Item(T value) }
print(1)
""", "cannot also be a size")

    def test_worker_publication_preserves_payload_ownership(self):
        self.output(OPTION + """
worker(Option(list(str)) item) { return item }
x = Some(["a","b"])
w = thread.start(worker, x)
y = join(w)
match y { Some(xs) => print(xs) Empty() => {} }
print(x)
""", "[a, b]\nSome(value=[a, b])\n")

    def test_specialization_query_and_cache_separation(self):
        self.source(OPTION + """
generic T
read(Option(T) x) { return match x { Some(n) => n Empty() => none } }
print(read(Some(8)),read(Some("s")))
""")
        records = json.loads(self.command("query", "--format=json",
                             "select types,key from instances where function='read'").stdout)
        self.assertEqual({record["types"][0] for record in records}, {"Option(int)", "Option(str)"})
        self.assertEqual(len({record["key"] for record in records}), 2)
        self.assertEqual(self.command("run").stdout, b"8 s\n")
