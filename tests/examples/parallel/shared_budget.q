// TARGETS: x86-64
// EXPECT: count_to: no alloc
#from <sched> import Scheduler

count_to(int n) {
    apply (budget = Fuel(100)) {
        mut i = 0
        while i < n {
            i++
        }
        return i
    }
}

split(int n) {
    apply (budget = Fuel(80)) {
        apply (sched = Scheduler(threads = 2)) {
            let first = spawn count_to(n)
            let second = spawn count_to(n)
            return await first + await second
        }
    }
}

for n in [30, 45] {
    match split(n) {
        ok(total) => print(total)
        err(OverBudget e) => print(e)
    }
}
