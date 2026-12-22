// TARGETS: x86-64
// CHECK: <rt_parse_whole_int>
noinline parse_number(str text) { return int.parse(text) }
noinline relay(str text) {
    saved = text
    return parse_number(saved)
}
noinline measure(str text) { return relay(text) + text.len() }
print(measure("123"), measure("7"))
