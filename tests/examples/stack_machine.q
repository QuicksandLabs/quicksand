// TARGETS: x86-64 aarch64 riscv64
// EXPECT: run: alloc
// EXPECT: count_pushes: no alloc

union Op { Push(int value); Add(); Mul(); Dup() }

int err panic run(list(Op) program) {
    mut list(int) stack = []
    for op in program {
        match op {
            Push(value) => stack.append(value)
            Add() => stack.append(stack.pop() + stack.pop())
            Mul() => stack.append(stack.pop() * stack.pop())
            Dup() => stack.append(stack[-1])
        }
    }
    return stack.pop()
}

count_pushes(list(Op) program) {
    mut n = 0
    for op in program {
        match op {
            Push(_) => n += 1
            Add() => continue
            Mul() => continue
            Dup() => continue
        }
    }
    return n
}

mut program = [Push(3), Dup(), Mul(), Push(4)]
program.append(Add())
print(program)
print(run(program), count_pushes(program))
