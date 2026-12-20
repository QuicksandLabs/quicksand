import csv
import io
import json
import random
import sqlite3

from support import CompilerCase


SAMPLE = """struct Item {
    int id
    str label
}

double_it(int n) {
    return n * 2
}

wrap_it(int n) {
    return double_it(n)
}

pick(x) {
    return x
}

test "core" {
    assert wrap_it(3) == 6
}

x = wrap_it(1073741824)
print(pick(x), pick("str"))
"""


class QueryCase(CompilerCase):
    def setUp(self):
        super().setUp()
        self.source(SAMPLE)

    def query(self, sql, *params, flags=()):
        return json.loads(self.command("query", *flags, "--format", "json", sql, *params).stdout)

    def check_sql(self, sql, rows, *params):
        actual = [list(row.values()) for row in self.query(sql, *params)]
        self.assertEqual(actual, rows, sql)

    def reject_sql(self, sql, message):
        result = self.command("query", "--format", "json", sql, status=1)
        self.assertIn(message, result.stderr.decode(), sql)
        self.assertEqual(result.stdout, b"")


class QueryFacts(QueryCase):
    def test_inventory(self):
        self.check_sql("select path, lines, bytes, length(hash) from files",
                       [["main.q", SAMPLE.count("\n"), len(SAMPLE), 64]])
        self.check_sql("select name, kind, fields, base from types", [["Item", "struct", ["id", "label"], None]])
        self.check_sql("select name, tested, generic from functions order by name", [
            ["core", False, False], ["double_it", True, False], ["main", False, False],
            ["pick", False, True], ["wrap_it", True, False]
        ])
        self.check_sql("select name, covers from tests", [["core", ["wrap_it", "double_it"]]])
        self.check_sql("select count(*), count(hits), min(observation) from coverage", [[6, 0, "unavailable"]])
        self.assertFalse((self.work / "main").exists())

    def test_calls(self):
        self.check_sql("select caller, line from calls where callee='double_it'", [["wrap_it", 11]])
        self.check_sql("select caller,callee,depth,path from calls+ where caller='main' order by depth,callee", [
            ["main", "pick", 1, ["main", "pick"]],
            ["main", "wrap_it", 1, ["main", "wrap_it"]],
            ["main", "double_it", 2, ["main", "wrap_it", "double_it"]]
        ])
        self.check_sql("select count(*) from calls* where depth=0", [[5]])
        self.check_sql("select name from functions where unsafe order by file", [])
        self.check_sql("select dep, count(*) from unsafe_blocks group by dep", [])
        self.check_sql("select name, context from coverage where kind='transition' and observation='unexplored'", [])

    def test_static_effects(self):
        self.check_sql("select effect, kind, via from effects where function='wrap_it' and effect='panic'",
                       [["panic", "transitive", "double_it"]])
        self.check_sql("select can_panic('double_it'), uses_slot('main', 'io'), uses_slot('pick', 'io')",
                       [[True, True, False]])
        self.assertIn("io.write", self.query("select effects('main') as chosen")[0]["chosen"])

    def test_inactive_branches_keep_references_without_live_routes(self):
        source = "leaf() { print(3) }\nbridge() { if false { leaf() } }\nmain() { bridge() }\n"
        self.source(source)
        self.check_sql("select callee, active from calls* where caller='main' order by depth",
                       [["main", True], ["bridge", True], ["leaf", False]])
        self.check_sql("select caller, active from calls+ where callee='leaf' order by depth",
                       [["bridge", False], ["main", False]])
        self.check_sql("select distinct active from checks where function='bridge'", [[False]])
        self.source(source.replace("false", "true"))
        self.check_sql("select distinct active from calls+", [[True]])
        self.source("""#import <db>
dataclass Item { int value }
shop = db.memory()
if false { shop.put("items", 8, Item(3)) }
""")
        self.check_sql("select kind from diagnostics", [])
        self.check_sql("select kind from db_routes", [])

    def test_inferred_text_access_in_signatures(self):
        self.source("""edit(s) { s[0] = 65; return s }
relay(s) { return edit(s) }
grow(s) { s += "!"; return s }
word = "cat"
print(relay(word), grow(word))
""")
        self.check_sql("select function, types from instances where function != 'main' order by function",
                       [["edit", ["mutable(str)"]], ["grow", ["growable(str)"]], ["relay", ["mutable(str)"]]])
        self.check_sql("select name from functions where signature like 'mutable(str) -> %' order by name",
                       [["edit"], ["relay"]])

    def test_references(self):
        self.check_sql("select source(span),type,type_of(span),type_of(span,instance) from exprs "
                       "where function='pick' order by type", [["x", "int", "int", "int"], ["x", "str", "str", "str"]])
        self.check_sql("select name, kind, type from refs where function = 'double_it' order by line, column",
                       [["n", "declaration", "int"], ["n", "reference", "int"]])
        self.check_sql("select source(span), type_of(span), type from exprs where kind='binary'",
                       [["n * 2", "int", "int"]])
        self.check_sql("select name from functions where name='double_it' and grep('return n')", [["double_it"]])
        self.check_sql("select count(*) from checks where function='double_it' and kind='IntegerOverflow'", [[1]])
        self.check_sql("select count(*) from flows where function='double_it' and kind='read'", [[1]])

    def test_shapes(self):
        self.check_sql("select name from functions where unifies(signature, 'int -> int panic') order by name",
                       [["double_it"], ["wrap_it"]])
        self.check_sql("select source(span) from exprs where kind='binary' and matches(span, '?x:int * 2')", [["n * 2"]])
        self.check_sql("select subtype_of('int8','int'), subtype_of('double','int')", [[True, False]])

    def test_imports(self):
        (self.work / "util.q").write_text("shared(int x) { return x + 1 }\n")
        self.source('#import "util.q" as util\nshared(int x) { return util.shared(x) }\nprint(shared(42))\n')
        self.check_sql("select name,file from functions where name='shared' order by file",
                       [["shared", "main.q"], ["shared", "util.q"]])
        self.check_sql("select caller_symbol,callee_symbol from calls+ where depth=2",
                       [["main.q::main", "util.q::shared"]])
        self.reject_sql("select can_panic('shared')", "ambiguous function")

    def test_closure_terminates_on_cycles(self):
        self.source("int panic down(int n) { if n > 0 { return down(n - 1) }; return n }\nprint(down(9))")
        self.check_sql("select caller,callee,depth from calls+ order by caller",
                       [["down", "down", 1], ["main", "down", 1]])
        self.check_sql("select caller,callee,depth from calls* order by caller, depth", [
            ["down", "down", 0], ["main", "main", 0], ["main", "down", 1]
        ])

    def test_query_never_runs_source(self):
        self.source('test "must not run" { panic("runtime failure") }\npanic("runtime failure")')
        self.check_sql("select name from tests", [["must not run"]])
        self.assertFalse((self.work / "main").exists())

