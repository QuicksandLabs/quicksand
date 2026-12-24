// TARGETS: x86-64 aarch64 riscv64
// EXPECT: pair: no alloc

generic T
struct Pair { T first; T second }
pair(a, b) { return Pair(second=b, first=a) }
show(int a, int b, bool p, bool q) {
    print(pair(a,b).first, pair(a,b).second, pair(p,q).first, pair(p,q).second)
}
show(12,34,true,false)
