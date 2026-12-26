// TARGETS: x86-64 aarch64 riscv64
// EXPECT: choose: frame <= 272, no alloc

choose(int code) heap(0) {
    text = "41"
    if code < 0 {
        text = "7"
    } else if code > 0 {
        text = "123"
    }
    saved = text
    text = "9"
    print(saved, text, saved.len(), int.parse(saved))
}
choose(-1)
choose(0)
choose(1)
