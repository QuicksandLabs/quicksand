// TARGETS: x86-64 aarch64 riscv64
// EXPECT: retry_delay: no alloc

class FakeClock {
    int now
    handle {
        Now(), k => k(now)
        Sleep(ms), k => {
            now += ms
            k()
        }
    }
}

int panic(IntegerOverflow) retry_delay(int attempts) {
    let int start = perform Now()
    mut wait = 10
    for _ in 1..attempts {
        perform Sleep(wait)
        wait *= 2
    }
    return perform Now() - start
}

apply (clock = FakeClock(1000)) {
    print(retry_delay(3))
    print(perform Now())
}
apply (clock = FakeClock(0)) {
    print(retry_delay(1), perform Now())
}
