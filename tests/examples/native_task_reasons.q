// TARGETS: x86-64
// EXPECT: divide: no alloc
noinline divide(int n, int d) { return floordiv(n, d) }
noinline detail(int n) { if n < 0 { panic("worker detail") }; return n }
noinline relay(int n) { return detail(n) }
apply (sched = Scheduler(threads = 3)) {
    a = spawn divide(1, 0)
    b = spawn relay(-1)
    match await a { panic(e) => print(e) }
    match await b { panic(e) => print(e) }
}
