// TARGETS: x86-64
// EXPECT: sum: no alloc
noinline sum(int a, int b) { return a+b }
noinline label(str name) { return name+"!" }
apply (sched=Scheduler(threads=3)) {
    text=spawn label("done")
    first=spawn sum(20,22)
    second=spawn sum(30,12)
    print(await first,await text,await second)
}
