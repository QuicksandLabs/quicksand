// TARGETS: x86-64
// CHECK: <rt_move_view_text_owned_whole16>
noinline cut(str prefix, str suffix) {
    text = utf16(prefix + suffix)
    return text[1:4]
}
noinline inspect(utf16 text) {
    print(text, text.len(), text.count(utf16("𐐨")), sep="|")
}
noinline run(str prefix, str suffix) {
    let saved = cut(prefix,suffix)
    inspect(saved)
    let initial = utf16(prefix + suffix)
    mut growable(utf16) text = initial
    let view = copy(text[1:4])
    text += view
    inspect(view)
    print(text)
}
run("aé","𐐨b")
