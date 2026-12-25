// TARGETS: x86-64
// EXPECT: parse: effects(alloc)
// EXPECT: total: effects(alloc, panic, thread.spawn)
#from <sched> import Scheduler
#import <thread>

// A task or a thread hands its caller the exact failure, not a message about it.
struct Rejected {
    int row
    str why
}
struct Corrupt {
    long offset
    list(int) seen
}

noinline int err(Rejected | Corrupt | OutOfMemory) parse(str line, int row) {
    if line.len() == 0 {
        return err(Rejected(row, "empty line"))
    }
    if line[0] == '#' {
        return err(Corrupt((long) row * 80, [row, line.len()]))
    }
    return line.len()
}

describe(str line, int row) {
    apply (sched = Scheduler(threads = 2)) {
        task = spawn parse(line, row)
        match await task {
            ok(n) => print(line, n)
            err(Rejected r) => print("row", r.row, "rejected:", r.why)
            err(Corrupt c) => print("corrupt at", c.offset, c.seen)
            err(e) => print(e)
        }
    }
}

// A scheduler waits for its tasks, so a failure that nobody awaited still arrives.
int err panic total(list(str) lines) {
    int sum = 0
    apply (sched = Scheduler(threads = 3)) {
        for row in 0..lines.len() - 1 {
            spawn parse(lines[row], row)
            sum += lines[row].len()
        }
    }
    return sum
}

describe("alpha", 0)
describe("", 1)
describe("#beta", 2)

worker = thread.start(parse, "", 7)
match thread.join(worker) {
    ok(n) => print(n)
    err(Rejected r) => print("thread", r.row, r.why)
    err(Corrupt c) => print("corrupt at", c.offset, c.seen)
    err(e) => print(e)
}

for lines in [["one", "two"], ["one", "", "#"]] {
    match total(lines) {
        ok(n) => print("total", n)
        err(Rejected r) => print("total stopped at row", r.row)
        err(Corrupt c) => print("corrupt at", c.offset, c.seen)
        err(e) => print(e)
        panic(p) => print(p)
    }
}
