// TARGETS: x86-64 aarch64 riscv64
// EXPECT: lookup: no alloc

class FixedRates {
    handle {
        Rate(code), k => k(code * 3)
    }
}

class DoubledRates {
    handle {
        Rate(code), k => k(code * 6)
        Audit(amount), k => {
            print("audit", amount)
            k()
        }
    }
}

int lookup(int code) {
    return perform Rate(code) + 1
}

void err charge(int code) {
    int amount = lookup(code)
    perform Audit(amount)
}

apply (rates = DoubledRates()) {
    print(lookup(2))
    apply (fixed = FixedRates()) {
        print(lookup(2))
        charge(5)
    }
}
