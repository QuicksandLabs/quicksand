// TARGETS: x86-64 aarch64 riscv64
// EXPECT: spikes: no alloc

spikes(list(int) readings, int limit) {
    over = (reading - limit for reading in readings if reading > limit)
    print("first spike", over.next() ?? 0)
    for extra in over {
        print("later spike", extra)
    }
}

spikes([12, 40, 18, 55, 61], 30)
