import re

from support import CompilerCase


SCHEMA = """
#import <db>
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
shop.put("stock", 18, Stock(5, false))
"""


class VolatileTransactions(CompilerCase):
    def test_success_reads_own_writes_and_has_one_commit(self):
        self.output(SCHEMA + """
cost = shop.transaction(isolation = serializable, body = tx => {
    tx.put("stock", 17, Stock(9, false))
    tx.put("stock", 18, Stock(10, true))
    tx.put("stock", 19, Stock(11, false))
    return quantity(tx, 17) + quantity(tx, 18) + quantity(tx, 19)
})
print(cost, quantity(shop, 17), quantity(shop, 18), quantity(shop, 19))
print(shop.get(Stock, 17).active, shop.get(Stock, 18).active)
""", "30 9 10 11\nfalse true\n")

    def test_propagated_absence_rolls_back_before_catch(self):
        self.output(SCHEMA + """
match shop.transaction(body=tx=>{
    tx.put("stock", 17, Stock(8, true))
    tx.put("stock", 19, Stock(55, false))
    return none
}, isolation=serializable) {
    none => print("rollback", quantity(shop, 17), quantity(shop, 19) ?? -1)
}
match shop.transaction(isolation=serializable, body=tx=>{
    tx.put("stock", 17, Stock(8, true))
    return quantity(tx, 99)
}) {
    none => print("nested", quantity(shop, 17))
}
""", "rollback 3 -1\nnested 3\n")

    def test_error_and_panic_rollback(self):
        for outcome in ('err("bad")', 'panic("bad")'):
            with self.subTest(outcome=outcome):
                name = outcome.split("(")[0]
                self.output(SCHEMA + f"""
match shop.transaction(isolation=serializable, body=tx=>{{
    tx.put("stock",17,Stock(8, true))
    return {outcome}
}}) {{
    {name}(e) => print(e, quantity(shop, 17))
}}
""", "bad 3\n")

    def test_quota_failure_after_stage_does_not_commit(self):
        self.output(SCHEMA + """
apply (budget = Fuel(3)) {
    match shop.transaction(isolation=serializable, body=tx=>{
        tx.put("stock",17,Stock(12, false))
    }) { err(OverBudget _) => {} }
}
print(quantity(shop, 17))
""", "3\n")

    def test_caught_absence_in_body_commits(self):
        self.output(SCHEMA + """
shop.transaction(isolation=serializable, body=tx=>{
    count = quantity(tx, 99) ?? 33
    tx.put("stock",17,Stock(count, false))
})
print(quantity(shop, 17))
""", "33\n")

    def test_growing_and_replacing_typed_rows(self):
        self.output("""
#from <db> import memory
dataclass Row { int id; int64 product; bool positive; double ratio }
shop = memory()
for i in 0..2047 {
    key = (i * 301) % 2048 - 1024
    shop.put("rows", key, Row(key, (int64)key * 5000000, key > 0, (double)key / 2))
}
for key in -1024..1023 {
    row = shop.get(Row, key)
    assert row.id == key
    assert row.product == (int64)key * 5000000
    assert row.positive == (key > 0)
    assert row.ratio == (double)key / 2
}
print("ok")
""", "ok\n")

    def test_irreversible_effects_rejected_transitively(self):
        for op, effect in [('print("side effect")', "io.write"), ("rand()", "rand"), ("read_line(stdin)", "io.read")]:
            with self.subTest(effect=effect):
                self.reject(SCHEMA + f"""
side() {{ {op} }}
shop.transaction(isolation=serializable, body=tx=>{{
    tx.put("stock", 1, Stock(1, false))
    side()
}})
""", f"irreversible effect '{effect}'")

    def test_database_writes_cannot_transfer_scoped_storage(self):
        helpers = """
write(store) { store.put("stock", 17, Stock(8, false)) }
forward(store) { write(store) }
transact(store) {
    store.transaction(isolation=serializable, body=tx=>{ write(tx) })
}
"""
        for body in [
            'alias = shop; alias.put("stock", 17, Stock(1, false))',
            "forward(shop)",
            "alias = shop; forward(alias)",
            "transact(shop)",
            "apply (alloc = lwmalloc) { forward(shop) }",
        ]:
            with self.subTest(body=body):
                self.reject(SCHEMA + helpers + "apply (alloc = arena) { " + body + " }", "may escape")
        self.reject(SCHEMA + helpers + """
shop.transaction(isolation=serializable, body=tx=>{
    apply (alloc = pool(4KiB)) { forward(tx) }
})
""", "may escape")

    def test_reads_and_local_writes_with_nested_allocators(self):
        self.output(SCHEMA + """
insert(store) { store.put("stock", 17, Stock(23, true)) }
read_and_create(store) {
    local = db.memory()
    insert(local)
    return quantity(local, 17) + quantity(store, 17)
}
apply (alloc = arena) {
    print(read_and_create(shop))
    apply (alloc = pool(8KiB)) {
        another = db.memory()
        insert(another)
        another.transaction(isolation=serializable, body=tx=>{ insert(tx) })
        print(read_and_create(another))
    }
}
print(quantity(shop, 17))
""", "26\n46\n3\n")

    def test_linear_boundary_and_closed_schema(self):
        for statement, error in [
            ("print(shop)", "opaque capability"),
            ("_ = shop.secret", "opaque capability"),
            ("_ = copy(shop)", "opaque capability"),
            ("_ = shop == shop", "opaque capabilities"),
            ("_ = (shop, 1)", "scoped capability"),
            ("shop.transaction(isolation=serializable, body=tx=>{ return tx })", "cannot escape"),
            ("shop.transaction(isolation=serializable, body=tx=>{ print(shop) })", "undefined name"),
            ("shop.transaction(isolation=serializable, body=tx=>{ tx.commit() })", "unsupported database"),
            ("shop.transaction(body=tx=>{})", "serializable"),
            ("shop.transaction(isolation=weak, body=tx=>{})", "serializable"),
            ('shop.put("second", 1, Stock(1,true))', "multiple tables"),
            ('shop.put("stock", 1, 2)', "flat database row"),
            ('shop.put("stock", 1, (1, true))', "flat database row"),
            ('shop.put("stock", 1, int2(1, 2))', "flat database row"),
            ('shop.put("stock", 1, shop)', "flat database row"),
            ('_ = shop.get(Unknown, 2)', "flat database row"),
            ('db.open("unsupported")', "db member"),
        ]:
            with self.subTest(statement=statement):
                self.reject(SCHEMA + statement, error)


