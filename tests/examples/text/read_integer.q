// TARGETS: x86-64
// EXPECT: read_number: no alloc

read_number() heap(0, static) { return int64.read_int(stdin, max=32) }

total = 0
while true {
    number = read_number() ?? break
    if number > 0 { total += 1 }
}
print(total)
