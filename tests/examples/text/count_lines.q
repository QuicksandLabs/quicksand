// TARGETS: x86-64 aarch64 riscv64
// EXPECT: count_lines: no bounds check, no alloc, effects(none)
// EXPECT: count_scalar: no bounds check, no overflow check, no alloc
// CHECK-FN: count_lines
// CHECK-NOT: {{call|bl|jal}}
// CHECK x86-64: vpcmpeqb [[MATCH:{{ymm[0-9]+}}]],
// CHECK-NEXT x86-64: vpsubb [[MATCH]], {{ymm[0-9]+}}, [[MATCH]]
// CHECK aarch64: cmeq [[MASK:v[0-9]+]].16b,
// CHECK-NEXT aarch64: saddlp [[PAIR:v[0-9]+]].8h, [[MASK]].16b
// CHECK-NEXT aarch64: sadalp [[SUM:v[0-9]+]].4s, [[PAIR]].8h
// CHECK aarch64: ldrb [[BYTE:w[0-9]+]],
// CHECK aarch64: cset [[FLAG:x[0-9]+]], eq
// CHECK riscv64: lbu [[BYTE:t[0-6]]],
// CHECK riscv64: sltiu [[BYTE]], [[BYTE]], 1
// CHECK-NOT: popcnt
// CHECK-NOT: {{call|bl|jal}}
int count_lines(str text) {
    return text.count("\n")
}

int count_scalar(str text) {
    n = 0
    for c in text {
        if c == '\n' { n += 1 }
    }
    return n
}

log = "08:17:21 temperature 21.1\n08:17:22 temperature 21.0\n08:17:23 temperature 21.1\n"
print(count_lines(log), count_scalar(log))

test "partial trailing line" {
    assert count_lines("first\nsecond") == 1
    assert count_scalar("") == 0
}