class Delegation(CompilerCase):
    def test_principal_preserves_restricted_reader_result_and_denial(self):
        self.source(SCHEMA + """
bool positive(int key) { return key > 0 }
read(store, int id) {
    return match quantity(store,id) { ok(n) => n err(Denied _) => -1 none => -2 }
}
reader = shop.only(Db.get).restrict(get=positive)
print(read(reader,-1),read(reader,17),read(reader,19))
""")
        self.assertEqual(self.command("run", "--require-algebraic-result").stdout, b"-1 3 -2\n")
        self.command("build", "--no-type-seed", "--no-cache")
        original = (self.work / "main").read_bytes()
        self.command("build", "--require-algebraic-result", "--no-cache")
        self.assertEqual(original, (self.work / "main").read_bytes())

    def test_restrictions_are_immutable_intersections(self):
        self.output(SCHEMA + """
bool positive(int key) { return key > 0 }
bool low(int key) { return key < 18 }
bool high(int key) { return key > 17 }
read(store, int id) {
    return match quantity(store,id) { ok(n) => n err(Denied _) => -1 none => -2 }
}
base = shop.only(Db.get).only(Db.get).restrict(get=positive)
lower = base.restrict(get=low).only(Db.get)
upper = base.restrict(get=high)
neither = lower.restrict(get=high).restrict(get=positive)
print(read(base, -1), read(base, 17), read(base, 18), read(base, 19))
print(read(lower, -1), read(lower, 17), read(lower, 18))
print(read(upper, 17), read(upper, 18))
print(read(neither, 17), read(neither, 18))
apply (authority = lower) {
    print(read(shop, 17), read(shop, 18), read(upper, 17), read(upper, 18))
    apply (authority = shop) { print(read(shop, -1), read(shop, 18)) }
}
print(read(shop, 17), read(shop, 18))
""", "-1 3 5 -2\n-1 3 -1\n-1 5\n-1 -1\n3 -1 -1 -1\n-1 -1\n3 5\n")
        report = self.command("stack").stdout
        quantity = re.search(rb"quantity: frame (\d+) bytes, peak (\d+) bytes", report)
        predicate = re.search(rb"positive: frame (\d+) bytes", report)
        self.assertIsNotNone(quantity)
        self.assertIsNotNone(predicate)
        self.assertGreaterEqual(int(quantity[2]), int(quantity[1]) + int(predicate[1]))


    def test_failed_composition_preserves_original(self):
        self.output(SCHEMA + """
bool first(int id) { return id == 17 }
bool second(int id) { return id == 18 }
limited(store) heap(0) {
    base = store.only(Db.get).restrict(get=first)
    match base.restrict(get=second) {
        err(OutOfMemory _) => return quantity(base, 17)
    }
    return -1
}
print(limited(shop), quantity(shop, 18))
""", "3 5\n")

    def test_derived_authority_unwind(self):
        self.output(SCHEMA + """
bool first(int id) { return id == 17 }
bool positive(int id) { return id > 0 }
deny(store) {
    apply (authority=store.only(Db.get).restrict(get=first).restrict(get=positive)) {
        return quantity(store, 18)
    }
}
for i in 1..1000 {
    match deny(shop) {
        ok(_) => panic("grant widened")
        err(Denied _) => assert quantity(shop, 18) == 5
    }
}
print("ok")
""", "ok\n")

    def test_same_code_different_key_grants_and_broad_helper(self):
        self.output(SCHEMA + """
bool allow_first(int id) { return id == 17 }
bool allow_second(int id) { return id == 18 }
first = shop.only(Db.get).restrict(get = allow_first)
second = shop.only(Db.get).restrict(get = allow_second)
read(store, int id) {
    return match quantity(store,id) { ok(n) => n err(Denied _) => -1 none => -2 }
}
print(read(shop, 17), read(shop, 18))
apply (authority = first) {
    print(read(shop, 17), read(shop, 18), read(shop, 55))
    apply (authority = shop) { print(read(shop, 18)) }
    apply (authority = second) { print(read(shop, 17), read(shop, 18)) }
    print(read(shop, 17))
}
apply (authority = second) { print(read(shop, 17), read(shop, 18)) }
print(read(shop, 17), read(shop, 18))
""", "3 5\n3 -1 -1\n-1\n-1 -1\n3\n-1 5\n3 5\n")
        lower = self.command("lower").stdout
        self.assertEqual(lower.count(b" read("), 1)
        self.assertEqual(lower.count(b" quantity("), 1)

    def test_restriction_applies_even_without_ambient_ceiling(self):
        self.output(SCHEMA + """
bool first(int id) { return 16 < id && id < 18 }
limited = shop.only(Db.get).restrict(get = first)
print(quantity(limited, 17))
match quantity(limited, 18) { err(Denied e) => print(e) }
print(quantity(shop, 18))
""", "3\nDenied\n5\n")

    def test_no_writes_or_cross_source_reads_under_read_grant(self):
        self.output(SCHEMA + """
other = db.memory()
other.put("stock",17,Stock(8, false))
apply (authority = shop.only(Db.get)) {
    match quantity(other, 17) { err(Denied e) => print(e) }
    match shop.put("stock", 17, Stock(99, false)) { err(Denied e) => print(e) }
}
print(quantity(shop,17), quantity(other,17))
""", "Denied\nDenied\n3 8\n")

    def test_grant_restoration_after_failure(self):
        self.output(SCHEMA + """
bool first(int id) { return id == 17 }
attempt(store) {
    apply (authority = store.only(Db.get).restrict(get = first)) {
        return quantity(store, 18)
    }
}
for i in 1..3 {
    match attempt(shop) { err(Denied e) => print(e, quantity(shop,18)) }
}
""", "Denied 5\n" * 3)

    def test_no_forged_grants_or_unsafe_predicates(self):
        for statement, diagnostic in [
            ("apply (authority = 7) {}", "requires a scoped capability"),
            ("apply (authority = Stock(1,true)) {}", "requires a scoped capability"),
            ("shop.only(Db.write)", "Db.get"),
            ("shop.only(Db.get).put(1)", "not permitted"),
            ("shop.restrict(get = allowed)", "select Db.get"),
            ("shop.only(Db.get).restrict(open = allowed)", "expected restrict"),
            ("shop.only(Db.get).only(Db.put)", "expected Db.get"),
            ("a(int x) { return true }; b(int x) { return 7 }; " +
             "_ = shop.only(Db.get).restrict(get=a).restrict(get=b)", "return bool"),
            ("a(int x) { return true }; b(int x) { print(x); return true }; " +
             "_ = shop.only(Db.get).restrict(get=a).restrict(get=b)", "free of effects"),
            ("f(int x) { return x }; _ = shop.only(Db.get).restrict(get=f)", "return bool"),
            ("f(int x) { print(x); return true }; _ = shop.only(Db.get).restrict(get=f)", "free of effects"),
            ("f(int x) { return x + 1 > 0 }; _ = shop.only(Db.get).restrict(get=f)", "total"),
            ("f(int x) { while x > 0 {}; return true }; _ = shop.only(Db.get).restrict(get=f)", "finite"),
        ]:
            with self.subTest(statement=statement):
                self.reject(SCHEMA + statement, diagnostic)


