import random
import subprocess

from example_runner import emulator
from support import CompilerCase


def gen(seed):
    rnd = random.Random(seed)
    njobs = rnd.randint(1, 4)
    jobs = []
    for i in range(njobs):
        body = []
        def stmts(depth, budget):
            out = []
            for _ in range(rnd.randint(1, 4)):
                if budget[0] <= 0: break
                budget[0] -= 1
                c = rnd.random()
                if c < 0.25: out.append(("print",))
                elif c < 0.45: out.append(("pause",))
                elif c < 0.6: out.append(("update", rnd.randint(1, 9)))
                elif c < 0.7 and depth < 2: out.append(("loop", rnd.randint(1, 3), stmts(depth + 1, budget)))
                elif c < 0.8 and depth < 2: out.append(("if", rnd.randint(0, 9), stmts(depth + 1, budget), stmts(depth + 1, budget)))
                elif c < 0.85: out.append(("helper",))
                elif c < 0.93: out.append(("ask", rnd.randint(1, 5)))
                elif i > 0: out.append(("spawn", rnd.randrange(i), rnd.randint(0, 5)))
                else: out.append(("print",))
            return out
        jobs.append(stmts(0, [12]))
    starts = [(rnd.randrange(njobs), rnd.randint(0, 20)) for _ in range(rnd.randint(1, 4))]
    return jobs, starts

def render(jobs, starts):
    lines = ["class Sched {", "    ready = []", "    list(int) answers = []", "    handle {",
             "        Spawn(t), k => {", "            ready.append(t)", "            answers.append(0)", "            k()", "        }",
             "        Pause(), k => {", "            ready.append(k)", "            answers.append(0)", "        }",
             "        Ask(int q), k => {", "            ready.append(k)", "            answers.append(q * 7 % 23)", "        }",
             "        Run(), k => {", "            while ready.len() > 0 {", "                a = answers.pop(0)", "                ready.pop(0)(a)", "            }", "            k()", "        }",
             "    }", "}",
             "helper(int v) {", "    perform Pause()", "    return v + 1", "}"]
    for i, body in enumerate(jobs):
        lines.append(f"job{i}(int x) {{")
        lines.append("    mut v = x")
        counter = [0]
        def emit(stmts, indent):
            for s in stmts:
                pad = "    " * indent
                if s[0] == "print": lines.append(f"{pad}print({i}, v)")
                elif s[0] == "pause": lines.append(f"{pad}perform Pause()")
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
                elif s[0] == "helper": lines.append(f"{pad}v = helper(v) + 0")
                elif s[0] == "ask": lines.append(f"{pad}v = (v * {s[1]} + perform Ask(v)) % 1000")
                elif s[0] == "spawn": lines.append(f"{pad}spawn job{s[1]}(v % 7 + {s[2]})")
        emit(body, 1)
        lines.append(f"    print({i}, \"end\", v)")
        lines.append("}")
    lines.append("apply (s = Sched()) {")
    for j, x in starts: lines.append(f"    spawn job{j}({x})")
    lines.append("    perform Run()")
    lines.append("}")
    return "\n".join(lines) + "\n"

def simulate(jobs, starts):
    out = []
    ready = []
    def run_job(i, x):
        state = {"v": x}
        def ex(stmts):
            for s in stmts:
                if s[0] == "print": out.append(f"{i} {state['v']}")
                elif s[0] == "pause": yield
                elif s[0] == "update": state["v"] = (state["v"] * 3 + s[1]) % 1000
                elif s[0] == "loop":
                    for _ in range(s[1]): yield from ex(s[2])
                elif s[0] == "if":
                    yield from ex(s[2] if state["v"] % 10 < s[1] else s[3])
                elif s[0] == "helper":
                    yield
                    state["v"] = state["v"] + 1
                elif s[0] == "ask":
                    before = state["v"] * s[1]
                    yield
                    state["v"] = (before + state["v"] * 7 % 23) % 1000
                elif s[0] == "spawn":
                    ready.append(run_job(s[1], state["v"] % 7 + s[2]))
        yield from ex(jobs[i])
        out.append(f"{i} end {state['v']}")
    for j, x in starts: ready.append(run_job(j, x))
    while ready:
        g = ready.pop(0)
        try:
            next(g)
            ready.append(g)
        except StopIteration:
            pass
    return "\n".join(out) + ("\n" if out else "")


class ContinuationModel(CompilerCase):
    def test_random_schedulers_match_a_model(self):
        for seed in range(20):
            jobs, starts = gen(seed)
            expected = simulate(jobs, starts).encode()
            self.source(render(jobs, starts))
            with self.subTest(seed=seed):
                self.assertEqual(self.command("run").stdout, expected)
        for seed in (3, 11):
            jobs, starts = gen(seed)
            self.source(render(jobs, starts))
            for target, arch in (("armv8.2-a", "aarch64"), ("rv64gc", "riscv64")):
                with self.subTest(seed=seed, target=target):
                    self.command("build", "--target=" + target)
                    qemu = emulator(arch)
                    if qemu:
                        result = subprocess.run([qemu, self.work / "main"], cwd=self.work, capture_output=True, timeout=10)
                        self.assertEqual(result.stdout, simulate(jobs, starts).encode())
