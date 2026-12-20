// TARGETS: x86-64
// EXPECT: Bike.postage: no alloc, effects(none)
// EXPECT: quote: no alloc
dyn class Carrier {
    postage(int grams) {
        return grams
    }

    str name() {
        return "standard"
    }
}

dataclass Bike extends Carrier {
    int fee

    postage(int grams) {
        return this.fee
    }

    str name() {
        return "bike"
    }
}

dataclass Air extends Carrier {
    int rate
    str company

    postage(int grams) {
        return grams * this.rate
    }

    str name() {
        return this.company
    }
}

quote(dyn Carrier carrier, int grams) {
    return carrier.name(), carrier.postage(grams) + 25
}

for weight in [40, 75] {
    print(quote(Bike(100), weight), quote(Air(3, "air"), weight))
}

test "same weight, distinct prices" {
    assert quote(Bike(100), 40).1 == 125
    assert quote(Air(3, "air"), 40).1 == 145
}
