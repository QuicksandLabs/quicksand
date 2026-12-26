// TARGETS: x86-64 aarch64 riscv64
// EXPECT: issue_tickets: no alloc

ticket_counter(int first) {
    mut next = first
    return move () {
        next += 1
        return next - 1
    }
}

issue_tickets(int first, int count) {
    mut take = ticket_counter(first)
    for i in 0..count - 1 {
        print("ticket", take())
    }
    return take()
}

print("next free ticket", issue_tickets(100, 3))