class QueryLanguage(QueryCase):
    def test_boolean_logic(self):
        self.check_sql("select true and null, false or null, not null, false and null, true or null",
                       [[None, None, None, False, True]])
        self.check_sql("select null is null, null is not null, null is distinct from null, "
                       "null is distinct from 1, false is not distinct from false, 1<>2, 2!=2",
                       [[True, False, False, True, True, True, False]])
        self.check_sql("select 2 between 2 and 3, 1 not between 2 and 3, 1 between null and 0, "
                       "3 between null and 5, 1 in (null,1), 1 not in (null,2), 1 not in (2,3)",
                       [[True, True, False, None, True, None, True]])
        self.check_sql("select false and 1/0=1, true or 1/0=1, case when true then 2 else 1/0 end, "
                       "case 'qs' when 'go' then 1 when 'qs' then 2 end", [[False, True, 2, 2]])

    def test_numbers(self):
        self.check_sql("select 1+2*3, (1+2)*3, 3.0/2, 5/2, -5%3, -5/3, +7, 2e1-0.5",
                       [[7, 9, 1.5, 2, -2, -1, 7, 19.5]])
        self.check_sql("select coalesce(null,1,1/0), nullif(3,3), least(null,9,2), greatest(2,3), "
                       "abs(-4), round(1.25,1), round(-155,-1), '42'::int, cast('4.5' as real)",
                       [[1, None, 2, 3, 4, 1.3, -160, 42, 4.5]])
        self.check_sql("select 9007199254740993 > 9007199254740992.0, "
                       "-9223372036854775808 < -1, 9223372036854775807 < 9223372036854775808.0, "
                       "-9223372036854775808 % -1", [[True, True, True, 0]])

    def test_strings(self):
        self.check_sql("select 'quick'||'sand', lower('SAND'), upper('sand'), concat('a',null,'c',2), "
                       "length('é字🙂'), position('字' in 'é字🙂'), substr('é字🙂',2,1), "
                       "substring('é字🙂' from 2 for 2), left('é字🙂',-1), right('é字🙂',-1)",
                       [["quicksand", "sand", "SAND", "ac2", 3, 2, "字", "字🙂", "é字", "字🙂"]])
        self.check_sql("select trim('  trim  '), trim('éxé','é'), starts_with('quicksand','quick'), "
                       "replace('aaba','a','x'), split_part('a.b.c','.',-2), split_part('a.b.c','.',7), "
                       "format('%s | %I | %L | %%',21,'one','O''Hare')",
                       [["trim", "x", True, "xxbx", "b", "", "21 | \"one\" | 'O''Hare' | %"]])

    def test_like_and_regex(self):
        self.check_sql("select 'hello' like 'h%o', 'Hi' not like 'h_', 'hello' ilike 'H_l%', "
                       "'hello' similar to 'h(e|a)ll%', 'café' like 'caf_', '100%' like '100\\%'",
                       [[True, True, True, True, True, True]])
        self.check_sql("select 'abc123' ~ '^[a-z]+[0-9]{2,4}$', 'Hi' ~* '^h.', 'a' !~ '[[:digit:]]', "
                       "'ABC' !~* 'a', 'ac' ~ 'a(b|d)?c', 'aab' ~ 'a[^c]b', 'é' ~ '^.$'",
                       [[True, True, True, False, True, True, True]])
        self.check_sql("select regexp_match('abc123','([a-z]+)([0-9]+)'), "
                       "regexp_match('none','[0-9]+'), regexp_match('a','(a)(b)?'), "
                       "regexp_replace('a1 b2','([0-9])','[\\1]','g')",
                       [[["abc", "123"], None, ["a", None], "a[1] b[2]"]])
        self.check_sql("select regexp_matches('a1 b2','([a-z])([0-9])','g')", [[["a", "1"]], [["b", "2"]]])
        self.check_sql("select * from regexp_split_to_table('a,,b,c',',') as words(word)",
                       [["a"], [""], ["b"], ["c"]])
        self.check_sql("select $1 ~ '^(a+)+$'", [[False]], "a" * 4000 + "b")

    def test_arrays(self):
        self.check_sql("select 1=any(array[1,2]), 3<>all(array[1,2]), 1=any(array[null,2]), "
                       "1=any(array[]), 1=all(array[]), cardinality(array[]), array_length(array[],1), "
                       "array_length(array[1,2],1), array[1,2]||array[3]",
                       [[True, True, None, False, True, 0, None, 2, [1, 2, 3]]])
        self.check_sql("select name from types where 'label'=any(fields)", [["Item"]])
        self.check_sql("select name, unnest(parameters) from functions order by name",
                       [["double_it", "n"], ["pick", "x"], ["wrap_it", "n"]])
        self.check_sql("select name,p from functions f cross join unnest(f.parameters) params(p) order by name",
                       [["double_it", "n"], ["pick", "x"], ["wrap_it", "n"]])
        self.check_sql("select unnest(array[1,2,3]), unnest(array['a'])", [[1, "a"], [2, None], [3, None]])
        self.check_sql("select n+1 from (select array_agg(line) ns from functions where not generated) f, "
                       "unnest(ns) x(n) order by 1", [[7], [11], [15], [19]])
        self.check_sql("select unnest(array_agg(line)) from functions where not generated order by 1",
                       [[6], [10], [14], [18]])

    def test_aggregates(self):
        self.check_sql("select count(*),count(distinct caller),count(*) filter (where caller='main'),"
                       "min(line),max(line),array_agg(distinct callee),string_agg(distinct callee, ',') from calls",
                       [[5, 3, 3, 11, 23, ["double_it", "wrap_it", "pick"], "double_it,wrap_it,pick"]])
        self.check_sql("select f.name, count(c.callee) as n from functions f left join calls c on c.callee=f.name "
                       "group by f.name having count(*)>1 order by n desc, f.name", [["pick", 2], ["wrap_it", 2]])
        self.check_sql("select max(line), min(line), avg(line), sum(line), count(*) from functions where false",
                       [[None, None, None, None, 0]])
        self.check_sql("select sum(x),avg(x),count(x),array_agg(x),count(distinct x) from "
                       "unnest(array[2,null,4,2]) a(x)", [[8, 8 / 3, 3, [2, None, 4, 2], 2]])
        self.check_sql("select tested as t, count(*) from functions group by t order by t", [[False, 3], [True, 2]])
        self.check_sql("select distinct caller from calls order by caller desc limit 1 offset 1", [["main"]])

    def test_windows(self):
        self.check_sql("select x, row_number() over(order by x), rank() over(order by x), "
                       "lag(x,1,0) over(order by x),lead(x) over(order by x) "
                       "from unnest(array[3,1,1,2]) a(x) order by x,2", [
                           [1, 1, 1, 0, 1], [1, 2, 1, 1, 2], [2, 3, 3, 1, 3], [3, 4, 4, 2, None]
                       ])
        self.check_sql("select name, row_number() over(partition by tested order by name) as i "
                       "from functions order by name",
                       [["core", 1], ["double_it", 1], ["main", 2], ["pick", 3], ["wrap_it", 2]])

    def test_joins(self):
        prefix = "with a(x) as (select 1 union all select 2), b(x) as(select 2 union all select 3) "
        for kind, rows in {
            "inner": [[2, 2, 2]],
            "left": [[1, 1, None], [2, 2, 2]],
            "right outer": [[2, 2, 2], [3, None, 3]],
            "full": [[1, 1, None], [2, 2, 2], [3, None, 3]]
        }.items():
            with self.subTest(kind=kind):
                self.check_sql(prefix + "select x,a.x,b.x from a " + kind + " join b using(x) order by 1", rows)
        self.check_sql(prefix + "select * from a full outer join b using(x) order by x", [[1], [2], [3]])
        self.check_sql(prefix + "select a.x,b.x from a left join b on a.x>b.x where b.x is null order by a.x",
                       [[1, None], [2, None]])
        self.check_sql(prefix + "select count(*) from a cross join b", [[4]])
        self.check_sql("select f.name,p from functions f left join unnest(parameters) t(p) on true "
                       "where p is null order by f.name", [["core", None], ["main", None]])

    def test_set_operations(self):
        self.check_sql("select 1 union select 2 intersect select 3", [[1]])
        self.check_sql("select 1 union all select 1 except all select 1", [[1]])
        self.check_sql("select 1 union select 2 except select 1 order by 1 desc", [[2]])
        self.check_sql("select null union select null", [[None]])
        self.check_sql("select null as n union all select 2 union all select 1 order by n desc nulls last",
                       [[2], [1], [None]])
        self.check_sql("select 1 as x union all select 2.5 order by x", [[1], [2.5]])

    def test_subqueries(self):
        self.check_sql("select name from functions f where exists("
                       "select 1 from calls c where c.caller=f.name) order by 1",
                       [["core"], ["main"], ["wrap_it"]])
        self.check_sql("select name, (select count(*) from calls c where c.caller=f.name) as n "
                       "from functions f order by f.name",
                       [["core", 1], ["double_it", 0], ["main", 3], ["pick", 0], ["wrap_it", 1]])
        self.check_sql("select name from functions where name in (select caller from calls) order by 1",
                       [["core"], ["main"], ["wrap_it"]])
        self.check_sql("select 1=any(select 1 union all select 2), 3>all(select 1 union all select 2), "
                       "(select 1 where false)", [[True, True, None]])

    def test_ctes(self):
        self.check_sql("with recursive numbers(n) as(select 1 union all select n+1 from numbers where n<50) "
                       "select sum(n),avg(n),count(*) from numbers", [[1275, 25.5, 50]])
        self.check_sql("with recursive reached(fn) as (select 'main' union select callee from calls c "
                       "join reached r on c.caller=r.fn) select fn from reached order by fn",
                       [["double_it"], ["main"], ["pick"], ["wrap_it"]])
        self.check_sql("with recursive cycle(n) as (select 1 union select 1 from cycle) "
                       "select count(*) from cycle", [[1]])

    def test_parameters(self):
        self.check_sql("select name from functions where line=$1 or name=$2 order by 1 limit $3",
                       [["double_it"], ["main"]], "6", "main", "2")
        self.check_sql("select $1, $1::text, $2::int + 42", [["' or true --", "' or true --", 43]],
                       "' or true --", "1")
        self.check_sql("select name from functions where name=$1", [], "' or true --")

    def test_metadata(self):
        tables = {row["table"] for row in self.query("describe")}
        self.assertEqual(tables, {
            "files", "functions", "instances", "types", "calls", "unsafe_blocks", "diagnostics",
            "dependencies", "tests", "coverage", "refs", "exprs", "effects", "flows", "contracts",
            "checks", "service_calls", "db_routes", "cells", "fields", "bindings", "measurements", "proofs"
        })
        described = self.query("describe functions")
        self.assertIn(("signature", "text"), [(row["column"], row["type"]) for row in described])
        self.assertIn(("parameters", "array"), [(row["column"], row["type"]) for row in described])
        self.assertTrue(all(row["example"].startswith("select ") for row in described))
        plan = self.query("explain select f.name,count(*) from functions f join calls c on f.name=c.caller "
                          "where f.tested group by f.name order by 1 limit 3")
        self.assertEqual([step["operation"] for step in plan],
                         ["scan", "hash join", "filter", "aggregate", "sort", "limit", "project"])
        self.assertEqual(self.query("explain select 1/0")[-1]["operation"], "project")

    def test_output(self):
        sql = 'select $1 as "A", null as n, true as ok, 42 as i, array[1,2] as xs'
        data = 'a"b,\n\t\\é'
        self.assertEqual(self.query(sql, data), [{"A": data, "n": None, "ok": True, "i": 42, "xs": [1, 2]}])
        rendered = self.command("query", "--format", "csv", sql, data).stdout.decode()
        self.assertEqual(list(csv.reader(io.StringIO(rendered))),
                         [["A", "n", "ok", "i", "xs"], [data, "", "true", "42", "[1,2]"]])
        plain = self.command("query", "--format", "text", sql, "a\tb").stdout
        self.assertEqual(plain, b"A\tn\tok\ti\txs\na\\tb\t\\N\ttrue\t42\t[1,2]\n")
        self.assertEqual(self.query("select 1 as x,2 as x,3 as x"), [{"x": 1, "x_2": 2, "x_3": 3}])


