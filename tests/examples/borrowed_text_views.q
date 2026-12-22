// TARGETS: x86-64
// CHECK: <rt_print_text_span>
noinline inspect(str text) { print(text,text.len(),text.count("2"),int.parse(text)) }
noinline decorate(str text) { return "[" + text + "]" }
noinline whole_length(str text) { return text.len() }
run(int n) {
    text = "x" + str(n) + "y"
    view = text[1:-1]
    inspect(view)
    print(decorate(view),whole_length(text))
}
run(42)
