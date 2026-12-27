// TARGETS: x86-64 aarch64 riscv64
// EXPECT: main: no alloc
// CHECK x86-64: mov rax, qword [rbx]
// CHECK x86-64: mov rax, qword [rax]
noinline measure(str text, int extra) { return text.len() + extra }
print(measure("native", 1), measure("", 4))
