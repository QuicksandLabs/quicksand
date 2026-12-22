// TARGETS: x86-64
// CHECK: mov rax, qword [rbx]
// CHECK: mov rax, qword [rax]
noinline measure(str text, int extra) { return text.len() + extra }
print(measure("native", 1), measure("", 4))
