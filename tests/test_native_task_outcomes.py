from test_native_thread_outcomes import OutcomeCase, NativeThreadOutcomes


class NativeTaskOutcomes(OutcomeCase):
    worker = NativeThreadOutcomes.worker.replace("#import <thread>", "#from <sched> import Scheduler")

    def test_scheduler_end_reports_abandoned_failures_in_spawn_order(self):
        self.source(self.worker + """struct Mine { int k }
int err panic pair(int a, int b, int c) {
    apply (sched=Scheduler(threads=2)) {
        spawn work(a)
        spawn work(b)
        if c > 0 { return err(Mine(c)) }
    }
    return 5
}
n = read_int(stdin)
print(pair(floordiv(n, 100), floordiv(n, 10) % 10, n % 10))
""")
        def report(stdin, *lines):
            self.uncaught(stdin, "".join(line + "\n" for line in lines))
        halt = "panic at line 5: Halt {why=halt 9, n=9}"
        self.outputs({0: "5\n"})
        report(300, "err at line 6: Bad {text=value 3, n=3}")
        report(40, "err at line 6: Bad {text=value 4, n=4}")
        report(340, "err at line 6: Bad {text=value 3, n=3}", "secondary err at line 6: Bad {text=value 4, n=4}")
        report(900, halt)
        report(940, halt, "secondary err at line 6: Bad {text=value 4, n=4}")
        report(490, halt, "secondary err at line 6: Bad {text=value 4, n=4}")
        report(990, halt, "secondary panic at line 5: Halt {why=halt 9, n=9}")
        report(7, "err at line 14: Mine {k=7}")
        report(47, "err at line 14: Mine {k=7}", "secondary err at line 6: Bad {text=value 4, n=4}")
        report(347, "err at line 14: Mine {k=7}", "secondary err at line 6: Bad {text=value 3, n=3}", "additional cleanup failures")
        report(97, halt, "secondary err at line 14: Mine {k=7}")
        report(397, halt, "secondary err at line 14: Mine {k=7}", "additional cleanup failures")
        self.identical_builds()
