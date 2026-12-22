// TARGETS: x86-64
// CHECK: <rt_move_slice>
noinline cut(str a, str b, int hi) {
    text = a+b
    return text[1:hi]
}
noinline relay(str a, str b, int hi) { return cut(a,b,hi) }
noinline inspect(str text) { print(text,text.len()) }
run(int n) {
    result = relay("abc","def",n)
    inspect(result)
    print(result)
}
run(5)