class QueryErrors(QueryCase):
    def test_read_only(self):
        for statement in ["insert into calls values ('a','b')", "update functions set name='bad'",
                          "delete from functions", "drop table functions", "create table x(a int)",
                          "with x as(delete from functions) select * from x"]:
            with self.subTest(statement=statement):
                self.reject_sql(statement, "read-only")
        self.reject_sql("select 1; drop table functions", "unexpected input")
        self.check_sql("select count(*) from functions", [[5]])
        self.assertEqual(self.path.read_text(), SAMPLE)
        self.assertFalse((self.work / "main").exists())

    def test_names_and_types(self):
        cases = {
            "select * from funktions": "did you mean 'functions'",
            "select naem from functions": "did you mean 'name'",
            "select lenght('x')": "did you mean 'length'",
            "select * from sources": "unknown query table",
            "select * from functions+": "closure is defined only for calls",
            "select name from functions f join functions g on f.name=g.name": "ambiguous query column",
            "select 1 from functions,functions": "duplicate table alias",
            "select 1 where 3": "requires boolean",
            "select name,count(*) from functions": "must be grouped",
            "select avg(name) from functions": "requires a number",
            "select name from functions where count(*)>0": "not allowed here",
            "select sum(count(*)) from functions": "not allowed here",
            "select case when true then 1 else 'abc' end": "incompatible query types",
            "select distinct name from functions order by line": "ORDER BY",
            "select * from functions order by 1000": "invalid query column number",
            "select (select name from functions)": "multiple rows",
            "select (select name,line from functions)": "exactly one column",
            "select 1 union all select 2,3": "matching column counts",
            "select rank()": "requires an OVER clause",
            "select 2=any(array['x'])": "incompatible query types",
            "select unnest(5)": "requires array",
            "select array[1,'x']": "incompatible query types",
            "select 1::unknown": "unsupported query type",
            "select $0": "out of range",
            "select $1": "missing query parameter",
            "select 1 limit -1": "negative query LIMIT",
            "select 'unclosed": "unterminated"
        }
        for sql, message in cases.items():
            with self.subTest(sql=sql):
                self.reject_sql(sql, message)

    def test_checked_arithmetic(self):
        for expr in ["9223372036854775807+1", "-9223372036854775808-1",
                     "-9223372036854775808/-1", "abs(-9223372036854775808)", "10000000000*10000000000"]:
            self.reject_sql("select " + expr, "overflow")
        self.reject_sql("select 9223372036854775808", "out of range")
        self.reject_sql("select 1e1000", "out of range")
        self.reject_sql("select 1e300*1e300", "overflow")
        self.reject_sql("select 1/0", "division by zero")
        self.reject_sql("select 'xyz'::int", "invalid query cast")
        self.reject_sql("select 'NaN'::real", "invalid query cast")
        self.reject_sql("select 1.0%2", "remainder requires integers")
        self.reject_sql("select sum(x) from unnest(array[9223372036854775807,1]) a(x)", "aggregate overflow")

    def test_complexity_limits(self):
        self.reject_sql("select " + "(" * 120 + "1" + ")" * 120, "nesting too deep")
        self.reject_sql("select " + "1+" * 120 + "0", "too complex")
        self.reject_sql("select " + "1," * 256 + "2", "too many expressions")
        self.reject_sql("with recursive n(i) as(select 1 union all select i+1 from n) select count(*) from n",
                        "exceeded 1024")
        self.reject_sql("with recursive n(x) as(select array[array[1]] union all select array[x,x] from n) "
                        "select count(*) from n", "nested query array")
        self.reject_sql("select 'abc' ~ '('", "unclosed regular expression")
        self.reject_sql("select regexp_match('x','[z-a]')", "invalid regular expression range")
        self.reject_sql("select regexp_match('x','(x)\\1')", "backreferences")


