import os
import random
import subprocess

from support import CompilerCase


class TableTests(CompilerCase):
    def test_native_static_text_table_layout_print_and_algebra(self):
        source = """
noinline use() heap(256,static) {
    d = {"alpha": 1, "beta": 2}
    return d["alpha"] ?? -1
}
print(use())
mut d = {"alpha": 1, "beta": 2}
d["alpha"]=4
d.update({"gamma":3,"beta":5})
print(d)
print(d.len(),d.pop("beta")??-1,d["alpha"]??-1,d.get("gamma")??-1,d.get("beta")??-1)
print(d=={"alpha":4,"gamma":3},d.values())
let a={"cat","dog"}
let b={"dog","fox"}
let c=a.union(b)
print(c.len(), "fox" in c, "dog" in a.intersection(b), "cat" in a.difference(b))
"""
        self.source(source)
        expected=b"1\n{alpha: 4, beta: 5, gamma: 3}\n3 5 4 3 -1\ntrue [4, 3]\n3 true true true\n"
        for target in ("v1","v3"):
            self.assertEqual(self.command("run","--target="+target).stdout,expected)
            asm=self.command("build","--asm","--no-cache","--target="+target).stdout
            for helper in (b"<rt_new_static_text_table>",b"<rt_put_static_text_table>",
                           b"<rt_get_static_text_table>",b"<rt_remove_static_text_table>",
                           b"<rt_update_static_text_table>",b"<rt_equal_static_text_table>",
                           b"<rt_combine_static_text_table>",b"<rt_print_static_text_table>"):
                self.assertTrue(helper in asm, helper)
            self.assertTrue(b"<rt_table_" not in asm)
            self.assertTrue(b"<rt_copy_packed>" not in asm)
        (self.work / "main").unlink()
        self.reject(source.replace("256,static","255,static"),"exceeds heap")

    def test_native_static_text_item_columns(self):
        for kind, first, second, expected in (
            ("str", "one", "two", b"{1: one, 2: two} one 3\n"),
            ("utf16", "hé😀", "ça", "{1: hé😀, 2: ça} hé😀 2\n".encode()),
        ):
            with self.subTest(kind=kind):
                self.source(f'dict(int,{kind}) d={{1:"{first}",2:"{second}"}}\nprint(d,d[1],d[2].len())')
                self.assertEqual(self.command("run").stdout, expected)
                asm = self.command("build", "--asm", "--no-cache").stdout
                self.assertIn(b"<rt_new_static_item_table>", asm)
                self.assertIn(b"<rt_get_static_item_table>", asm)
                self.assertNotIn(b"<rt_table_", asm)
        self.source('d={1:"one",2:"two"}\ne=copy(d)\ne[1]="new"\nprint(d,e,d==e)\ne.update(d)\nprint(d==e)')
        self.assertEqual(self.command("run").stdout, b"{1: one, 2: two} {1: new, 2: two} false\ntrue\n")
        asm = self.command("build", "--asm", "--no-cache").stdout
        for name in ("clone", "equal", "update"):
            self.assertIn(f"<rt_{name}_static_item_table>".encode(), asm)
        self.assertNotIn(b"<rt_table_", asm)
        self.source('d={1:"one",2:"two"}\nfor k,v in d.items(){print(k,v)}\nfor k,v in d.items(){v="x"}\nprint(d)')
        self.assertEqual(self.command("run").stdout, b"1 one\n2 two\n{1: x, 2: x}\n")
        asm = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_read_static_item_table>", asm)
        self.assertIn(b"<rt_replace_static_item_table>", asm)
        self.assertNotIn(b"<rt_table_", asm)
        self.source('d={1:"one",2:"two"}\na=d.values()\nprint(a,a.join(","),d.keys())')
        self.assertEqual(self.command("run").stdout, b"[one, two] one,two [1, 2]\n")
        asm = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_collect_static_text_items>", asm)
        self.assertNotIn(b"<rt_table_", asm)
        self.source('d={1:"one",2:"two"}\nprint(d.pop(2))\nprint(d[9]??"missing")')
        self.assertEqual(self.command("run").stdout, b"two\nmissing\n")
        asm = self.command("build", "--asm", "--no-cache").stdout
        self.assertIn(b"<rt_remove_static_item_table>", asm)
        self.assertNotIn(b"<rt_table_", asm)

    def test_static_text_item_table_differential_and_heap_bound(self):
        rng = random.Random(6031)
        strings = ["", "a", "beta", "hé😀", "four"]
        for kind in ("str", "utf16"):
            for flat in (False, True):
                for trial in range(20):
                    source = [f'{"FlatDict" if flat else "dict"}(int,{kind}) d=' +
                              ("FlatDict()" if flat else "{}")]
                    model = {}
                    for _ in range(30):
                        key = rng.randrange(8)
                        if rng.randrange(3):
                            value = rng.choice(strings)
                            source.append(f'd[{key}]="{value}"')
                            model[key] = value
                        else:
                            source.append(f'_ = d.pop({key})??""')
                            model.pop(key, None)
                    source.append('print(d.len())')
                    for key in range(8):
                        source.append(f'print(d[{key}]??"missing")')
                    self.source("\n".join(source))
                    expected = f"{len(model)}\n" + "".join(model.get(key, "missing")+"\n" for key in range(8))
                    self.assertEqual(self.command("run").stdout, expected.encode())
                    asm = self.command("build", "--asm", "--no-cache").stdout
                    self.assertNotIn(b"<rt_table_", asm)
        source = 'noinline count() heap(256,static) {d={1:"one",2:"two"};return d[1].len()}\nprint(count())'
        self.output(source, "3\n")
        (self.work / "main").unlink(missing_ok=True)
        self.reject(source.replace("256,static", "255,static"), "exceeds heap")

    def test_native_static_wide_keys_and_nonstatic_key_guard(self):
        self.source("""
dict(utf16,int) d={}
d[utf16("hé😀")]=1
d[utf16("hé😀")]=2
d[utf16("x")]=3
print(d)
print(d.len(),d[utf16("hé😀")]??-1,d.pop(utf16("x"))??-1,utf16("x") in d)
""")
        self.assertEqual(self.command("run").stdout,"{hé😀: 2, x: 3}\n2 2 3 false\n".encode())
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertTrue(b"<rt_print_static_wide_table>" in asm)
        self.assertTrue(b"<rt_get_static_text_table>" in asm)
        self.assertTrue(b"<rt_table_" not in asm)
        # A run-time allocated key transfers a unique header, not a static borrow.
        self.source('dict(str,int) d={}\nn=read_int(stdin)\nd[str(n)]=7\nprint(d[str(n)])')
        self.assertEqual(self.command("run",stdin=b"42\n").stdout,b"7\n")
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertTrue(b"<rt_put_static_text_table>" not in asm)
        self.assertTrue(b"<rt_put_native_owned_text_table>" in asm)
        # Mixed owned and static insertions cannot use either homogeneous home.
        self.source('dict(str,int) d={"literal":1}\nn=read_int(stdin)\nd[str(n)]=7\nprint(d[str(n)],d["literal"])')
        self.assertEqual(self.command("run",stdin=b"42\n").stdout,b"7 1\n")
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertTrue(b"<rt_put_native_owned_text_table>" not in asm)
        self.assertTrue(b"<rt_put_static_text_table>" not in asm)
        self.assertTrue(b"<rt_table_put>" in asm)

    def test_native_static_key_origins_and_read_only_dynamic_lookup(self):
        self.source("""
mut dict(str,int) d={}
let n=read_int(stdin)
let k="a" if n<0 else "b"
let alias=k
d[k]=3
d[alias]=7
print(d)
print(d[alias]??-1)
""")
        for number,key in ((b"1\n",b"b"),(b"-1\n",b"a")):
            self.assertEqual(self.command("run",stdin=number).stdout,b"{"+key+b": 7}\n7\n")
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertTrue(b"<rt_put_static_text_table>" in asm)
        self.assertTrue(b"<rt_get_static_text_table>" in asm)
        self.assertTrue(b"<rt_table_" not in asm)
        for source,data,expected,helper in (
            ('d={"1":10,"2":20}\nprint(d[str(read_int(stdin))] ?? -1)',b"2\n",b"20\n",b"<rt_unique_format_whole_integer>"),
            ('d={"foo":10,"bar":20}\nprint(d[read_line(stdin)] ?? -1)',b"foo\n",b"10\n",b"<rt_unique_input_whole>"),
            ('d={"foo":10,"bar":20}\nprint(d[read_line(stdin)] ?? -1)',b"baz\n",b"-1\n",b"<rt_unique_input_whole>"),
        ):
            with self.subTest(source=source,data=data):
                self.source(source)
                self.assertEqual(self.command("run",stdin=data).stdout,expected)
                asm=self.command("build","--asm","--no-cache").stdout
                self.assertTrue(b"<rt_get_static_text_table>" in asm)
                self.assertTrue(b"<rt_table_" not in asm)
                self.assertTrue(helper in asm)

    def test_native_static_keys_read_iterate_remove_without_descriptors(self):
        self.source("""
let d={"one":1,"two":2,"three":3}
for k,v in d.items() {print(k,k.len(),v,d[k]??-1)}
let a={"a","bb","ccc"}
for k in a { print(k,k.len(),"a" in a) }
mut b={"a","bb","ccc"}
b.remove("bb")
b.discard("zzz")
print(b)
""")
        expected=b"one 3 1 1\ntwo 3 2 2\nthree 5 3 3\na 1 true\nbb 2 true\nccc 3 true\n{a, ccc}\n"
        self.assertEqual(self.command("run").stdout,expected)
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertTrue(b"<rt_read_static_text_table>" in asm)
        self.assertTrue(b"<rt_step_static_text_table>" in asm)
        self.assertTrue(b"<rt_remove_static_text_table>" in asm)
        self.assertTrue(b"<rt_table_" not in asm)

    def test_native_static_key_columns_and_explicit_copy(self):
        source = """
noinline use() heap(512,static) {
    d={"a":1,"b":2}
    e=copy(d)
    e["a"]=7
    return (d["a"]??0)+(e["a"]??0)
}
print(use())
d={"one":1,"two":2,"three":3}
ks=d.keys()
print(ks)
print(ks.len(),ks.join("|"))
"""
        self.source(source)
        self.assertEqual(self.command("run").stdout,b"8\n[one, two, three]\n3 one|two|three\n")
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertTrue(b"<rt_clone_static_text_table>" in asm)
        self.assertTrue(b"<rt_collect_static_text_keys>" in asm)
        self.assertTrue(b"<rt_table_" not in asm)
        self.assertTrue(b"<rt_copy_packed>" not in asm)
        self.assertIn(b"static header list alias to owner slot, no runtime copy", self.command("lower").stdout)
        (self.work/"main").unlink()
        self.reject(source.replace("512,static","511,static"),"exceeds heap")

    def test_legacy_managed_table_copy_is_deep_and_explicit(self):
        self.source("""
n=read_int(stdin)
dict(str,list(str)) d={}
d[str(n)]=["alpha","beta"]
e=copy(d)
e[str(n)]=["gamma"]
print(d[str(n)],e[str(n)])
""")
        self.assertEqual(self.command("run",stdin=b"5\n").stdout,b"[alpha, beta] [gamma]\n")
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertTrue(b"<rt_clone_owned_table>" in asm)

    def test_native_owned_text_key_tables_transfer_clone_and_drop(self):
        for table in ("dict","FlatDict"):
            for keytype,key in (("str","str(i)"),("utf16","utf16(str(i))")):
                with self.subTest(table=table,keytype=keytype):
                    self.source(f"""
{table}({keytype},int) d={{}}
n=read_int(stdin)
for i in 1..n {{d[{key}]=i*2}}
for i in 1..n {{d[{key}]=i*3}}
e=copy(d)
int64 total=0
for i in 1..n {{total+=e[{key}] ?? -1}}
for i in 1..n {{if i%2==0 {{d.pop({key})}}}}
print(total,d.len(),e.len())
d.clear()
print(d.len(),e.len())
""")
                    self.assertEqual(self.command("run",stdin=b"1000\n").stdout,b"1501500 500 1000\n0 1000\n")
                    asm=self.command("build","--asm","--no-cache").stdout
                    for helper in (b"<rt_put_native_owned_text_table>",b"<rt_get_native_owned_text_table>",
                                   b"<rt_remove_native_owned_text_table>",b"<rt_clone_native_owned_text_table>",
                                   b"<rt_drop_native_owned_text_table>",b"<rt_unique_format_whole_integer>"):
                        self.assertTrue(helper in asm, helper)
                    self.assertTrue(b"<rt_table_" not in asm)
                    self.assertTrue(b"<rt_copy_packed>" not in asm)
        self.source('dict(str,int) d={}\nn=read_int(stdin)\nd["prefix"+str(n)]=9\nprint(d["prefix"+str(n)])')
        self.assertEqual(self.command("run",stdin=b"24\n").stdout,b"9\n")
        self.assertTrue(b"<rt_put_native_owned_text_table>" in self.command("build","--asm","--no-cache").stdout)

    def test_native_owned_text_key_set_and_mixed_equality(self):
        self.source("""
n=read_int(stdin)
dict(str,int) a={}
a[str(n)]=1
b={"1":1}
print(a==b,b==a,a)
set(str) s=set()
s.add(str(n))
s.add(str(n))
print(s,s.len())
s.remove(str(n))
s.discard(str(n))
print(s.len())
""")
        self.assertEqual(self.command("run",stdin=b"1\n").stdout,b"true true {1: 1}\n{1} 1\n0\n")
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertTrue(b"<rt_equal_native_owned_text_table>" in asm)
        self.assertTrue(b"<rt_remove_native_owned_text_table>" in asm)
        self.assertTrue(b"<rt_table_" not in asm)
        self.source('d={"":1,"foo":2}\nprint(d[read_line(stdin)] ?? -1)')
        self.assertEqual(self.command("run",stdin=b"\n").stdout,b"1\n")
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertTrue(b"<rt_get_static_text_table_nullable>" in asm)

    def test_native_owned_key_read_lifetime_and_scalar_value_mutation(self):
        self.source("""
dict(str,int) d={}
n=read_int(stdin)
for i in 1..n {d[str(i)]=i*2}
static_keys={"1","3"}
for k,v in d.items() {
    d[k]+=1
    print(k,k.len(),v,k in static_keys)
}
print(d["1"],d.len())
""")
        self.assertEqual(self.command("run",stdin=b"3\n").stdout,b"1 1 3 true\n2 1 5 false\n3 1 7 true\n3 3\n")
        self.assertIn(b"borrow native table key header, statically bounded lifetime",self.command("lower").stdout)
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertTrue(b"<rt_read_static_text_table>" in asm)
        self.assertTrue(b"<rt_get_static_text_table_nullable>" in asm)
        self.assertTrue(b"<rt_table_" not in asm)
        # A key kept across destruction requires an explicit independent copy.
        invalid = """
dict(str,int) d={}
n=read_int(stdin)
d[str(n)]=1
saved=""
for k in d { saved=k }
d.clear()
print(saved)
"""
        (self.work / "main").unlink(missing_ok=True)
        self.reject(invalid, "borrowed table key may outlive its source")
        self.source(invalid.replace("saved=k", "saved=copy(k)"))
        self.assertEqual(self.command("run",stdin=b"5\n").stdout,b"5\n")
        self.source(invalid.replace("d.clear()\nprint(saved)", "print(saved)\nd.clear()"))
        self.assertEqual(self.command("run",stdin=b"5\n").stdout,b"5\n")

    def test_table_key_loans_flow_through_branches_aliases_and_scope(self):
        prefix = 'dict(str,int) d={}\nn=read_int(stdin)\nd[str(n)]=1\nsaved=""\n'
        read = 'for k in d {saved=k}\n'
        for body in (
            read + 'if n>0 {d.clear()}\nprint(saved)',
            read + 'd.pop(str(n))??0\nprint(saved)',
            read + 'd={}\nprint(saved)',
            'other=d\n' + read + 'other.clear()\nprint(saved)',
            read + 'other=d\nother.clear()\nprint(saved)',
        ):
            with self.subTest(body=body):
                self.reject(prefix + body, "borrowed table key may outlive its source")
        self.reject(prefix + read + 'saved+="x"\nprint(saved)', "cannot modify a borrowed table key")
        self.reject('saved=""\nif true {dict(str,int) d={}\nn=read_int(stdin)\n'
                    'd[str(n)]=1\nfor k in d {saved=k}}\nprint(saved)',
                    "borrowed table key may outlive its source")
        self.reject('get(int n) {dict(str,int) d={}\nd[str(n)]=1\n'
                    'for k in d {return k}\nreturn ""}\nprint(get(3))',
                    "cannot return a borrowed table key")
        for body, expected in (
            (read + 'd.clear()\nsaved="new"\nprint(saved)', b"new\n"),
            ('other=d\n' + read + 'other={}\nprint(saved)', b"5\n"),
            (read + 'print(saved)\nd.clear()', b"5\n"),
        ):
            with self.subTest(body=body):
                self.source(prefix + body)
                self.assertEqual(self.command("run", stdin=b"5\n").stdout, expected)
        self.output('get(int n) {dict(str,int) d={}\nd[str(n)]=1\n'
                    'for k in d {return copy(k)}\nreturn ""}\nprint(get(3))', "3\n")

    def test_managed_table_value_loans_invalidate_before_use(self):
        prefix = 'n=read_int(stdin)\nd={1:str(n)}\n'
        for body in (
            'saved=d[1]\nd.clear()\nprint(saved)',
            'saved=d[1]\nd[1]="new"\nprint(saved)',
            'saved=d[1]??"fallback"\nd.clear()\nprint(saved)',
            'saved=d[1]\nother=d\nother.clear()\nprint(saved)',
        ):
            with self.subTest(body=body):
                self.reject(prefix + body, "borrowed table value may outlive its source")
        self.reject('d={1:[1,2]}\nsaved=d[1]\nd.clear()\nprint(saved)',
                    "borrowed table value may outlive its source")
        self.reject(prefix + 'saved=d[1]\nsaved+="x"\nprint(saved,d)',
                    "cannot modify a borrowed table value binding")
        self.reject('get(int n) {d={1:str(n)};return d[1]}\nprint(get(3))',
                    "cannot return a borrowed local table value")
        self.output('get(int n) {d={1:str(n)};return copy(d[1])}\nprint(get(3))', "3\n")
        self.source(prefix + 'saved=copy(d[1])\nd.clear()\nprint(saved)')
        self.assertEqual(self.command("run", stdin=b"5\n").stdout, b"5\n")
        self.output('d={1:[1,2]}\nd[1].append(3)\nprint(d)', "{1: [1, 2, 3]}\n")

    def test_native_owned_text_items_lookup_move_clone_and_iteration(self):
        for kind, make in (("str","str"), ("utf16","utf16")):
            new = "str(n)" if make == "str" else "utf16(str(n))"
            next_value = "str(n+1)" if make == "str" else "utf16(str(n+1))"
            prefix = f'dict(int,{kind}) d={{}}\nn=read_int(stdin)\nd[1]={new}\n'
            for body, expected, helper in (
                ('print(d,d[1],d[1].len())', b"{1: 3} 3 1\n", "get_static_item_table"),
                (f'd[1]={next_value}\nprint(d[1])', b"4\n", "put_native_owned_item_table"),
                ('e=copy(d)\nd.clear()\nprint(e[1])', b"3\n", "clone_native_owned_item_table"),
                ('x=d.pop(1)\nprint(x,x.len(),d)', b"3 1 {}\n", "remove_native_owned_item_table"),
                ('for k,v in d.items(){print(k,v,v.len())}', b"1 3 1\n", "read_static_item_table"),
                (f'for k,v in d.items(){{v={next_value}}}\nprint(d)', b"{1: 4}\n", "replace_native_owned_item_table"),
            ):
                with self.subTest(kind=kind, body=body):
                    self.source(prefix+body)
                    self.assertEqual(self.command("run",stdin=b"3\n").stdout, expected)
                    asm=self.command("build","--asm","--no-cache").stdout
                    self.assertIn(f"<rt_{helper}>".encode(),asm)
                    self.assertIn(b"<rt_drop_native_owned_item_table>",asm)
                    self.assertNotIn(b"<rt_table_",asm)
        self.source('dict(int,str) d={}\nn=read_int(stdin)\nd[1]=str(n)\n'
                    'print(d[1].len())')
        self.assertEqual(self.command("run",stdin=b"3\n").stdout,b"1\n")
        self.assertIn(b"borrow native table item header, statically bounded lifetime",self.command("lower").stdout)
        # Popping repeatedly writes into a unique result slot, replacing any
        # previous ownership, and survives destruction of the table.
        self.source('dict(int,str) d={}\nfor i in 1..1000 {d[i]=str(i)}\n'
                    'int64 total=0\nfor i in 1..1000 {v=d.pop(i);total+=v.len()}\nprint(total,d.len())')
        self.assertEqual(self.command("run").stdout,b"2893 0\n")
        self.assertNotIn(b"<rt_table_",self.command("build","--asm","--no-cache").stdout)

    def test_native_owned_text_item_differential(self):
        rng=random.Random(9325)
        for kind in ("str","utf16"):
            for flat in (False,True):
                for trial in range(20):
                    n=rng.randrange(100,10000)
                    source=['n=read_int(stdin)', f'{"FlatDict" if flat else "dict"}(int,{kind}) d=' +
                            ("FlatDict()" if flat else "{}")]
                    model={}
                    for _ in range(30):
                        key=rng.randrange(8)
                        if key in model and rng.randrange(4)==0:
                            source.append(f'_ = d.pop({key})')
                            del model[key]
                        else:
                            offset=rng.randrange(1000)
                            item=f'str(n+{offset})'
                            if kind=="utf16": item=f'utf16({item})'
                            source.append(f'd[{key}]={item}')
                            model[key]=str(n+offset)
                    source.append('print(d.len())')
                    for key in sorted(model):
                        source.append(f'print(d[{key}])')
                    self.source("\n".join(source))
                    expected=f"{len(model)}\n"+"".join(model[key]+"\n" for key in sorted(model))
                    self.assertEqual(self.command("run",stdin=f"{n}\n".encode()).stdout,expected.encode())
                    asm=self.command("build","--asm","--no-cache").stdout
                    self.assertNotIn(b"<rt_table_",asm)

    def test_native_owned_text_item_heap_ceiling(self):
        for body, bound in (
            ('return d[1].len()', 288),
            ('e=copy(d);return e[1].len()', 576),
            ('d[1]=str(n+1);return d[1].len()', 320),
        ):
            source = f'noinline use(int n) heap({bound},static) {{dict(int,str) d={{}};d[1]=str(n);{body}}}\nprint(use(7))'
            self.output(source,"1\n")
            (self.work / "main").unlink(missing_ok=True)
            self.reject(source.replace(f"{bound},static",f"{bound-1},static"),"exceeds heap")

    def test_table_result_loans_across_calls_and_cache_edits(self):
        prefix=('get(dict(int,str) d) {return d[1]}\n'
                'n=read_int(stdin)\nd={1:str(n)}\nsaved=get(d)\n')
        invalid=prefix+'d.clear()\nprint(saved)'
        self.reject(invalid, "borrowed table value may outlive its source")
        self.reject(prefix+'other=d\nother.clear()\nprint(saved)',
                    "borrowed table value may outlive its source")
        self.reject(prefix.replace('saved=get(d)', 'other=d\nsaved=get(d)')+
                    'other.clear()\nprint(saved)', "borrowed table value may outlive its source")
        self.reject(invalid.replace('n=read_int(stdin)',
                    'forward(dict(int,str) d) {return get(d)}\nn=read_int(stdin)')
                    .replace('saved=get(d)', 'saved=forward(d)'),
                    "borrowed table value may outlive its source")
        self.reject('str? get(dict(int,str) d,int n) {if n<=0 {return d[1]};return get(d,n-1)}\n'
                    'n=read_int(stdin)\nd={1:str(n)}\nsaved=get(d,2)\nd.clear()\nprint(saved)',
                    "borrowed table value may outlive its source")
        self.reject('choose(dict(int,str) a,dict(int,str) b,bool left) {if left {return a[1]};return b[1]}\n'
                    'n=read_int(stdin)\na={1:str(n)}\nb={1:str(n+1)}\nsaved=choose(a,b,n>0)\n'
                    'b.clear()\nprint(saved)', "borrowed table value may outlive its source")
        self.reject('get(dict(str,int) d) {for k in d {return k};return ""}\n'
                    'n=read_int(stdin)\nd={str(n):1}\nsaved=get(d)\nd.clear()\nprint(saved)',
                    "borrowed table key may outlive its source")
        self.reject('get(dict(int,str) d) {return d[1]}\n'
                    'extract(int n) {d={1:str(n)};return get(d)}\nprint(extract(7))',
                    "cannot return a borrowed local table value")
        self.reject('generic K,V\nget(dict(K,V) d,K key) {return d[key]}\n'
                    'd={1:"x"}\nsaved=get(d,1)\nd.clear()\nprint(saved)',
                    "borrowed table value may outlive its source")
        self.source(prefix+'print(saved)\nd.clear()')
        self.assertEqual(self.command("run",stdin=b"5\n").stdout,b"5\n")
        self.source(invalid.replace('saved=get(d)', 'saved=copy(get(d))'))
        self.assertEqual(self.command("run",stdin=b"5\n").stdout,b"5\n")
        # The source and signature of the caller do not change. A cached
        # independently owned result must not hide a new callee borrow.
        self.source(invalid.replace('return d[1]', 'return copy(d[1])'))
        self.assertEqual(self.command("run",stdin=b"5\n").stdout,b"5\n")
        (self.work / "main").unlink(missing_ok=True)
        self.reject(invalid, "borrowed table value may outlive its source")

    def test_table_result_loans_follow_callee_aliases_across_cfg(self):
        source=('get(dict(int,str) a,dict(int,str) b,bool left) {d=a;if left {d=b};return d[1]}\n'
                'n=read_int(stdin)\na={1:str(n)}\nb={1:str(n+1)}\nsaved=get(a,b,n>0)\n')
        self.reject(source+'a.clear()\nprint(saved)',"borrowed table value may outlive its source")
        self.reject(source+'b.clear()\nprint(saved)',"borrowed table value may outlive its source")
        self.source(source+'print(saved)\na.clear()\nb.clear()')
        self.assertEqual(self.command("run",stdin=b"5\n").stdout,b"6\n")
        (self.work / "main").unlink(missing_ok=True)
        self.reject('get(dict(int,str) d) {return d[1]}\n'
                    'forward(dict(int,str) d) {other=d;return get(other)}\n'
                    'n=read_int(stdin)\nd={1:str(n)}\nsaved=forward(d)\nd.clear()\nprint(saved)',
                    "borrowed table value may outlive its source")
        self.reject('get(dict(str,int) d) {other=d;for k in other {return k};return ""}\n'
                    'n=read_int(stdin)\nd={str(n):1}\nsaved=get(d)\nd.clear()\nprint(saved)',
                    "borrowed table key may outlive its source")
        self.reject('get(dict(int,str) a,int n) {d=a;if n>0 {d={1:str(n)}};return d[1]}\n'
                    'n=read_int(stdin)\na={1:"x"}\nprint(get(a,n))',
                    "cannot return a borrowed local table value")
        transitive=('get(dict(int,str) d) {return copy(d[1])}\n'
                    'forward(dict(int,str) d) {return get(d)}\n'
                    'n=read_int(stdin)\nd={1:str(n)}\nsaved=forward(d)\nd.clear()\nprint(saved)')
        self.source(transitive)
        self.assertEqual(self.command("run",stdin=b"5\n").stdout,b"5\n")
        (self.work / "main").unlink(missing_ok=True)
        self.reject(transitive.replace("copy(d[1])","d[1]"),"borrowed table value may outlive its source")

    def test_native_owned_key_heap_ceiling_accounts_for_key_and_copy(self):
        source="""
noinline use(int n) heap(320,static) {
    dict(str,int) d={}
    d[str(n)]=n
    return d[str(n)]??0
}
print(use(42))
"""
        self.output(source,"42\n")
        self.reject(source.replace("320,static","319,static"),"exceeds heap")
        copy="""
noinline use(int n) heap(608,static) {
    dict(str,int) d={}
    d[str(n)]=n
    e=copy(d)
    return (d[str(n)]??0)+(e[str(n)]??0)
}
print(use(42))
"""
        self.output(copy,"84\n")
        self.reject(copy.replace("608,static","607,static"),"exceeds heap")

    def test_native_scalar_table_core_operations(self):
        for table in ("dict", "FlatDict"):
            with self.subTest(table=table):
                self.source(f"""
{table}(int,int64) d={table}(int,int64)()
n=read_int(stdin)
for i in 1..n {{ d[i]=(int64)i*2 }}
int64 total=0
for k,v in d.items() {{d[k]+=1; total+=v}}
int64 removed=0
for i in 1..n {{if i%2==0 {{removed+=d.pop(i) ?? -1}}}}
print(total,removed,d.len(),1 in d,2 in d,d.get(1) ?? -1)
d.clear()
print(d.len(), d.get(1) ?? -1)
""")
                expected=b"100020000 50015000 5000 true false 3\n0 -1\n"
                for target in ("v1","v3"):
                    self.assertEqual(self.command("run","--target="+target,stdin=b"10000\n").stdout,expected)
                    asm=self.command("build","--asm","--no-cache","--target="+target).stdout
                    for helper in (b"<rt_put_unique_table>",b"<rt_get_unique_table>",b"<rt_remove_unique_table>",
                                   b"<rt_step_unique_table>",b"<rt_read_unique_table>",b"<rt_replace_unique_table>"):
                        self.assertIn(helper,asm)
                    self.assertIn(b"rt_native_probe16:" if target=="v1" else b"rt_native_probe32:",asm)
                    self.assertNotIn(b"<rt_table_",asm)
                    self.assertNotIn(b"<rt_copy_packed>",asm)
                    self.assertIn(b"16-byte statically owned Swiss table",self.command("lower","--target="+target).stdout)

    def test_native_scalar_set_compaction_and_duplicate_keys(self):
        for table in ("set","FlatSet"):
            with self.subTest(table=table):
                self.source(f"""
{table}(int) s={table}(int)()
for j in 1..12 {{
    for i in 1..500 {{s.add(i)}}
    for i in 1..500 {{if i%2==0 {{s.discard(i)}}}}
    for i in 1..500 {{if i%2==1 {{s.add(i)}}}}
}}
int64 sum=0
for k in s {{sum+=(int64)k}}
print(s.len(),sum,3 in s,4 not in s)
s.remove(3)
print(s.len(),3 in s)
""")
                self.assertEqual(self.command("run").stdout,b"250 62500 true true\n249 false\n")
                asm=self.command("build","--asm","--no-cache").stdout
                self.assertNotIn(b"<rt_table_",asm)
                self.assertIn(b"<rt_put_unique_table>",asm)
                self.assertIn(b"<rt_remove_unique_table>",asm)

    def test_native_scalar_dictionary_float_key_and_value(self):
        self.output("""
dict(float,double) d={}
float neg=-0.0
float pos=0.0
d[neg]=1.25
d[pos]=2.5
print(d.len(),d[neg],d[pos],d.pop(pos),d.len())
""","1 2.5 2.5 2.5 0\n")
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertNotIn(b"<rt_table_",asm)
        self.assertIn(b"<rt_put_unique_table>",asm)

    def test_native_table_copy_update_algebra_and_print_loans(self):
        self.source("""
a={1,2,3}
b={2,4}
c=copy(a)
print(a,b,a.union(b),a.intersection(b),a.difference(b),a==c,a==b)
a.update(b)
print(a,b,c,a==c)
a={5,6}
q=copy(a)
print(a,q,a==q)
""")
        expected=(b"{1, 2, 3} {2, 4} {1, 2, 3, 4} {2} {1, 3} true false\n"
                  b"{1, 2, 3, 4} {2, 4} {1, 2, 3} false\n"
                  b"{5, 6} {5, 6} true\n")
        for target in ("v1","v3"):
            self.assertEqual(self.command("run","--target="+target).stdout,expected)
            asm=self.command("build","--asm","--no-cache","--target="+target).stdout
            for helper in (b"<rt_clone_unique_table>",b"<rt_update_unique_table>",b"<rt_combine_unique_table>",
                           b"<rt_equal_unique_table>",b"<rt_print_native_table>"):
                self.assertIn(helper,asm)
            self.assertNotIn(b"<rt_table_",asm)
            self.assertNotIn(b"<rt_copy_packed>",asm)

    def test_native_scalar_copy_heap_bound_and_cross_call_fallback(self):
        source="""
noinline calculate() heap(448,static) {
    d={1:2}
    e=copy(d)
    return (d[1] ?? 0)+(e[1] ?? 0)
}
print(calculate())
"""
        self.output(source,"4\n")
        self.reject(source.replace("448,static","447,static"),"exceeds heap")
        self.output("""
noinline copy_out(dict(int,int) d) {return copy(d)}
a={1:2}
b=copy_out(a)
b[1]=3
print(a,b)
""","{1: 2} {1: 3}\n")

    def test_native_table_alias_chain_is_a_static_anchor(self):
        self.output("""
a={1:2,3:4}
b=a
c=b
print(a,b,c,a==b,b==c)
int64 sum=0
for k,v in c.items() {sum+=(int64)v}
print(sum,b.len())
""","{1: 2, 3: 4} {1: 2, 3: 4} {1: 2, 3: 4} true true\n6 2\n")
        report=self.command("lower").stdout
        self.assertGreaterEqual(report.count(b"static table alias to owner slot, no runtime copy"),2)
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertNotIn(b"<rt_table_",asm)
        self.assertNotIn(b"<rt_copy_packed>",asm)
        self.source("""
a={1:2}
b=a
n=read_int(stdin)
int64 total=0
for i in 1..n {total+=(int64)(b[1] ?? 0)}
print(total,b[1] ?? 0)
print(a)
""")
        self.assertEqual(self.command("run",stdin=b"10000\n").stdout,b"20000 2\n{1: 2}\n")
        self.assertIn(b"static table alias to owner slot",self.command("lower").stdout)
        self.assertNotIn(b"<rt_table_",self.command("build","--asm","--no-cache").stdout)
        (self.work / "main").unlink(missing_ok=True)
        self.reject("a={1:2}\nb=a\na[1]=3\nprint(b)", "use of moved value")

    def test_native_table_many_straight_line_call_loans(self):
        source=["noinline get(dict(int,int) d,int k) {return d[k]??-1}", "d={1:2,2:3}"]
        # All 128 distinct call packets borrow the same owner. This must
        # not repeatedly scan and charge the entire function per alias.
        source += ["print(get(d,1))"] * 64
        source.append("d[1]=7")
        source += ["print(get(d,1))"] * 64
        source.append("print(d)")
        self.source("\n".join(source))
        self.assertEqual(self.command("run").stdout, b"2\n"*64+b"7\n"*64+b"{1: 7, 2: 3}\n")
        report=self.command("lower").stdout
        self.assertEqual(report.count(b"borrowed native table arguments (one pointer)"),128)
        asm=self.command("build","--asm","--no-cache").stdout
        self.assertNotIn(b"<rt_table_",asm)
        self.assertNotIn(b"<rt_copy>",asm)
        # A branch or write separates distinct lexical borrow intervals.
        self.source("""
noinline get(dict(int,int) d,int k) {return d[k]??-1}
d={1:2}
n=read_int(stdin)
print(get(d,1))
if n==0 {d[1]=7;print(get(d,1))} else {d[1]=9;print(get(d,1))}
print(get(d,1))
""")
        self.assertEqual(self.command("run",stdin=b"0\n").stdout,b"2\n7\n7\n")
        self.assertEqual(self.command("run",stdin=b"1\n").stdout,b"2\n9\n9\n")

    def test_native_table_read_only_call_abi(self):
        self.source("""
noinline length(dict(int,int) d) {return d.len()}
noinline find(int k,dict(int,int) d) {return d[k] ?? -9}
noinline both(dict(int,int) a,dict(int,int) b) {return (a[1]??0)+(b[2]??0)}
noinline forward(dict(int,int) d,int k) {return find(k,d)+length(d)}
noinline sumset(set(int) s) {
    int64 total=0
    for v in s {total+=(int64)v}
    return total
}
noinline sumdict(dict(int,int) d) {
    int64 total=0
    for k,v in d.items() {total+=(int64)(k+v)}
    return total
}
dict(int,int) d={1:2,2:30}
dict(int,int) e={}
s={1,2,3}
print(length(d),length(e),find(1,d),find(7,e),both(d,d),forward(d,2),sumset(s),sumdict(d),d)
""")
        expected=b"2 0 2 -9 32 32 6 35 {1: 2, 2: 30}\n"
        for target in ("v1","v3"):
            for cache in (("--no-cache",), ()):
                self.assertEqual(self.command("run","--target="+target,*cache).stdout,expected)
            report=self.command("lower","--target="+target).stdout
            self.assertGreaterEqual(report.count(b"borrowed native table arguments (one pointer)"),10)
            asm=self.command("build","--asm","--no-cache","--target="+target).stdout
            for helper in (b"<rt_get_unique_table>",b"<rt_step_unique_table>",b"<rt_read_unique_table>"):
                self.assertIn(helper,asm)
            for helper in (b"<rt_table_",b"<rt_copy>",b"<rt_drop>",b"<rt_copy_packed>"):
                self.assertNotIn(helper,asm)

    def test_native_table_read_only_algebra_and_copy_across_calls(self):
        self.source("""
noinline bool equal(dict(int,int) a,dict(int,int) b) {return a==b}
noinline values(dict(int,int) d) {return d.values().sum()}
noinline changed(dict(int,int) d) {e=copy(d);e[1]=9;return (e[1]??0)+(d[1]??0)}
noinline union_size(set(int) a,set(int) b) {return a.union(b).len()}
noinline update_value(dict(int,int) d) {v={1:90};v.update(d);return v[2]??0}
a={1:2,2:3}
b={1:2,2:4}
x={1,2}
y={2,3}
print(equal(a,a),equal(a,b),values(a),changed(a),union_size(x,y),update_value(a),a)
""")
        for target in ("v1","v3"):
            self.assertEqual(self.command("run","--target="+target).stdout,
                             b"true false 5 11 3 3 {1: 2, 2: 3}\n")
            asm=self.command("build","--asm","--no-cache","--target="+target).stdout
            for helper in (b"<rt_equal_unique_table>",b"<rt_collect_unique_table>",b"<rt_clone_unique_table>",
                           b"<rt_combine_unique_table>",b"<rt_update_unique_table>"):
                self.assertIn(helper,asm)
            self.assertNotIn(b"<rt_table_",asm)
            self.assertNotIn(b"<rt_copy>",asm)

    def test_native_table_unique_result_and_forwarding(self):
        self.source("""
noinline make() {return {1:2,2:4}}
noinline build(int n) {d={1:n};d[2]=n+1;return d}
noinline forward(int n) {return build(n)}
noinline copy_changed(dict(int,int) d) {e=copy(d);e[1]=9;return e}
d=make()
e=forward(5)
f=copy_changed(d)
f[2]=7
_=build(22)
print(d,e,f)
""")
        for target in ("v1","v3"):
            self.assertEqual(self.command("run","--target="+target).stdout,
                             b"{1: 2, 2: 4} {1: 5, 2: 6} {1: 9, 2: 7}\n")
            self.assertGreaterEqual(self.command("lower","--target="+target).stdout.count(
                b"unique native table result"),5)
            asm=self.command("build","--asm","--no-cache","--target="+target).stdout
            self.assertIn(b"<rt_move_unique_packed>",asm)
            for helper in (b"<rt_table_",b"<rt_move_packed>",b"<rt_copy>",b"<rt_drop>"):
                self.assertNotIn(helper,asm)
        self.output("""
noinline choose(int n) {if n==0 {dict(int,int) d={};return d};return {n:n+1}}
d=choose(0)
e=choose(2)
d[1]=9
print(d,e)
""","{1: 9} {2: 3}\n")
        self.assertIn(b"unique native table result",self.command("lower").stdout)

    def test_native_text_table_borrows_static_and_unique_columns(self):
        for kind in ("str","utf16"):
            with self.subTest(kind=kind):
                number = "str(read_int(stdin))" if kind == "str" else "utf16(str(read_int(stdin)))"
                self.source(f"""
noinline lookup(dict({kind},int) d) {{return d["alpha"]??-1}}
noinline count(dict({kind},int) d) {{return d.len()}}
noinline sumkeys(dict({kind},int) d) {{
    int64 total=0
    for k,v in d.items() {{total+=(int64)k.len()+(int64)v}}
    return total
}}
noinline itemlen(dict(int,{kind}) d,int k) {{return d[k].len()}}
noinline sumitems(dict(int,{kind}) d) {{
    int64 total=0
    for k,v in d.items() {{total+=(int64)v.len()+(int64)k}}
    return total
}}
dict({kind},int) a={{"alpha":2,"beta":3}}
dict(int,{kind}) b={{1:"one",2:"two"}}
dict({kind},int) c={{}}
c[{number}]=7
c[{number}]=8
dict(int,{kind}) e={{}}
e[1]={number}
e[2]={number}
print(lookup(a),lookup(c),count(a),sumkeys(a),itemlen(b,1),sumitems(b),count(c),sumkeys(c),itemlen(e,1),sumitems(e))
""")
                for target in ("v1","v3"):
                    self.assertEqual(self.command("run","--target="+target,stdin=b"123\n456\n123\n4567\n").stdout,
                                     b"2 -1 2 14 3 9 2 21 3 10\n")
                    report=self.command("lower","--target="+target).stdout
                    self.assertGreaterEqual(report.count(b"borrowed native table arguments (one pointer)"),10)
                    self.assertIn(b"borrow native table item header",report)
                    self.assertIn(b"borrow native table key header",report)
                    asm=self.command("build","--asm","--no-cache","--target="+target).stdout
                    for helper in (b"<rt_get_native_owned_text_table>",b"<rt_get_static_item_table>",
                                   b"<rt_drop_native_owned_text_table>",b"<rt_drop_native_owned_item_table>"):
                        self.assertIn(helper,asm)
                    self.assertNotIn(b"<rt_table_",asm)
                    self.assertNotIn(b"<rt_copy>",asm)

    def test_native_text_table_result_modes_and_forwarding(self):
        for kind in ("str","utf16"):
            number="str(n)" if kind=="str" else "utf16(str(n))"
            input_value="str(read_int(stdin))" if kind=="str" else "utf16(str(read_int(stdin)))"
            self.source(f"""
noinline static_keys(int n) {{dict({kind},int) d={{"alpha":n,"beta":n+1}};return d}}
noinline static_items() {{dict(int,{kind}) d={{1:"one",2:"two"}};return d}}
noinline owned_keys(int n) {{dict({kind},int) d={{}};d[{number}]=n+1;return d}}
noinline owned_items(int n) {{dict(int,{kind}) d={{}};d[1]={number};return d}}
noinline forward_keys(int n) {{return owned_keys(n)}}
noinline forward_items(int n) {{return owned_items(n)}}
s=static_keys(3)
t=static_items()
s["alpha"]=7
t[2]="three"
a=forward_keys(10)
a[{input_value}]=99
b=forward_items(123)
b[2]={input_value}
c=copy(a)
e=copy(b)
a.clear()
b.clear()
_=owned_keys(80)
_=owned_items(90)
print(s,t,c,e,a,b)
""")
            for target in ("v1","v3"):
                self.assertEqual(self.command("run","--target="+target,stdin=b"11\n456\n").stdout,
                    b"{alpha: 7, beta: 4} {1: one, 2: three} {10: 11, 11: 99} {1: 123, 2: 456} {} {}\n")
                report=self.command("lower","--target="+target).stdout
                self.assertGreaterEqual(report.count(b"unique native table result (static text)"),2)
                self.assertGreaterEqual(report.count(b"unique native table result (owned text)"),6)
                asm=self.command("build","--asm","--no-cache","--target="+target).stdout
                for helper in (b"<rt_move_native_owned_text_table>", b"<rt_move_native_owned_item_table>",
                               b"<rt_move_unique_packed>"):
                    self.assertIn(helper,asm)
                for helper in (b"<rt_table_",b"<rt_move_packed>",b"<rt_copy>",b"<rt_drop>"):
                    self.assertNotIn(helper,asm)

    def test_text_table_result_conflicting_ownership_modes(self):
        self.source("""
noinline choose(int n) {
    if n==0 {return {"alpha":1}}
    dict(str,int) d={}
    d[str(n)]=2
    return d
}
print(choose(0),choose(1))
""")
        self.assertEqual(self.command("run").stdout,b"{alpha: 1} {1: 2}\n")
        self.assertNotIn(b"unique native table result",self.command("lower").stdout)
        # Caller overwrites a returned table with a different column
        # ownership mode; do not silently insert a dynamic ownership tag.
        self.source("""
noinline make() {return {"alpha":1}}
d=make()
d[str(read_int(stdin))]=2
print(d)
""")
        self.assertEqual(self.command("run",stdin=b"7\n").stdout,b"{alpha: 1, 7: 2}\n")
        self.assertNotIn(b"unique native table result",self.command("lower").stdout)
        # The cached call site keeps the same result type but the mode
        # changes. The compiler must reselect it from the new body.
        src='noinline make(int n) {return {"alpha":n}}\nd=make(7)\nprint(d)'
        self.source(src)
        self.assertEqual(self.command("run").stdout,b"{alpha: 7}\n")
        self.assertIn(b"unique native table result (static text)",self.command("lower").stdout)
        self.source(src.replace('return {"alpha":n}', 'dict(str,int) d={};d[str(n)]=n;return d'))
        self.assertEqual(self.command("run").stdout,b"{7: 7}\n")
        self.assertIn(b"unique native table result (owned text)",self.command("lower").stdout)

    def test_native_table_text_query_parameter_and_forwarding(self):
        for kind in ("str","utf16"):
            number = "str(read_int(stdin))" if kind=="str" else "utf16(str(read_int(stdin)))"
            self.source(f"""
noinline lookup(dict({kind},int) d,{kind} key) {{return d[key]??-1}}
noinline forward(dict({kind},int) d,{kind} key) {{return lookup(d,key)+d.len()}}
dict({kind},int) d={{}}
d[{number}]=7
print(lookup(d,{number}),forward(d,{number}),lookup(d,""),d)
""")
            for target in ("v1","v3"):
                self.assertEqual(self.command("run","--target="+target,stdin=b"123\n123\n123\n").stdout,
                                 b"7 8 -1 {123: 7}\n")
                self.assertGreaterEqual(self.command("lower","--target="+target).stdout.count(
                    b"borrowed native table arguments (one pointer)"),4)
                asm=self.command("build","--asm","--no-cache","--target="+target).stdout
                self.assertIn(b"<rt_get_native_owned_text_table>",asm)
                for helper in (b"<rt_table_",b"<rt_copy>",b"<rt_drop>"):
                    self.assertNotIn(helper,asm)
        # A string parameter stored into a table is not a read-only lookup
        # and may not be treated as an immortal literal.
        self.source("""
noinline use(dict(str,int) d,str key) {d[key]=9;return d[key]}
d={"a":2}
print(use(d,"a"),d)
""")
        self.assertEqual(self.command("run").stdout,b"9 {a: 2}\n")
        self.assertNotIn(b"borrowed native table arguments",self.command("lower").stdout)

    def test_native_text_table_borrow_empty_columns(self):
        self.source("""
noinline lookup(dict(str,int) d) {return d[""]??-1}
noinline measure(dict(int,str) d) {return d[1].len()}
dict(str,int) a={"":7}
dict(int,str) b={1:""}
dict(str,int) e={}
print(lookup(a),lookup(e),measure(b))
""")
        self.assertEqual(self.command("run").stdout,b"7 -1 0\n")
        self.assertEqual(self.command("lower").stdout.count(b"borrowed native table arguments (one pointer)"),3)
        self.assertNotIn(b"<rt_table_",self.command("build","--asm","--no-cache").stdout)

    def test_native_flat_table_read_only_call_abi(self):
        self.source("""
noinline double get(FlatDict(float,double) d,float k) {return d[k]??-1.0}
noinline bool contains(FlatSet(int8) s,int8 k) {return k in s}
d=FlatDict(float,double)()
d[1.5]=2.5
s=FlatSet(int8)()
s.add((int8)7)
print(get(d,1.5),get(d,2.5),contains(s,(int8)7),contains(s,(int8)8),d.len(),s.len())
""")
        self.assertEqual(self.command("run").stdout,b"2.5 -1.0 true false 1 1\n")
        self.assertEqual(self.command("lower").stdout.count(b"borrowed native table arguments (one pointer)"),4)
        self.assertNotIn(b"<rt_table_",self.command("build","--asm","--no-cache").stdout)

    def test_native_table_call_does_not_assume_mutating_or_escaping_parameters(self):
        self.source("""
noinline read(dict(int,int) d) {return d[1]??0}
noinline change(dict(int,int) d) {d[1]=8;return read(d)}
d={1:2}
print(read(d),change(d),d)
""")
        self.assertEqual(self.command("run").stdout,b"2 8 {1: 2}\n")
        report=self.command("lower").stdout
        self.assertNotIn(b"borrowed native table arguments",report)
        # A cached read-only signature must not be reused after its body
        # starts mutating the table. The caller's value is unchanged.
        source='noinline f(dict(int,int) d) {return d[1]??0}\nd={1:2}\nprint(f(d),d)'
        self.source(source)
        self.assertEqual(self.command("run").stdout,b"2 {1: 2}\n")
        self.assertIn(b"borrowed native table arguments",self.command("lower").stdout)
        self.source(source.replace("return d[1]??0","d[1]=7;return d[1]??0"))
        self.assertEqual(self.command("run").stdout,b"7 {1: 2}\n")
        self.assertNotIn(b"borrowed native table arguments",self.command("lower").stdout)

    def test_native_scalar_table_call_randomized(self):
        rng=random.Random(26319)
        for trial in range(40):
            source=["generic K,V", "noinline get(dict(K,V) d,K k,V fallback) {return d[k]??fallback}",
                    "noinline count(dict(int,int) d) {return d.len()}", "dict(int,int) d={}"]
            model={}
            for _ in range(30):
                key=rng.randrange(12)
                if rng.randrange(3):
                    value=rng.randrange(-500,500)
                    source.append(f"d[{key}]={value}")
                    model[key]=value
                else:
                    source.append(f"_=d.pop({key})??0")
                    model.pop(key,None)
            source.append("for key in 0..11 {print(get(d,key,-999))}")
            source.append("print(count(d))")
            self.source("\n".join(source))
            expected="".join(f"{model.get(k,-999)}\n" for k in range(12))+f"{len(model)}\n"
            self.assertEqual(self.command("run").stdout,expected.encode())
            self.assertIn(b"borrowed native table arguments",self.command("lower").stdout)

    def test_native_table_columns_are_independently_owned_packed_lists(self):
        self.source("""
d={1:10,2:20,3:30}
d.pop(2)
d[4]=40
ks=d.keys()
vs=d.values()
ks[0]=7
ks.append(8)
vs.append(50)
vs.reverse()
print(d,ks,vs,ks.sum(),vs.sum())
""")
        for target in ("v1","v3"):
            self.assertEqual(self.command("run","--target="+target).stdout,
                b"{1: 10, 3: 30, 4: 40} [7, 3, 4, 8] [50, 40, 30, 10] 22 130\n")
            asm=self.command("build","--asm","--no-cache","--target="+target).stdout
            self.assertIn(b"<rt_collect_unique_table>",asm)
            self.assertNotIn(b"<rt_table_",asm)
            self.assertNotIn(b"<rt_copy_packed>",asm)
            self.assertIn(b"native indexed store, statically unique owner",self.command("lower","--target="+target).stdout)
        self.output("""
dict(int,int) empty={}
print(empty,empty.keys(),empty.values())
""","{} [] []\n")

    def test_native_table_alias_has_no_additional_heap_charge(self):
        source="""
noinline show() heap(224,static) {
    a={1:2}
    b=a
    print(a,b)
}
show()
"""
        self.output(source,"{1: 2} {1: 2}\n")
        self.assertIn(b"static table alias to owner slot",self.command("lower").stdout)
        self.reject(source.replace("224,static","223,static"),"exceeds heap")

    def test_literal_order_overwrite_pop_and_reinsert(self):
        self.output("""d = {
    "red": 1, "blue": 2,
    "red": 3, "green": 4,
}
print(d, d.keys(), d.values())
d["blue"] = 99
old = d.pop("red")
d["red"] = old + 1
print(d.len(), d, d.get("gone") ?? -10, d["gone"] ?? 5)
""", "{red: 3, blue: 2, green: 4} [red, blue, green] [3, 2, 4]\n3 {blue: 99, green: 4, red: 4} -10 5\n")

    def test_empty_types_and_constructors(self):
        self.output("""dict(str,int) d = {}
set(str) s = set()
f = FlatDict(str, int)()
g = FlatSet(uint64)()
print(d, s, f, g, d.len(), s.len(), f.len(), g.len())
d["hi"] = 8
s.add("yes")
f["hi"] = 5
g.add(18446744073709551615)
print(d.get("hi"), "yes" in s, f["hi"], 18446744073709551615 in g)
d.clear()
s.clear()
print(d, s)
""", "{} set() {} set() 0 0 0 0\n8 true 5 true\n{} set()\n")

    def test_empty_bindings_infer_from_insertions(self):
        self.output("""d = {}
s = set()
f = FlatDict()
g = FlatSet()
a = []
d["a"] = 1
s.add(10)
f[7] = "ok"
g.add(22)
a.append(3)
print(d, s, f.get(7), 22 in g, a)
d2 = {}
for i in 1..3 { d2[i] = i }
print(d2)
""", "{a: 1} {10} ok true [3]\n{1: 1, 2: 2, 3: 3}\n")

    def test_membership_equality_and_set_operations(self):
        self.output("""a = {1, 2, 1, 3}
b = {2, 4}
print(3 in a, 7 not in a, 1 in b, 4 not in b)
print(a.union(b), a.intersection(b), a.difference(b))
print(a == {3,2,1}, a != b, a == b)
a.add(1)
a.remove(2)
a.discard(42)
a.add(2)
print(a, b, a.len())
d = {"a":1,"b":2}
print("a" in d, "c" not in d, d == {"b":2,"a":1}, d != {"a":2,"b":2})
""", "true true false false\n{1, 2, 3, 4} {2} {1, 3}\ntrue true false\n"
     "{1, 3, 2} {2, 4} 3\ntrue true true true\n")

    def test_update_is_ordered_and_does_not_alias(self):
        self.output("""a = {"x":1,"y":2}
b = copy(a)
a.update({"z":0,"y":3,"w":5})
a.update(a)
print(a, b)
s = {"one", "two"}
t = copy(s)
s.update({"two","three"})
print(s.join(":"), t.join(""))
""", "{x: 1, y: 3, z: 0, w: 5} {x: 1, y: 2}\none:two:three onetwo\n")

    def test_checked_lookup_and_pop_outcomes(self):
        self.output("""fallback() { print(77); return 5 }
d = {"a":1}
print(d.get("a") ?? fallback())
print(d["x"] ?? fallback())
print(d.pop("x") ?? -1, d)
match d.pop("a") { ok(v) => print(v) none => print("missing") err(e) => print(e) }
print(d)
""", "1\n77\n5\n-1 {a: 1}\n1\n{}\n")
        self.reject("""int get_x(dict(str,int) d) { return d.get("x") }
print(get_x({"x":1}))
""", "undeclared outcome")

    def test_iteration_writes_through_and_preserves_copy(self):
        self.output("""a = {"x":1, "y":2}
b = copy(a)
for k,v in a.items() {
    a[k] += 3
    print(k,v)
    v++
}
for v in a.values() { v *= 2 }
for k in a { a[k] = 1 + a[k] }
print(a, b)
print([k for k in a.keys()], [v for v in a.values()])
""", "x 4\ny 5\n{x: 11, y: 13} {x: 1, y: 2}\n[x, y] [11, 13]\n")

    def test_iteration_exit_paths(self):
        self.output("""d = {1:1,2:4,3:9,4:16}
for k,v in d.items() {
    if k == 2 { continue }
    if k == 4 { break }
    v++
}
d[5] = 25
print(d)
xs = {3,4,5}
print(every x in xs: x>2, some k in d: k==3)
""", "{1: 2, 2: 4, 3: 10, 4: 16, 5: 25}\ntrue true\n")

    def test_comprehensions_and_projection(self):
        self.output("""nums = [1,2,3,4,5]
s = {i % 3 for i in nums}
d = {i: i*i for i in nums if i % 2 == 1}
print(s, d)
print({v:k for k,v in d.items()}, [k + v for k,v in d.items()])
print({k for k,_ in d.items() if k > 1}, {i: i + 1 for i in s})
print({i:i for i in 1..0}, {i for i in 1..0})
""", "{1, 2, 0} {1: 1, 3: 9, 5: 25}\n{1: 1, 9: 3, 25: 5} [2, 12, 30]\n"
     "{3, 5} {1: 2, 2: 3, 0: 1}\n{} set()\n")

    def test_slices_and_reversed_text_are_equal_keys(self):
        self.output("""d = {"alpha":1, "beta":2}
x = "ahpla"
print(d.get(x[:]) ?? -1, d["__beta!"[2:6]] ?? -1)
d[copy("xabex"[1:-1])] = 3
print(d["abe"], d)
""", '-1 2\n3 {alpha: 1, beta: 2, abe: 3}\n')

    def test_table_insertion_requires_explicit_copy_of_string_view(self):
        for source in (
            'd={"a":1}\nd["xx"[:]]=2',
            'xs={"a"}\nxs.add("xx"[:])',
            'dict(str,int) d={"xx"[:]:1}',
            'd={"xx"[:]:1}',
            'd={"a":"a"}\nd["a"]="xx"[:]',
            'dict(str,str) d={"x":"xx"[:]}',
            'd={1:"xx"[:]}',
        ):
            with self.subTest(source=source):
                self.reject(source, "use copy(view)")
        self.output('d={"a":1}\nprint(d.get("xa"[1:]))\nd["xa"[1:]]+=2\nprint(d)',
                    "1\n{a: 3}\n")
        self.output('d={copy("xa"[1:]):copy("xy"[1:])}\nprint(d)', "{a: y}\n")

    def test_text_encodings_and_nested_values(self):
        self.output("""dict(utf16,utf16) d = {"汉字":"🐾", "a":"α"}
print(d, d.get("汉字"), f"{d}", "汉字" in d)
rows = {"a":[1,2], "z":[3]}
saved = copy(rows)
row = copy(rows.get("a"))
row.append(9)
rows["a"] = row
print(rows, saved, rows.values(), rows == saved)
""", "{汉字: 🐾, a: α} 🐾 {汉字: 🐾, a: α} true\n"
     "{a: [1, 2, 9], z: [3]} {a: [1, 2], z: [3]} [[1, 2, 9], [3]] false\n")

    def test_keys_must_be_stable_and_homogeneous(self):
        for text, message in [
            ("d = {[1]: 1}", "table key"),
            ("d = {1, 2: 3}", "cannot mix"),
            ("d = {1: 2, 3}", "cannot mix"),
            ("d = {1: 2, 3: true}", "incompatible types"),
            ('d = {"a":1,2:2}', "incompatible types"),
            ("d = {}\nprint(d)", "empty table needs"),
            ("s = set()\nprint(s)", "empty table needs"),
            ("set(int) s = {}", "different types"),
            ("dict(int,int) d = set()", "different types"),
            ("a = {1,2}\na[1] = 3", "sets require add"),
            ("a = {1,2}\nprint(a[1])", "sets have no indexed values"),
            ('d = {"x": 1}\nd[1] = 3', "cannot convert"),
            ('d = {"x": 1}\nprint(d[1])', "cannot convert"),
            ("a = {1:2}\nprint(a[0,1])", "one key"),
            ("a = {1:2}\nprint(a[0:1])", "one key"),
            ("a = {1:2}\nprint(a < a)", "incompatible comparison"),
            ("a = {1:2}\nprint(a + a)", "invalid arithmetic"),
            ("a = {1,2}\nprint(a.join())", "strings"),
        ]:
            with self.subTest(text=text):
                self.reject(text, message)

    def test_iteration_guards(self):
        for code in ["d.clear()", "d.pop(k)", "d[4] = v", "d.update({4:5})", "d = {4:5}"]:
            with self.subTest(code=code):
                self.reject("d = {1:2}\nfor k,v in d.items() { " + code + "; print(k,v) }", "borrowed")
        for code in ["s.add(3)", "s.remove(k)", "s.discard(k)", "s.clear()"]:
            with self.subTest(code=code):
                self.reject("s = {1,2}\nfor k in s { " + code + "; print(k) }", "borrowed")
        self.reject('d = {"a":1}\nfor k,v in d.items() { k="b"; print(v) }', "immutable")
        self.reject('let d = {"a":1}\nfor k,v in d.items() { v++; print(k) }', "immutable")
        self.reject('d = {1:2}\nfor k,v in d { print(k,v) }', "key and a value")
        self.reject('d = {1:2}\nfor k in d.items() { print(k) }', "key and a value")

    def test_owners_moves_and_allocator_scope(self):
        self.reject('d = {1:2}\na = d\na[2] = 4\nprint(d)', "moved")
        self.reject('x = {1,2}\ny = x\ny.add(5)\nprint(x)', "moved")
        self.reject('s = {1,2}\napply (alloc = arena) { s.add(3) }\nprint(s)', "may escape")
        self.reject("d = {1:2}\napply (alloc = arena) { d[1] = 4 }\nprint(d)", "may escape")
        self.reject("d = {1:2}\nfor v in d.values() { apply (alloc = arena) { v++ } }", "may escape")
        self.reject("make() { apply (alloc = arena) { return {1:2} } }\nprint(make())", "cannot outlive")
        self.output("""apply (alloc = arena) {
    d = {k:k for k in 0..400}
    print(d.len(), d[300])
}
""", "401 300\n")

    def test_allocation_failure_is_atomic(self):
        self.output("""change(dict(int,str) table) heap(0) {
    match table.pop(2) { ok(v) => print(v) none=>print("missing") err(e)=>print(e) }
    print(table)
}
d = {1:"one",2:"two"}
change(d)
print(d)
""", "OutOfMemory\n{1: one, 2: two}\n{1: one, 2: two}\n")
        self.output("""change(dict(int,str) table) heap(0) {
    match table.update({3:"three"}) { err(e) => print(e, table) }
}
change({1:"one",2:"two"})
""", "OutOfMemory {1: one, 2: two}\n")

    def test_invariant_checks_at_mutation(self):
        head = """struct Bag { dict(str,int) data; invariant data.len()<=2 && data.len()>0 }
b = Bag({"x":1,"y":2})
"""
        for statement in ['b.data["z"] = 1', 'b.data.clear()', 'b.data.update({"y":1,"z":2})']:
            with self.subTest(statement=statement):
                self.fails(head + statement, "InvariantFailed")
        self.output(head + 'b.data["y"]++\nprint(b.data)', "{x: 1, y: 3}\n")

    def test_integer_and_floating_point_layouts(self):
        for key_type, low, high in [("int8", -128, 127), ("uint8", 0, 255),
                                    ("int16", -32768, 32767), ("uint16", 0, 65535),
                                    ("int32", -2147483648, 2147483647), ("uint32", 0, 4294967295),
                                    ("int64", -(2**63), 2**63-1), ("uint64", 0, 2**64-1)]:
            with self.subTest(key_type=key_type):
                self.output(f"""dict({key_type},{key_type}) d = {{{low}:{high},{high}:{low}}}
print(d.get({low}), d[{high}], {high} in d, {low} in d)
""", f"{high} {low} true true\n")
        self.output("""dict(float, double) d = {0.0:2.0,-0.0:3.0}
print(d.len(), d[-0.0], d.get(0.0))
s = {true:false, false:true}
print(s[true], s[false])
""", "1 3.0 3.0\nfalse true\n")

    def test_large_growth_order_and_reinsert(self):
        self.output("""dict(int,int) d = {}
for i in 0..40000 { d[i] = i }
for i in 0..40000 { if i % 2 == 0 { _ = d.pop(i) } }
for i in 0..40000 { d[i] = i }
keys = d.keys()
print(d.len(), d[20555], keys[0], keys[19999], keys[20000], keys[-1])
""", "40001 20555 1 39999 0 40000\n")

    def test_flat_types(self):
        self.output("""FlatDict(str,int) f = FlatDict()
f["first"] = 1
f["second"] = 2
f["first"] = 3
g = copy(f)
_ = g.pop("first")
print(f.len(), g.len(), f.get("first"), g.get("first") ?? -1)
s = FlatSet(int)()
for i in 1..2000 { s.add(i) }
for i in 1..1000 { s.remove(i) }
total = 0
for x in s { total += x }
print(s.len(), total)
""", "2 1 3 -1\n1000 1500500\n")

    def test_lists_in_dictionaries_preserve_the_whole_owner_chain(self):
        self.output("""d = {1: [[2,3],[4]], 2:[[5]]}
b = copy(d)
for k,v in d.items() { for row in v { row.append(k); for x in row { x++ } } }
d[1][1].extend([13,14])
d[2][0][0] *= 3
print(d,b,d[99].pop() ?? [77])
""", "{1: [[3, 4, 2], [5, 2, 13, 14]], 2: [[18, 3]]} {1: [[2, 3], [4]], 2: [[5]]} [77]\n")
        self.output("""struct Box { dict(str,list(int)) x }
b = Box({"a":[3], "b":[4]})
for k in b.x { b.x[k].append(7) }
for n in b.x["a"] { n++ }
print(b.x)
""", "{a: [4, 8], b: [4, 7]}\n")
        self.reject("""d={1:[2,3],2:[4]}
for k,v in d.items() { for cell in v { d[k] = [1]; print(cell) } }
print(d)
""", "borrowed")
        self.reject("d = {1:[1]}\nfor x in d[1] { d[1].append(x) }", "borrowed")

    def test_table_write_back_checks_original_allocator(self):
        for body in ["for x in d[1] { x++ }", "for row in d.values() { for x in row { x++ } }",
                     "for k,row in d.items() { row.append(k) }", "d[1].append(3)", "d[1][0] = 9"]:
            with self.subTest(body=body):
                self.reject("d = {1:[1]}\napply (alloc = arena) { " + body + " }\nprint(d)", "may escape")
        self.reject("""struct Bag { dict(int,list(int)) data }
b = Bag({1:[2]})
apply (alloc=arena) { for cell in b.data[1] { cell++ } }
print(b)
""", "may escape")

    def test_tainted_lookups_preserve_taint(self):
        self.source("""line = read_line(stdin)
d = {"alpha":42}
print(d.get(line[2:7]) ?? 0, line[2:7] in d, d[line[2:7]])
""")
        self.assertEqual(self.command("run", stdin=b"xxalpha\n").stdout, b"42 true 42\n")
        self.reject('d = {"a":1}\nint v = d.get(read_line(stdin)) ?? 0\nprint(v)', "tainted")
        self.reject('d = {"a":1}\nd[read_line(stdin)] = 5', "tainted")

    def test_cache_all_worker_counts_and_edits(self):
        for kind in ["dict", "FlatDict", "dict"]:
            for item in ["int", "int64", "int8"]:
                self.source(f"""{kind}(int,{item}) err panic make() {{
    {kind}(int,{item}) d = {{}}
    for k in 0..50 {{ d[k] = ({item}) k }}
    return d
}}
d = make()
print(d[40],d.len())
""")
                self.command("build", "-j4")
                binary = (self.work / "main").read_bytes()
                self.command("build", "--no-cache", "-j1")
                self.assertEqual((self.work / "main").read_bytes(), binary)
                self.assertEqual(self.command("run").stdout, b"40 51\n")

    def test_width_and_guard_follow_emitted_code(self):
        self.source('d={"x":1}\nprint(d["x"])')
        for level in (1, 2, 3, 4):
            target = f"--target=v{level}"
            asm = self.command("build", "--asm", target).stdout
            if level == 4:
                self.assertIn(b"rt_native_text_probe64:", asm)
                self.assertIn(b"zmm", asm)
                self.assertIn(b"cpuid", asm)
                self.assertNotIn(b"rt_native_text_probe32:", asm)
            elif level == 3:
                self.assertIn(b"rt_native_text_probe32:", asm)
                self.assertIn(b"vpcmpeqb", asm)
                self.assertIn(b"cpuid", asm)
            else:
                self.assertIn(b"rt_native_text_probe16:", asm)
                self.assertNotIn(b"rt_native_text_probe32:", asm)
                self.assertNotIn(b"cpuid", asm)
            if os.getenv("QS_QEMU"):
                run = subprocess.run([os.environ["QS_QEMU"], "-cpu", "qemu64", self.work / "main"],
                                     capture_output=True, timeout=5)
                if level >= 3:
                    self.assertEqual(run.returncode, 1)
                    self.assertIn(b"UnsupportedCpu", run.stderr)
                else:
                    self.assertEqual(run.returncode, 0)
                    self.assertEqual(run.stdout, b"1\n")
        self.source("dict(int,int) d = {}\nprint(d.len())")
        asm = self.command("build", "--asm").stdout
        self.assertNotIn(b"rt_probe", asm)
        self.assertNotIn(b"cpuid", asm)

    def test_first_literal_insertion_never_needs_a_probe(self):
        for value, expected in [('{"hi":1}', b"{hi: 1}\n"), ("{3}", b"{3}\n")]:
            self.source(f"d = {value}\nprint(d)")
            for level in (1, 3, 4):
                asm = self.command("build", "--asm", f"--target=v{level}").stdout
                self.assertIn(b"rt_new_unique_table:" if value == "{3}" else b"rt_new_static_text_table:", asm)
                self.assertNotIn(b"rt_probe", asm)
                self.assertNotIn(b"rt_native_probe", asm)
                self.assertNotIn(b"rt_native_text_probe", asm)
                self.assertNotIn(b"cpuid", asm)
                self.assertNotIn(b"xgetbv", asm)
                run = subprocess.run([self.work / "main"], capture_output=True, timeout=5)
                self.assertEqual(run.returncode, 0)
                self.assertEqual(run.stdout, expected)

    def test_proven_empty_calls_skip_wide_probes(self):
        self.source("""dict(int,int) d = {}
dict(int,int) other = {}
d.update(other)
print(d == other, 20 in d, d.get(8) ?? -1, d.pop(4) ?? 2)""")
        for level in (3, 4):
            asm = self.command("build", "--asm", f"--target=v{level}").stdout
            self.assertNotIn(b"rt_probe32:", asm)
            self.assertNotIn(b"rt_probe64:", asm)
            self.assertNotIn(b"rt_native_probe32:", asm)
            self.assertNotIn(b"rt_native_probe64:", asm)
            self.assertNotIn(b"cpuid", asm)
            self.assertNotIn(b"xgetbv", asm)
            result = subprocess.run([self.work / "main"], capture_output=True, timeout=5)
            self.assertEqual(result.returncode, 0)
            self.assertEqual(result.stdout, b"true false -1 2\n")

    def test_randomized_dictionary_against_reference(self):
        rng = random.Random(29726)
        for _ in range(10):
            d = {}
            out = []
            code = ["dict(int,int) d = {}"]
            for _ in range(180):
                op = rng.randrange(8)
                key = rng.randrange(-20, 21)
                n = rng.randrange(1000)
                if op < 4:
                    d[key] = n
                    code.append(f"d[{key}] = {n}")
                elif op == 4:
                    code.append(f"print(d.pop({key}) ?? -2)")
                    out.append(str(d.pop(key, -2)))
                elif op == 5:
                    code.append(f"print(d.get({key}) ?? -1)")
                    out.append(str(d.get(key, -1)))
                elif op == 6:
                    code.append(f"print({key} in d)")
                    out.append(str(key in d).lower())
                else:
                    code.append(f"d.update({{{key}:{n},{key+2}:{n-1}}})")
                    d.update({key: n, key+2: n-1})
            code.append("print(d)")
            out.append(str(d))
            self.output("\n".join(code), "\n".join(out) + "\n")
