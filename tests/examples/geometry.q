// TARGETS: x86-64 aarch64 riscv64
// EXPECT: Point.dot: no alloc, no bounds check
// EXPECT: split: no alloc, effects(panic)
dataclass Point {
    int x
    int y

    int panic dot(Point other) {
        return this.x * other.x + this.y * other.y
    }
}

dataclass Segment {
    Point start
    Point end

    Point panic delta() {
        return Point(this.end.x - this.start.x, this.end.y - this.start.y)
    }

    int panic length_squared() {
        vector = this.delta()
        return vector.dot(vector)
    }
}

(Point, Point) panic split(Segment line) {
    d = line.delta()
    center = Point(line.start.x + floordiv(d.x, 2), line.start.y + floordiv(d.y, 2))
    return center, line.end
}

line = Segment(Point(8, 9), Point(5, 13))
mid, end = split(line)
print(line.length_squared(), mid, end)

test "negative odd displacement" {
    segment = Segment(Point(0, 0), Point(-5, -1))
    assert split(segment).0 == Point(-3, -1)
}

test "overflow is catchable" {
    match Point(50000, 1).dot(Point(50000, 1)) {
        ok(_) => assert false
        panic(IntegerOverflow _) => return
    }
}
