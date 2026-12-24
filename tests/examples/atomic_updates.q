// TARGETS: x86-64 aarch64 riscv64
// EXPECT: update: effects(thread.atomic), no alloc
atomic bool ready

update(int32 initial, int32 replacement) {
    atomic int32 counter = initial
    previous = counter.swap(replacement, acq_rel)
    return previous, counter.load(acquire)
}

published = ready.compare_swap(false, true, release)
before, after = update(7, 12)
print(published, ready.load(acquire), before, after)
