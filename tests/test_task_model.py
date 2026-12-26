import inspect
import random
import subprocess

from example_runner import emulator
from support import CompilerCase

SCHED = """dataclass Pt {
    int a
    int b
}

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
        Pause(), k => {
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
    }
}

class Console { handle { Log(int n), k => { print("console", n); k() } } }
class Audit { handle { Log(int n), k => { print("audit", n); k() } } }

int panic deep(int n) recursion(5) {
    if n == 0 { return 0 }
    perform Pause()
    below = deep(n - 1)
    return n + below
}

Pt panic shift(Pt p) {
    perform Pause()
    return Pt(p.b, (p.a + p.b) % 97)
}
"""

def gen(seed):
    rnd = random.Random(seed)
    njobs = rnd.randint(1, 4)
    jobs = []
    for i in range(njobs):
        def stmts(depth, budget):
            out = []
            for _ in range(rnd.randint(1, 4)):
                if budget[0] <= 0: break
                budget[0] -= 1
                c = rnd.random()
                if c < 0.2: out.append(("print",))
                elif c < 0.35: out.append(("yield",))
                elif c < 0.47: out.append(("update", rnd.randint(1, 9)))
                elif c < 0.55 and depth < 2: out.append(("loop", rnd.randint(1, 3), stmts(depth + 1, budget)))
                elif c < 0.63 and depth < 2: out.append(("if", rnd.randint(0, 9), stmts(depth + 1, budget), stmts(depth + 1, budget)))
                elif c < 0.66: out.append(("log",))
                elif c < 0.7: out.append(("deep", rnd.randint(0, 4)))
                elif c < 0.78: out.append(("rec", rnd.randint(1, 9)))
                elif c < 0.9 and i > 0 and depth == 0: out.append(("spawn", rnd.randrange(i), rnd.randint(0, 5)))
                elif depth == 0: out.append(("await",))
                else: out.append(("print",))
            return out
        jobs.append(stmts(0, [10]))
    starts = [(rnd.randrange(njobs), rnd.randint(0, 20), rnd.random() < 0.4, rnd.random() < 0.3) for _ in range(rnd.randint(1, 5))]
    return jobs, starts

def render(jobs, starts):
    lines = SCHED.split("\n")
    for i, body in enumerate(jobs):
        lines.append(f"job{i}(int x) {{")
        lines.append("    mut v = x")
        lines.append("    mut p = Pt(x % 13, 3)")
        counter = [0]
        tasks = []
        def emit(stmts, indent):
            for s in stmts:
                pad = "    " * indent
                if s[0] == "print": lines.append(f"{pad}print({i}, v, p.a, p.b)")
                elif s[0] == "log": lines.append(f"{pad}perform Log({i} * 1000 + v)")
                elif s[0] == "yield": lines.append(f"{pad}perform Pause()")
                elif s[0] == "update": lines.append(f"{pad}v = (v * 3 + {s[1]}) % 1000")
                elif s[0] == "loop":
                    counter[0] += 1
                    lines.append(f"{pad}for j{counter[0]} in 1..{s[1]} {{")
                    emit(s[2], indent + 1)
                    lines.append(f"{pad}}}")
                elif s[0] == "if":
                    lines.append(f"{pad}if v % 10 < {s[1]} {{")
                    emit(s[2], indent + 1)
                    lines.append(f"{pad}}} else {{")
                    emit(s[3], indent + 1)
                    lines.append(f"{pad}}}")
                elif s[0] == "deep": lines.append(f"{pad}v = (v + deep({s[1]})) % 1000")
                elif s[0] == "rec": lines.append(f"{pad}p = shift(Pt((p.a + v) % 97, {s[1]}))")
                elif s[0] == "spawn":
                    counter[0] += 1
                    tasks.append(counter[0])
                    lines.append(f"{pad}t{counter[0]} = spawn job{s[1]}(v % 7 + {s[2]})")
                elif s[0] == "await":
                    if tasks: lines.append(f"{pad}v = (v + await t{tasks.pop(0)}) % 1000")
                    else: lines.append(f"{pad}v = (v + 1) % 1000")
        emit(body, 1)
        lines.append(f"    print({i}, \"end\", v)")
        lines.append("    return (v + p.a) % 1000")
        lines.append("}")
    lines.append("apply (s = Scheduler()) {")
    lines.append("    apply (c = Console()) {")
    for n, (j, x, audit, run) in enumerate(starts):
        if audit: lines.append(f"        apply (a = Audit()) {{ spawn job{j}({x}) }}")
        else: lines.append(f"        spawn job{j}({x})")
        if run: lines.append("        perform Run()")
    lines.append("        perform Run()")
    lines.append("    }")
    lines.append("}")
    return "\n".join(lines) + "\n"