ORDERS = """
#import <db>
dataclass User {
    int id
    int shop_id
    bool is_admin
}
dataclass Order {
    int id
    int shop_id
    int customer_id
    int total_cents
}
bool can_view_order(User viewer, Order row) {
    return viewer.shop_id == row.shop_id &&
           (viewer.id == row.customer_id || viewer.is_admin)
}
shop = db.memory()
shop.put("orders",17,Order(17,3,7,400))
orders = shop.protect(Order, table = "orders",
    key = Order.id,
    owner = Order.customer_id,
    tenant = Order.shop_id,
    open = can_view_order)
"""


class ProtectedRows(CompilerCase):
    def test_principal_keeps_protected_handles_opaque(self):
        self.source(ORDERS + """
lookup(store,int id) {
    match store.get(Order,id).open() { ok(_) => print("unexpected") err(Denied _) => print("denied") }
}
check(order) {
    match order.open() { ok(_) => print("unexpected") err(Denied _) => print("denied") }
}
check(orders.get(17))
check(orders.get(98))
apply(authority=orders.get(17)) { lookup(shop,17); lookup(shop,98) }
lookup(shop,17)
""")
        self.assertEqual(self.command("run", "--require-algebraic-result").stdout, b"denied\n"*5)
        self.command("build", "--no-type-seed", "--no-cache")
        original = (self.work / "main").read_bytes()
        self.command("build", "--require-algebraic-result", "--no-cache")
        self.assertEqual(original, (self.work / "main").read_bytes())
        self.source(ORDERS + "read(store,int id) { return store.get(Order,id).total_cents }\nprint(read(shop,17))")
        self.assertIn(b"opaque", self.command("check", "--require-algebraic-result", status=1).stderr)

    def test_no_ambient_server_account_or_existence_leak(self):
        self.output(ORDERS + """
lookup(store, int id) {
    match store.get(Order, id).open() {
        ok(_) => print("leak")
        err(Denied e) => print(e)
    }
}
check(order) {
    match order.open() {
        ok(_) => print("leak")
        err(Denied e) => print(e)
    }
}
order = orders.get(17)
check(order)
check(orders.get(98))
apply (authority = order) {
    lookup(shop, 17)
    lookup(shop, 98)
}
lookup(shop, 17)
""", "Denied\n" * 5)
        self.assertEqual(self.command("lower").stdout.count(b" lookup("), 1)

    def test_catalog_cannot_be_bypassed_or_unwrapped(self):
        for statement, message in [
            ("print(orders.get(17))", "opaque capability"),
            ("print(orders.get(17).total_cents)", "no public fields"),
            ("print(shop.get(Order, 17).customer_id)", "no public fields"),
            ("_ = copy(orders.get(17))", "cannot clone"),
            ("_ = (Order)orders.get(17)", "cannot convert"),
            ("_ = orders.get(17).open(User(7, 3, true))", "without arguments"),
            ("print(orders.get(17).open())", "opaque capability"),
            ("_ = orders.get(17).open().total_cents", "no public fields"),
            ("_ = orders.get(17).get(18)", "only accepts"),
            ("apply (authority = User(7,3,true)) {}", "requires a scoped capability"),
            ('shop.put("orders",17,Order(17,3,8,100))', "raw writes"),
            ('_ = shop.protect(Order)', "cannot replace"),
            ('_ = orders.protect(Order)', "not permitted"),
        ]:
            with self.subTest(statement=statement):
                self.reject(ORDERS + statement, message)

    def test_catalog_selectors_and_policy_are_checked(self):
        for before, after, message in [
            ("key = Order.id", "key = Order.missing", "unknown field"),
            ("key = Order.id", "key = User.id", "field selector"),
            ("key = Order.id", "key = 17", "field selector"),
            ("owner = Order.customer_id", "key = Order.customer_id", "duplicate protect"),
            ("tenant = Order.shop_id,", "", "missing protect"),
            ("table = \"orders\"", "table = \"other\"", "multiple tables"),
            ("open = can_view_order", "open = true", "requires a policy"),
            ("User viewer, Order row", "User viewer, Order row, int x", "trusted principal"),
            ("return viewer.shop_id", "match print(row.id) { err(_) => {} }; return viewer.shop_id", "free of effects"),
            ("orders = shop.protect", "_ = shop.get(Order, 17); orders = shop.protect", "before any read"),
        ]:
            with self.subTest(change=after):
                self.reject(ORDERS.replace(before, after), message)

    def test_no_registration_when_keys_disagree(self):
        self.fails(ORDERS.replace("Order(17,3,7,400)", "Order(44,3,7,400)"), "Denied", "err")
