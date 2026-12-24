// TARGETS: x86-64
// CHECK: <rt_unique_replace_spans16>
noinline transform(utf16 text, utf16 query, utf16 replacement) {
    return text.replace(query,replacement)
}
noinline show(str a, str b) {
    text = utf16(a+b)
    print(transform(text,text[1:3],text[3:4]),text,sep="|")
}
show("a𐐨","b𐐨")
