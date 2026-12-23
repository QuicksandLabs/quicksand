// TARGETS: x86-64
// EXPECT: at: no alloc

comptime Bounded(generic T, T low, T high) type {
    return T where low <= self && self <= high
}

type Hour = Bounded(int, 0, 23)
type Minute = Bounded(int, 0, 59)

at(Hour h, Minute m) {
    return h * 60 + m
}

later(int minutes) {
    return ((Hour) (floordiv(minutes, 60) % 24), (Minute) (minutes % 60))
}

print(at(9, 30), at(23, 59))
h, m = later(at(22, 45) + 90)
print(h, m)
