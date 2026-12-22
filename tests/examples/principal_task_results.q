// TARGETS: x86-64
// EXPECT: identity: no alloc
identity(x) { return x }
int? available(bool flag) { return 7 if flag else none }
pair(int n) {
    first=spawn identity(n)
    second=spawn identity(true)
    return await first,await second
}
recover(bool flag) {
    task=spawn available(flag)
    return await task ?? 0
}
apply (sched=Scheduler()) {
    print(pair(5),recover(true),recover(false))
}