class QueryDifferential(QueryCase):
    def test_sql_against_independent_engine(self):
        randomizer = random.Random(834219)
        names = [f"item_{i:03d}" for i in range(131)]
        randomizer.shuffle(names)
        self.source("".join(f"{name}(int n) {{ return n }}\n" for name in names) + "main() { print(1) }\n")
        connection = sqlite3.connect(":memory:")
        self.addCleanup(connection.close)
        connection.execute("create table functions(name text, line integer)")
        connection.executemany("insert into functions values (?,?)",
                               [(name, i) for i, name in enumerate(names + ["main"], 1)])
        sqls = [
            "select name,line from functions order by line",
            "select name,row_number() over(partition by line%7 order by name) from functions order by name",
            "select name,lead(line,2,0) over(order by line) from functions order by name",
            "select f.name,g.name from functions f join functions g on g.line=f.line+2 order by f.line",
            "select a.name,b.line from functions a left join functions b on a.name=b.name "
            "where a.line%5=3 order by a.line",
            "select line%7 as k,count(distinct name),min(line),max(line),sum(line),avg(line) "
            "from functions group by k having count(*)>1 order by k",
            "select name from functions where line%5=2 except select name from functions where line%3=0 order by 1",
            "select line%13 from functions intersect select line%5 from functions order by 1"
        ]
        for _ in range(16):
            modulus = randomizer.randint(2, 15)
            residue = randomizer.randrange(modulus)
            offset, count = randomizer.randrange(5), randomizer.randrange(1, 30)
            sqls.append(f"select name, line*line+{residue} from functions where line%{modulus}={residue} "
                        f"order by name desc limit {count} offset {offset}")
        for sql in sqls:
            with self.subTest(sql=sql):
                expected = [list(row) for row in connection.execute(sql)]
                self.check_sql(sql, expected)


