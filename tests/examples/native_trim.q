// TARGETS: x86-64
// CHECK: <rt_trim_native16>
noinline clean(str a, str b) {
    wide = utf16(a+b)
    return copy(wide.strip())
}
noinline inspect(utf16 value) {
    print(value, value.strip(utf16("xy")), sep="|")
}
inspect(clean("　xé","𐐨y "))
