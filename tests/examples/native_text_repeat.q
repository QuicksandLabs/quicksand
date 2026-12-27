// TARGETS: x86-64 aarch64 riscv64
// EXPECT: unit_copy: no alloc
noinline triple(str text) { return text*3 }
noinline repeat_owned(str text, int n) {
    mut result = text+"!"
    let alias = copy(result)
    result *= n
    return result,alias
}
noinline unit_copy(str text) heap(0) { return text*1 }
noinline empty_copy(str text) heap(0) { return text*0 }
noinline wide_repeat(utf16 text) { return text*2 }
utf16 text = "é𐐨"
print(triple("ab"),unit_copy("ab"),empty_copy("ab"),sep="|")
print(repeat_owned("ab",3),repeat_owned("ab",1),repeat_owned("ab",0),repeat_owned("ab",-1))
print(wide_repeat(text))
noinline repeated_result(str text, int n) {
    let source=text+"!"
    let repeated=source*n
    return repeated*n
}
print(repeated_result("x",2),repeated_result("x",1),repeated_result("x",0),sep="|")
