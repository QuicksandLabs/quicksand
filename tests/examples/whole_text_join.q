// TARGETS: x86-64
// CHECK: <rt_unique_join_whole>
noinline render(str first, str middle, str last) {
    text = first + middle + last
    saved = copy(text)
    text += ":" + first
    print(text, saved, sep="|")
}
render("alpha", "-", "beta")
