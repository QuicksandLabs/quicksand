// TARGETS: x86-64
// EXPECT: describe: alloc, effects(alloc, panic)
union Packet {
    Ping(int id)
    Start(str name)
    Data(str name, list(int) values)
    End()
}

describe(Packet packet) {
    return match packet {
        Ping(id) => f"ping {id}"
        Data(name, values) if values.len() > 0 => f"{name} sum={values.sum()}"
        Start(name) | Data(name, _) => f"start {name}"
        End() => "end"
    }
}

print(describe(Ping(5)))
print(describe(Start("altitude")))
print(describe(Data("altitude", [6, -4, 9])))
print(describe(End()))

test "empty batch" {
    assert describe(Data("empty", [])) == "start empty"
}

test "distinct packets" {
    assert Start("A") != Data("A", [])
}
