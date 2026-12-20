import json

from support import CompilerCase


STORE = """
generic K, V
class Store {
    dict(K,V) values
    put(K key, V item) { values[key] = item }
    get(K key) { return values[key] }
}
"""


class GenericTables(CompilerCase):
    def test_independent_key_and_value_parameters(self):
        self.output("""
generic K, V
get(dict(K,V) table, K key) { return table[key] }
print(get({"a":3}, "a"), get({1:"one"}, 1), get({true:[2,4]}, true))
""", "3 one [2, 4]\n")

    def test_repeated_parameters_bind_nested_list_elements(self):
        source = """
generic T
read(dict(T,list(T)) d, T key) { return d[key] }
"""
        self.reject(source + 'print(read({1:["a"]},1))', "requires the same type")
        self.output(source + 'print(read({1:[2,3]},1), read({"s":["a"]},"s"))', "[2, 3] [a]\n")

    def test_shared_variables_and_literal_deferral(self):
        self.output("""
generic T
first(T x, dict(str,T) values) { return x, values.len() }
generic T
second(dict(T,T) values, T x) { return values.len(), x }
print(first(3,{}), second({},9))
""", "(3, 0) (0, 9)\n")

    def test_constructors_and_declared_results_materialize_real_types(self):
        self.output("""
generic T
dict(str,T) err catalog(T x) {
    m = dict(str,T)()
    m["key"] = x
    return m
}
generic T
set(T) err unique(T x) {
    m = set(T)()
    m.add(x)
    return m
}
print(catalog(8)["key"], catalog(true)["key"], 1 in unique(1), "y" in unique("x"))
""", "8 true true false\n")

    def test_generic_return_preserves_nested_list_levels(self):
        self.output("""
generic T
dict(str,T) echo(dict(str,T) input) { return input }
generic T
read(dict(str,list(T)) d) { return d["a"] }
print(echo({"a":[1,2]})["a"], read({"a":[[1],[2,3]]}))
""", "[1, 2] [[1], [2, 3]]\n")

    def test_flat_and_regular_tables_remain_distinct(self):
        self.reject("""
generic T
contains(FlatSet(T) values) { return values.len() }
print(contains({1, 2}))
""", "expected FlatSet(T), got set(int)")
        self.reject("""
generic T
contains(set(T) values) { return values.len() }
print(contains({"a":1}))
""", "expected set(T), got dict(str, int)")
        self.output("""
generic K, V
get(FlatDict(K,V) values, K key) { return values[key] }
generic T
has(FlatSet(T) values, T value) { return value in values }
FlatDict(int8,str) x = {1:"one"}
FlatSet(uint64) y = {1,2}
print(get(x,1), has(y,2))
""", "one true\n")

    def test_unsupported_table_components_are_rejected_after_substitution(self):
        self.reject("""
generic T
make(T x) { return dict(T, int)() }
print(make([1,2]).len())
""", "a table key must be a number, bool or string")
        self.reject("""
generic T
make(T x) { return dict(int,T)() }
print(make((1,2)).len())
""", "expected a number, bool, string or list")
        self.reject("""
generic T
make(dict(list(T),int) values) { return values.len() }
""", "a table key must be a number, bool or string")

    def test_deferred_field_inference_and_specialized_methods(self):
        self.output(STORE + """
s = Store({})
s.put("a", 42)
t = Store({"a":[5,7]})
t.put("b",[4])
x = Store(uint8, str)({})
x.put(2,"ok")
print(s.get("a"), t.get("a"), t.get("b"), x.get(2))
""", "42 [5, 7] [4] ok\n")

    def test_empty_set_infers_type_from_first_method_call(self):
        self.output("""
generic T
class Bag { set(T) items; put(T key) { items.add(key) } }
b = Bag(set())
b.put("a")
b.put("a")
print("a" in b.items, b.items.len())
""", "true 1\n")

    def test_row_replacement_aliases_and_projected_fields(self):
        for layout in ("aos", "soa", "aosoa(4)"):
            with self.subTest(layout=layout):
                self.output(STORE + """
LAYOUT rows = [Store({"a":"first"}), Store({"a":"next"})]
old = copy(rows)
rows[0].put("a", "changed")
rows[1] = Store({"a":"last"})
rows.append(Store({"a":"extra"}))
print(rows[0].get("a"), rows[1].get("a"), rows[2].get("a"))
print(old[0].values["a"], old[1].values["a"])
""".replace("LAYOUT", layout), "changed last extra\nfirst next\n")

    def test_owned_rows_survive_variadics_and_thread_publication(self):
        self.output(STORE + """
worker(list(Store(str,list(int))) rows) {
    rows[0].put("a", [7,8])
    return rows
}
inspect(Store(str,list(int)) ...xs) { return xs[1].get("a") }
soa rows = [Store({"a":[1]}), Store({"a":[2,3]})]
w = thread.start(worker, rows)
other = join(w)
print(rows[0].get("a"), other[0].get("a"), inspect(rows[0], rows[1]))
""", "[1] [7, 8] [2, 3]\n")

    def test_generic_table_headers_and_concrete_query_identities(self):
        self.source(STORE + """
generic K,V
read(dict(K,V) data, K k) { return data[k] }
s = Store({"a":4})
print(read(s.values,"a"), read({1:"x"},1))
""")
        def query(sql):
            return json.loads(self.command("query", "--format=json", sql).stdout)
        fields = query("select name,type from fields")
        self.assertIn({"name": "values", "type": "dict(K, V)"}, fields)
        rows = query("select types,key from instances where function='read'")
        self.assertEqual({row["types"][0] for row in rows}, {"dict(int, str)", "dict(str, int)"})
        self.assertEqual(len({row["key"] for row in rows}), 2)
