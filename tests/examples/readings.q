// TARGETS: x86-64
// EXPECT: parse_reading: no alloc, effects(none)
// EXPECT: report: no alloc
#from <stdio> import read_line, stdin

parse_reading(tainted str line) {
    value = int.parse(line.strip())
    if value < -1000 || value > 1000 {
        return err("outside sensor range")
    }
    return value
}

report(list(int) samples) {
    if samples.len() == 0 {
        print("no samples")
        return
    }
    print(samples.len(), samples.min(), samples.max(), samples.sum() / samples.len())
}

list(int) readings = []
while true bound(10001) {
    line = read_line(stdin, max=128) ?? break
    match parse_reading(line) {
        ok(n) => readings.append(n)
        err(InvalidInteger _) => print("invalid number")
        err(e) => print(e)
    }
}
report(readings)

test "signed reading" {
    assert parse_reading("   -8 ") == -8
}

test "outliers" {
    match parse_reading("1234") {
        ok(_) => assert false
        err(str reason) => assert reason == "outside sensor range"
    }
}
