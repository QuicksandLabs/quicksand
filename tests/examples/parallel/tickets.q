// TARGETS: x86-64
// EXPECT: reserve: waitfree, effects(thread.atomic), no alloc
// CHECK-FN: reserve
// CHECK-NOT: {{call|cmpxchg}}
// CHECK x86-64: lock xadd
// CHECK-NOT: {{call|cmpxchg}}
atomic wrap int tickets = 100

waitfree reserve(atomic wrap int *counter) {
    return counter->fetch_add(1)
}

first = reserve(&tickets)
last = reserve(&tickets)
print(first, last, tickets.load())

test "separate queues" {
    atomic wrap int local
    assert reserve(&local) == 0
    assert reserve(&local) == 1
}
