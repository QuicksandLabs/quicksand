// TARGETS: x86-64
// EXPECT: label: no alloc
#from <sched> import Scheduler

label(int n) {
    return n * 100
}

let prefix = str(int.parse("7")) + ":"
let tag = (int n) { return prefix + str(label(n)) }
apply (sched = Scheduler(threads = 2)) {
    let first = spawn tag(1)
    let second = spawn tag(2)
    print(await first, await second)
    mut total = 0
    for i in 1..3 {
        let step = i * 10
        let bump = () { return step + 1 }
        let task = spawn bump()
        total += await task
    }
    print(total)
}
let worker = thread.start(tag, 3, name = "tagger")
print(join(worker))
