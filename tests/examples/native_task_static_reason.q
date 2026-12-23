// TARGETS: x86-64
// EXPECT: literal: no alloc
noinline literal(int n) { if n < 0 { panic("static") }; return n }
noinline relay(int n) { return literal(n) }
noinline owned(int n) { if n < 0 { panic("dynamic " + str(n)) }; return n }
apply (sched = Scheduler(threads = 3)) {
    first = spawn relay(-1)
    second = spawn owned(-2)
    match await first { panic(e) => print(e) }
    match await second { panic(e) => print(e) }
}
