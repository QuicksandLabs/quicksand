// TARGETS: x86-64 aarch64 riscv64
// EXPECT: trigger: no alloc

dataclass Binding { str key; fn(int) -> int panic action }

louder(int volume) { return volume + 10 }

trigger(Binding binding, int volume) {
    return binding.action(volume)
}

let up = Binding("up", louder)
mut down = Binding("down", (volume) { return volume - 10 })
mut volume = trigger(up, 50)
print(up.key, volume)
volume = trigger(down, volume)
print(down.key, volume)
down.action = (volume) { return 0 }
print("mute", trigger(down, volume))
