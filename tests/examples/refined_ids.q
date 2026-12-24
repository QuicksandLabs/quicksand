// TARGETS: x86-64 aarch64 riscv64
// EXPECT: score: no alloc
distinct type UserId = int where self > 0
distinct type OrderId = int where self > 0
type Port = int where self > 0
relay(UserId id) { return id }
label(UserId id) { return id + 1 }
promote(long long value) { return value }
score(UserId id, Port port) { return promote(label(relay(id))) + promote(port) }
from_input(int n) { return (UserId) n }
print(score(from_input(7), (Port) 22))
match from_input(0) {
    ok(id) => print(id)
    panic(InvariantFailed _) => print("invalid id")
}
