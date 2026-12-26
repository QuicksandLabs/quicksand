import random
import subprocess

from example_runner import emulator
from support import CompilerCase

SCHED = """class Sched {
    ready = []
    handle {
        Spawn(t), k => {
            ready.append(t)
            k()
        }
        Pause(), k => { ready.append(k) }
        Run(), k => {
            while ready.len() > 0 { ready.pop(0)() }
            k()
        }
    }
}
"""


def gen(seed):
    rnd = random.Random(seed)
    handlers = rnd.randint(2, 12)
    njobs = rnd.randint(1, 4)

    def statement(depth, job, budget):
        c = rnd.random()
        if c < 0.25: return ("pause",)
        if c < 0.5: return ("log", rnd.randint(0, 9))
        if c < 0.6: return ("print", rnd.randint(0, 9))
        if c < 0.75 and job + 1 < njobs and budget[0] > 0:
            budget[0] -= 1
            return ("spawn", rnd.randint(job + 1, njobs - 1), rnd.randint(0, 9), rnd.randrange(4))
        if c < 0.9 and depth < 2:
            return ("apply", rnd.randrange(handlers), [statement(depth + 1, job, budget) for _ in range(rnd.randint(1, 3))])
        return ("pause",)

    jobs = []
    for job in range(njobs):
        budget = [2]
        jobs.append([statement(0, job, budget) for _ in range(rnd.randint(1, 5))])
    batches = [(rnd.randrange(handlers), rnd.randint(0, njobs - 1), rnd.randint(0, 9), rnd.random() < 0.5)
               for _ in range(rnd.randint(1, 4))]
    return handlers, jobs, batches


def render(handlers, jobs, batches):
    lines = [f"class H{i} {{ handle {{ Log(int v), k => {{ print(\"h{i}\", v); k() }} }} }}" for i in range(handlers)]

    aliases = [0]

    def body(statements, job, indent):
        out = []
        for s in statements:
            pad = "    " * indent
            if s[0] == "pause": out.append(pad + "perform Pause()")
            elif s[0] == "log": out.append(pad + f"perform Log(x * 10 + {s[1]})")
            elif s[0] == "print": out.append(pad + f"print(\"j{job}\", x, {s[1]})")
            elif s[0] == "spawn" and s[3] == 0: out.append(pad + f"spawn job{s[1]}(x + {s[2]})")
            elif s[0] == "spawn" and s[3] == 1: out.append(pad + f"launch(job{s[1]}, x + {s[2]})")
            elif s[0] == "spawn" and s[3] == 3:
                aliases[0] += 1
                out.append(pad + f"h{aliases[0]} = (int y) {{ spawn job{s[1]}(y + x) }}")
                out.append(pad + f"spawn h{aliases[0]}({s[2]})")
            elif s[0] == "spawn":
                aliases[0] += 1
                out.append(pad + f"g{aliases[0]} = job{s[1]}")
                out.append(pad + f"spawn g{aliases[0]}(x + {s[2]})")
            else:
                out.append(pad + f"apply (a{indent} = H{s[1]}()) {{")
                out += body(s[2], job, indent + 1)
                out.append(pad + "}")
        return out

    for job, statements in enumerate(jobs):
        lines.append(f"job{job}(int x) {{")
        lines += body(statements, job, 1)
        lines.append("}")
    lines += ["launch(f, int x) {", "    spawn f(x)", "}"]
    lines += ["batch(int x) {", "    apply (s = Sched()) {"]
    for b, (_, job, x, hop) in enumerate(batches):
        if hop:
            lines += [f"        if x == {b} {{", f"            h = (int y) {{ spawn job{job}(y + x) }}",
                      f"            spawn h({x - b})", "        }"]
        else: lines.append(f"        if x == {b} {{ spawn job{job}({x}) }}")
    lines += ["        perform Run()", "    }", "}"]
    lines += [f"apply (h = H{h}()) {{ batch({b}) }}" for b, (h, _, _, _) in enumerate(batches)]
    return SCHED + "\n".join(lines) + "\n"


def simulate(handlers, jobs, batches):
    out = []

    def task(job, x, handler):
        def run(statements, handler):
            for s in statements:
                if s[0] == "pause": yield ("pause",)
                elif s[0] == "log": out.append(f"h{handler} {x * 10 + s[1]}")
                elif s[0] == "print": out.append(f"j{job} {x} {s[1]}")
                elif s[0] == "spawn" and s[3] == 3: yield ("hop", s[1], x + s[2], handler)
                elif s[0] == "spawn": yield ("spawn", s[1], x + s[2], handler)
                else: yield from run(s[2], s[1])
        return run(jobs[job], handler)

    for handler, job, x, hop in batches:
        if hop:
            def first(job=job, x=x, handler=handler):
                yield ("spawn", job, x, handler)
            ready = [first()]
        else: ready = [task(job, x, handler)]
        while ready:
            t = ready.pop(0)
            for event in t:
                if event[0] == "pause":
                    ready.append(t)
                    break
                if event[0] == "hop":
                    def hop(job=event[1], x=event[2], handler=event[3]):
                        yield ("spawn", job, x, handler)
                    ready.append(hop())
                else: ready.append(task(event[1], event[2], event[3]))
    return "".join(line + "\n" for line in out)


class HandlerSetModel(CompilerCase):
    def test_random_tasks_under_many_handlers_match_a_model(self):
        for seed in range(20):
            program = gen(seed)
            self.source(render(*program))
            with self.subTest(seed=seed):
                self.assertEqual(self.command("run").stdout, simulate(*program).encode())
        for seed in (3, 11):
            program = gen(seed)
            self.source(render(*program))
            for target, arch in (("armv8.2-a", "aarch64"), ("rv64gc", "riscv64")):
                with self.subTest(seed=seed, target=target):
                    self.command("build", "--target=" + target)
                    qemu = emulator(arch)
                    if qemu:
                        result = subprocess.run([qemu, self.work / "main"], cwd=self.work, capture_output=True, timeout=10)
                        self.assertEqual(result.stdout, simulate(*program).encode())