class QueryIndexTests(QueryCase):
    def test_stale_and_current(self):
        sql = "select name,signature,hash,span,source(span) as body from functions where name='double_it'"
        first = self.query(sql)
        self.assertEqual(len(first), 1)
        self.assertEqual(first, self.query(sql, flags=("--no-update",)))
        self.source(SAMPLE.replace("n * 2", "n * 3"))
        self.assertEqual(first, self.query(sql, flags=("--no-update",)))
        fresh = self.query(sql, flags=("--no-cache",))
        self.assertEqual(first, self.query(sql, flags=("--no-update",)))
        self.assertNotEqual(fresh[0]["hash"], first[0]["hash"])
        self.assertIn("n * 3", fresh[0]["body"])
        self.assertEqual(fresh, self.query(sql))
        self.assertEqual(fresh, self.query(sql, flags=("--no-update",)))
        self.assertFalse((self.work / "main").exists())

    def test_broken_sources_keep_last_good_rows(self):
        sql = "select name,symbol,source(span) as body from functions order by symbol"
        previous = self.query(sql)
        for source, diagnostic in [(b"print(\n", "expression"), (b"\xff\xff\n", "UTF-8"),
                                   (b"print(unknown)\n", "undefined")]:
            with self.subTest(source=source):
                self.source(source)
                self.assertEqual(previous, self.query(sql))
                errors = self.query("select * from diagnostics", flags=("--no-update",))
                self.assertEqual(len(errors), 1)
                self.assertEqual(errors[0]["kind"], "error")
                self.assertEqual(errors[0]["file"], "main.q")
                self.assertIn(diagnostic, errors[0]["message"])
                self.assertEqual(previous, self.query(sql, flags=("--no-update",)))
                self.assertEqual(self.query(sql, flags=("--no-cache",)), [])
        self.source(SAMPLE)
        self.check_sql("select count(*) from diagnostics where kind='error'", [[0]])
        self.assertEqual(previous, self.query(sql, flags=("--no-update",)))

    def test_fresh_diagnostic_index(self):
        self.source(b"\xff\n")
        self.check_sql("select kind,line,column from diagnostics", [["error", 1, 1]])
        self.assertEqual(self.query("select name from functions", flags=("--no-update",)), [])
        self.source("print(42)\n")
        self.check_sql("select count(*) from diagnostics", [[0]])
        self.check_sql("select name from functions", [["main"]])

    def test_warnings(self):
        self.source("unused = 1\nprint(42)\n")
        sql = "select kind,file,line from diagnostics where message like '%unused%'"
        self.check_sql(sql, [["warning", "main.q", 1]])
        self.assertEqual(self.query(sql), self.query(sql, flags=("--no-update",)))
        self.source("used = 1\nprint(used)\n")
        self.check_sql(sql, [])

    def test_imports_invalidate_typed_data(self):
        util = self.work / "util.q"
        util.write_text("value() { return 1 }\n")
        self.source('#import "util.q" as util\nanswer() { return util.value() }\nprint(answer())\n')
        sql = "select name,result from functions where name in ('answer','value') order by name"
        previous = self.query(sql)
        self.assertEqual([row["result"] for row in previous], ["int", "int"])
        util.write_text('value() { return "ok" }\n')
        self.assertEqual(previous, self.query(sql, flags=("--no-update",)))
        self.check_sql(sql, [["answer", "str"], ["value", "str"]])
        util.write_text("value( {\n")
        self.check_sql("select kind,file from diagnostics", [["error", "util.q"]])
        self.check_sql(sql, [["answer", "str"], ["value", "str"]])

    def test_isolated_snapshots(self):
        (self.work / "other.q").write_text("other() { return 1 }\nprint(other())\n")
        self.check_sql("select name from functions where name='other'", [])
        rows = self.query("select name from functions where name='other'", flags=("--file", "other.q"))
        self.assertEqual(rows, [{"name": "other"}])
        self.assertEqual(self.query("select name from functions where name='other'", flags=("--no-update",)), [])
        generic = "select key,types from instances where function='pick' order by key"
        serial = self.query(generic, flags=("-j1", "--no-cache"))
        parallel = self.query(generic, flags=("-j4", "--no-cache"))
        self.assertEqual(serial, parallel)
        self.assertEqual(serial, self.query(generic, flags=("--no-update",)))
        self.assertEqual(len({row["key"] for row in serial}), 2)
        self.assertTrue(all(len(row["key"]) == 64 and int(row["key"], 16) for row in serial))
        self.assertNotEqual(serial, self.query(generic, flags=("--target=x86-64-v1",)))
        self.assertEqual(serial, self.query(generic, flags=("--no-update",)))

    def test_damaged_index_rebuild(self):
        sql = "select * from functions order by name"
        expected = self.query(sql)
        paths = [path for path in (self.work / "cache").rglob("*.bin") if b"QSIX" in path.read_bytes()]
        self.assertEqual(len(paths), 1)
        path = paths[0]
        good = path.read_bytes()
        damaged = bytearray(good)
        damaged[len(damaged) // 2] ^= 1
        for content in [b"", good[:64], damaged, good + b"x"]:
            path.write_bytes(content)
            error = self.command("query", "--no-update", sql, status=1)
            self.assertIn(b"no saved query index", error.stderr)
            self.assertEqual(self.query(sql), expected)
            self.assertEqual(self.query(sql, flags=("--no-update",)), expected)
        self.command("cache", "clean")
        self.command("query", "--no-update", sql, status=1)
        self.assertEqual(self.query(sql), expected)

    def test_query_entry_options(self):
        self.command("query", "--no-update", "select 1", status=1)
        self.command("query", "--no-cache", "--format", "json", "select 42")
        self.command("query", "--no-update", "select 1", status=1)
        self.command("query", "--format", "yaml", "select 1", status=1)
        self.command("query", "--format", "json", "--format", "json", "select 1", status=1)
        self.command("query", "--file", status=1)
        self.command("query", status=1)
        self.check_sql("select $1", [["--no-update"]], "--", "--no-update")


    def test_restored_trace_relocates_to_edited_tokens(self):
        program = ("triple(int n) { return n * 3 }\n"
                   "identity(int x) { return x }\n"
                   "other(int n) { v = triple(n); return identity(v) }\n"
                   "main() { print(other(2000000000)) }\n")
        self.source(program)
        self.check_sql("select can_panic('other')", [[True]])
        before = self.query("select key from instances order by key")
        edits = ["\n\n" + program.replace("n * 3", "n    *   3"), program.replace("n * 3", "n")]
        for index, text in enumerate(edits):
            with self.subTest(edit=index):
                self.source(text)
                update = self.command("query", "--timings", "--format", "json", "select key from instances order by key")
                self.assertRegex(update.stderr, rb"reused syntax [1-9]\d*\s+checked [1-9]\d*")
                if not index:
                    self.assertEqual(before, json.loads(update.stdout))
                    self.check_sql("select line,source(span) from exprs where kind='binary'", [[3, "n    *   3"]])
                else:
                    self.check_sql("select can_panic('other')", [[False]])
                for table in ["functions", "instances", "calls", "refs", "exprs", "flows", "effects", "checks"]:
                    sql = f"select *,source(span) as snippet from {table}"
                    warm = self.command("query", "--no-update", "--format", "json", sql)
                    cold = self.command("query", "--no-cache", "--format", "json", sql)
                    self.assertEqual(warm.stdout, cold.stdout, table)

    def test_call_references_are_symbols(self):
        self.check_sql("select caller,callee,column,source(span) from calls where callee='double_it'",
                       [["wrap_it", "double_it", 12, "double_it"]])
        self.check_sql("select function,name,source(span) from refs where kind='call' and function='wrap_it'",
                       [["wrap_it", "double_it", "double_it"]])
        self.check_sql("select function,name from refs where function='wrap_it' and kind='declaration'",
                       [["wrap_it", "n"]])
        self.check_sql("select name from functions where grep('return n')", [["double_it"]])
        self.check_sql("select line,source(span) from functions where generated",
                       [[22, 'x = wrap_it(1073741824)\nprint(pick(x), pick("str"))']])


    def test_generation_context_isolation(self):
        self.source("""read_file(str path) { return "live" }
config(str path) { return read_file(path) }
test "isolated" {
    mock read_file(path) { return "fake" }
    assert config("name") == "fake"
}
test "original" { assert config("name") == "live" }
apply (rand = () { return 5 }) { print(config("name"),rand()) }
""")
        self.check_sql("select generated, tested, exported from functions where name='read_file' order by generated",
                       [[False, True, True], [True, True, False]])
        self.check_sql("select name from functions where generated order by name",
                       [["main"], ["rand"], ["read_file"]])
        self.check_sql("select c.caller,f.generated from calls+ c join functions f on c.callee_symbol=f.symbol "
                       "where c.callee='read_file' order by c.caller,f.generated",
                       [["config", False], ["config", True], ["isolated", True], ["main", False], ["original", False]])
        self.check_sql("select f.generated, c.depth, c.path from calls+ c join functions f "
                       "on c.callee_symbol=f.symbol where c.caller='isolated' and c.callee='read_file'",
                       [[True, 2, ["isolated", "config", "read_file"]]])
        self.check_sql("select caller,depth,path from calls+ where callee=$1 and caller='main'",
                       [["main", 2, ["main", "config", "read_file"]]], "read_file")
        self.check_sql("select count(distinct caller_context) from calls where caller='config'", [[2]])
        self.check_sql("select count(*) from instances where function='config' and can_panic(key)", [[0]])

    def test_local_database_routes(self):
        self.source("""#import <db>
dataclass Stock {
    int quantity
    bool active
}
quantity(store, int id) {
    row = store.get(Stock, id)
    return row.quantity
}
shop = db.memory()
shop.put("stock", 17, Stock(3, true))
cost = shop.transaction(isolation = serializable, body = tx => {
    tx.put("stock", 17, Stock(9, false))
    return quantity(tx, 17)
})
print(cost, quantity(shop, 17))
""")
        self.check_sql("select kind,target,participants,path from db_routes where function='main' "
                       "and transaction is not null order by kind", [
                           ["read", "stock", 1, ["main", "body", "quantity"]],
                           ["write", "stock", 1, ["main", "body"]]
                       ])
        self.check_sql("select kind,path from db_routes where function='main' and transaction is null order by kind",
                       [["read", ["main", "quantity"]], ["write", ["main"]]])
        self.check_sql("select count(distinct owner), count(distinct instance) from db_routes where function='main'",
                       [[1, 1]])
        self.check_sql("select uses_slot('main','db.write'), uses_slot('main','db.read')", [[True, True]])
        self.source(self.path.read_text() + """
second = shop.transaction(isolation = serializable, body = tx => {
    return quantity(tx, 18)
})
print(second)
""")
        self.check_sql("select count(distinct transaction) from db_routes where function='main' and kind='read'", [[2]])
        self.assertFalse((self.work / "main").exists())
