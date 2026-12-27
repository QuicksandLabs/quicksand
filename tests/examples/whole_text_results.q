// TARGETS: x86-64 aarch64 riscv64
// EXPECT: main: alloc
// CHECK x86-64: <rt_move_unique_whole_text>
noinline label(str first, str last) { return first + ":" + last }
noinline relay(str first, str last) { return label(first, last) }
text = relay("low", "high")
saved = copy(text)
text += "!"
print(text, saved, sep="|")
