// TARGETS: x86-64 aarch64 riscv64
// EXPECT: main: no alloc

class Scheduler {
    ready = []
    list(int) ready_ids = []
    list(int) ready_values = []
    joiners = []
    list(int) joiner_targets = []
    list(int) joiner_ids = []
    list(int) done = []
    list(int) results = []
    int running = 0
    bool paused = false
    queue(k, int id, int value) {
        ready.append(k)
        ready_ids.append(id)
        ready_values.append(value)
    }
    finish(int id, int value) {
        done[id] = 1
        results[id] = value
        waiting = joiners.len()
        while waiting > 0 {
            j = joiners.pop(0)
            target = joiner_targets.pop(0)
            who = joiner_ids.pop(0)
            if target == id { queue(j, who, value) } else {
                joiners.append(j)
                joiner_targets.append(target)
                joiner_ids.append(who)
            }
            waiting -= 1
        }
    }
    handle {
        Spawn(task), k => {
            id = done.len()
            done.append(0)
            results.append(0)
            queue(task, id, 0)
            k(id)
        }
        Yield(), k => {
            paused = true
            queue(k, running, 0)
        }
        Join(int id), k => {
            paused = true
            if done[id] == 1 { queue(k, running, results[id]) } else {
                joiners.append(k)
                joiner_targets.append(id)
                joiner_ids.append(running)
            }
        }
        Run(), k => {
            while ready.len() > 0 {
                running = ready_ids.pop(0)
                value = ready_values.pop(0)
                paused = false
                result = ready.pop(0)(value)
                if !paused { finish(running, result) }
            }
            k()
        }
        Result(int id), k => k(results[id])
    }
}

square(int x) {
    perform Yield()
    return x * x
}

sum_of_squares(int n) {
    a = spawn square(n)
    b = spawn square(n + 1)
    print(n)
    return await a + await b
}

apply (s = Scheduler()) {
    t = spawn sum_of_squares(3)
    u = spawn sum_of_squares(10)
    perform Run()
    print(perform Result(t), perform Result(u))
}
