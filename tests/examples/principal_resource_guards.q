// TARGETS: x86-64 aarch64 riscv64
// EXPECT: plain: no alloc
bool panic(StackOverflow) limited(bool flag) stack(1024) { return flag }
bool plain(bool flag) heap(0, static) { return flag }
bool err(TooDeep) recurse(bool flag) recursion(2) {
    if flag { return true }
    return recurse(flag)
}
bool handled(bool flag) {
    match limited(flag) { ok(value)=>{ return value } panic(StackOverflow _)=>{ return false } }
}
print(plain(true),handled(false),recurse(true))
match recurse(false) { err(e)=>print(e) }