def simulate(jobs, starts):
    out = []
    ready, joiners, done, results = [], [], [], []
    state = {"running": 0}
    def spawn(j, x, h):
        tid = len(done)
        done.append(0); results.append(0)
        ready.append((run_job(j, x, h), tid, 0))
        return tid
    def run_job(i, x, h):
        st = {"v": x, "p": (x % 13, 3)}
        tasks = []
        def ex(stmts):
            for s in stmts:
                if s[0] == "print": out.append(f"{i} {st['v']} {st['p'][0]} {st['p'][1]}")
                elif s[0] == "log": out.append(f"{h} {i * 1000 + st['v']}")
                elif s[0] == "yield": yield ("yield",)
                elif s[0] == "update": st["v"] = (st["v"] * 3 + s[1]) % 1000
                elif s[0] == "loop":
                    for _ in range(s[1]): yield from ex(s[2])
                elif s[0] == "if":
                    yield from ex(s[2] if st["v"] % 10 < s[1] else s[3])
                elif s[0] == "deep":
                    for _ in range(s[1]): yield ("yield",)
                    st["v"] = (st["v"] + s[1] * (s[1] + 1) // 2) % 1000
                elif s[0] == "rec":
                    a = (st["p"][0] + st["v"]) % 97
                    b = s[1]
                    yield ("yield",)
                    st["p"] = (b, (a + b) % 97)
                elif s[0] == "spawn":
                    tasks.append(spawn(s[1], st["v"] % 7 + s[2], h))
                elif s[0] == "await":
                    if tasks:
                        t = tasks.pop(0)
                        got = yield ("join", t)
                        st["v"] = (st["v"] + got) % 1000
                    else: st["v"] = (st["v"] + 1) % 1000
        yield from ex(jobs[i])
        out.append(f"{i} end {st['v']}")
        return (st["v"] + st["p"][0]) % 1000
    def finish(tid, value):
        done[tid] = 1; results[tid] = value
        waiting = len(joiners)
        while waiting > 0:
            g, target, who = joiners.pop(0)
            if target == tid: ready.append((g, who, value))
            else: joiners.append((g, target, who))
            waiting -= 1
    def run_all():
      while ready:
        g, tid, value = ready.pop(0)
        state["running"] = tid
        try:
            req = next(g) if inspect.getgeneratorstate(g) == inspect.GEN_CREATED else g.send(value)
            if req[0] == "yield": ready.append((g, tid, 0))
            else:
                target = req[1]
                if done[target] == 1: ready.append((g, tid, results[target]))
                else: joiners.append((g, target, tid))
        except StopIteration as e:
            finish(tid, e.value)
    for j, x, audit, run in starts:
        spawn(j, x, "audit" if audit else "console")
        if run: run_all()
    run_all()
    return "\n".join(out) + ("\n" if out else "")

class TaskModel(CompilerCase):
    def test_random_tasks_with_results_and_handlers_match_a_model(self):
        for seed in range(15):
            jobs, starts = gen(seed)
            self.source(render(jobs, starts))
            with self.subTest(seed=seed):
                self.assertEqual(self.command("run").stdout, simulate(jobs, starts).encode())
        for seed in (2, 9):
            jobs, starts = gen(seed)
            self.source(render(jobs, starts))
            for target, arch in (("armv8.2-a", "aarch64"), ("rv64gc", "riscv64")):
                with self.subTest(seed=seed, target=target):
                    self.command("build", "--target=" + target)
                    qemu = emulator(arch)
                    if qemu:
                        result = subprocess.run([qemu, self.work / "main"], cwd=self.work, capture_output=True, timeout=10)
                        self.assertEqual(result.stdout, simulate(jobs, starts).encode())
