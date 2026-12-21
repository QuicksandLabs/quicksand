// TARGETS: x86-64
// EXPECT: describe: alloc

union Reading { Celsius(double degrees); Missing() }
dataclass Sensor { str name; Reading reading; list(int) history }

describe(Sensor s) { return f"sensor {s}" }

kitchen = Sensor("kitchen", Celsius(21.5), [20, 21])
attic = Sensor("attic", Missing(), [])
print(describe(kitchen))
print(describe(attic))
pair = (kitchen.name, attic.name)
print(str(pair))
