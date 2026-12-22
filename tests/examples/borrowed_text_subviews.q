// TARGETS: x86-64
// CHECK: <rt_view_text_span>
noinline inspect(str text) { print(text,text.len()) }
noinline relay(str text, int end) {
    inspect(text[1:end])
    inspect(text[:])
}
run(int n) {
    value = "x" + str(n) + "y"
    relay(value,3)
}
run(42)
